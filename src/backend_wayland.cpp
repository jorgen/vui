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

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>

#include <vio/operation/fd_watch.h>

#include "backends.h"
#include "drag_linux.h"
#include "portal_linux.h"
#include "vui/vui.h"

#include <linux/input-event-codes.h>
#include <wayland-client.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>

#include "primary-selection-unstable-v1.h"
#include "xdg-decoration-unstable-v1.h"
#include "xdg-shell.h"
#if defined(VUI_HAVE_XDG_TOPLEVEL_DRAG)
#include "xdg-toplevel-drag-v1.h"
#else
// The installed wayland-protocols is older than the protocol: nothing is ever bound.
struct xdg_toplevel_drag_manager_v1;
struct xdg_toplevel_drag_v1;
#endif
#if defined(VUI_HAVE_ALPHA_MODIFIER)
#include "alpha-modifier-v1.h"
#else
struct wp_alpha_modifier_v1;
struct wp_alpha_modifier_surface_v1;
#endif

namespace vui::internal
{
using namespace detail;

namespace
{
constexpr const char *text_mime = "text/plain;charset=utf-8";
constexpr const char *object_mime = "application/x-vui-object";
constexpr std::uint32_t drag_version = 3;
constexpr auto drag_read_wait = std::chrono::milliseconds(500);

// What a drag among the program's own windows offers (G111): a name with the process's number in
// it, which no other program is looking for. The drag carries nothing another program could read,
// so none is to take it for something it can accept.
const std::string &local_mime()
{
  static const std::string name = "application/x-vui-local-drag-" + std::to_string(::getpid());
  return name;
}

std::uint32_t wayland_actions(drop_action_t actions) noexcept
{
  std::uint32_t out = WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE;
  if (has(actions, drop_action_t::copy))
    out |= WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY;
  if (has(actions, drop_action_t::move))
    out |= WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE;
  return out;
}

bool read_pipe(int fds[2]) noexcept
{
  if (::pipe2(fds, O_CLOEXEC) < 0)
    return false;
  ::fcntl(fds[0], F_SETFL, ::fcntl(fds[0], F_GETFL) | O_NONBLOCK);
  return true;
}

drop_action_t actions_of(std::uint32_t actions) noexcept
{
  auto out = drop_action_t::none;
  if (actions & WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY)
    out = out | drop_action_t::copy;
  if (actions & WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE)
    out = out | drop_action_t::move;
  return out;
}

key_t translate_key(std::uint32_t code)
{
  switch (code)
  {
  case KEY_A: return key_t::a;
  case KEY_B: return key_t::b;
  case KEY_C: return key_t::c;
  case KEY_D: return key_t::d;
  case KEY_E: return key_t::e;
  case KEY_F: return key_t::f;
  case KEY_G: return key_t::g;
  case KEY_H: return key_t::h;
  case KEY_I: return key_t::i;
  case KEY_J: return key_t::j;
  case KEY_K: return key_t::k;
  case KEY_L: return key_t::l;
  case KEY_M: return key_t::m;
  case KEY_N: return key_t::n;
  case KEY_O: return key_t::o;
  case KEY_P: return key_t::p;
  case KEY_Q: return key_t::q;
  case KEY_R: return key_t::r;
  case KEY_S: return key_t::s;
  case KEY_T: return key_t::t;
  case KEY_U: return key_t::u;
  case KEY_V: return key_t::v;
  case KEY_W: return key_t::w;
  case KEY_X: return key_t::x;
  case KEY_Y: return key_t::y;
  case KEY_Z: return key_t::z;
  case KEY_1: return key_t::digit_1;
  case KEY_2: return key_t::digit_2;
  case KEY_3: return key_t::digit_3;
  case KEY_4: return key_t::digit_4;
  case KEY_5: return key_t::digit_5;
  case KEY_6: return key_t::digit_6;
  case KEY_7: return key_t::digit_7;
  case KEY_8: return key_t::digit_8;
  case KEY_9: return key_t::digit_9;
  case KEY_0: return key_t::digit_0;
  case KEY_SPACE: return key_t::space;
  case KEY_APOSTROPHE: return key_t::apostrophe;
  case KEY_COMMA: return key_t::comma;
  case KEY_MINUS: return key_t::minus;
  case KEY_DOT: return key_t::period;
  case KEY_SLASH: return key_t::slash;
  case KEY_SEMICOLON: return key_t::semicolon;
  case KEY_EQUAL: return key_t::equal;
  case KEY_LEFTBRACE: return key_t::left_bracket;
  case KEY_BACKSLASH: return key_t::backslash;
  case KEY_RIGHTBRACE: return key_t::right_bracket;
  case KEY_GRAVE: return key_t::grave_accent;
  case KEY_ESC: return key_t::escape;
  case KEY_ENTER: return key_t::enter;
  case KEY_TAB: return key_t::tab;
  case KEY_BACKSPACE: return key_t::backspace;
  case KEY_INSERT: return key_t::insert;
  case KEY_DELETE: return key_t::delete_key;
  case KEY_RIGHT: return key_t::right;
  case KEY_LEFT: return key_t::left;
  case KEY_DOWN: return key_t::down;
  case KEY_UP: return key_t::up;
  case KEY_PAGEUP: return key_t::page_up;
  case KEY_PAGEDOWN: return key_t::page_down;
  case KEY_HOME: return key_t::home;
  case KEY_END: return key_t::end;
  case KEY_CAPSLOCK: return key_t::caps_lock;
  case KEY_SCROLLLOCK: return key_t::scroll_lock;
  case KEY_NUMLOCK: return key_t::num_lock;
  case KEY_SYSRQ: return key_t::print_screen;
  case KEY_PAUSE: return key_t::pause;
  case KEY_F1: return key_t::f1;
  case KEY_F2: return key_t::f2;
  case KEY_F3: return key_t::f3;
  case KEY_F4: return key_t::f4;
  case KEY_F5: return key_t::f5;
  case KEY_F6: return key_t::f6;
  case KEY_F7: return key_t::f7;
  case KEY_F8: return key_t::f8;
  case KEY_F9: return key_t::f9;
  case KEY_F10: return key_t::f10;
  case KEY_F11: return key_t::f11;
  case KEY_F12: return key_t::f12;
  case KEY_KP0: return key_t::keypad_0;
  case KEY_KP1: return key_t::keypad_1;
  case KEY_KP2: return key_t::keypad_2;
  case KEY_KP3: return key_t::keypad_3;
  case KEY_KP4: return key_t::keypad_4;
  case KEY_KP5: return key_t::keypad_5;
  case KEY_KP6: return key_t::keypad_6;
  case KEY_KP7: return key_t::keypad_7;
  case KEY_KP8: return key_t::keypad_8;
  case KEY_KP9: return key_t::keypad_9;
  case KEY_KPDOT: return key_t::keypad_decimal;
  case KEY_KPSLASH: return key_t::keypad_divide;
  case KEY_KPASTERISK: return key_t::keypad_multiply;
  case KEY_KPMINUS: return key_t::keypad_subtract;
  case KEY_KPPLUS: return key_t::keypad_add;
  case KEY_KPENTER: return key_t::keypad_enter;
  case KEY_KPEQUAL: return key_t::keypad_equal;
  case KEY_LEFTSHIFT: return key_t::left_shift;
  case KEY_LEFTCTRL: return key_t::left_control;
  case KEY_LEFTALT: return key_t::left_alt;
  case KEY_LEFTMETA: return key_t::left_super;
  case KEY_RIGHTSHIFT: return key_t::right_shift;
  case KEY_RIGHTCTRL: return key_t::right_control;
  case KEY_RIGHTALT: return key_t::right_alt;
  case KEY_RIGHTMETA: return key_t::right_super;
  case KEY_COMPOSE: return key_t::menu;
  default: return key_t::unknown;
  }
}

const char *cursor_name(cursor_t cursor)
{
  switch (cursor)
  {
  case cursor_t::text: return "xterm";
  case cursor_t::hand: return "hand2";
  case cursor_t::crosshair: return "crosshair";
  case cursor_t::resize_horizontal: return "sb_h_double_arrow";
  case cursor_t::resize_vertical: return "sb_v_double_arrow";
  case cursor_t::resize_all: return "fleur";
  case cursor_t::not_allowed: return "crossed_circle";
  case cursor_t::wait: return "watch";
  default: return "left_ptr";
  }
}

const char *cursor_fallback(cursor_t cursor)
{
  switch (cursor)
  {
  case cursor_t::text: return "text";
  case cursor_t::hand: return "pointer";
  case cursor_t::resize_horizontal: return "ew-resize";
  case cursor_t::resize_vertical: return "ns-resize";
  case cursor_t::resize_all: return "move";
  case cursor_t::not_allowed: return "not-allowed";
  case cursor_t::wait: return "wait";
  default: return "default";
  }
}

struct output_t
{
  wl_output *output = nullptr;
  std::uint32_t name = 0;
  int scale = 1;
};

class wayland_display_t;

class wayland_window_t final : public window_backend_t
{
public:
  wayland_window_t(wayland_display_t &display, window_impl_t &window);
  ~wayland_window_t() override;

  int create(const window_config_t &config);

  void set_title(std::string_view title) override;
  int set_size(extent_t size) override;
  int set_position(point_t position) override;
  [[nodiscard]] std::expected<point_t, int> position() const override;
  void set_size_limits(extent_t min_size, extent_t max_size) override;
  void set_visible(bool visible) override;
  void set_fullscreen(bool fullscreen) override;
  void minimize() override;
  void maximize() override;
  void restore() override;
  void focus() override;
  void set_cursor(cursor_t cursor) override;
  void frame_wanted() override;
  void frame_delivered() override;
  void frame_dropped() override;
  bool start_drag(drag_data_t data, drop_action_t allowed) override;
  std::optional<bool> start_local_drag(std::shared_ptr<const drag_data_t> data, window_impl_t *carry, point_t grab) override;
  void drop_answer_changed() override;
  void open_file_dialog(std::shared_ptr<file_dialog_request_t> request) override;
  void set_opacity(float opacity) override;
  [[nodiscard]] native_window_t native() const override;

  void output_scale_changed();
  // Null while the window is hidden: it has a toplevel only for as long as it is shown.
  [[nodiscard]] xdg_toplevel *toplevel() const noexcept
  {
    return _toplevel;
  }

  window_impl_t &window;
  wl_surface *surface = nullptr;
  cursor_t cursor = cursor_t::arrow;

private:
  void create_role();
  void destroy_role();
  void apply_size();
  int scale() const;

