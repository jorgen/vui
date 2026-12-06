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

#include <chrono>
#include <cstring>
#include <string>

#include <sys/mman.h>
#include <unistd.h>

#include <vio/event_loop.h>
#include <vui/vui.h>
#include <vio/operation/sleep.h>
#include <vio/task.h>

#include "gui_test_helpers.h"

#include <wayland-client.h>

#if defined(VUI_HAVE_WAYLAND_MOCK)
#include <algorithm>
#include <any>
#include <optional>
#include <variant>
#include <vector>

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

#endif

#endif
