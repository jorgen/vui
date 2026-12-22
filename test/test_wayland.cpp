/*
Copyright (c) 2026 Jørgen Lind

  Permission is hereby granted, free of charge, to any person obtaining a copy of
  this software and associated documentation files (the "Software"), to deal in
  the Software without restriction, including without limitation the rights to
  use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
  of the Software, and to permit persons to whom the Software is furnished to do
  so, subject to the following conditions:

  The above copyright notice and this permission notice shall be included in
  all copies or substantial portions of the Software.

  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
  OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
  THE SOFTWARE.
*/

#if defined(VUI_HAVE_WAYLAND)

#include <doctest/doctest.h>

#include <algorithm>
#include <any>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <sys/mman.h>
#include <unistd.h>

#include <vio/event_loop.h>
#include <vui/ui/ui.h>
#include <vui/vui.h>
#include <vio/operation/sleep.h>
#include <vio/task.h>

#include "gui_test_helpers.h"
#include "ui_dock.h"

#include <wayland-client.h>

#if defined(VUI_HAVE_WAYLAND_MOCK)
#include "wayland_mock.h"
#endif

using namespace std::chrono_literals;

namespace
{
bool wayland_available()
{
  wl_display *probe = wl_display_connect(nullptr);
  if (!probe)
    return false;
  wl_display_disconnect(probe);
  return true;
}

vui::display_t open_wayland(vio::event_loop_t &loop, vui::display_config_t config = {})
{
  config.backend = "wayland";
  auto display = vui::display_t::open(loop, config);
  REQUIRE(display.has_value());
  CHECK(std::string(display->backend_name()) == "wayland");
  return std::move(*display);
}

class shm_painter_t
{
public:
  explicit shm_painter_t(wl_display *display)
  {
    _registry = wl_display_get_registry(display);
    wl_registry_add_listener(_registry, &listener, this);
    wl_display_roundtrip(display);
  }
  ~shm_painter_t()
  {
    if (_shm)
      wl_shm_destroy(_shm);
    wl_registry_destroy(_registry);
  }

  void paint(wl_surface *surface, vui::extent_t size, std::uint32_t colour)
  {
    const int stride = size.width * 4;
    const int bytes = stride * size.height;
    const int fd = memfd_create("vio-test", MFD_CLOEXEC);
    REQUIRE(fd >= 0);
    REQUIRE(ftruncate(fd, bytes) == 0);
    void *pixels = mmap(nullptr, static_cast<std::size_t>(bytes), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    REQUIRE(pixels != MAP_FAILED);
    auto *words = static_cast<std::uint32_t *>(pixels);
    for (int i = 0; i < size.width * size.height; ++i)
      words[i] = colour;
    munmap(pixels, static_cast<std::size_t>(bytes));
    wl_shm_pool *pool = wl_shm_create_pool(_shm, fd, bytes);
    wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, size.width, size.height, stride, WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_surface_attach(surface, buffer, 0, 0);
    wl_surface_damage_buffer(surface, 0, 0, size.width, size.height);
    wl_surface_commit(surface);
    wl_buffer_destroy(buffer);
  }

private:
  static void on_global(void *data, wl_registry *registry, std::uint32_t name, const char *interface, std::uint32_t)
  {
    if (std::strcmp(interface, wl_shm_interface.name) == 0)
      static_cast<shm_painter_t *>(data)->_shm = static_cast<wl_shm *>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
  }
  static void on_global_remove(void *, wl_registry *, std::uint32_t)
  {
  }
  static constexpr wl_registry_listener listener{&on_global, &on_global_remove};

  wl_registry *_registry = nullptr;
  wl_shm *_shm = nullptr;
};
} // namespace

TEST_CASE("wayland: a configured window delivers frames paced by the compositor")
{
  if (!wayland_available())
    return;
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_wayland(loop);
    {
      auto window = vui::window_t::create(display, {.title = "frames", .size = {240, 160}});
      REQUIRE(window.has_value());
      shm_painter_t painter(static_cast<wl_display *>(display.native_display()));
      auto *surface = static_cast<wl_surface *>(window->native().handle);
      std::uint64_t last = 0;
      for (int i = 0; i < 4; ++i)
      {
        auto frame = co_await window->frame();
        REQUIRE(frame.has_value());
        CHECK(frame->number > last);
        last = frame->number;
        CHECK(frame->size == vui::extent_t{240, 160});
        CHECK(frame->framebuffer.width == 240 * static_cast<int>(frame->scale));
        painter.paint(surface, frame->framebuffer, 0xff2040u + static_cast<std::uint32_t>(i));
      }
      CHECK(window->visible());
    }
    loop.stop();
  }(loop));
}

TEST_CASE("wayland: a size the client chooses comes back as a resize")
{
  if (!wayland_available())
    return;
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_wayland(loop);
    {
      auto window = vui::window_t::create(display, {.size = {200, 120}});
      co_await window->frame();
      auto sizes = window->subscribe<vui::resize_event_t>();
      REQUIRE(window->set_size({330, 210}).has_value());
      for (;;)
      {
        auto resized = co_await sizes;
        REQUIRE(resized.has_value());
        if (resized->size == vui::extent_t{330, 210})
          break;
      }
      CHECK(!window->set_position({10, 10}).has_value());
    }
    loop.stop();
  }(loop));
}

TEST_CASE("wayland: hiding unmaps the window and showing configures it again")
{
  if (!wayland_available())
    return;
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_wayland(loop);
    {
      auto window = vui::window_t::create(display, {.size = {100, 100}});
      co_await window->frame();
      window->hide();
      CHECK(!window->visible());
      window->show();
      auto frame = co_await window->frame();
      REQUIRE(frame.has_value());
      CHECK(frame->damaged);
      CHECK(window->visible());
    }
    loop.stop();
  }(loop));
}

TEST_CASE("wayland: a selection set before any input focus is refused and reads back empty")
{
  if (!wayland_available())
    return;
  vio::event_loop_t loop;
  std::string text;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::string &text) -> vio::task_t<void> {
    auto display = open_wayland(loop);
    display.set_clipboard_text("wayland text");
    co_await vio::sleep(loop, 50ms);
    auto got = co_await display.clipboard_text();
    REQUIRE(got.has_value());
    text = *got;
    loop.stop();
  }(loop, text));
  CHECK(text.empty());
}

TEST_CASE("wayland: the primary selection is there where the compositor offers it, refused before focus")
{
  if (!wayland_available())
    return;
  vio::event_loop_t loop;
  std::string text;
  bool supported = false;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::string &text, bool &supported) -> vio::task_t<void> {
    auto display = open_wayland(loop);
    supported = display.has_primary_selection();
    display.set_primary_text("selected");
    co_await vio::sleep(loop, 50ms);
    auto got = co_await display.primary_text();
    if (supported)
    {
      REQUIRE(got.has_value());
      text = *got;
    }
    else
      CHECK_FALSE(got.has_value());
    loop.stop();
  }(loop, text, supported));
  MESSAGE((std::string("primary selection ") + (supported ? "offered" : "not offered") + " by the compositor"));
  CHECK(text.empty());
}

// Against whatever compositor the tests run in, weston in CI: a child toplevel is nothing the mock
// can refuse.
TEST_CASE("wayland: a window that belongs to another is shown as its child, and a local drag needs a press")
{
  if (!wayland_available())
    return;
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_wayland(loop);
    auto *wayland = static_cast<wl_display *>(display.native_display());
    {
      shm_painter_t painter(wayland);
      const auto drawn = [&](vui::window_t &window, std::uint32_t colour) -> vio::task_t<void> {
        for (int i = 0; i < 2; ++i)
        {
          auto frame = co_await window.frame();
          REQUIRE(frame.has_value());
          painter.paint(static_cast<wl_surface *>(window.native().handle), frame->size, colour);
        }
      };
      auto owner = vui::window_t::create(display, {.title = "owner", .size = {240, 160}});
      REQUIRE(owner.has_value());
      auto owned = vui::window_t::create(display, {.title = "owned", .size = {160, 120}, .owner = &*owner});
      REQUIRE(owned.has_value());
      // One that is shown later is tied to its owner then.
      auto later = vui::window_t::create(display, {.title = "owned later", .size = {160, 120}, .visible = false, .owner = &*owner});
      REQUIRE(later.has_value());
      co_await drawn(*owner, 0xff203040);
      co_await drawn(*owned, 0xff402030);
      later->show();
      co_await drawn(*later, 0xff304020);

      vui::drag_data_t data;
      data.object = 1;
      CHECK_FALSE(owner->start_local_drag(data, {.carry = &*owned, .grab = {10, 10}}));

      // What is owned closes, and the owner goes on.
      later->close();
      owned->close();
      co_await drawn(*owner, 0xff203040);
      wl_display_roundtrip(wayland);
      CHECK(wl_display_get_error(wayland) == 0);
    }
    loop.stop();
  }(loop));
}

// A drag among the program's windows through a real compositor (G111), run by hand: with
// VUI_REAL_LOCAL_DRAG=1, inside a compositor that is the test's own. test/run_kwin.sh starts a KWin
// on a virtual output for it, apart from any desktop session, and never one that somebody is using:
// the test moves the pointer and presses its button.

namespace
{
// org_kde_kwin_fake_input as far as its fourth version, of which the pointer's moves and button
// and the keyboard's keys are used here. KWin gives it to clients it trusts, and a private instance
// started with KWIN_WAYLAND_NO_PERMISSION_CHECKS=1 to any. It is written out because its XML comes
// with Plasma and not with wayland-protocols.
const wl_interface *no_objects[3] = {nullptr, nullptr, nullptr};
const wl_message fake_input_requests[] = {{"authenticate", "ss", no_objects},  {"pointer_motion", "ff", no_objects}, {"button", "uu", no_objects},  {"axis", "uf", no_objects},
                                          {"touch_down", "2uff", no_objects},  {"touch_motion", "2uff", no_objects}, {"touch_up", "2u", no_objects}, {"touch_cancel", "2", no_objects},
                                          {"touch_frame", "2", no_objects},    {"pointer_motion_absolute", "3ff", no_objects}, {"keyboard_key", "4uu", no_objects}};
const wl_interface fake_input_interface = {"org_kde_kwin_fake_input", 4, 11, fake_input_requests, 0, nullptr};

class fake_pointer_t
{
public:
  explicit fake_pointer_t(wl_display *display)
    : _display(display)
  {
    _registry = wl_display_get_registry(display);
    wl_registry_add_listener(_registry, &registry_listener, this);
    wl_display_roundtrip(display);
    wl_display_roundtrip(display);
    if (_input)
      wl_proxy_marshal_flags(_input, 0, nullptr, _version, 0, "vui tests", "a drag among the program's windows");
  }
  ~fake_pointer_t()
  {
    if (_input)
      wl_proxy_destroy(_input);
    if (_output)
      wl_output_destroy(_output);
    wl_registry_destroy(_registry);
  }