  static void on_surface_enter(void *data, wl_surface *, wl_output *output);
  static void on_surface_leave(void *data, wl_surface *, wl_output *output);
  static void on_preferred_scale(void *data, wl_surface *, std::int32_t factor);
  static void on_preferred_transform(void *, wl_surface *, std::uint32_t);
  static void on_xdg_configure(void *data, xdg_surface *, std::uint32_t serial);
  static void on_toplevel_configure(void *data, xdg_toplevel *, std::int32_t width, std::int32_t height, wl_array *states);
  static void on_toplevel_close(void *data, xdg_toplevel *);
  static void on_toplevel_bounds(void *, xdg_toplevel *, std::int32_t, std::int32_t);
  static void on_toplevel_capabilities(void *, xdg_toplevel *, wl_array *);
  static void on_frame_done(void *data, wl_callback *callback, std::uint32_t time);
  static void tick(void *context);

  static constexpr wl_surface_listener surface_listener{&on_surface_enter, &on_surface_leave, &on_preferred_scale, &on_preferred_transform};
  static constexpr xdg_surface_listener xdg_listener{&on_xdg_configure};
  static constexpr xdg_toplevel_listener toplevel_listener{&on_toplevel_configure, &on_toplevel_close, &on_toplevel_bounds, &on_toplevel_capabilities};
  static constexpr wl_callback_listener frame_listener{&on_frame_done};

  wayland_display_t &_display;
  xdg_surface *_xdg_surface = nullptr;
  xdg_toplevel *_toplevel = nullptr;
  zxdg_toplevel_decoration_v1 *_decoration = nullptr;
  // The surface's wp_alpha_modifier_surface_v1, made the first time the window is see-through.
  wp_alpha_modifier_surface_v1 *_alpha = nullptr;
  wl_callback *_frame_callback = nullptr;
  frame_clock_t _clock;
  std::vector<wl_output *> _outputs;
  std::string _title;
  extent_t _size;
  extent_t _pending_size;
  extent_t _min_size;
  extent_t _max_size;
  int _preferred_scale = 0;
  int _applied_scale = 1;
  bool _configured = false;
  bool _fullscreen = false;
  bool _maximized = false;
  bool _decorated = true;
  bool _resizable = true;
  bool _shown = false;
};

class pipe_read_t
{
public:
  using done_t = std::function<void(std::expected<std::string, int>)>;

  pipe_read_t(wayland_display_t &display, int fd, done_t done);
  ~pipe_read_t();

  static void on_readable(void *context);
  void finish(std::expected<std::string, int> result);
  void abandon() noexcept;

  wayland_display_t &display;
  std::optional<vio::fd_watch_t> watch;
  std::string bytes;
  done_t done;
  int fd;
  bool finished = false;
};

class pipe_write_t
{
public:
  pipe_write_t(wayland_display_t &display, int fd, std::shared_ptr<const std::string> bytes);
  ~pipe_write_t();

  static void on_writable(void *context);
  void finish() noexcept;

  wayland_display_t &display;
  std::optional<vio::fd_watch_t> watch;
  std::shared_ptr<const std::string> bytes;
  std::size_t sent = 0;
  int fd;
  bool finished = false;
};

struct offer_t
{
  wayland_display_t *display = nullptr;
  wl_data_offer *offer = nullptr;
  std::vector<std::string> names;
  std::uint32_t source_actions = 0;
  std::uint32_t action = 0;
  bool actions_known = false;
};

class wayland_display_t final : public display_backend_t
{
public:
  explicit wayland_display_t(display_impl_t &display)
    : impl(display)
    , _repeat(make_timer(*display.loop))
    , _drag_read_timer(make_timer(*display.loop))
    , _reap(*display.loop, [this] {
      std::erase_if(reads, [](const auto &read) { return read->finished; });
      std::erase_if(writes, [](const auto &write) { return write->finished; });
    })
  {
    vio::timer_set_keeps_loop_alive(_repeat, false);
    vio::timer_on_fire(_repeat, [this] { on_repeat(); });
    vio::timer_set_keeps_loop_alive(_drag_read_timer, false);
    vio::timer_on_fire(_drag_read_timer, [this] { drag_reads_timed_out(); });
  }

  ~wayland_display_t() override
  {
    _watch.reset();
    reads.clear();
    writes.clear();
    // The display is closing: what is left of a drag goes with the connection. An
    // xdg_toplevel_drag_v1 goes without the request that may only follow the drag's end, and its
    // source the same way, since destroying that under an attached window is left undefined.
    if (_out)
      _parked.push_back({_out->source, _out->toplevel_drag});
    for (const auto &parked : _parked)
    {
      if (parked.toplevel_drag)
      {
        wl_proxy_destroy(reinterpret_cast<wl_proxy *>(parked.toplevel_drag));
        wl_proxy_destroy(reinterpret_cast<wl_proxy *>(parked.source));
      }
      else
      {
        wl_data_source_destroy(parked.source);
      }
    }
    destroy_toplevel_drag_manager();
    destroy_alpha_manager();
    if (_source)
      wl_data_source_destroy(_source);
    for (auto &offer : _offers)
      wl_data_offer_destroy(offer->offer);
    if (_data_device)
      wl_data_device_destroy(_data_device);
    if (_data_manager)
      wl_data_device_manager_destroy(_data_manager);
    if (_primary_source)
      zwp_primary_selection_source_v1_destroy(_primary_source);
    if (_primary_offer)
      zwp_primary_selection_offer_v1_destroy(_primary_offer);
    if (_primary_device)
      zwp_primary_selection_device_v1_destroy(_primary_device);
    if (_primary_manager)
      zwp_primary_selection_device_manager_v1_destroy(_primary_manager);
    if (_cursor_surface)
      wl_surface_destroy(_cursor_surface);
    if (_cursor_theme)
      wl_cursor_theme_destroy(_cursor_theme);
    if (_xkb_state)
      xkb_state_unref(_xkb_state);
    if (_xkb_keymap)
      xkb_keymap_unref(_xkb_keymap);
    if (_xkb)
      xkb_context_unref(_xkb);
    if (_pointer)
      wl_pointer_destroy(_pointer);
    if (_keyboard)
      wl_keyboard_destroy(_keyboard);
    if (_seat)
      wl_seat_destroy(_seat);
    for (auto &output : outputs)
      wl_output_destroy(output.output);
    if (decoration_manager)
      zxdg_decoration_manager_v1_destroy(decoration_manager);
    if (wm_base)
      xdg_wm_base_destroy(wm_base);
    if (_shm)
      wl_shm_destroy(_shm);
    if (compositor)
      wl_compositor_destroy(compositor);
    if (_registry)
      wl_registry_destroy(_registry);
    if (display)
      wl_display_disconnect(display);
  }

  int open()
  {
    display = wl_display_connect(nullptr);
    if (!display)
      return vio::errc::no_such_device;
    _registry = wl_display_get_registry(display);
    wl_registry_add_listener(_registry, &registry_listener, this);
    if (wl_display_roundtrip(display) < 0 || wl_display_roundtrip(display) < 0)
      return vio::errc::io_error;
    if (!compositor || !wm_base)
      return vio::errc::not_supported;
    _xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    auto watch = vio::fd_watch_create(*impl.loop, wl_display_get_fd(display));
    if (!watch)
      return watch.error().code;
    _watch.emplace(std::move(*watch));
    vio::fd_watch_set_keeps_loop_alive(*_watch, false);
    vio::fd_watch_arm(*_watch, vio::fd_interest::read);
    return 0;
  }

  [[nodiscard]] const char *name() const noexcept override
  {
    return "wayland";
  }
  [[nodiscard]] platform_t platform() const noexcept override
  {
    return platform_t::wayland;
  }

  std::expected<std::unique_ptr<window_backend_t>, int> create_window(window_impl_t &window, const window_config_t &config) override
  {
    auto made = std::make_unique<wayland_window_t>(*this, window);
    if (int result = made->create(config); result < 0)
      return std::unexpected(result);
    windows.push_back(made.get());
    return made;
  }

  void dispatch() override
  {
    wl_display_dispatch_pending(display);
    for (;;)
    {
      while (wl_display_prepare_read(display) != 0)
        wl_display_dispatch_pending(display);
      wl_display_flush(display);
      pollfd descriptor{wl_display_get_fd(display), POLLIN, 0};
      if (::poll(&descriptor, 1, 0) <= 0)
      {
        wl_display_cancel_read(display);
        break;
      }
      if (wl_display_read_events(display) < 0)
        break;
      wl_display_dispatch_pending(display);
    }
    vio::fd_watch_arm(*_watch, vio::fd_interest::read);
  }

  bool dispatch_queued() override
  {
    return wl_display_dispatch_pending(display) > 0;
  }

  void flush() override
  {
    wl_display_flush(display);
  }

  void set_clipboard_text(std::string text) override
  {
    _clipboard_text = std::move(text);
    if (!_data_manager || !_data_device)
      return;
    if (_source)
      wl_data_source_destroy(_source);
    _source = wl_data_device_manager_create_data_source(_data_manager);
    wl_data_source_add_listener(_source, &source_listener, this);
    wl_data_source_offer(_source, text_mime);
    wl_data_source_offer(_source, "text/plain");
    wl_data_source_offer(_source, "UTF8_STRING");
    wl_data_device_set_selection(_data_device, _source, _serial);
  }

  void request_clipboard_text() override
  {
    if (_source)
    {
      impl.clipboard_arrived(_clipboard_text);
      return;
    }
    if (!_selection || std::find(_selection->names.begin(), _selection->names.end(), text_mime) == _selection->names.end())
    {
      impl.clipboard_arrived(std::string());
      return;
    }
    int fds[2];
    if (!read_pipe(fds))
    {
      impl.clipboard_arrived(std::unexpected(vio::errc::too_many_open_files));
      return;
    }
    wl_data_offer_receive(_selection->offer, text_mime, fds[1]);
    ::close(fds[1]);
    wl_display_flush(display);
    reads.push_back(std::make_unique<pipe_read_t>(*this, fds[0], [this](std::expected<std::string, int> text) { impl.clipboard_arrived(std::move(text), selection_t::clipboard); }));
  }

  // The primary selection (G79), through zwp_primary_selection_device_manager_v1 where the
  // compositor has it: the clipboard's protocol again under other names, set with the serial of the
  // latest input as the clipboard is.
  [[nodiscard]] bool has_primary_selection() const noexcept override
  {
    return _primary_manager != nullptr;
  }

  void set_primary_text(std::string text) override
  {
    _primary_text = std::move(text);
    if (!_primary_device)
      return;
    if (_primary_source)
      zwp_primary_selection_source_v1_destroy(_primary_source);
    _primary_source = zwp_primary_selection_device_manager_v1_create_source(_primary_manager);
    zwp_primary_selection_source_v1_add_listener(_primary_source, &primary_source_listener, this);
    zwp_primary_selection_source_v1_offer(_primary_source, text_mime);
    zwp_primary_selection_source_v1_offer(_primary_source, "text/plain");
    zwp_primary_selection_source_v1_offer(_primary_source, "UTF8_STRING");
    zwp_primary_selection_device_v1_set_selection(_primary_device, _primary_source, _serial);
  }

  void request_primary_text() override
  {
    if (_primary_source)
    {
      impl.clipboard_arrived(_primary_text, selection_t::primary);
      return;
    }
    if (!_primary_offer || !_primary_offer_has_text)
    {
      impl.clipboard_arrived(std::string(), selection_t::primary);
      return;
    }
    int fds[2];
    if (!read_pipe(fds))
    {
      impl.clipboard_arrived(std::unexpected(vio::errc::too_many_open_files), selection_t::primary);
      return;
    }
    zwp_primary_selection_offer_v1_receive(_primary_offer, text_mime, fds[1]);
    ::close(fds[1]);
    wl_display_flush(display);
    reads.push_back(std::make_unique<pipe_read_t>(*this, fds[0], [this](std::expected<std::string, int> text) { impl.clipboard_arrived(std::move(text), selection_t::primary); }));
  }

  [[nodiscard]] void *native_display() const noexcept override
  {
    return display;
  }

  // A drag moves a window along only where the compositor does it, through xdg_toplevel_drag_v1
  // (G111): a program can neither see the pointer outside its windows nor place one.
  [[nodiscard]] bool carries_window() const noexcept override
  {
    return _toplevel_drag_manager != nullptr;
  }

  void close() noexcept override
  {
    _portal.reset();
    for (auto &read : reads)
      read->abandon();
    for (auto &write : writes)
      write->finish();
    vio::timer_disarm(_drag_read_timer);
    _watch.reset();
  }

  // The desktop portal, reached the first time a file dialog is asked for (G81).
  portal_t &portal()
  {
    if (!_portal)
      _portal = std::make_unique<portal_t>(*impl.loop);
    return *_portal;
  }

  void remove(wayland_window_t *window)
  {
    std::erase(windows, window);
    if (_in && _in->window == window)
      end_incoming(false);
    // The compositor lets go of a carried window that is unmapped, and the drag goes on without it.
    if (_out && _out->carry == window)
    {
      _out->carry = nullptr;
      _out->attached = false;
    }
    if (_out && _out->origin == window)
    {
      if (_in && _in->own)
        end_incoming(true);
      const outgoing_t gone = std::move(*_out);
      _out.reset();
      dispose(gone);
    }
    if (_press_window == window)
      _press_window = nullptr;
    if (_pointer_window == window)
      _pointer_window = nullptr;
    if (_keyboard_window == window)
    {
      _keyboard_window = nullptr;
      vio::timer_disarm(_repeat);
    }
  }

  wayland_window_t *find(wl_surface *surface)
  {
    for (auto *window : windows)
    {
      if (window->surface == surface)
        return window;
    }
    return nullptr;
  }

  output_t *find(wl_output *output)
  {
    for (auto &entry : outputs)
    {
      if (entry.output == output)
        return &entry;
    }
    return nullptr;
  }

  void apply_cursor(wayland_window_t &window)
  {
    if (!_pointer || _pointer_window != &window)
      return;
    if (window.cursor == cursor_t::hidden)
    {
      wl_pointer_set_cursor(_pointer, _pointer_serial, nullptr, 0, 0);
      return;
    }
    show_cursor({cursor_name(window.cursor), cursor_fallback(window.cursor)});
  }

  void show_cursor(std::initializer_list<const char *> names)
  {
    if (!_pointer)
      return;
    if (!_cursor_theme && _shm)
      _cursor_theme = wl_cursor_theme_load(nullptr, 24, _shm);
    if (!_cursor_theme)
      return;
    wl_cursor *shape = nullptr;
    for (const char *name : names)
    {
      if (!shape)
        shape = wl_cursor_theme_get_cursor(_cursor_theme, name);
    }
    if (!shape || shape->image_count == 0)
      return;
    wl_cursor_image *image = shape->images[0];
    wl_buffer *buffer = wl_cursor_image_get_buffer(image);
    if (!buffer)
      return;
    if (!_cursor_surface)
      _cursor_surface = wl_compositor_create_surface(compositor);
    wl_pointer_set_cursor(_pointer, _pointer_serial, _cursor_surface, static_cast<std::int32_t>(image->hotspot_x), static_cast<std::int32_t>(image->hotspot_y));
    wl_surface_attach(_cursor_surface, buffer, 0, 0);
    wl_surface_damage(_cursor_surface, 0, 0, static_cast<std::int32_t>(image->width), static_cast<std::int32_t>(image->height));
    wl_surface_commit(_cursor_surface);
  }

  void read_finished() noexcept
  {
    _reap.schedule();
  }

  bool start_drag(wayland_window_t &origin, drag_data_t data, drop_action_t allowed)
  {
    if (_out || !_data_device || _data_version < drag_version || _pressed == 0 || _press_window != &origin)
      return false;
    auto &out = _out.emplace();
    out.origin = &origin;
    out.allowed = allowed;
    out.data = std::make_shared<const drag_data_t>(std::move(data));
    out.actions = wayland_actions(allowed);
    if (out.actions != WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE)
      out.payloads = drag_payloads(*out.data);
    else
      out.actions = WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY;
    out.source = wl_data_device_manager_create_data_source(_data_manager);
    wl_data_source_add_listener(out.source, &drag_source_listener, this);
    for (const auto &payload : out.payloads)
      wl_data_source_offer(out.source, payload.name.c_str());
    if (out.payloads.empty())
      wl_data_source_offer(out.source, object_mime);
    wl_data_source_set_actions(out.source, out.actions);
    wl_data_device_start_drag(_data_device, out.source, origin.surface, nullptr, _press_serial);
    return true;
  }

  // A drag among the program's own windows (G111). Wayland shows a program neither the pointer
  // outside its windows nor where they are, so the drag is the compositor's: a wl_data_device one,
  // which comes back to the program's windows as any drag of its own does, with what it was
  // started with. With xdg_toplevel_drag_v1 the compositor moves `carry` with the pointer as if the
  // user were moving it, and passes over it when it looks for what the pointer is on. Without, the
  // drag is a plain one and `carry` stays where it is.
  bool start_local_drag(wayland_window_t &origin, std::shared_ptr<const drag_data_t> data, wayland_window_t *carry, point_t grab)
  {
    if (_out || !_data_device || _data_version < drag_version || _pressed == 0 || _press_window != &origin || !origin.window.left_held)
      return false;
    auto &out = _out.emplace();
    out.origin = &origin;
    out.local = true;
    out.allowed = drop_action_t::move;
    out.data = std::move(data);
    out.actions = WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE;
    out.source = wl_data_device_manager_create_data_source(_data_manager);
    wl_data_source_add_listener(out.source, &drag_source_listener, this);
    wl_data_source_offer(out.source, local_mime().c_str());
    wl_data_source_set_actions(out.source, out.actions);
    if (carry && _toplevel_drag_manager)
    {
      out.toplevel_drag = get_toplevel_drag(out.source);
      out.carry = carry;
      out.grab = grab;
      attach_carried();
    }
    wl_data_device_start_drag(_data_device, out.source, origin.surface, nullptr, _press_serial);
    return true;
  }

  // The carried window is handed to the drag once it has a toplevel: at the start, or when a
  // window that was hidden then is shown. One that is hidden is let go of by the compositor, so it
  // is handed over again when it is shown again.
  void role_created(wayland_window_t &window)
  {
    if (_out && _out->carry == &window)
      attach_carried();
  }

  void role_destroyed(wayland_window_t &window)
  {
    if (_out && _out->carry == &window)
      _out->attached = false;
  }

  void answer_drag(wayland_window_t &window)
  {
    if (!_in || _in->window != &window || !_in->entered)
      return;
    auto &in = *_in;
    const auto answer = window.window.drop_answer & in.allowed;
    if (answer == in.answered)
      return;
    in.answered = answer;
    const auto plain = answer & (drop_action_t::copy | drop_action_t::move);
    std::uint32_t actions = wayland_actions(plain);
    std::uint32_t preferred = wayland_actions(first_of(plain));
    in.linking = in.own && plain == drop_action_t::none && has(answer, drop_action_t::link);
    if (in.linking)
    {
      const std::uint32_t carried = _out->actions;
      actions = preferred = carried & WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY ? WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY : WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE;
    }
    const bool taken = actions != WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE && !in.offer->names.empty();
    wl_data_offer_accept(in.offer->offer, in.serial, taken ? in.offer->names.front().c_str() : nullptr);
    wl_data_offer_set_actions(in.offer->offer, actions, preferred);
  }

  // wp_alpha_modifier_v1, which draws a surface see-through (window_t::set_opacity), and is not in
  // every wayland-protocols either. Without it set_opacity does nothing.
#if defined(VUI_HAVE_ALPHA_MODIFIER)
  void destroy_alpha_manager() noexcept
  {
    if (_alpha_manager)
      wp_alpha_modifier_v1_destroy(_alpha_manager);
  }
  wp_alpha_modifier_surface_v1 *get_alpha_surface(wl_surface *surface)
  {
    return _alpha_manager ? wp_alpha_modifier_v1_get_surface(_alpha_manager, surface) : nullptr;
  }
  static void set_alpha(wp_alpha_modifier_surface_v1 *alpha, float opacity)
  {
    const double scaled = std::round(static_cast<double>(opacity) * static_cast<double>(UINT32_MAX));
    wp_alpha_modifier_surface_v1_set_multiplier(alpha, static_cast<std::uint32_t>(scaled));
  }
  static void destroy_alpha_surface(wp_alpha_modifier_surface_v1 *alpha)
  {
    if (alpha)
      wp_alpha_modifier_surface_v1_destroy(alpha);
  }
#else
  void destroy_alpha_manager() noexcept
  {
  }
  wp_alpha_modifier_surface_v1 *get_alpha_surface(wl_surface *)
  {
    return nullptr;
  }
  static void set_alpha(wp_alpha_modifier_surface_v1 *, float)
  {
  }
  static void destroy_alpha_surface(wp_alpha_modifier_surface_v1 *)
  {
  }
#endif