  [[nodiscard]] bool available() const noexcept
  {
    return _input && _size.width > 0 && _size.height > 0;
  }
  [[nodiscard]] bool has_keyboard() const noexcept
  {
    return _version >= 4;
  }
  [[nodiscard]] vui::extent_t output() const noexcept
  {
    return _size;
  }
  [[nodiscard]] vui::point_t at() const noexcept
  {
    return _at;
  }

  // The compositor stops the pointer at the output's edge, so a move far past its corner leaves it
  // in the corner, and every place after is counted from there.
  void home()
  {
    move(-100000, -100000);
  }
  void move(double dx, double dy)
  {
    wl_proxy_marshal_flags(_input, 1, nullptr, _version, 0, wl_fixed_from_double(dx), wl_fixed_from_double(dy));
    wl_display_flush(_display);
    _at = {std::clamp(_at.x + dx, 0.0, _size.width - 1.0), std::clamp(_at.y + dy, 0.0, _size.height - 1.0)};
  }
  void go(vui::point_t to)
  {
    move(to.x - _at.x, to.y - _at.y);
  }
  void button(bool pressed)
  {
    wl_proxy_marshal_flags(_input, 2, nullptr, _version, 0, 0x110u, pressed ? 1u : 0u);
    wl_display_flush(_display);
  }
  // A key by its evdev code.
  void key(std::uint32_t code, bool pressed)
  {
    wl_proxy_marshal_flags(_input, 10, nullptr, _version, 0, code, pressed ? 1u : 0u);
    wl_display_flush(_display);
  }

private:
  static void on_global(void *data, wl_registry *registry, std::uint32_t name, const char *interface, std::uint32_t version)
  {
    auto *self = static_cast<fake_pointer_t *>(data);
    if (std::strcmp(interface, fake_input_interface.name) == 0)
    {
      self->_version = std::min(version, 4u);
      self->_input = static_cast<wl_proxy *>(wl_registry_bind(registry, name, &fake_input_interface, self->_version));
    }
    else if (std::strcmp(interface, wl_output_interface.name) == 0 && !self->_output)
    {
      self->_output = static_cast<wl_output *>(wl_registry_bind(registry, name, &wl_output_interface, 1));
      wl_output_add_listener(self->_output, &output_listener, self);
    }
  }
  static void on_global_remove(void *, wl_registry *, std::uint32_t)
  {
  }
  static void on_geometry(void *, wl_output *, std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::int32_t, const char *, const char *, std::int32_t)
  {
  }
  static void on_mode(void *data, wl_output *, std::uint32_t flags, std::int32_t width, std::int32_t height, std::int32_t)
  {
    if (flags & WL_OUTPUT_MODE_CURRENT)
      static_cast<fake_pointer_t *>(data)->_size = {width, height};
  }
  static void on_done(void *, wl_output *)
  {
  }
  static void on_scale(void *, wl_output *, std::int32_t)
  {
  }
  static constexpr wl_registry_listener registry_listener{&on_global, &on_global_remove};
  // Bound at version 1, which has only the first two events.
  static constexpr wl_output_listener output_listener{.geometry = &on_geometry, .mode = &on_mode, .done = &on_done, .scale = &on_scale};

  wl_display *_display;
  wl_registry *_registry = nullptr;
  wl_proxy *_input = nullptr;
  wl_output *_output = nullptr;
  std::uint32_t _version = 0;
  vui::extent_t _size;
  vui::point_t _at;
};

// What a window has reported so far, kept by a coroutine that listens until the window closes.
struct heard_t
{
  bool inside = false;
  bool focused = false;
  vui::point_t at;
  int presses = 0;
  int releases = 0;
  std::vector<vui::drop_event_t> drops;
  std::vector<vui::drop_action_t> ends;

  [[nodiscard]] bool over(vui::point_t where) const
  {
    return !drops.empty() && drops.back().phase != vui::drop_phase_t::leave && drops.back().phase != vui::drop_phase_t::drop && std::abs(drops.back().position.x - where.x) <= 2 && std::abs(drops.back().position.y - where.y) <= 2;
  }
  [[nodiscard]] bool pointer_at(vui::point_t where) const
  {
    return inside && std::abs(at.x - where.x) <= 2 && std::abs(at.y - where.y) <= 2;
  }
};

vio::task_t<void> listen(vui::window_t &window, heard_t &heard)
{
  auto events = window.subscribe<vui::pointer_enter_event_t, vui::pointer_move_event_t, vui::pointer_button_event_t, vui::drop_event_t, vui::drag_end_event_t, vui::focus_event_t>();
  while (auto event = co_await events)
  {
    if (const auto *focus = std::get_if<vui::focus_event_t>(&*event))
      heard.focused = focus->focused;
    else if (const auto *entered = std::get_if<vui::pointer_enter_event_t>(&*event))
    {
      heard.inside = entered->entered;
      if (entered->entered)
        heard.at = entered->position;
    }
    else if (const auto *moved = std::get_if<vui::pointer_move_event_t>(&*event))
      heard.at = moved->position;
    else if (const auto *button = std::get_if<vui::pointer_button_event_t>(&*event))
      ++(button->pressed ? heard.presses : heard.releases);
    else if (const auto *drop = std::get_if<vui::drop_event_t>(&*event))
      heard.drops.push_back(*drop);
    else if (const auto *ended = std::get_if<vui::drag_end_event_t>(&*event))
      heard.ends.push_back(ended->action);
  }
}

template <typename Ready>
vio::task_t<bool> eventually(vio::event_loop_t &loop, Ready ready, int turns = 400)
{
  for (int turn = 0; turn < turns; ++turn)
  {
    if (ready())
      co_return true;
    co_await vio::sleep(loop, 5ms);
  }
  co_return ready();
}

// The window's first frame: it is on the screen once this is committed.
vio::task_t<void> show(shm_painter_t &painter, vui::window_t &window, std::uint32_t colour)
{
  auto frame = co_await window.frame();
  REQUIRE(frame.has_value());
  painter.paint(static_cast<wl_surface *>(window.native().handle), frame->size, colour);
}

// The pointer goes there as a hand moves it, a little at a time.
vio::task_t<void> glide(vio::event_loop_t &loop, fake_pointer_t &pointer, vui::point_t to)
{
  const auto from = pointer.at();
  const int steps = std::max(1, static_cast<int>(std::max(std::abs(to.x - from.x), std::abs(to.y - from.y)) / 8));
  for (int step = 1; step <= steps; ++step)
  {
    pointer.go({from.x + (to.x - from.x) * step / steps, from.y + (to.y - from.y) * step / steps});
    co_await vio::sleep(loop, 4ms);
  }
}

// The pointer goes straight down until it is in the window: from a window's title bar into its
// content.
vio::task_t<bool> into(vio::event_loop_t &loop, fake_pointer_t &pointer, const heard_t &heard)
{
  for (int step = 0; step < 12 && !heard.inside; ++step)
  {
    pointer.move(0, 10);
    co_await vio::sleep(loop, 30ms);
  }
  co_await vio::sleep(loop, 30ms);
  co_return heard.inside;
}

// Where the compositor put a window's content: the pointer is taken over the output until the
// window says the pointer is in it, and where in it.
vio::task_t<std::optional<vui::point_t>> locate(vio::event_loop_t &loop, fake_pointer_t &pointer, const heard_t &heard, vui::extent_t size)
{
  const auto output = pointer.output();
  std::vector<vui::point_t> places{{output.width / 2.0, output.height / 2.0}};
  for (double y = size.height / 4.0; y < output.height; y += size.height / 2.0)
  {
    for (double x = size.width / 4.0; x < output.width; x += size.width / 2.0)
      places.push_back({x, y});
  }
  for (const auto &place : places)
  {
    pointer.go(place);
    if (co_await eventually(loop, [&] { return heard.inside; }, 16))
    {
      co_await vio::sleep(loop, 20ms);
      co_return vui::point_t{place.x - heard.at.x, place.y - heard.at.y};
    }
  }
  co_return std::nullopt;
}
} // namespace