  display_impl_t &impl;
  wl_display *display = nullptr;
  wl_compositor *compositor = nullptr;
  xdg_wm_base *wm_base = nullptr;
  zxdg_decoration_manager_v1 *decoration_manager = nullptr;
  std::vector<output_t> outputs;
  std::vector<wayland_window_t *> windows;
  std::vector<std::unique_ptr<pipe_read_t>> reads;
  std::vector<std::unique_ptr<pipe_write_t>> writes;
  std::uint32_t compositor_version = 0;

private:
  struct incoming_t
  {
    offer_t *offer = nullptr;
    wayland_window_t *window = nullptr;
    std::uint32_t serial = 0;
    std::uint64_t generation = 0;
    bool own = false;
    std::shared_ptr<drag_data_t> reading;
    std::shared_ptr<const drag_data_t> data;
    std::size_t pending = 0;
    point_t position;
    drop_action_t allowed = drop_action_t::none;
    drop_action_t answered = drop_action_t::none;
    bool linking = false;
    bool entered = false;
    bool dropped = false;
  };

  struct outgoing_t
  {
    wl_data_source *source = nullptr;
    wayland_window_t *origin = nullptr;
    std::shared_ptr<const drag_data_t> data;
    std::vector<drag_payload_t> payloads;
    drop_action_t allowed = drop_action_t::none;
    std::uint32_t actions = 0;
    std::uint32_t action = 0;
    std::optional<drop_action_t> settled;
    // A drag among the program's own windows (G111), and the window it carries, if any.
    bool local = false;
    xdg_toplevel_drag_v1 *toplevel_drag = nullptr;
    wayland_window_t *carry = nullptr;
    point_t grab;
    bool attached = false;
  };

  // A drag that vui is done with before the compositor has said how it ended: the window it was
  // started on closed, or the compositor never took it up. xdg_toplevel_drag_v1 may only be
  // destroyed after its data source heard dnd_drop_performed or cancelled, and what destroying the
  // source under an attached window does is left undefined, so both are kept until that word
  // comes, or until the display closes if it never does.
  struct parked_t
  {
    wl_data_source *source = nullptr;
    xdg_toplevel_drag_v1 *toplevel_drag = nullptr;
  };

  void dispose(const outgoing_t &out)
  {
    if (out.toplevel_drag)
      _parked.push_back({out.source, out.toplevel_drag});
    else
      wl_data_source_destroy(out.source);
  }

  parked_t *parked_of(wl_data_source *source) noexcept
  {
    for (auto &parked : _parked)
    {
      if (parked.source == source)
        return &parked;
    }
    return nullptr;
  }

  void attach_carried()
  {
    auto &out = *_out;
    if (!out.toplevel_drag || !out.carry || out.attached || !out.carry->toplevel())
      return;
    attach_toplevel(out.toplevel_drag, out.carry->toplevel(), out.grab);
    out.attached = true;
  }

  // The four requests of xdg-toplevel-drag-v1, which is not in every wayland-protocols.
#if defined(VUI_HAVE_XDG_TOPLEVEL_DRAG)
  void bind_toplevel_drag_manager(wl_registry *registry, std::uint32_t name)
  {
    // VUI_WAYLAND_TOPLEVEL_DRAG=0 leaves it alone, for a compositor that does it badly and for
    // trying the drag that carries nothing.
    const char *wanted = std::getenv("VUI_WAYLAND_TOPLEVEL_DRAG");
    if (wanted && std::string_view(wanted) == "0")
      return;
    _toplevel_drag_manager = static_cast<xdg_toplevel_drag_manager_v1 *>(wl_registry_bind(registry, name, &xdg_toplevel_drag_manager_v1_interface, 1));
  }
  void destroy_toplevel_drag_manager() noexcept
  {
    if (_toplevel_drag_manager)
      xdg_toplevel_drag_manager_v1_destroy(_toplevel_drag_manager);
  }
  xdg_toplevel_drag_v1 *get_toplevel_drag(wl_data_source *source)
  {
    return xdg_toplevel_drag_manager_v1_get_xdg_toplevel_drag(_toplevel_drag_manager, source);
  }
  // The offset is where the pointer holds the window, from the corner of its geometry, which is
  // its content: vui sets no other. KWin counts it from the corner of the frame it draws around a
  // decorated window instead, so there the content hangs lower by the title bar, whose height no
  // program is told. A window without decoration hangs where it is held.
  static void attach_toplevel(xdg_toplevel_drag_v1 *drag, xdg_toplevel *toplevel, point_t grab)
  {
    xdg_toplevel_drag_v1_attach(drag, toplevel, static_cast<std::int32_t>(std::lround(grab.x)), static_cast<std::int32_t>(std::lround(grab.y)));
  }
  static void destroy_toplevel_drag(xdg_toplevel_drag_v1 *drag)
  {
    if (drag)
      xdg_toplevel_drag_v1_destroy(drag);
  }
#else
  void destroy_toplevel_drag_manager() noexcept
  {
  }
  xdg_toplevel_drag_v1 *get_toplevel_drag(wl_data_source *)
  {
    return nullptr;
  }
  static void attach_toplevel(xdg_toplevel_drag_v1 *, xdg_toplevel *, point_t)
  {
  }
  static void destroy_toplevel_drag(xdg_toplevel_drag_v1 *)
  {
  }
#endif

  offer_t *offer_of(wl_data_offer *offer) noexcept
  {
    for (auto &entry : _offers)
    {
      if (entry->offer == offer)
        return entry.get();
    }
    return nullptr;
  }

  void release(offer_t *entry) noexcept
  {
    if (!entry)
      return;
    wl_data_offer_destroy(entry->offer);
    std::erase_if(_offers, [entry](const auto &each) { return each.get() == entry; });
  }

  [[nodiscard]] drop_action_t told() const noexcept
  {
    const auto action = actions_of(_in->offer->action);
    if (_in->linking)
      return action == drop_action_t::none ? drop_action_t::none : drop_action_t::link;
    return action & _in->allowed;
  }

  void drag_event(drop_phase_t phase, drop_action_t action = drop_action_t::none)
  {
    _in->window->window.on_input(drop_event_t{phase, _in->position, _modifiers, _in->allowed, _in->data, action});
  }

  void drag_ready()
  {
    auto &in = *_in;
    if (in.dropped)
    {
      if (in.pending == 0)
        finish_drop();
      return;
    }
    if (in.entered || !in.data || !in.offer->actions_known)
      return;
    in.allowed = in.own ? _out->allowed : actions_of(in.offer->source_actions);
    in.entered = true;
    drag_event(drop_phase_t::enter);
  }

  void drag_reads_timed_out()
  {
    if (!_in || _in->pending == 0)
      return;
    auto &in = *_in;
    if (in.dropped)
    {
      in.pending = 0;
      in.data = std::move(in.reading);
    }
    else if (!in.data)
      in.data = std::make_shared<const drag_data_t>(*in.reading);
    drag_ready();
  }

  void finish_drop()
  {
    auto &in = *_in;
    vio::timer_disarm(_drag_read_timer);
    const auto action = told();
    if (in.own)
      _out->settled = action;
    drag_event(drop_phase_t::drop, action);
    wl_data_offer_finish(in.offer->offer);
    end_incoming(false);
  }

  void end_incoming(bool leave)
  {
    const incoming_t in = std::move(*_in);
    _in.reset();
    vio::timer_disarm(_drag_read_timer);
    release(in.offer);
    if (leave && in.entered)
      in.window->window.on_input(drop_event_t{drop_phase_t::leave, in.position, _modifiers, in.allowed, in.data, drop_action_t::none});
  }

  // The source was told the drag is over: cancelled, or dropped and done with.
  void end_drag(drop_action_t action)
  {
    if (_in && _in->own)
      end_incoming(true);
    const outgoing_t out = std::move(*_out);
    _out.reset();
    _pressed = 0;
    destroy_toplevel_drag(out.toplevel_drag);
    wl_data_source_destroy(out.source);
    out.origin->window.on_input(drag_end_event_t{action});
    out.origin->window.on_input(pointer_button_event_t{pointer_button_t::left, false, _pointer_position, _modifiers});
  }

  static void on_global(void *data, wl_registry *registry, std::uint32_t name, const char *interface, std::uint32_t version)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    const std::string_view kind(interface);
    if (kind == wl_compositor_interface.name)
    {
      self->compositor_version = std::min(version, 6u);
      self->compositor = static_cast<wl_compositor *>(wl_registry_bind(registry, name, &wl_compositor_interface, self->compositor_version));
    }
    else if (kind == xdg_wm_base_interface.name)
    {
      self->wm_base = static_cast<xdg_wm_base *>(wl_registry_bind(registry, name, &xdg_wm_base_interface, std::min(version, 4u)));
      xdg_wm_base_add_listener(self->wm_base, &wm_base_listener, self);
    }
    else if (kind == wl_shm_interface.name)
    {
      self->_shm = static_cast<wl_shm *>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
    }
    else if (kind == wl_seat_interface.name && !self->_seat)
    {
      self->_seat = static_cast<wl_seat *>(wl_registry_bind(registry, name, &wl_seat_interface, std::min(version, 5u)));
      wl_seat_add_listener(self->_seat, &seat_listener, self);
      self->create_data_device();
      self->create_primary_device();
    }
    else if (kind == wl_output_interface.name)
    {
      auto *output = static_cast<wl_output *>(wl_registry_bind(registry, name, &wl_output_interface, std::min(version, 2u)));
      self->outputs.push_back({output, name, 1});
      wl_output_add_listener(output, &output_listener, self);
    }
    else if (kind == zxdg_decoration_manager_v1_interface.name)
    {
      self->decoration_manager = static_cast<zxdg_decoration_manager_v1 *>(wl_registry_bind(registry, name, &zxdg_decoration_manager_v1_interface, 1));
    }
    else if (kind == wl_data_device_manager_interface.name)
    {
      self->_data_version = std::min(version, drag_version);
      self->_data_manager = static_cast<wl_data_device_manager *>(wl_registry_bind(registry, name, &wl_data_device_manager_interface, self->_data_version));
      self->create_data_device();
    }
    else if (kind == zwp_primary_selection_device_manager_v1_interface.name)
    {
      self->_primary_manager = static_cast<zwp_primary_selection_device_manager_v1 *>(wl_registry_bind(registry, name, &zwp_primary_selection_device_manager_v1_interface, 1));
      self->create_primary_device();
    }
#if defined(VUI_HAVE_XDG_TOPLEVEL_DRAG)
    else if (kind == xdg_toplevel_drag_manager_v1_interface.name)
    {
      self->bind_toplevel_drag_manager(registry, name);
    }
#endif
#if defined(VUI_HAVE_ALPHA_MODIFIER)
    else if (kind == wp_alpha_modifier_v1_interface.name)
    {
      self->_alpha_manager = static_cast<wp_alpha_modifier_v1 *>(wl_registry_bind(registry, name, &wp_alpha_modifier_v1_interface, 1));
    }
#endif
  }

  static void on_global_remove(void *data, wl_registry *, std::uint32_t name)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    auto found = std::find_if(self->outputs.begin(), self->outputs.end(), [name](const output_t &output) { return output.name == name; });
    if (found == self->outputs.end())
      return;
    wl_output_destroy(found->output);
    self->outputs.erase(found);
    for (auto *window : self->windows)
      window->output_scale_changed();
  }

  static void on_ping(void *, xdg_wm_base *base, std::uint32_t serial)
  {
    xdg_wm_base_pong(base, serial);
  }

  static void on_output_geometry(void *, wl_output *, std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::int32_t, const char *, const char *, std::int32_t)
  {
  }
  static void on_output_mode(void *, wl_output *, std::uint32_t, std::int32_t, std::int32_t, std::int32_t)
  {
  }
  static void on_output_done(void *data, wl_output *)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    for (auto *window : self->windows)
      window->output_scale_changed();
  }
  static void on_output_scale(void *data, wl_output *output, std::int32_t factor)
  {
    if (auto *entry = static_cast<wayland_display_t *>(data)->find(output))
      entry->scale = std::max(1, factor);
  }

  void create_data_device()
  {
    if (_data_device || !_data_manager || !_seat)
      return;
    _data_device = wl_data_device_manager_get_data_device(_data_manager, _seat);
    wl_data_device_add_listener(_data_device, &data_device_listener, this);
  }

  void create_primary_device()
  {
    if (_primary_device || !_primary_manager || !_seat)
      return;
    _primary_device = zwp_primary_selection_device_manager_v1_get_device(_primary_manager, _seat);
    zwp_primary_selection_device_v1_add_listener(_primary_device, &primary_device_listener, this);
  }

  static void on_capabilities(void *data, wl_seat *seat, std::uint32_t capabilities)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    const bool pointer = capabilities & WL_SEAT_CAPABILITY_POINTER;
    const bool keyboard = capabilities & WL_SEAT_CAPABILITY_KEYBOARD;
    if (pointer && !self->_pointer)
    {
      self->_pointer = wl_seat_get_pointer(seat);
      wl_pointer_add_listener(self->_pointer, &pointer_listener, self);
    }
    else if (!pointer && self->_pointer)
    {
      wl_pointer_destroy(self->_pointer);
      self->_pointer = nullptr;
      self->_pointer_window = nullptr;
    }
    if (keyboard && !self->_keyboard)
    {
      self->_keyboard = wl_seat_get_keyboard(seat);
      wl_keyboard_add_listener(self->_keyboard, &keyboard_listener, self);
    }
    else if (!keyboard && self->_keyboard)
    {
      wl_keyboard_destroy(self->_keyboard);
      self->_keyboard = nullptr;
      self->_keyboard_window = nullptr;
    }
  }
  static void on_seat_name(void *, wl_seat *, const char *)
  {
  }

  static void on_pointer_enter(void *data, wl_pointer *, std::uint32_t serial, wl_surface *surface, wl_fixed_t x, wl_fixed_t y)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    self->_pointer_serial = serial;
    self->_pointer_window = self->find(surface);
    self->_pointer_position = {wl_fixed_to_double(x), wl_fixed_to_double(y)};
    if (!self->_pointer_window)
      return;
    self->apply_cursor(*self->_pointer_window);
    self->_pointer_window->window.on_input(pointer_enter_event_t{true, self->_pointer_position});
  }
  static void on_pointer_leave(void *data, wl_pointer *, std::uint32_t, wl_surface *)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    self->_pressed = 0;
    if (self->_pointer_window)
      self->_pointer_window->window.on_input(pointer_enter_event_t{false, self->_pointer_position});
    self->_pointer_window = nullptr;
  }
  static void on_pointer_motion(void *data, wl_pointer *, std::uint32_t, wl_fixed_t x, wl_fixed_t y)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    self->_pointer_position = {wl_fixed_to_double(x), wl_fixed_to_double(y)};
    if (self->_pointer_window)
      self->_pointer_window->window.on_input(pointer_move_event_t{self->_pointer_position, self->_modifiers});
  }
  static void on_pointer_button(void *data, wl_pointer *, std::uint32_t serial, std::uint32_t, std::uint32_t code, std::uint32_t state)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    self->_serial = serial;
    const bool pressed = state == WL_POINTER_BUTTON_STATE_PRESSED;
    if (pressed)
    {
      ++self->_pressed;
      self->_press_serial = serial;
      self->_press_window = self->_pointer_window;
    }
    else if (self->_pressed > 0)
      --self->_pressed;
    if (!pressed && self->_out)
    {
      if (self->_in && self->_in->own)
        self->end_incoming(true);
      const outgoing_t refused = std::move(*self->_out);
      self->_out.reset();
      self->dispose(refused);
      refused.origin->window.on_input(drag_end_event_t{drop_action_t::none});
    }
    if (!self->_pointer_window)
      return;
    pointer_button_t button = pointer_button_t::other;
    if (code == BTN_LEFT)
      button = pointer_button_t::left;
    else if (code == BTN_RIGHT)
      button = pointer_button_t::right;
    else if (code == BTN_MIDDLE)
      button = pointer_button_t::middle;
    else if (code == BTN_SIDE)
      button = pointer_button_t::back;
    else if (code == BTN_EXTRA)
      button = pointer_button_t::forward;
    self->_pointer_window->window.on_input(pointer_button_event_t{button, pressed, self->_pointer_position, self->_modifiers});
  }
  static void on_pointer_axis(void *data, wl_pointer *, std::uint32_t, std::uint32_t axis, wl_fixed_t value)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    if (!self->_pointer_window)
      return;
    const double amount = -wl_fixed_to_double(value) / 10.0;
    scroll_event_t event{0, 0, self->_pointer_position, self->_modifiers};
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
      event.dy = amount;
    else
      event.dx = -amount;
    self->_pointer_window->window.on_input(event);
  }
  static void on_pointer_frame(void *, wl_pointer *)
  {
  }
  static void on_pointer_axis_source(void *, wl_pointer *, std::uint32_t)
  {
  }
  static void on_pointer_axis_stop(void *, wl_pointer *, std::uint32_t, std::uint32_t)
  {
  }
  static void on_pointer_axis_discrete(void *, wl_pointer *, std::uint32_t, std::int32_t)
  {
  }
  static void on_pointer_axis_value120(void *, wl_pointer *, std::uint32_t, std::int32_t)
  {
  }
  static void on_pointer_axis_direction(void *, wl_pointer *, std::uint32_t, std::uint32_t)
  {
  }

  static void on_keymap(void *data, wl_keyboard *, std::uint32_t format, std::int32_t fd, std::uint32_t size)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || !self->_xkb)
    {
      ::close(fd);
      return;
    }
    void *mapped = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    ::close(fd);
    if (mapped == MAP_FAILED)
      return;
    xkb_keymap *keymap = xkb_keymap_new_from_buffer(self->_xkb, static_cast<const char *>(mapped), strnlen(static_cast<const char *>(mapped), size), XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    ::munmap(mapped, size);
    if (!keymap)
      return;
    if (self->_xkb_state)
      xkb_state_unref(self->_xkb_state);
    if (self->_xkb_keymap)
      xkb_keymap_unref(self->_xkb_keymap);
    self->_xkb_keymap = keymap;
    self->_xkb_state = xkb_state_new(keymap);
  }
  static void on_keyboard_enter(void *data, wl_keyboard *, std::uint32_t serial, wl_surface *surface, wl_array *)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    self->_serial = serial;
    self->_keyboard_window = self->find(surface);
    if (self->_keyboard_window)
      self->_keyboard_window->window.on_input(focus_event_t{true});
  }
  static void on_keyboard_leave(void *data, wl_keyboard *, std::uint32_t, wl_surface *)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    vio::timer_disarm(self->_repeat);
    if (self->_keyboard_window)
      self->_keyboard_window->window.on_input(focus_event_t{false});
    self->_keyboard_window = nullptr;
  }
  static void on_key(void *data, wl_keyboard *, std::uint32_t serial, std::uint32_t, std::uint32_t code, std::uint32_t state)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    self->_serial = serial;
    if (!self->_keyboard_window)
      return;
    const bool pressed = state == WL_KEYBOARD_KEY_STATE_PRESSED;
    self->emit_key(code, pressed, false);
    if (pressed && self->_repeat_rate > 0 && self->_xkb_keymap && xkb_keymap_key_repeats(self->_xkb_keymap, code + 8))
    {
      self->_repeat_code = code;
      (void)vio::timer_rearm(self->_repeat, std::chrono::milliseconds(self->_repeat_delay));
    }
    else if (!pressed && code == self->_repeat_code)
    {
      vio::timer_disarm(self->_repeat);
    }
  }
  static void on_modifiers(void *data, wl_keyboard *, std::uint32_t, std::uint32_t depressed, std::uint32_t latched, std::uint32_t locked, std::uint32_t group)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    if (!self->_xkb_state)
      return;
    xkb_state_update_mask(self->_xkb_state, depressed, latched, locked, 0, 0, group);
    auto active = [self](const char *name) { return xkb_state_mod_name_is_active(self->_xkb_state, name, XKB_STATE_MODS_EFFECTIVE) > 0; };
    auto modifiers = modifier_t::none;
    if (active(XKB_MOD_NAME_SHIFT))
      modifiers = modifiers | modifier_t::shift;
    if (active(XKB_MOD_NAME_CTRL))
      modifiers = modifiers | modifier_t::control;
    if (active(XKB_MOD_NAME_ALT))
      modifiers = modifiers | modifier_t::alt;
    if (active(XKB_MOD_NAME_LOGO))
      modifiers = modifiers | modifier_t::super;
    if (active(XKB_MOD_NAME_CAPS))
      modifiers = modifiers | modifier_t::caps_lock;
    if (active(XKB_MOD_NAME_NUM))
      modifiers = modifiers | modifier_t::num_lock;
    self->_modifiers = modifiers;
  }
  static void on_repeat_info(void *data, wl_keyboard *, std::int32_t rate, std::int32_t delay)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    self->_repeat_rate = rate;
    self->_repeat_delay = delay;
  }

  void on_repeat()
  {
    if (!_keyboard_window || _repeat_rate <= 0)
      return;
    emit_key(_repeat_code, true, true);
    (void)vio::timer_rearm(_repeat, std::chrono::nanoseconds(1'000'000'000 / _repeat_rate));
  }

  void emit_key(std::uint32_t code, bool pressed, bool repeat)
  {
    key_event_t event{translate_key(code), code, _modifiers, pressed, repeat};
    _keyboard_window->window.on_input(event);
    if (!pressed || !_xkb_state)
      return;
    char buffer[64];
    const int length = xkb_state_key_get_utf8(_xkb_state, code + 8, buffer, sizeof(buffer));
    if (length <= 0 || length >= static_cast<int>(sizeof(buffer)))
      return;
    std::string text(buffer, static_cast<std::size_t>(length));
    if (static_cast<unsigned char>(text[0]) < 0x20 || text[0] == 0x7f)
      return;
    _keyboard_window->window.on_input(text_event_t{std::move(text)});
  }

  static void on_data_offer(void *data, wl_data_device *, wl_data_offer *offer)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    auto &entry = self->_offers.emplace_back(std::make_unique<offer_t>());
    entry->display = self;
    entry->offer = offer;
    wl_data_offer_add_listener(offer, &offer_listener, entry.get());
  }
  static void on_drag_enter(void *data, wl_data_device *, std::uint32_t serial, wl_surface *surface, wl_fixed_t x, wl_fixed_t y, wl_data_offer *offer)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    if (self->_in)
      self->end_incoming(true);
    auto *entry = self->offer_of(offer);
    auto *window = self->find(surface);
    // A local drag that is not `_out` is one whose window closed, kept only until the compositor
    // ends it: no window hears of it.
    const bool nobodys = entry && !self->_out && std::find(entry->names.begin(), entry->names.end(), local_mime()) != entry->names.end();
    // The window a drag carries is no target of it. The compositor passes over it, but KWin takes
    // a drag to be over the surface it began on until the pointer first moves, and a window that
    // drags itself is that surface.
    const bool carried = window && self->_out && self->_out->attached && self->_out->carry == window;
    if (!entry || !window || nobodys || carried || self->_data_version < drag_version)
    {
      self->release(entry);
      return;
    }
    auto &in = self->_in.emplace();
    in.offer = entry;
    in.window = window;
    in.serial = serial;
    in.generation = ++self->_drag_generation;
    in.position = {wl_fixed_to_double(x), wl_fixed_to_double(y)};
    if (self->_out)
    {
      in.own = true;
      in.data = self->_out->data;
    }
    else
    {
      in.reading = std::make_shared<drag_data_t>();
      in.reading->offered = offered_names(entry->names);
      const auto wanted = drag_reads(entry->names, window->window.drop_formats);
      in.pending = wanted.size();
      for (const auto &read : wanted)
        self->read_drag(read);
      if (in.pending > 0)
        (void)vio::timer_rearm(self->_drag_read_timer, drag_read_wait);
      else if (!in.data)
        in.data = std::move(in.reading);
    }
    self->drag_ready();
  }
  void read_drag(const drag_read_t &read)
  {
    int fds[2];
    if (!read_pipe(fds))
    {
      --_in->pending;
      return;
    }
    wl_data_offer_receive(_in->offer->offer, read.name.c_str(), fds[1]);
    ::close(fds[1]);
    wl_display_flush(display);
    reads.push_back(std::make_unique<pipe_read_t>(*this, fds[0], [this, read, generation = _in->generation](std::expected<std::string, int> bytes) {
      if (!_in || _in->generation != generation || _in->pending == 0)
        return;
      auto &in = *_in;
      if (bytes)
        store_drag_read(*in.reading, read, std::move(*bytes));
      if (--in.pending > 0)
        return;
      vio::timer_disarm(_drag_read_timer);
      in.data = std::move(in.reading);
      drag_ready();
    }));
  }
  static void on_drag_leave(void *data, wl_data_device *)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    if (self->_in)
      self->end_incoming(true);
  }
  static void on_drag_motion(void *data, wl_data_device *, std::uint32_t, wl_fixed_t x, wl_fixed_t y)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    if (!self->_in || self->_in->dropped)
      return;
    self->_in->position = {wl_fixed_to_double(x), wl_fixed_to_double(y)};
    if (self->_in->entered)
      self->drag_event(drop_phase_t::over);
  }
  static void on_drop(void *data, wl_data_device *)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    if (!self->_in)
      return;
    auto &in = *self->_in;
    if (!in.entered || self->told() == drop_action_t::none)
    {
      self->end_incoming(true);
      return;
    }
    in.dropped = true;
    if (in.pending > 0)
      (void)vio::timer_rearm(self->_drag_read_timer, drag_read_wait);
    else
      self->finish_drop();
  }
  static void on_selection(void *data, wl_data_device *, wl_data_offer *offer)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    auto *entry = self->offer_of(offer);
    if (self->_selection && self->_selection != entry)
      self->release(self->_selection);
    self->_selection = entry;
  }
  static void on_offer_mime(void *data, wl_data_offer *, const char *mime)
  {
    static_cast<offer_t *>(data)->names.emplace_back(mime);
  }
  static void on_offer_actions(void *data, wl_data_offer *, std::uint32_t actions)
  {
    auto *entry = static_cast<offer_t *>(data);
    auto *self = entry->display;
    entry->source_actions = actions;
    entry->actions_known = true;
    if (!self->_in || self->_in->offer != entry)
      return;
    if (self->_in->entered && !self->_in->own)
      self->_in->allowed = actions_of(actions);
    self->drag_ready();
  }
  static void on_offer_action(void *data, wl_data_offer *, std::uint32_t action)
  {
    static_cast<offer_t *>(data)->action = action;
  }

  static void on_source_target(void *, wl_data_source *, const char *)
  {
  }
  // Write all of `text` into a reader's pipe and close it.
  static void send_text(const std::string &text, std::int32_t fd)
  {
    const int flags = ::fcntl(fd, F_GETFL);
    ::fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
    std::size_t sent = 0;
    while (sent < text.size())
    {
      const auto written = ::write(fd, text.data() + sent, text.size() - sent);
      if (written < 0 && errno == EINTR)
        continue;
      if (written <= 0)
        break;
      sent += static_cast<std::size_t>(written);
    }
    ::close(fd);
  }
  static void on_source_send(void *data, wl_data_source *, const char *, std::int32_t fd)
  {
    send_text(static_cast<wayland_display_t *>(data)->_clipboard_text, fd);
  }

  static void on_primary_offer(void *data, zwp_primary_selection_device_v1 *, zwp_primary_selection_offer_v1 *offer)
  {
    zwp_primary_selection_offer_v1_add_listener(offer, &primary_offer_listener, data);
  }
  static void on_primary_selection(void *data, zwp_primary_selection_device_v1 *, zwp_primary_selection_offer_v1 *offer)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    if (self->_primary_offer && self->_primary_offer != offer)
      zwp_primary_selection_offer_v1_destroy(self->_primary_offer);
    self->_primary_offer = offer;
    self->_primary_offer_has_text = offer && zwp_primary_selection_offer_v1_get_user_data(offer) == self->primary_marker();
  }
  static void on_primary_offer_mime(void *data, zwp_primary_selection_offer_v1 *offer, const char *mime)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    if (std::strcmp(mime, text_mime) == 0)
      zwp_primary_selection_offer_v1_set_user_data(offer, self->primary_marker());
  }
  void *primary_marker() noexcept
  {
    return &_primary_offer_has_text;
  }
  static void on_primary_send(void *data, zwp_primary_selection_source_v1 *, const char *, std::int32_t fd)
  {
    send_text(static_cast<wayland_display_t *>(data)->_primary_text, fd);
  }
  static void on_primary_cancelled(void *data, zwp_primary_selection_source_v1 *source)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    if (self->_primary_source == source)
      self->_primary_source = nullptr;
    zwp_primary_selection_source_v1_destroy(source);
  }
  static void on_source_cancelled(void *data, wl_data_source *source)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    if (self->_source == source)
      self->_source = nullptr;
    wl_data_source_destroy(source);
  }
  static void on_source_dnd_drop(void *, wl_data_source *)
  {
  }
  static void on_source_dnd_finished(void *, wl_data_source *)
  {
  }
  static void on_source_action(void *, wl_data_source *, std::uint32_t)
  {
  }

  static void on_drag_target(void *, wl_data_source *, const char *)
  {
  }
  static void on_drag_send(void *data, wl_data_source *source, const char *mime, std::int32_t fd)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    if (self->_out && self->_out->source == source)
    {
      for (const auto &payload : self->_out->payloads)
      {
        if (payload.name != mime)
          continue;
        self->writes.push_back(std::make_unique<pipe_write_t>(*self, fd, payload.bytes));
        return;
      }
    }
    ::close(fd);
  }
  static void on_drag_cancelled(void *data, wl_data_source *source)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    if (self->_out && self->_out->source == source)
      self->end_drag(drop_action_t::none);
    else
      self->parked_ended(source, true);
  }
  // The button was let go over something that takes the drop: the carried window is where it
  // stays, and the object that carried it has done its work.
  static void on_drag_dropped(void *data, wl_data_source *source)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    if (self->_out && self->_out->source == source)
      destroy_toplevel_drag(std::exchange(self->_out->toplevel_drag, nullptr));
    else
      self->parked_ended(source, false);
  }
  static void on_drag_finished(void *data, wl_data_source *source)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    if (self->_out && self->_out->source == source)
      self->end_drag(self->_out->settled ? *self->_out->settled : actions_of(self->_out->action) & self->_out->allowed);
    else
      self->parked_ended(source, true);
  }
  // The compositor's word on a parked drag: after it the carrying object may go, and once the drag
  // is over altogether the source goes too.
  void parked_ended(wl_data_source *source, bool over)
  {
    auto *parked = parked_of(source);
    if (!parked)
      return;
    destroy_toplevel_drag(std::exchange(parked->toplevel_drag, nullptr));
    if (!over)
      return;
    wl_data_source_destroy(source);
    std::erase_if(_parked, [source](const parked_t &each) { return each.source == source; });
  }
  static void on_drag_action(void *data, wl_data_source *source, std::uint32_t action)
  {
    auto *self = static_cast<wayland_display_t *>(data);
    if (!self->_out || self->_out->source != source)
      return;
    self->_out->action = action;
    const bool linking = self->_in && self->_in->own && self->_in->linking;
    // Letting go of a local drag over nothing is no mistake: what it carries stays there.
    if (action == WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE && self->_out->local)
      self->show_cursor({"left_ptr", "default"});
    else if (action == WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE)
      self->show_cursor({"no-drop", "dnd-no-drop", "not-allowed"});
    else if (linking)
      self->show_cursor({"alias", "dnd-link", "link"});
    else if (action == WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE)
      self->show_cursor({"dnd-move", "grabbing"});
    else
      self->show_cursor({"copy", "dnd-copy"});
  }

  static constexpr wl_registry_listener registry_listener{&on_global, &on_global_remove};
  static constexpr xdg_wm_base_listener wm_base_listener{&on_ping};
  static constexpr wl_output_listener output_listener{&on_output_geometry, &on_output_mode, &on_output_done, &on_output_scale};
  static constexpr wl_seat_listener seat_listener{&on_capabilities, &on_seat_name};
  static constexpr wl_pointer_listener pointer_listener{&on_pointer_enter, &on_pointer_leave, &on_pointer_motion, &on_pointer_button, &on_pointer_axis, &on_pointer_frame, &on_pointer_axis_source, &on_pointer_axis_stop, &on_pointer_axis_discrete, &on_pointer_axis_value120, &on_pointer_axis_direction};
  static constexpr wl_keyboard_listener keyboard_listener{&on_keymap, &on_keyboard_enter, &on_keyboard_leave, &on_key, &on_modifiers, &on_repeat_info};
  static constexpr wl_data_device_listener data_device_listener{&on_data_offer, &on_drag_enter, &on_drag_leave, &on_drag_motion, &on_drop, &on_selection};
  static constexpr wl_data_offer_listener offer_listener{&on_offer_mime, &on_offer_actions, &on_offer_action};
  static constexpr wl_data_source_listener source_listener{&on_source_target, &on_source_send, &on_source_cancelled, &on_source_dnd_drop, &on_source_dnd_finished, &on_source_action};
  static constexpr wl_data_source_listener drag_source_listener{&on_drag_target, &on_drag_send, &on_drag_cancelled, &on_drag_dropped, &on_drag_finished, &on_drag_action};
  static constexpr zwp_primary_selection_device_v1_listener primary_device_listener{&on_primary_offer, &on_primary_selection};
  static constexpr zwp_primary_selection_offer_v1_listener primary_offer_listener{&on_primary_offer_mime};
  static constexpr zwp_primary_selection_source_v1_listener primary_source_listener{&on_primary_send, &on_primary_cancelled};

  std::optional<vio::fd_watch_t> _watch;
  std::unique_ptr<portal_t> _portal;
  wl_registry *_registry = nullptr;
  wl_shm *_shm = nullptr;
  wl_seat *_seat = nullptr;
  wl_pointer *_pointer = nullptr;
  wl_keyboard *_keyboard = nullptr;
  wl_data_device_manager *_data_manager = nullptr;
  wl_data_device *_data_device = nullptr;
  std::vector<std::unique_ptr<offer_t>> _offers;
  offer_t *_selection = nullptr;
  std::optional<incoming_t> _in;
  std::optional<outgoing_t> _out;
  std::vector<parked_t> _parked;
  xdg_toplevel_drag_manager_v1 *_toplevel_drag_manager = nullptr;
  wp_alpha_modifier_v1 *_alpha_manager = nullptr;
  wayland_window_t *_press_window = nullptr;
  std::uint64_t _drag_generation = 0;
  std::uint32_t _data_version = 0;
  std::uint32_t _press_serial = 0;
  int _pressed = 0;
  wl_data_source *_source = nullptr;
  zwp_primary_selection_device_manager_v1 *_primary_manager = nullptr;
  zwp_primary_selection_device_v1 *_primary_device = nullptr;
  zwp_primary_selection_offer_v1 *_primary_offer = nullptr;
  zwp_primary_selection_source_v1 *_primary_source = nullptr;
  bool _primary_offer_has_text = false;
  wl_cursor_theme *_cursor_theme = nullptr;
  wl_surface *_cursor_surface = nullptr;
  xkb_context *_xkb = nullptr;
  xkb_keymap *_xkb_keymap = nullptr;
  xkb_state *_xkb_state = nullptr;
  wayland_window_t *_pointer_window = nullptr;
  wayland_window_t *_keyboard_window = nullptr;
  point_t _pointer_position;
  modifier_t _modifiers = modifier_t::none;
  vio::timer_t _repeat;
  vio::timer_t _drag_read_timer;
  vio::deferred_call_t _reap;
  std::string _clipboard_text;
  std::string _primary_text;
  std::uint32_t _serial = 0;
  std::uint32_t _pointer_serial = 0;
  std::uint32_t _repeat_code = 0;
  std::int32_t _repeat_rate = 0;
  std::int32_t _repeat_delay = 0;
};