TEST_CASE("wayland: a real local drag moves a window with the pointer and gives it to the window under it")
{
  const char *wanted = std::getenv("VUI_REAL_LOCAL_DRAG");
  if (!wanted || std::string(wanted) != "1")
  {
    MESSAGE("set VUI_REAL_LOCAL_DRAG=1 inside a compositor of the test's own (test/run_kwin.sh) to run a drag through it, skipped");
    return;
  }
  REQUIRE(wayland_available());
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_wayland(loop);
    auto *wayland = static_cast<wl_display *>(display.native_display());
    {
      fake_pointer_t pointer(wayland);
      REQUIRE(pointer.available());
      shm_painter_t painter(wayland);
      const auto move = vui::drop_action_t::move;
      const auto none = vui::drop_action_t::none;
      const vui::extent_t main_size{400, 300};
      auto main = vui::window_t::create(display, {.title = "vui local drag: main", .size = main_size});
      REQUIRE(main.has_value());
      heard_t in_main;
      auto main_listens = listen(*main, in_main);
      co_await show(painter, *main, 0xff2b3a55);
      pointer.home();
      const auto found = co_await locate(loop, pointer, in_main, main_size);
      REQUIRE(found.has_value());
      // The drags below leave the window by its top left corner, which needs room there.
      REQUIRE(found->x >= 120);
      REQUIRE(found->y >= 120);
      const auto in_window = [origin = *found](double x, double y) { return vui::point_t{origin.x + x, origin.y + y}; };
      const bool carries = main->carries_window();
      MESSAGE("the main window's content is at " << found->x << "," << found->y << ", and a drag carries a window: " << carries);

      vui::drag_data_t data;
      data.object = std::string("a panel");
      const vui::point_t grab{30, 12};

      // A panel is taken out of the main window: the button goes down in it, a window is made for
      // the panel and handed to the drag before it is first drawn.
      co_await glide(loop, pointer, in_window(40, 20));
      REQUIRE(co_await eventually(loop, [&] { return in_main.pointer_at({40, 20}); }));
      pointer.button(true);
      REQUIRE(co_await eventually(loop, [&] { return in_main.presses == 1; }));
      auto floating = vui::window_t::create(display, {.title = "vui local drag: floating", .size = {240, 160}, .owner = &*main});
      REQUIRE(floating.has_value());
      heard_t in_floating;
      auto floating_listens = listen(*floating, in_floating);
      REQUIRE(main->start_local_drag(data, {.carry = &*floating, .grab = grab}));
      CHECK_FALSE(main->start_local_drag(data));
      co_await show(painter, *floating, 0xff7a4f2a);
      // See-through while it is carried, through wp_alpha_modifier_v1 where the compositor has it:
      // each change asks for a frame, whose commit carries it.
      floating->set_opacity(0.5f);
      co_await show(painter, *floating, 0xff7a4f2a);
      floating->set_opacity(1.0f);
      co_await show(painter, *floating, 0xff7a4f2a);
      wl_display_roundtrip(wayland);
      CHECK(wl_display_get_error(wayland) == 0);
      co_await glide(loop, pointer, in_window(60, 40));
      REQUIRE(co_await eventually(loop, [&] { return in_main.over({60, 40}); }));
      CHECK(in_main.drops.front().phase == vui::drop_phase_t::enter);
      CHECK(in_main.drops.front().allowed == move);
      REQUIRE(in_main.drops.front().data);
      const auto *object = std::any_cast<std::string>(&in_main.drops.front().data->object);
      REQUIRE(object);
      CHECK(*object == "a panel");

      // Off the main window, and let go over nothing: the drag was taken by nobody.
      co_await glide(loop, pointer, in_window(-80, -80));
      REQUIRE(co_await eventually(loop, [&] { return in_main.drops.back().phase == vui::drop_phase_t::leave; }));
      pointer.button(false);
      REQUIRE(co_await eventually(loop, [&] { return in_main.ends.size() == 1 && in_main.releases == 1; }));
      CHECK(in_main.ends.back() == none);

      // How far a carried window's content is from where the pointer holds it: see below.
      vui::point_t frame;
      if (!carries)
      {
        // Nothing moved the floating window. A drop the main window takes is a move all the same.
        co_await vio::sleep(loop, 100ms);
        CHECK_FALSE(in_floating.pointer_at(grab));
        co_await glide(loop, pointer, in_window(40, 20));
        REQUIRE(co_await eventually(loop, [&] { return in_main.pointer_at({40, 20}); }));
        pointer.button(true);
        REQUIRE(co_await eventually(loop, [&] { return in_main.presses == 2; }));
        REQUIRE(main->start_local_drag(data, {.carry = &*floating, .grab = grab}));
        co_await glide(loop, pointer, in_window(60, 40));
        REQUIRE(co_await eventually(loop, [&] { return in_main.over({60, 40}); }));
        main->accept_drop(move);
        co_await vio::sleep(loop, 100ms);
        pointer.move(2, 2);
        REQUIRE(co_await eventually(loop, [&] { return in_main.over({62, 42}); }));
        pointer.button(false);
        REQUIRE(co_await eventually(loop, [&] { return in_main.drops.back().phase == vui::drop_phase_t::drop && in_main.ends.size() == 2; }));
        CHECK(in_main.drops.back().action == move);
        CHECK(in_main.ends.back() == move);
        CHECK(wl_display_get_error(wayland) == 0);
      }
      else
      {
        // The compositor moved the floating window with the pointer and left it where the button
        // came up, hanging from the pointer by `grab`. KWin counts that from the corner of the
        // frame it draws around the window, where the protocol says the window's own geometry, so
        // the content is lower by the title bar: the pointer goes down until it is in the content,
        // and the difference is the frame's.
        const auto let_go = pointer.at();
        REQUIRE(co_await into(loop, pointer, in_floating));
        frame = {pointer.at().x - in_floating.at.x - (let_go.x - grab.x), pointer.at().y - in_floating.at.y - (let_go.y - grab.y)};
        MESSAGE("the carried window's content is " << frame.x << "," << frame.y << " from where the pointer held it; the keyboard is in the carried window: " << in_floating.focused << ", in the main one: " << in_main.focused);
        CHECK(frame.x >= -1);
        CHECK(frame.x <= 16);
        CHECK(frame.y >= -1);
        CHECK(frame.y <= 80);
        // It was passed over as a target all the way.
        CHECK(in_floating.drops.empty());

        // The floating window is dragged by its own content back over the main window, which takes
        // it. The window under the carried one is what hears the drag, and the carried one nothing.
        // It is held far enough down that the pointer is still in its content afterwards.
        pointer.move(30 - in_floating.at.x, 110 - in_floating.at.y);
        REQUIRE(co_await eventually(loop, [&] { return in_floating.pointer_at({30, 110}); }));
        pointer.button(true);
        REQUIRE(co_await eventually(loop, [&] { return in_floating.presses == 1; }));
        const vui::point_t held{30 - frame.x, 110 - frame.y};
        REQUIRE(floating->start_local_drag(data, {.carry = &*floating, .grab = {30, 110}}));
        co_await glide(loop, pointer, in_window(60, 40));
        REQUIRE(co_await eventually(loop, [&] { return in_main.over({60, 40}); }));
        main->accept_drop(move);
        co_await vio::sleep(loop, 100ms);
        pointer.move(2, 2);
        REQUIRE(co_await eventually(loop, [&] { return in_main.over({62, 42}); }));
        pointer.button(false);
        REQUIRE(co_await eventually(loop, [&] { return in_main.drops.back().phase == vui::drop_phase_t::drop; }));
        CHECK(in_main.drops.back().action == move);
        REQUIRE(co_await eventually(loop, [&] { return in_floating.ends.size() == 1 && in_floating.releases == 1; }));
        CHECK(in_floating.ends.back() == move);
        CHECK(in_floating.drops.empty());
        REQUIRE(co_await eventually(loop, [&] { return in_floating.inside; }));
        CHECK(in_floating.pointer_at(held));

        // The same again, and the floating window is closed the moment the drop is heard, as a
        // toolkit does that has taken the panel back: before the window's source was told anything.
        pointer.button(true);
        REQUIRE(co_await eventually(loop, [&] { return in_floating.presses == 2; }));
        REQUIRE(floating->start_local_drag(data, {.carry = &*floating, .grab = in_floating.at}));
        co_await glide(loop, pointer, in_window(80, 60));
        REQUIRE(co_await eventually(loop, [&] { return in_main.over({80, 60}); }));
        main->accept_drop(move);
        co_await vio::sleep(loop, 100ms);
        pointer.move(2, 2);
        REQUIRE(co_await eventually(loop, [&] { return in_main.over({82, 62}); }));
        pointer.button(false);
        REQUIRE(co_await eventually(loop, [&] { return in_main.drops.back().phase == vui::drop_phase_t::drop; }));
        floating->close();
        co_await std::move(floating_listens);
        co_await vio::sleep(loop, 200ms);
        CHECK(wl_display_get_error(wayland) == 0);
        pointer.move(3, 3);
        REQUIRE(co_await eventually(loop, [&] { return in_main.pointer_at({85, 65}); }));

        // A window that is shown only once the drag is on its way is carried from then on.
        co_await glide(loop, pointer, in_window(40, 20));
        REQUIRE(co_await eventually(loop, [&] { return in_main.pointer_at({40, 20}); }));
        pointer.button(true);
        REQUIRE(co_await eventually(loop, [&] { return in_main.presses == 2; }));
        auto second = vui::window_t::create(display, {.title = "vui local drag: second", .size = {240, 160}, .visible = false, .owner = &*main});
        REQUIRE(second.has_value());
        heard_t in_second;
        auto second_listens = listen(*second, in_second);
        REQUIRE(main->start_local_drag(data, {.carry = &*second, .grab = grab}));
        co_await glide(loop, pointer, in_window(50, 30));
        second->show();
        co_await show(painter, *second, 0xff2a7a4f);
        co_await glide(loop, pointer, in_window(-80, -80));
        pointer.button(false);
        REQUIRE(co_await eventually(loop, [&] { return in_main.ends.size() == 2 && in_main.releases == 2; }));
        CHECK(in_main.ends.back() == none);
        const auto second_let_go = pointer.at();
        REQUIRE(co_await into(loop, pointer, in_second));
        CHECK(std::abs(pointer.at().x - in_second.at.x - (second_let_go.x - grab.x) - frame.x) <= 2);
        CHECK(std::abs(pointer.at().y - in_second.at.y - (second_let_go.y - grab.y) - frame.y) <= 2);
        CHECK(in_second.drops.empty());

        // A window that closes while it is being dragged: the drag is nobody's from then on, no
        // window hears of it, and the next drag starts as any.
        pointer.button(true);
        REQUIRE(co_await eventually(loop, [&] { return in_second.presses == 1; }));
        REQUIRE(second->start_local_drag(data, {.carry = &*second, .grab = in_second.at}));
        co_await glide(loop, pointer, in_window(-60, -70));
        second->close();
        co_await std::move(second_listens);
        co_await vio::sleep(loop, 100ms);
        const auto drops_so_far = in_main.drops.size();
        co_await glide(loop, pointer, in_window(40, 20));
        pointer.button(false);
        co_await vio::sleep(loop, 200ms);
        CHECK(wl_display_get_error(wayland) == 0);
        CHECK(in_main.drops.size() == drops_so_far);
        pointer.move(3, 3);
        REQUIRE(co_await eventually(loop, [&] { return in_main.pointer_at({43, 23}); }));
        const int released = in_main.releases;
        pointer.button(true);
        REQUIRE(co_await eventually(loop, [&] { return in_main.presses == 3; }));
        REQUIRE(main->start_local_drag(data));
        co_await glide(loop, pointer, in_window(60, 40));
        REQUIRE(co_await eventually(loop, [&] { return in_main.over({60, 40}); }));
        pointer.button(false);
        REQUIRE(co_await eventually(loop, [&] { return in_main.ends.size() == 3 && in_main.releases == released + 1; }));
        CHECK(in_main.ends.back() == none);
        CHECK(wl_display_get_error(wayland) == 0);
      }
      // Escape ends a drag, even over a window that would take it. That is the compositor's doing:
      // it has the keyboard for as long as a drag lasts.
      if (pointer.has_keyboard())
      {
        co_await glide(loop, pointer, in_window(40, 20));
        REQUIRE(co_await eventually(loop, [&] { return in_main.pointer_at({40, 20}); }));
        const auto ends = in_main.ends.size();
        const int presses = in_main.presses;
        pointer.button(true);
        REQUIRE(co_await eventually(loop, [&] { return in_main.presses == presses + 1; }));
        REQUIRE(main->start_local_drag(data));
        co_await glide(loop, pointer, in_window(60, 40));
        REQUIRE(co_await eventually(loop, [&] { return in_main.over({60, 40}); }));
        main->accept_drop(move);
        co_await vio::sleep(loop, 100ms);
        pointer.key(1, true);
        pointer.key(1, false);
        REQUIRE(co_await eventually(loop, [&] { return in_main.ends.size() == ends + 1; }));
        CHECK(in_main.ends.back() == none);
        CHECK(in_main.drops.back().phase == vui::drop_phase_t::leave);
        pointer.button(false);
        co_await vio::sleep(loop, 100ms);
        CHECK(wl_display_get_error(wayland) == 0);
      }
      // A window without the compositor's frame hangs from the pointer exactly where it is held.
      if (carries)
      {
        co_await glide(loop, pointer, in_window(40, 20));
        REQUIRE(co_await eventually(loop, [&] { return in_main.pointer_at({40, 20}); }));
        const auto ends = in_main.ends.size();
        const int presses = in_main.presses;
        const int releases = in_main.releases;
        pointer.button(true);
        REQUIRE(co_await eventually(loop, [&] { return in_main.presses == presses + 1; }));
        auto bare = vui::window_t::create(display, {.title = "vui local drag: bare", .size = {200, 120}, .decorated = false, .owner = &*main});
        REQUIRE(bare.has_value());
        heard_t in_bare;
        auto bare_listens = listen(*bare, in_bare);
        const vui::point_t held{25, 15};
        REQUIRE(main->start_local_drag(data, {.carry = &*bare, .grab = held}));
        co_await show(painter, *bare, 0xff5a2a7a);
        co_await glide(loop, pointer, in_window(-80, -80));
        pointer.button(false);
        REQUIRE(co_await eventually(loop, [&] { return in_main.ends.size() == ends + 1 && in_main.releases == releases + 1; }));
        CHECK(in_main.ends.back() == none);
        pointer.move(1, 1);
        REQUIRE(co_await eventually(loop, [&] { return in_bare.inside; }));
        CHECK(in_bare.pointer_at({held.x + 1, held.y + 1}));
        CHECK(in_bare.drops.empty());
        bare->close();
        co_await std::move(bare_listens);
        CHECK(wl_display_get_error(wayland) == 0);
      }
      // The button comes up just as a drag is asked for: the compositor has seen the release, the
      // program not yet. The compositor never takes the drag up, and the release comes as any.
      // What was made for the drag is kept, since nothing says it ended, and the window it was to
      // carry is carried by the next: the main window itself, which this moves.
      if (carries)
      {
        co_await glide(loop, pointer, in_window(40, 100));
        REQUIRE(co_await eventually(loop, [&] { return in_main.pointer_at({40, 100}); }));
        const auto ends = in_main.ends.size();
        const int presses = in_main.presses;
        const int releases = in_main.releases;
        pointer.button(true);
        REQUIRE(co_await eventually(loop, [&] { return in_main.presses == presses + 1; }));
        pointer.button(false);
        REQUIRE(main->start_local_drag(data, {.carry = &*main, .grab = {40, 100}}));
        REQUIRE(co_await eventually(loop, [&] { return in_main.ends.size() == ends + 1 && in_main.releases == releases + 1; }));
        CHECK(in_main.ends.back() == none);
        co_await vio::sleep(loop, 100ms);
        CHECK(wl_display_get_error(wayland) == 0);
        pointer.move(1, 1);
        REQUIRE(co_await eventually(loop, [&] { return in_main.pointer_at({41, 101}); }));
        pointer.button(true);
        REQUIRE(co_await eventually(loop, [&] { return in_main.presses == presses + 2; }));
        REQUIRE(main->start_local_drag(data, {.carry = &*main, .grab = {41, 101}}));
        co_await glide(loop, pointer, {pointer.at().x + 30, pointer.at().y + 20});
        pointer.button(false);
        REQUIRE(co_await eventually(loop, [&] { return in_main.ends.size() == ends + 2 && in_main.releases == releases + 2; }));
        CHECK(in_main.ends.back() == none);
        REQUIRE(co_await eventually(loop, [&] { return in_main.inside; }));
        CHECK(in_main.pointer_at({41 - frame.x, 101 - frame.y}));
        CHECK(wl_display_get_error(wayland) == 0);
      }
      if (*floating)
      {
        floating->close();
        co_await std::move(floating_listens);
      }
      main->close();
      co_await std::move(main_listens);
    }
    loop.stop();
  }(loop));
}