pipe_read_t::pipe_read_t(wayland_display_t &display, int fd, done_t done)
  : display(display)
  , done(std::move(done))
  , fd(fd)
{
  auto created = vio::fd_watch_create(*display.impl.loop, fd);
  if (!created)
  {
    finish(std::unexpected(created.error().code));
    return;
  }
  watch.emplace(std::move(*created));
  vio::fd_watch_set_keeps_loop_alive(*watch, false);
  vio::fd_watch_on_ready(*watch, [this](vio::fd_interest) { on_readable(this); });
  on_readable(this);
}

pipe_read_t::~pipe_read_t()
{
  watch.reset();
  ::close(fd);
}

void pipe_read_t::abandon() noexcept
{
  finished = true;
  watch.reset();
}

void pipe_read_t::on_readable(void *context)
{
  auto *self = static_cast<pipe_read_t *>(context);
  if (self->finished)
    return;
  char buffer[4096];
  for (;;)
  {
    const auto count = ::read(self->fd, buffer, sizeof(buffer));
    if (count > 0)
    {
      self->bytes.append(buffer, static_cast<std::size_t>(count));
      continue;
    }
    if (count == 0)
    {
      self->finish(std::move(self->bytes));
      return;
    }
    if (errno == EINTR)
      continue;
    if (errno == EAGAIN)
    {
      vio::fd_watch_arm(*self->watch, vio::fd_interest::read);
      return;
    }
    self->finish(std::unexpected(vio::errc::io_error));
    return;
  }
}

void pipe_read_t::finish(std::expected<std::string, int> result)
{
  finished = true;
  watch.reset();
  display.read_finished();
  done(std::move(result));
}

pipe_write_t::pipe_write_t(wayland_display_t &display, int fd, std::shared_ptr<const std::string> bytes)
  : display(display)
  , bytes(std::move(bytes))
  , fd(fd)
{
  ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
  auto created = vio::fd_watch_create(*display.impl.loop, fd);
  if (!created)
  {
    finish();
    return;
  }
  watch.emplace(std::move(*created));
  vio::fd_watch_set_keeps_loop_alive(*watch, false);
  vio::fd_watch_on_ready(*watch, [this](vio::fd_interest) { on_writable(this); });
  on_writable(this);
}

pipe_write_t::~pipe_write_t()
{
  finish();
}

void pipe_write_t::on_writable(void *context)
{
  auto *self = static_cast<pipe_write_t *>(context);
  while (!self->finished && self->sent < self->bytes->size())
  {
    const auto count = ::write(self->fd, self->bytes->data() + self->sent, self->bytes->size() - self->sent);
    if (count > 0)
    {
      self->sent += static_cast<std::size_t>(count);
      continue;
    }
    if (count < 0 && errno == EINTR)
      continue;
    if (count < 0 && errno == EAGAIN)
    {
      vio::fd_watch_arm(*self->watch, vio::fd_interest::write);
      return;
    }
    break;
  }
  self->finish();
}

void pipe_write_t::finish() noexcept
{
  if (finished)
    return;
  finished = true;
  watch.reset();
  ::close(fd);
  display.read_finished();
}

wayland_window_t::wayland_window_t(wayland_display_t &display, window_impl_t &window)
  : window(window)
  , _display(display)
  , _clock(*window.display.loop, window.display.config.frame_interval_ns, &wayland_window_t::tick, this)
{
}

wayland_window_t::~wayland_window_t()
{
  _display.remove(this);
  if (_frame_callback)
    wl_callback_destroy(_frame_callback);
  destroy_role();
  wayland_display_t::destroy_alpha_surface(_alpha);
  if (surface)
    wl_surface_destroy(surface);
  wl_display_flush(_display.display);
}

int wayland_window_t::create(const window_config_t &config)
{
  surface = wl_compositor_create_surface(_display.compositor);
  if (!surface)
    return vio::errc::out_of_memory;
  wl_surface_add_listener(surface, &surface_listener, this);
  _title = config.title;
  _size = config.size;
  _min_size = config.min_size;
  _max_size = config.max_size;
  _decorated = config.decorated;
  _resizable = config.resizable;
  _fullscreen = config.fullscreen;
  window.on_resize(_size, _size, 1.0f);
  if (config.visible)
    create_role();
  return 0;
}