// The same through the toolkit (G111): a panel's tab is pulled out of a window that vui::run draws,
// its window goes with the pointer, and it is docked back, by the same pointer in the same private
// compositor. Where no window can be carried the panel stays until it is let go.

namespace
{

struct dock_part_t
{
  vui::input_source_t body;
  int started = 0;
  int ended = 0;

  vui::node_t view() const
  {
    return vui::box_t{.size = {160, 120}, .color = {0.2f, 0.3f, 0.45f, 1}, .events = body};
  }
  vui::behaviour_t behave(vui::scope_t &)
  {
    struct ended_t
    {
      int &count;
      ~ended_t()
      {
        ++count;
      }
    } at_end{ended};
    ++started;
    auto presses = vui::subscribe<vui::press_event_t>(body);
    while (co_await presses)
    {
    }
  }
};

struct dock_root_t
{
  dock_part_t left, right;
  vui::input_source_t slot_left, slot_right, idle;
  vui::scope_t *scope = nullptr;

  vui::node_t view() const
  {
    vui::row_t row{.align = vui::align_t::stretch};
    row.children.push_back(vui::box_t{.events = slot_left, .grow = 1, .align_x = vui::align_t::stretch, .align_y = vui::align_t::stretch, .children = {vui::mount(left).dockable({.title = "Left"})}});
    row.children.push_back(vui::box_t{.events = slot_right, .grow = 1, .align_x = vui::align_t::stretch, .align_y = vui::align_t::stretch, .children = {vui::mount(right).dockable({.title = "Right"})}});
    return row;
  }
  vui::behaviour_t behave(vui::scope_t &s)
  {
    scope = &s;
    auto never = vui::subscribe<vui::press_event_t>(idle);
    while (co_await never)
    {
    }
  }
};

using dock_seen_t = std::vector<std::pair<vui::rect_t, const vui::input_source_t *>>;

vui::rect_t place_of(const dock_seen_t &seen, const vui::input_source_t *source)
{
  for (const auto &[rect, from] : seen)
  {
    if (from == source)
      return rect;
  }
  return {};
}

// The middle of the square a drag is aimed at over a leaf, as the toolkit lays the squares out:
// the one in the middle, or the one to its right.
vui::point_t dock_square(const vui::rect_t &leaf, bool right)
{
  const int size = std::clamp((std::min(leaf.width, leaf.height) - 24) / 3, 12, 34);
  const double x = leaf.x + (leaf.width - size) / 2 + size / 2.0;
  const double y = leaf.y + (leaf.height - size) / 2 + size / 2.0;
  return {right ? x + size + 6 : x, y};
}
} // namespace