void wayland_window_t::create_role()
{
  if (_toplevel)
    return;
  _xdg_surface = xdg_wm_base_get_xdg_surface(_display.wm_base, surface);
  xdg_surface_add_listener(_xdg_surface, &xdg_listener, this);
  _toplevel = xdg_surface_get_toplevel(_xdg_surface);
  xdg_toplevel_add_listener(_toplevel, &toplevel_listener, this);
  xdg_toplevel_set_title(_toplevel, _title.c_str());
  xdg_toplevel_set_app_id(_toplevel, "vio");
  if (!_resizable)
  {
    xdg_toplevel_set_min_size(_toplevel, _size.width, _size.height);
    xdg_toplevel_set_max_size(_toplevel, _size.width, _size.height);
  }
  else
  {
    xdg_toplevel_set_min_size(_toplevel, _min_size.width, _min_size.height);
    xdg_toplevel_set_max_size(_toplevel, _max_size.width, _max_size.height);
  }
  if (_display.decoration_manager)
  {
    _decoration = zxdg_decoration_manager_v1_get_toplevel_decoration(_display.decoration_manager, _toplevel);
    zxdg_toplevel_decoration_v1_set_mode(_decoration, _decorated ? ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE : ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
  }
  if (_fullscreen)
    xdg_toplevel_set_fullscreen(_toplevel, nullptr);
  // A window that belongs to another (G111) is its child to the compositor, which keeps it above
  // its parent and gives it no place of its own among the windows it lists. The tie is to the
  // parent's toplevel, so it is made from whichever of the two is shown last.
  const auto same_display = [this](const window_impl_t *other) { return other && other->open() && &other->display == &window.display; };
  if (same_display(window.owner))
  {
    if (auto *parent = static_cast<wayland_window_t *>(window.owner->backend.get())->_toplevel)
      xdg_toplevel_set_parent(_toplevel, parent);
  }
  for (auto *other : _display.windows)
  {
    if (other->_toplevel && other->window.owner == &window)
      xdg_toplevel_set_parent(other->_toplevel, _toplevel);
  }
  _display.role_created(*this);
  _configured = false;
  _shown = true;
  wl_surface_commit(surface);
}

void wayland_window_t::destroy_role()
{
  if (_toplevel)
    _display.role_destroyed(*this);
  if (_decoration)
    zxdg_toplevel_decoration_v1_destroy(_decoration);
  if (_toplevel)
    xdg_toplevel_destroy(_toplevel);
  if (_xdg_surface)
    xdg_surface_destroy(_xdg_surface);
  _decoration = nullptr;
  _toplevel = nullptr;
  _xdg_surface = nullptr;
  _configured = false;
}

int wayland_window_t::scale() const
{
  if (_preferred_scale > 0)
    return _preferred_scale;
  int result = 1;
  for (auto *output : _outputs)
  {
    if (auto *entry = _display.find(output))
      result = std::max(result, entry->scale);
  }
  return result;
}

void wayland_window_t::apply_size()
{
  const int factor = scale();
  window.on_resize(_size, {_size.width * factor, _size.height * factor}, static_cast<float>(factor));
}

void wayland_window_t::output_scale_changed()
{
  std::erase_if(_outputs, [this](wl_output *output) { return _display.find(output) == nullptr; });
  if (_configured)
    apply_size();
}

void wayland_window_t::on_surface_enter(void *data, wl_surface *, wl_output *output)
{
  auto *self = static_cast<wayland_window_t *>(data);
  self->_outputs.push_back(output);
  self->output_scale_changed();
}

void wayland_window_t::on_surface_leave(void *data, wl_surface *, wl_output *output)
{
  auto *self = static_cast<wayland_window_t *>(data);
  std::erase(self->_outputs, output);
  self->output_scale_changed();
}

void wayland_window_t::on_preferred_scale(void *data, wl_surface *, std::int32_t factor)
{
  auto *self = static_cast<wayland_window_t *>(data);
  self->_preferred_scale = std::max(1, factor);
  self->output_scale_changed();
}

void wayland_window_t::on_preferred_transform(void *, wl_surface *, std::uint32_t)
{
}

void wayland_window_t::on_toplevel_configure(void *data, xdg_toplevel *, std::int32_t width, std::int32_t height, wl_array *states)
{
  auto *self = static_cast<wayland_window_t *>(data);
  self->_pending_size = {width, height};
  bool fullscreen = false;
  bool maximized = false;
  auto *begin = static_cast<std::uint32_t *>(states->data);
  auto *end = begin + states->size / sizeof(std::uint32_t);
  for (auto *state = begin; state != end; ++state)
  {
    if (*state == XDG_TOPLEVEL_STATE_FULLSCREEN)
      fullscreen = true;
    else if (*state == XDG_TOPLEVEL_STATE_MAXIMIZED)
      maximized = true;
  }
  self->_fullscreen = fullscreen;
  self->_maximized = maximized;
}

void wayland_window_t::on_xdg_configure(void *data, xdg_surface *surface, std::uint32_t serial)
{
  auto *self = static_cast<wayland_window_t *>(data);
  xdg_surface_ack_configure(surface, serial);
  if (self->_pending_size.width > 0 && self->_pending_size.height > 0)
    self->_size = self->_pending_size;
  self->_configured = true;
  self->apply_size();
  self->window.on_damage();
  self->window.on_visible(true);
}

void wayland_window_t::on_toplevel_close(void *data, xdg_toplevel *)
{
  static_cast<wayland_window_t *>(data)->window.on_close_request();
}

void wayland_window_t::on_toplevel_bounds(void *, xdg_toplevel *, std::int32_t, std::int32_t)
{
}

void wayland_window_t::on_toplevel_capabilities(void *, xdg_toplevel *, wl_array *)
{
}

void wayland_window_t::on_frame_done(void *data, wl_callback *callback, std::uint32_t)
{
  auto *self = static_cast<wayland_window_t *>(data);
  wl_callback_destroy(callback);
  self->_frame_callback = nullptr;
  self->window.on_frame(now_ns(self->window));
}

void wayland_window_t::tick(void *context)
{
  auto *self = static_cast<wayland_window_t *>(context);
  if (!self->_frame_callback)
    self->window.on_frame(now_ns(self->window));
}

void wayland_window_t::frame_wanted()
{
  if (!_frame_callback)
    _clock.request();
}

bool wayland_window_t::start_drag(drag_data_t data, drop_action_t allowed)
{
  return _display.start_drag(*this, std::move(data), allowed);
}

std::optional<bool> wayland_window_t::start_local_drag(std::shared_ptr<const drag_data_t> data, window_impl_t *carry, point_t grab)
{
  const bool ours = carry && carry->open() && &carry->display == &window.display;
  return _display.start_local_drag(*this, std::move(data), ours ? static_cast<wayland_window_t *>(carry->backend.get()) : nullptr, grab);
}

void wayland_window_t::drop_answer_changed()
{
  _display.answer_drag(*this);
}

// The multiplier is the surface's state, so it outlasts the window being hidden, and takes effect at
// the next commit. That is left to the frame it asks for: a commit of our own could carry an
// acknowledged configure or a new buffer scale ahead of the buffer drawn for them.
void wayland_window_t::set_opacity(float opacity)
{
  if (!_alpha)
    _alpha = _display.get_alpha_surface(surface);
  if (!_alpha)
    return;
  wayland_display_t::set_alpha(_alpha, opacity);
  window.on_damage();
}

void wayland_window_t::frame_delivered()
{
  const int factor = scale();
  if (factor != _applied_scale)
  {
    wl_surface_set_buffer_scale(surface, factor);
    _applied_scale = factor;
  }
  if (_frame_callback || !_configured)
    return;
  _frame_callback = wl_surface_frame(surface);
  wl_callback_add_listener(_frame_callback, &frame_listener, this);
}

// The callback asked for when the frame was delivered comes once the surface is committed, which
// drawing the frame would have done. Nothing will: the next frame is the clock's to give.
void wayland_window_t::frame_dropped()
{
  if (!_frame_callback)
    return;
  wl_callback_destroy(_frame_callback);
  _frame_callback = nullptr;
}

// Without xdg-foreign the portal cannot be told which window the dialog is for, so it is not
// modal to it.
void wayland_window_t::open_file_dialog(std::shared_ptr<file_dialog_request_t> request)
{
  _display.portal().open_file_dialog(std::move(request), {});
}

void wayland_window_t::set_title(std::string_view title)
{
  _title = title;
  if (_toplevel)
    xdg_toplevel_set_title(_toplevel, _title.c_str());
}

int wayland_window_t::set_size(extent_t size)
{
  if (_fullscreen || _maximized)
    return vio::errc::busy;
  _size = size;
  if (!_resizable && _toplevel)
  {
    xdg_toplevel_set_min_size(_toplevel, size.width, size.height);
    xdg_toplevel_set_max_size(_toplevel, size.width, size.height);
  }
  apply_size();
  return 0;
}

int wayland_window_t::set_position(point_t)
{
  return vio::errc::not_supported;
}

std::expected<point_t, int> wayland_window_t::position() const
{
  return std::unexpected(vio::errc::not_supported);
}

void wayland_window_t::set_size_limits(extent_t min_size, extent_t max_size)
{
  _min_size = min_size;
  _max_size = max_size;
  if (_toplevel && _resizable)
  {
    xdg_toplevel_set_min_size(_toplevel, min_size.width, min_size.height);
    xdg_toplevel_set_max_size(_toplevel, max_size.width, max_size.height);
  }
}

void wayland_window_t::set_visible(bool visible)
{
  if (visible == _shown)
    return;
  if (visible)
  {
    create_role();
    return;
  }
  _shown = false;
  if (_frame_callback)
  {
    wl_callback_destroy(_frame_callback);
    _frame_callback = nullptr;
  }
  destroy_role();
  wl_surface_attach(surface, nullptr, 0, 0);
  wl_surface_commit(surface);
  window.on_visible(false);
}

void wayland_window_t::set_fullscreen(bool fullscreen)
{
  if (!_toplevel)
  {
    _fullscreen = fullscreen;
    return;
  }
  if (fullscreen)
    xdg_toplevel_set_fullscreen(_toplevel, nullptr);
  else
    xdg_toplevel_unset_fullscreen(_toplevel);
}

void wayland_window_t::minimize()
{
  if (_toplevel)
    xdg_toplevel_set_minimized(_toplevel);
}

void wayland_window_t::maximize()
{
  if (_toplevel)
    xdg_toplevel_set_maximized(_toplevel);
}

void wayland_window_t::restore()
{
  if (!_shown)
    create_role();
  else if (_toplevel)
    xdg_toplevel_unset_maximized(_toplevel);
}

void wayland_window_t::focus()
{
}

void wayland_window_t::set_cursor(cursor_t shape)
{
  cursor = shape;
  _display.apply_cursor(*this);
}

native_window_t wayland_window_t::native() const
{
  return {platform_t::wayland, _display.display, surface, 0, nullptr};
}
} // namespace

std::expected<std::unique_ptr<display_backend_t>, int> make_wayland_backend(display_impl_t &display)
{
  auto made = std::make_unique<wayland_display_t>(display);
  if (int result = made->open(); result < 0)
    return std::unexpected(result);
  return made;
}
} // namespace vui::internal