TEST_CASE("wayland: a real local drag takes a panel out of its window and docks it back")
{
  const char *wanted = std::getenv("VUI_REAL_LOCAL_DRAG");
  if (!wanted || std::string(wanted) != "1")
  {
    MESSAGE("set VUI_REAL_LOCAL_DRAG=1 inside a compositor of the test's own (test/run_kwin.sh) to drag a panel through it, skipped");
    return;
  }
  REQUIRE(wayland_available());
  vio::event_loop_t loop;
  run_gui_test(
    loop,
    [](vio::event_loop_t &loop) -> vio::task_t<void> {
      auto display = open_wayland(loop);
      auto *wayland = static_cast<wl_display *>(display.native_display());
      {
        fake_pointer_t pointer(wayland);
        REQUIRE(pointer.available());
        const vui::extent_t main_size{560, 360};
        auto main = vui::window_t::create(display, {.title = "vui dock: main", .size = main_size});
        REQUIRE(main.has_value());
        heard_t in_main;
        auto main_listens = listen(*main, in_main);
        dock_root_t root;
        dock_seen_t seen;
        vui::run_config_t config;
        config.on_layout = [&seen](std::span<const vui::draw_item_t> items)
        {
          seen.clear();
          for (const auto &item : items)
            seen.emplace_back(item.rect, item.box->events.source);
        };
        auto running = vui::run(*main, root, std::move(config));
        REQUIRE(co_await eventually(loop, [&] { return root.scope != nullptr && place_of(seen, &root.slot_left).width > 0; }));
        co_await vio::sleep(loop, 200ms);
        pointer.home();
        const auto found = co_await locate(loop, pointer, in_main, main_size);
        REQUIRE(found.has_value());
        REQUIRE(found->x >= 120);
        REQUIRE(found->y >= 120);
        // A place in the layout as one in the window, and as one on the output.
        const auto unit = root.scope->to_logical({1, 1});
        const auto in_window = [unit](double x, double y) { return vui::point_t{x / unit.x, y / unit.y}; };
        const auto on_output = [unit, origin = *found](double x, double y) { return vui::point_t{origin.x + x / unit.x, origin.y + y / unit.y}; };
        const auto where = [&] { return vui::docked(*root.scope, root.left); };
        const bool carries = main->carries_window();
        MESSAGE("the main window's content is at " << found->x << "," << found->y << ", and a drag carries a window: " << carries);

        // The left panel's tab is pressed and pulled.
        auto home = place_of(seen, &root.slot_left);
        const vui::point_t tab{home.x + 12.0, home.y + 8.0};
        co_await glide(loop, pointer, on_output(tab.x, tab.y));
        REQUIRE(co_await eventually(loop, [&] { return in_main.pointer_at(in_window(tab.x, tab.y)); }));
        pointer.button(true);
        REQUIRE(co_await eventually(loop, [&] { return in_main.presses == 1; }));
        co_await glide(loop, pointer, on_output(tab.x + 30, tab.y + 20));

        if (carries)
        {
          // It is in a window of its own at once, and that window goes with the pointer.
          REQUIRE(co_await eventually(loop, [&] { return where() == vui::docked_t::floating; }));
          vui::window_t *floating = nullptr;
          for (const auto &info : vui::internal::dock_panels(*root.scope))
          {
            if (info.component == &root.left)
              floating = info.window;
          }
          REQUIRE(floating != nullptr);
          REQUIRE(floating != &*main);
          heard_t in_floating;
          auto floating_listens = listen(*floating, in_floating);
          co_await glide(loop, pointer, on_output(-90, -90));
          co_await vio::sleep(loop, 100ms);
          pointer.button(false);
          REQUIRE(co_await eventually(loop, [&] { return in_main.ends.size() == 1; }));
          CHECK(in_main.ends.back() == vui::drop_action_t::none);
          CHECK(where() == vui::docked_t::floating);
          CHECK(root.left.started == 1);
          // The window is where the pointer let it go: straight down from the pointer, past the
          // frame the compositor gave it, is its content, as far in as the tab was held.
          REQUIRE(co_await into(loop, pointer, in_floating));
          CHECK(std::abs(in_floating.at.x - 12 / unit.x) <= 3);
          MESSAGE("the floating window's content is " << in_floating.at.y << " down from where the pointer came into it");

          // By its tab the window is taken back, onto the square that stands for the home it left
          // while a panel is dragged over the window: in the middle of that home.
          const vui::point_t origin{pointer.at().x - in_floating.at.x, pointer.at().y - in_floating.at.y};
          co_await glide(loop, pointer, {origin.x + 12 / unit.x, origin.y + 8 / unit.y});
          REQUIRE(co_await eventually(loop, [&] { return in_floating.pointer_at(in_window(12, 8)); }));
          pointer.button(true);
          REQUIRE(co_await eventually(loop, [&] { return in_floating.presses == 1; }));
          co_await glide(loop, pointer, {pointer.at().x + 24, pointer.at().y + 16});
          co_await vio::sleep(loop, 200ms);
          home = place_of(seen, &root.slot_left);
          REQUIRE(home.width > 0);
          const double square_x = home.x + home.width / 2.0;
          const double square_y = home.y + home.height / 2.0;
          co_await glide(loop, pointer, on_output(square_x, square_y));
          REQUIRE(co_await eventually(loop, [&] { return in_main.over(in_window(square_x, square_y)); }));
          co_await vio::sleep(loop, 150ms);
          pointer.button(false);
          REQUIRE(co_await eventually(loop, [&] { return where() == vui::docked_t::home; }));
          CHECK(root.left.started == 1);
          CHECK(root.left.ended == 0);
          // The window it left is gone.
          REQUIRE(co_await eventually(loop, [&] { return floating_listens.done(); }));
          co_await std::move(floating_listens);

          // Out again and, in the same pull, beside the other panel: on the square to its right.
          co_await vio::sleep(loop, 200ms);
          home = place_of(seen, &root.slot_left);
          const vui::point_t again{home.x + 12.0, home.y + 8.0};
          co_await glide(loop, pointer, on_output(again.x, again.y));
          REQUIRE(co_await eventually(loop, [&] { return in_main.pointer_at(in_window(again.x, again.y)); }));
          pointer.button(true);
          REQUIRE(co_await eventually(loop, [&] { return in_main.presses == 2; }));
          co_await glide(loop, pointer, on_output(again.x + 30, again.y + 20));
          REQUIRE(co_await eventually(loop, [&] { return where() == vui::docked_t::floating; }));
          co_await vio::sleep(loop, 200ms);
          const auto aim = dock_square(place_of(seen, &root.slot_right), true);
          co_await glide(loop, pointer, on_output(aim.x, aim.y));
          REQUIRE(co_await eventually(loop, [&] { return in_main.over(in_window(aim.x, aim.y)); }));
          co_await vio::sleep(loop, 150ms);
          pointer.button(false);
          REQUIRE(co_await eventually(loop, [&] { return where() == vui::docked_t::elsewhere; }));
          CHECK(root.left.started == 1);
          CHECK(root.right.started == 1);
        }
        else
        {
          // Nothing can go with the pointer here: the panel stays until it is let go. Over the
          // other panel's middle square it becomes a tab there.
          co_await vio::sleep(loop, 200ms);
          CHECK(where() == vui::docked_t::home);
          const auto aim = dock_square(place_of(seen, &root.slot_right), false);
          co_await glide(loop, pointer, on_output(aim.x, aim.y));
          REQUIRE(co_await eventually(loop, [&] { return in_main.over(in_window(aim.x, aim.y)); }));
          co_await vio::sleep(loop, 150ms);
          pointer.button(false);
          REQUIRE(co_await eventually(loop, [&] { return where() == vui::docked_t::elsewhere; }));
          CHECK(root.left.started == 1);

          // Home again, pulled out of the window and let go over nothing: it floats, where the
          // compositor puts its window.
          vui::redock(*root.scope, root.left);
          REQUIRE(co_await eventually(loop, [&] { return where() == vui::docked_t::home; }));
          co_await vio::sleep(loop, 200ms);
          home = place_of(seen, &root.slot_left);
          const vui::point_t again{home.x + 12.0, home.y + 8.0};
          co_await glide(loop, pointer, on_output(again.x, again.y));
          REQUIRE(co_await eventually(loop, [&] { return in_main.pointer_at(in_window(again.x, again.y)); }));
          pointer.button(true);
          REQUIRE(co_await eventually(loop, [&] { return in_main.presses == 2; }));
          co_await glide(loop, pointer, on_output(-90, -90));
          co_await vio::sleep(loop, 100ms);
          CHECK(where() == vui::docked_t::home);
          pointer.button(false);
          REQUIRE(co_await eventually(loop, [&] { return where() == vui::docked_t::floating; }));
          CHECK(root.left.started == 1);
          CHECK(root.left.ended == 0);
        }
        co_await vio::sleep(loop, 200ms);
        CHECK(wl_display_get_error(wayland) == 0);
        main->close();
        co_await std::move(running);
        co_await std::move(main_listens);
      }
      loop.stop();
    }(loop),
    60s);
}

#if defined(VUI_HAVE_WAYLAND_MOCK)

namespace
{
constexpr auto every_action = vui::drop_action_t::copy | vui::drop_action_t::move | vui::drop_action_t::link;

template <typename Ready>
vio::task_t<bool> until(vio::event_loop_t &loop, Ready ready)
{
  for (int turn = 0; turn < 600; ++turn)
  {
    if (ready())
      co_return true;
    co_await vio::sleep(loop, 5ms);
  }
  co_return false;
}

vio::task_t<std::string> asked(vio::event_loop_t &loop, wayland_mock::compositor_t &compositor, const std::string &name)
{
  compositor.ask(name);
  std::optional<std::string> bytes;
  const bool arrived = co_await until(loop, [&] {
    bytes = compositor.asked();
    return bytes.has_value();
  });
  REQUIRE(arrived);
  co_return std::move(*bytes);
}

vio::task_t<wayland_mock::started_drag_t> started(vio::event_loop_t &loop, wayland_mock::compositor_t &compositor)
{
  std::optional<wayland_mock::started_drag_t> drag;
  const bool arrived = co_await until(loop, [&] {
    drag = compositor.started_drag();
    return drag.has_value();
  });
  REQUIRE(arrived);
  co_return std::move(*drag);
}

std::vector<std::byte> bytes_of(std::string_view text)
{
  return {reinterpret_cast<const std::byte *>(text.data()), reinterpret_cast<const std::byte *>(text.data()) + text.size()};
}
} // namespace

TEST_CASE("wayland: a drag from another client is reported with its data, answered and dropped")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    wayland_mock::compositor_t compositor;
    auto display = open_wayland(loop);
    {
      auto window = vui::window_t::create(display, {.title = "drop target", .size = {320, 200}});
      REQUIRE(window.has_value());
      REQUIRE(co_await until(loop, [&] { return compositor.has_surface(); }));
      window->drop_formats({"application/x-vui-test", "application/x-not-offered"});
      auto drops = window->subscribe<vui::drop_event_t>();

      const std::string large(300000, 'x');
      compositor.offer({{"text/uri-list", "file:///tmp/vui%20test/a.txt\r\n# a comment\r\nfile://localhost/tmp/b\r\nhttps://example.org/c\r\n"},
                        {"text/plain;charset=utf-8", "dragged \xc3\xa6"},
                        {"application/x-vui-test", large},
                        {"text/html", "<b>dragged</b>"}},
                       wayland_mock::copy | wayland_mock::move, 12, 20);
      auto entered = co_await drops;
      REQUIRE(entered.has_value());
      CHECK(entered->phase == vui::drop_phase_t::enter);
      CHECK(entered->position == vui::point_t{12, 20});
      CHECK(entered->allowed == (vui::drop_action_t::copy | vui::drop_action_t::move));
      CHECK(entered->action == vui::drop_action_t::none);
      REQUIRE(entered->data);
      CHECK(entered->data->paths == std::vector<std::string>{"/tmp/vui test/a.txt", "/tmp/b"});
      CHECK(entered->data->text == "dragged \xc3\xa6");
      REQUIRE(entered->data->formats.size() == 1);
      CHECK(entered->data->formats.front().name == "application/x-vui-test");
      CHECK(entered->data->formats.front().bytes.size() == large.size());
      CHECK(entered->data->formats.front().bytes == bytes_of(large));
      CHECK(entered->data->offers("text/html"));
      CHECK(entered->data->offers("text/plain"));
      CHECK_FALSE(entered->data->offers("image/png"));
      auto answer = compositor.answer();
      CHECK(answer.answers == 0);
      CHECK(std::find(answer.received.begin(), answer.received.end(), "text/html") == answer.received.end());

      window->accept_drop(vui::drop_action_t::copy | vui::drop_action_t::move);
      REQUIRE(co_await until(loop, [&] { return compositor.answer().answers == 1; }));
      answer = compositor.answer();
      CHECK(answer.actions == (wayland_mock::copy | wayland_mock::move));
      CHECK(answer.preferred == wayland_mock::copy);
      CHECK(answer.accepted.has_value());

      compositor.motion(30, 40);
      auto over = co_await drops;
      REQUIRE(over.has_value());
      CHECK(over->phase == vui::drop_phase_t::over);
      CHECK(over->position == vui::point_t{30, 40});
      CHECK(over->data == entered->data);

      window->accept_drop(vui::drop_action_t::link);
      REQUIRE(co_await until(loop, [&] { return compositor.answer().answers == 2; }));
      answer = compositor.answer();
      CHECK(answer.actions == 0);
      CHECK_FALSE(answer.accepted.has_value());

      window->accept_drop(vui::drop_action_t::move);
      REQUIRE(co_await until(loop, [&] { return compositor.answer().answers == 3; }));
      answer = compositor.answer();
      CHECK(answer.actions == wayland_mock::move);
      CHECK(answer.preferred == wayland_mock::move);

      compositor.drop();
      auto dropped = co_await drops;
      REQUIRE(dropped.has_value());
      CHECK(dropped->phase == vui::drop_phase_t::drop);
      CHECK(dropped->action == vui::drop_action_t::move);
      CHECK(dropped->position == vui::point_t{30, 40});
      CHECK(dropped->data == entered->data);
      CHECK(co_await until(loop, [&] { return compositor.answer().finished && compositor.answer().destroyed; }));

      compositor.offer({{"text/plain", "not wanted"}}, wayland_mock::copy, 5, 6);
      entered = co_await drops;
      REQUIRE(entered.has_value());
      CHECK(entered->phase == vui::drop_phase_t::enter);
      CHECK(entered->allowed == vui::drop_action_t::copy);
      REQUIRE(entered->data);
      CHECK(entered->data->text == "not wanted");
      compositor.leave();
      auto left = co_await drops;
      REQUIRE(left.has_value());
      CHECK(left->phase == vui::drop_phase_t::leave);
      CHECK(co_await until(loop, [&] { return compositor.answer().destroyed; }));
      CHECK_FALSE(compositor.answer().finished);
    }
    loop.stop();
  }(loop));
}

TEST_CASE("wayland: start_drag needs a held press, offers its data and reports how the drag ended")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    wayland_mock::compositor_t compositor;
    auto display = open_wayland(loop);
    {
      auto window = vui::window_t::create(display, {.title = "drag source", .size = {200, 150}});
      REQUIRE(window.has_value());
      REQUIRE(co_await until(loop, [&] { return compositor.has_surface(); }));
      auto ends = window->subscribe<vui::drag_end_event_t, vui::pointer_button_event_t>();

      const std::string large(700000, 'y');
      vui::drag_data_t data;
      data.paths = {"/tmp/vui test/a.txt"};
      data.text = "dragged";
      data.formats.push_back({"application/x-vui-test", bytes_of(large)});
      CHECK_FALSE(window->start_drag(data, every_action));

      const auto serial = compositor.press(10, 10);
      auto pressed = co_await ends;
      REQUIRE(pressed.has_value());
      REQUIRE(std::holds_alternative<vui::pointer_button_event_t>(*pressed));
      CHECK(std::get<vui::pointer_button_event_t>(*pressed).pressed);
      REQUIRE(window->start_drag(data, every_action));
      CHECK_FALSE(window->start_drag(data, every_action));
      auto drag = co_await started(loop, compositor);
      CHECK(drag.serial == serial);
      CHECK(drag.from_the_surface);
      CHECK(drag.actions == (wayland_mock::copy | wayland_mock::move));
      CHECK(drag.names == std::vector<std::string>{"application/x-vui-test", "text/uri-list", "text/plain;charset=utf-8", "UTF8_STRING", "text/plain"});
      compositor.pointer_leave();

      const auto format = co_await asked(loop, compositor, "application/x-vui-test");
      CHECK(format == large);
      const auto uris = co_await asked(loop, compositor, "text/uri-list");
      CHECK(uris == "file:///tmp/vui%20test/a.txt\r\n");
      const auto text = co_await asked(loop, compositor, "UTF8_STRING");
      CHECK(text == "dragged");
      const auto not_offered = co_await asked(loop, compositor, "image/png");
      CHECK(not_offered.empty());

      compositor.source_action(wayland_mock::move);
      compositor.source_dropped();
      compositor.source_finished();
      auto ended = co_await ends;
      REQUIRE(ended.has_value());
      REQUIRE(std::holds_alternative<vui::drag_end_event_t>(*ended));
      CHECK(std::get<vui::drag_end_event_t>(*ended).action == vui::drop_action_t::move);
      auto released = co_await ends;
      REQUIRE(released.has_value());
      REQUIRE(std::holds_alternative<vui::pointer_button_event_t>(*released));
      CHECK_FALSE(std::get<vui::pointer_button_event_t>(*released).pressed);
      CHECK(co_await until(loop, [&] { return !compositor.source_alive(); }));
      CHECK_FALSE(window->start_drag(data, every_action));

      compositor.press(10, 10);
      (void)co_await ends;
      REQUIRE(window->start_drag(data, vui::drop_action_t::copy));
      drag = co_await started(loop, compositor);
      CHECK(drag.actions == wayland_mock::copy);
      compositor.pointer_leave();
      compositor.source_cancelled();
      ended = co_await ends;
      REQUIRE(ended.has_value());
      REQUIRE(std::holds_alternative<vui::drag_end_event_t>(*ended));
      CHECK(std::get<vui::drag_end_event_t>(*ended).action == vui::drop_action_t::none);
      (void)co_await ends;

      compositor.press(10, 10);
      (void)co_await ends;
      REQUIRE(window->start_drag(data, every_action));
      (void)co_await started(loop, compositor);
      compositor.release();
      ended = co_await ends;
      REQUIRE(ended.has_value());
      REQUIRE(std::holds_alternative<vui::drag_end_event_t>(*ended));
      CHECK(std::get<vui::drag_end_event_t>(*ended).action == vui::drop_action_t::none);
      released = co_await ends;
      REQUIRE(released.has_value());
      REQUIRE(std::holds_alternative<vui::pointer_button_event_t>(*released));
      CHECK_FALSE(std::get<vui::pointer_button_event_t>(*released).pressed);
      CHECK(co_await until(loop, [&] { return !compositor.source_alive(); }));
    }
    loop.stop();
  }(loop));
}

TEST_CASE("wayland: a drag dropped on a window of its own display hands back what it was started with")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    wayland_mock::compositor_t compositor;
    auto display = open_wayland(loop);
    {
      auto window = vui::window_t::create(display, {.title = "drag to itself", .size = {200, 150}});
      REQUIRE(window.has_value());
      REQUIRE(co_await until(loop, [&] { return compositor.has_surface(); }));
      auto buttons = window->subscribe<vui::pointer_button_event_t>();
      auto drops = window->subscribe<vui::drop_event_t>();
      auto ends = window->subscribe<vui::drag_end_event_t>();

      vui::drag_data_t data;
      data.text = "dragged";
      data.object = std::string("the program's own");
      compositor.press(10, 10);
      (void)co_await buttons;
      REQUIRE(window->start_drag(data, every_action));
      (void)co_await started(loop, compositor);
      compositor.pointer_leave();
      compositor.offer_the_drag(15, 25);
      auto entered = co_await drops;
      REQUIRE(entered.has_value());
      CHECK(entered->phase == vui::drop_phase_t::enter);
      CHECK(entered->position == vui::point_t{15, 25});
      CHECK(entered->allowed == every_action);
      REQUIRE(entered->data);
      CHECK(entered->data->text == "dragged");
      const auto *object = std::any_cast<std::string>(&entered->data->object);
      REQUIRE(object);
      CHECK(*object == "the program's own");
      CHECK(compositor.answer().received.empty());

      window->accept_drop(vui::drop_action_t::link);
      REQUIRE(co_await until(loop, [&] { return compositor.answer().answers == 1; }));
      CHECK(compositor.answer().actions == wayland_mock::copy);
      compositor.drop();
      auto dropped = co_await drops;
      REQUIRE(dropped.has_value());
      CHECK(dropped->phase == vui::drop_phase_t::drop);
      CHECK(dropped->action == vui::drop_action_t::link);
      CHECK(dropped->data == entered->data);
      CHECK(co_await until(loop, [&] { return compositor.answer().finished; }));
      compositor.source_finished();
      auto ended = co_await ends;
      REQUIRE(ended.has_value());
      CHECK(ended->action == vui::drop_action_t::link);
      auto released = co_await buttons;
      REQUIRE(released.has_value());
      CHECK_FALSE(released->pressed);

      vui::drag_data_t only_object;
      only_object.object = 42;
      compositor.press(10, 10);
      (void)co_await buttons;
      REQUIRE(window->start_drag(only_object, vui::drop_action_t::link));
      const auto drag = co_await started(loop, compositor);
      CHECK(drag.names == std::vector<std::string>{"application/x-vui-object"});
      compositor.pointer_leave();
      compositor.offer_the_drag(1, 2);
      entered = co_await drops;
      REQUIRE(entered.has_value());
      CHECK(entered->allowed == vui::drop_action_t::link);
      REQUIRE(entered->data);
      const auto *number = std::any_cast<int>(&entered->data->object);
      REQUIRE(number);
      CHECK(*number == 42);
      window->accept_drop(vui::drop_action_t::copy);
      co_await vio::sleep(loop, 30ms);
      CHECK(compositor.answer().answers == 0);
      window->accept_drop(vui::drop_action_t::link);
      REQUIRE(co_await until(loop, [&] { return compositor.answer().answers == 1; }));
      compositor.drop();
      dropped = co_await drops;
      REQUIRE(dropped.has_value());
      CHECK(dropped->phase == vui::drop_phase_t::drop);
      CHECK(dropped->action == vui::drop_action_t::link);
      compositor.source_finished();
      ended = co_await ends;
      REQUIRE(ended.has_value());
      CHECK(ended->action == vui::drop_action_t::link);
    }
    loop.stop();
  }(loop));
}

// A drag among the program's own windows (G111). The mock plays the compositor's part by hand: it
// says which window the drag is over, and the tests look at what it was asked.

namespace
{
using ends_t = vui::window_subscription_t<vui::drag_end_event_t, vui::pointer_button_event_t>;

// The next two events of a window a drag was started on: how it ended, then the release.
vio::task_t<vui::drop_action_t> ended_with(ends_t &ends)
{
  auto ended = co_await ends;
  REQUIRE(ended.has_value());
  REQUIRE(std::holds_alternative<vui::drag_end_event_t>(*ended));
  auto released = co_await ends;
  REQUIRE(released.has_value());
  REQUIRE(std::holds_alternative<vui::pointer_button_event_t>(*released));
  CHECK_FALSE(std::get<vui::pointer_button_event_t>(*released).pressed);
  co_return std::get<vui::drag_end_event_t>(*ended).action;
}

const std::optional<std::size_t> nobody;
std::optional<std::size_t> window_number(std::size_t number)
{
  return number;
}
} // namespace

TEST_CASE("wayland: a local drag is a plain one between the program's windows without xdg_toplevel_drag_v1")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    wayland_mock::compositor_t compositor;
    auto display = open_wayland(loop);
    {
      auto main = vui::window_t::create(display, {.title = "main", .size = {320, 200}});
      REQUIRE(main.has_value());
      auto other = vui::window_t::create(display, {.title = "other", .size = {200, 150}, .owner = &*main});
      REQUIRE(other.has_value());
      REQUIRE(co_await until(loop, [&] { return compositor.has_surface() && compositor.windows() == 2; }));
      CHECK_FALSE(main->carries_window());
      CHECK(compositor.parent_of(1) == window_number(0));
      CHECK(compositor.parent_of(0) == nobody);
      auto ends = main->subscribe<vui::drag_end_event_t, vui::pointer_button_event_t>();
      auto drops = main->subscribe<vui::drop_event_t>();
      auto other_drops = other->subscribe<vui::drop_event_t>();

      vui::drag_data_t data;
      data.object = std::string("a panel");
      CHECK_FALSE(main->start_local_drag(data));

      const auto serial = compositor.press_on(0, 30, 10);
      (void)co_await ends;
      REQUIRE(main->start_local_drag(data, {.carry = &*other, .grab = {12, 8}}));
      CHECK_FALSE(main->start_local_drag(data));
      CHECK_FALSE(other->start_local_drag(data));
      const auto drag = co_await started(loop, compositor);
      CHECK(drag.serial == serial);
      CHECK(drag.from_the_surface);
      CHECK(drag.origin == 0);
      CHECK(drag.actions == wayland_mock::move);
      REQUIRE(drag.names.size() == 1);
      CHECK(drag.names.front().starts_with("application/x-vui-local-drag-"));
      CHECK_FALSE(compositor.toplevel_drag().created);
      compositor.pointer_leave();

      // Nothing carries the other window, so it is a target like any.
      compositor.offer_the_drag_on(1, 20, 30);
      auto entered = co_await other_drops;
      REQUIRE(entered.has_value());
      CHECK(entered->phase == vui::drop_phase_t::enter);
      CHECK(entered->position == vui::point_t{20, 30});
      CHECK(entered->allowed == vui::drop_action_t::move);
      REQUIRE(entered->data);
      const auto *object = std::any_cast<std::string>(&entered->data->object);
      REQUIRE(object);
      CHECK(*object == "a panel");
      CHECK(compositor.answer().received.empty());
      compositor.leave();
      auto left = co_await other_drops;
      REQUIRE(left.has_value());
      CHECK(left->phase == vui::drop_phase_t::leave);

      compositor.offer_the_drag_on(0, 40, 50);
      entered = co_await drops;
      REQUIRE(entered.has_value());
      CHECK(entered->phase == vui::drop_phase_t::enter);
      CHECK(entered->position == vui::point_t{40, 50});
      // Only a move is to be had, whatever the window would take.
      main->accept_drop(vui::drop_action_t::copy);
      co_await vio::sleep(loop, 30ms);
      CHECK(compositor.answer().answers == 0);
      main->accept_drop(vui::drop_action_t::copy | vui::drop_action_t::move);
      REQUIRE(co_await until(loop, [&] { return compositor.answer().answers == 1; }));
      CHECK(compositor.answer().actions == wayland_mock::move);
      CHECK(compositor.answer().accepted.has_value());
      compositor.motion(60, 70);
      auto over = co_await drops;
      REQUIRE(over.has_value());
      CHECK(over->phase == vui::drop_phase_t::over);
      CHECK(over->position == vui::point_t{60, 70});
      CHECK(over->data == entered->data);
      compositor.drop();
      auto dropped = co_await drops;
      REQUIRE(dropped.has_value());
      CHECK(dropped->phase == vui::drop_phase_t::drop);
      CHECK(dropped->action == vui::drop_action_t::move);
      CHECK(dropped->data == entered->data);
      CHECK(co_await until(loop, [&] { return compositor.answer().finished; }));
      compositor.source_dropped();
      compositor.source_finished();
      CHECK(co_await ended_with(ends) == vui::drop_action_t::move);
      CHECK(co_await until(loop, [&] { return !compositor.source_alive(); }));

      // Let go over a window that does not take it, or over nothing: the source is told cancelled.
      compositor.press_on(0, 30, 10);
      (void)co_await ends;
      REQUIRE(main->start_local_drag(data));
      (void)co_await started(loop, compositor);
      compositor.pointer_leave();
      compositor.offer_the_drag_on(0, 5, 6);
      entered = co_await drops;
      REQUIRE(entered.has_value());
      CHECK(entered->phase == vui::drop_phase_t::enter);
      compositor.drop();
      left = co_await drops;
      REQUIRE(left.has_value());
      CHECK(left->phase == vui::drop_phase_t::leave);
      compositor.source_cancelled();
      CHECK(co_await ended_with(ends) == vui::drop_action_t::none);
      CHECK(co_await until(loop, [&] { return !compositor.source_alive(); }));
    }
    loop.stop();
  }(loop));
}

TEST_CASE("wayland: set_opacity does nothing without wp_alpha_modifier_v1")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    wayland_mock::compositor_t compositor;
    auto display = open_wayland(loop);
    auto *wayland = static_cast<wl_display *>(display.native_display());
    {
      auto window = vui::window_t::create(display, {.title = "plain", .size = {200, 150}});
      REQUIRE(window.has_value());
      REQUIRE(co_await until(loop, [&] { return compositor.has_surface() && compositor.windows() == 1; }));
      window->set_opacity(0.5f);
      window->set_opacity(1.0f);
      wl_display_roundtrip(wayland);
      CHECK(wl_display_get_error(wayland) == 0);
      CHECK(compositor.alpha(0).made == 0);
    }
    loop.stop();
  }(loop));
}

#if defined(VUI_HAVE_ALPHA_MODIFIER)

TEST_CASE("wayland: set_opacity sets the surface's alpha multiplier through wp_alpha_modifier_v1")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    wayland_mock::compositor_t compositor({.alpha_modifier = true});
    auto display = open_wayland(loop);
    auto *wayland = static_cast<wl_display *>(display.native_display());
    {
      auto window = vui::window_t::create(display, {.title = "see-through", .size = {200, 150}});
      REQUIRE(window.has_value());
      REQUIRE(co_await until(loop, [&] { return compositor.has_surface() && compositor.windows() == 1; }));
      // Nothing is made for a window that is never see-through.
      co_await vio::sleep(loop, 20ms);
      CHECK(compositor.alpha(0).made == 0);

      const auto multiplier_is = [&](std::uint32_t wanted) { return compositor.alpha(0).multiplier == wanted; };
      window->set_opacity(0.5f);
      REQUIRE(co_await until(loop, [&] { return compositor.alpha(0).multiplier.has_value(); }));
      const auto half = *compositor.alpha(0).multiplier;
      CHECK(half >= 0x7fffffffu);
      CHECK(half <= 0x80000000u);
      window->set_opacity(-3.0f);
      CHECK(co_await until(loop, [&] { return multiplier_is(0); }));
      window->set_opacity(7.0f);
      CHECK(co_await until(loop, [&] { return multiplier_is(UINT32_MAX); }));

      // The multiplier is the surface's, so it is set while the window is hidden too.
      window->hide();
      window->set_opacity(0.25f);
      CHECK(co_await until(loop, [&] { return compositor.alpha(0).multiplier < 0x40000001u && compositor.alpha(0).multiplier > 0x3ffffffeu; }));
      window->show();
      REQUIRE(co_await until(loop, [&] { return compositor.windows() == 1; }));
      CHECK(compositor.alpha(0).made == 1);
      CHECK(compositor.alpha(0).alive);

      window->close();
      CHECK(co_await until(loop, [&] { return !compositor.alpha(0).alive; }));
      CHECK(compositor.alpha(0).made == 1);
      wl_display_roundtrip(wayland);
      CHECK(wl_display_get_error(wayland) == 0);
    }
    loop.stop();
  }(loop));
}

#endif

#if defined(VUI_HAVE_XDG_TOPLEVEL_DRAG)

TEST_CASE("wayland: a local drag carries a window through xdg_toplevel_drag_v1")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    wayland_mock::compositor_t compositor({.toplevel_drag = true});
    auto display = open_wayland(loop);
    {
      auto main = vui::window_t::create(display, {.title = "main", .size = {320, 200}});
      REQUIRE(main.has_value());
      REQUIRE(co_await until(loop, [&] { return compositor.has_surface(); }));
      CHECK(main->carries_window());
      auto ends = main->subscribe<vui::drag_end_event_t, vui::pointer_button_event_t>();
      auto drops = main->subscribe<vui::drop_event_t>();

      vui::drag_data_t data;
      data.object = std::string("a panel");
      const auto serial = compositor.press_on(0, 30, 10);
      (void)co_await ends;
      // The window to carry is made when the drag is wanted, as a panel taken out of its window is,
      // and handed over before it is first drawn.
      auto floating = vui::window_t::create(display, {.title = "floating", .size = {200, 150}, .owner = &*main});
      REQUIRE(floating.has_value());
      REQUIRE(main->start_local_drag(data, {.carry = &*floating, .grab = {12.4, 7.6}}));
      const auto drag = co_await started(loop, compositor);
      CHECK(drag.serial == serial);
      CHECK(drag.origin == 0);
      CHECK(drag.actions == wayland_mock::move);
      auto carried = compositor.toplevel_drag();
      CHECK(carried.created);
      CHECK(carried.for_the_source);
      CHECK(carried.window == window_number(1));
      CHECK(carried.x == 12);
      CHECK(carried.y == 8);
      CHECK(carried.attaches == 1);
      CHECK(compositor.parent_of(1) == window_number(0));
      compositor.pointer_leave();

      // The compositor passes over the carried window, so what is under it hears the drag.
      compositor.offer_the_drag_on(0, 40, 50);
      auto entered = co_await drops;
      REQUIRE(entered.has_value());
      CHECK(entered->phase == vui::drop_phase_t::enter);
      CHECK(entered->allowed == vui::drop_action_t::move);
      REQUIRE(entered->data);
      const auto *object = std::any_cast<std::string>(&entered->data->object);
      REQUIRE(object);
      CHECK(*object == "a panel");
      main->accept_drop(vui::drop_action_t::move);
      REQUIRE(co_await until(loop, [&] { return compositor.answer().answers == 1; }));
      compositor.drop();
      auto dropped = co_await drops;
      REQUIRE(dropped.has_value());
      CHECK(dropped->phase == vui::drop_phase_t::drop);
      CHECK(dropped->action == vui::drop_action_t::move);
      CHECK(co_await until(loop, [&] { return compositor.answer().finished; }));
      CHECK_FALSE(compositor.toplevel_drag().destroyed);
      // The object that carried the window goes once the source hears the drop was made.
      compositor.source_dropped();
      CHECK(co_await until(loop, [&] { return compositor.toplevel_drag().destroyed; }));
      compositor.source_finished();
      CHECK(co_await ended_with(ends) == vui::drop_action_t::move);
      CHECK(co_await until(loop, [&] { return !compositor.source_alive(); }));
      CHECK_FALSE(compositor.toplevel_drag().destroyed_early);
      CHECK_FALSE(compositor.toplevel_drag().attached_twice);

      // A window drags itself by something drawn in it, and stays where it is let go. It is no
      // target of its own drag, whatever the compositor says the drag is over.
      auto float_ends = floating->subscribe<vui::drag_end_event_t, vui::pointer_button_event_t>();
      auto float_drops = floating->subscribe<vui::drop_event_t>();
      compositor.press_on(1, 9, 9);
      (void)co_await float_ends;
      REQUIRE(floating->start_local_drag(data, {.carry = &*floating, .grab = {9, 9}}));
      const auto second = co_await started(loop, compositor);
      CHECK(second.origin == 1);
      carried = compositor.toplevel_drag();
      CHECK(carried.for_the_source);
      CHECK(carried.window == window_number(1));
      CHECK(carried.x == 9);
      compositor.pointer_leave();
      compositor.offer_the_drag_on(1, 9, 9);
      CHECK(co_await until(loop, [&] { return compositor.answer().destroyed; }));
      CHECK(compositor.answer().answers == 0);
      compositor.drop();
      compositor.source_cancelled();
      CHECK(co_await ended_with(float_ends) == vui::drop_action_t::none);
      CHECK(co_await until(loop, [&] { return compositor.toplevel_drag().destroyed && !compositor.source_alive(); }));
      CHECK_FALSE(compositor.toplevel_drag().destroyed_early);
      // The first drag it hears of is another program's.
      compositor.offer({{"text/plain;charset=utf-8", "from elsewhere"}}, wayland_mock::copy, 1, 2);
      auto heard = co_await float_drops;
      REQUIRE(heard.has_value());
      CHECK(heard->phase == vui::drop_phase_t::enter);
      REQUIRE(heard->data);
      CHECK(heard->data->text == "from elsewhere");
    }
    loop.stop();
  }(loop));
}

TEST_CASE("wayland: a carried window is attached when it is shown, and the drag goes on without it")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    wayland_mock::compositor_t compositor({.toplevel_drag = true});
    auto display = open_wayland(loop);
    {
      auto main = vui::window_t::create(display, {.title = "main", .size = {320, 200}});
      REQUIRE(main.has_value());
      REQUIRE(co_await until(loop, [&] { return compositor.has_surface(); }));
      auto ends = main->subscribe<vui::drag_end_event_t, vui::pointer_button_event_t>();
      auto drops = main->subscribe<vui::drop_event_t>();
      auto floating = vui::window_t::create(display, {.title = "floating", .size = {200, 150}, .visible = false, .owner = &*main});
      REQUIRE(floating.has_value());

      vui::drag_data_t data;
      data.object = 7;
      compositor.press_on(0, 30, 10);
      (void)co_await ends;
      REQUIRE(main->start_local_drag(data, {.carry = &*floating, .grab = {3, 4}}));
      (void)co_await started(loop, compositor);
      compositor.pointer_leave();
      CHECK(compositor.toplevel_drag().created);
      CHECK(compositor.toplevel_drag().window == nobody);

      floating->show();
      REQUIRE(co_await until(loop, [&] { return compositor.toplevel_drag().window == window_number(1); }));
      CHECK(compositor.toplevel_drag().x == 3);
      CHECK(compositor.toplevel_drag().y == 4);
      CHECK(compositor.parent_of(1) == window_number(0));
      // The compositor lets go of a window that is hidden; shown again, it is handed over again.
      floating->hide();
      REQUIRE(co_await until(loop, [&] { return compositor.toplevel_drag().window == nobody; }));
      floating->show();
      REQUIRE(co_await until(loop, [&] { return compositor.toplevel_drag().window == window_number(1); }));
      CHECK(compositor.toplevel_drag().attaches == 2);
      CHECK_FALSE(compositor.toplevel_drag().attached_twice);

      floating->close();
      REQUIRE(co_await until(loop, [&] { return compositor.toplevel_drag().window == nobody; }));
      compositor.offer_the_drag_on(0, 40, 50);
      auto entered = co_await drops;
      REQUIRE(entered.has_value());
      CHECK(entered->phase == vui::drop_phase_t::enter);
      REQUIRE(entered->data);
      CHECK(std::any_cast<int>(&entered->data->object) != nullptr);
      compositor.leave();
      (void)co_await drops;
      compositor.source_cancelled();
      CHECK(co_await ended_with(ends) == vui::drop_action_t::none);
      CHECK(co_await until(loop, [&] { return compositor.toplevel_drag().destroyed && !compositor.source_alive(); }));
      CHECK_FALSE(compositor.toplevel_drag().destroyed_early);
    }
    loop.stop();
  }(loop));
}

TEST_CASE("wayland: a local drag the program is done with is kept until the compositor ends it")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    wayland_mock::compositor_t compositor({.toplevel_drag = true});
    auto display = open_wayland(loop);
    {
      auto main = vui::window_t::create(display, {.title = "main", .size = {320, 200}});
      REQUIRE(main.has_value());
      REQUIRE(co_await until(loop, [&] { return compositor.has_surface(); }));
      auto drops = main->subscribe<vui::drop_event_t>();
      vui::drag_data_t data;
      data.object = std::string("a panel");

      // A floating window is dragged onto the main one by its own content, and closed as soon as
      // the drop is taken: before its source has heard anything.
      {
        auto floating = vui::window_t::create(display, {.title = "floating", .size = {200, 150}, .owner = &*main});
        REQUIRE(floating.has_value());
        REQUIRE(co_await until(loop, [&] { return compositor.windows() == 2; }));
        auto buttons = floating->subscribe<vui::pointer_button_event_t>();
        compositor.press_on(1, 9, 9);
        (void)co_await buttons;
        REQUIRE(floating->start_local_drag(data, {.carry = &*floating, .grab = {9, 9}}));
        (void)co_await started(loop, compositor);
        CHECK(compositor.toplevel_drag().window == window_number(1));
        compositor.pointer_leave();
        compositor.offer_the_drag_on(0, 40, 50);
        auto entered = co_await drops;
        REQUIRE(entered.has_value());
        CHECK(entered->phase == vui::drop_phase_t::enter);
        main->accept_drop(vui::drop_action_t::move);
        REQUIRE(co_await until(loop, [&] { return compositor.answer().answers == 1; }));
        compositor.drop();
        auto dropped = co_await drops;
        REQUIRE(dropped.has_value());
        CHECK(dropped->phase == vui::drop_phase_t::drop);
        CHECK(dropped->action == vui::drop_action_t::move);
      }
      REQUIRE(co_await until(loop, [&] { return compositor.windows() == 1; }));
      co_await vio::sleep(loop, 30ms);
      CHECK_FALSE(compositor.toplevel_drag().destroyed);
      CHECK(compositor.source_alive());
      compositor.source_dropped();
      CHECK(co_await until(loop, [&] { return compositor.toplevel_drag().destroyed; }));
      CHECK(compositor.source_alive());
      compositor.source_finished();
      CHECK(co_await until(loop, [&] { return !compositor.source_alive(); }));
      CHECK_FALSE(compositor.toplevel_drag().destroyed_early);

      // The window a drag began on closes while the button is still held. No window hears of the
      // drag after that, and what is left of it goes when the compositor says it is over.
      {
        auto origin = vui::window_t::create(display, {.title = "origin", .size = {200, 150}});
        REQUIRE(origin.has_value());
        REQUIRE(co_await until(loop, [&] { return compositor.windows() == 2; }));
        auto buttons = origin->subscribe<vui::pointer_button_event_t>();
        compositor.press(9, 9);
        (void)co_await buttons;
        REQUIRE(origin->start_local_drag(data, {.carry = &*main, .grab = {1, 2}}));
        const auto drag = co_await started(loop, compositor);
        CHECK(compositor.toplevel_drag().window == window_number(0));
        compositor.pointer_leave();
        origin->close();
        REQUIRE(co_await until(loop, [&] { return compositor.windows() == 1; }));
        compositor.offer_the_drag_on(0, 40, 50);
        REQUIRE(co_await until(loop, [&] { return compositor.answer().destroyed; }));
        CHECK(compositor.answer().answers == 0);
        compositor.offer({{"text/plain;charset=utf-8", "from elsewhere"}}, wayland_mock::copy, 1, 2);
        auto entered = co_await drops;
        REQUIRE(entered.has_value());
        CHECK(entered->phase == vui::drop_phase_t::enter);
        REQUIRE(entered->data);
        CHECK(entered->data->text == "from elsewhere");
        compositor.leave();
        (void)co_await drops;
        CHECK_FALSE(compositor.toplevel_drag().destroyed);
        CHECK(compositor.source_alive());
        compositor.source_cancelled();
        CHECK(co_await until(loop, [&] { return compositor.toplevel_drag().destroyed && !compositor.source_alive(); }));
        CHECK_FALSE(compositor.toplevel_drag().destroyed_early);
      }

      // The compositor never takes the drag up: the release comes as any release. Nothing says the
      // drag ended, so nothing of it is destroyed, and the next drag is a new one.
      auto ends = main->subscribe<vui::drag_end_event_t, vui::pointer_button_event_t>();
      compositor.press_on(0, 30, 10);
      (void)co_await ends;
      REQUIRE(main->start_local_drag(data, {.carry = &*main, .grab = {30, 10}}));
      (void)co_await started(loop, compositor);
      compositor.release();
      CHECK(co_await ended_with(ends) == vui::drop_action_t::none);
      co_await vio::sleep(loop, 30ms);
      CHECK_FALSE(compositor.toplevel_drag().destroyed);
      CHECK(compositor.source_alive());
      compositor.press_on(0, 30, 10);
      (void)co_await ends;
      REQUIRE(main->start_local_drag(data, {.carry = &*main, .grab = {30, 10}}));
      (void)co_await started(loop, compositor);
      CHECK(compositor.toplevel_drag().for_the_source);
      CHECK(compositor.toplevel_drag().window == window_number(0));
      compositor.pointer_leave();
      compositor.source_cancelled();
      CHECK(co_await ended_with(ends) == vui::drop_action_t::none);
      CHECK(co_await until(loop, [&] { return compositor.toplevel_drag().destroyed && !compositor.source_alive(); }));
      CHECK_FALSE(compositor.toplevel_drag().destroyed_early);
    }
    loop.stop();
  }(loop));
}

#endif

#endif

#endif
