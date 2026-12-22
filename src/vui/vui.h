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

#pragma once

#include <expected>
#include <memory>
#include <string>
#include <string_view>

#include <vio/event_loop.h>

#include "vui/detail/core.h"
#include "vui/events.h"

namespace vui
{
class window_t;

// The text of the clipboard or of the primary selection, awaited: `co_await window.clipboard_text()`.
class clipboard_awaitable_t : detail::value_waiter_t<std::string>
{
public:
  explicit clipboard_awaitable_t(detail::display_impl_t *display, detail::selection_t which = detail::selection_t::clipboard) noexcept
    : _display(display)
    , _which(which)
  {
  }
  clipboard_awaitable_t(const clipboard_awaitable_t &) = delete;
  clipboard_awaitable_t &operator=(const clipboard_awaitable_t &) = delete;
  ~clipboard_awaitable_t()
  {
    if (list)
      list->remove(*this);
  }

  [[nodiscard]] bool await_ready() const noexcept
  {
    return !_display;
  }
  void await_suspend(std::coroutine_handle<> continuation)
  {
    handle = continuation;
    _display->add_clipboard_waiter(*this, _which);
  }
  std::expected<std::string, vio::error_t> await_resume()
  {
    if (!_display)
      return std::unexpected(vio::make_error(vio::errc::canceled));
    if (error)
      return std::unexpected(vio::make_error(error));
    return std::move(*value);
  }

private:
  detail::display_impl_t *_display;
  detail::selection_t _which;
};

// A file dialog, awaited: `co_await window.file_dialog({.mode = vui::file_dialog_mode_t::save})`
// (G81). The window system's own dialog, for the window it belongs to; it yields the chosen paths,
// UTF-8, none when the user cancelled. errc::not_supported means this window system has none, which
// is what vui::file_dialog falls back from; errc::canceled, that the window closed first. The
// dialog is shown when the awaitable is first awaited, not when it is made.
class file_dialog_awaitable_t : detail::waiter_t
{
public:
  file_dialog_awaitable_t(detail::window_impl_t *window, file_dialog_t options) noexcept
    : _window(window)
    , _options(std::move(options))
  {
  }
  file_dialog_awaitable_t(const file_dialog_awaitable_t &) = delete;
  file_dialog_awaitable_t &operator=(const file_dialog_awaitable_t &) = delete;
  ~file_dialog_awaitable_t()
  {
    if (list)
      list->remove(*this);
    if (_request && _request->waiter == this)
      _request->waiter = nullptr;
  }

  [[nodiscard]] bool await_ready()
  {
    if (!_request)
    {
      if (!_window || !_window->open())
        return true;
      _request = std::make_shared<detail::file_dialog_request_t>(std::move(_options));
      _request->display = &_window->display;
      _window->attach(*_request);
      _window->backend->open_file_dialog(_request);
    }
    return _request->result.has_value();
  }
  void await_suspend(std::coroutine_handle<> continuation) noexcept
  {
    handle = continuation;
    _request->waiter = this;
  }
  std::expected<std::vector<std::string>, vio::error_t> await_resume()
  {
    if (!_request || !_request->result)
      return std::unexpected(vio::make_error(vio::errc::canceled));
    auto &result = *_request->result;
    if (!result)
      return std::unexpected(vio::make_error(result.error()));
    return std::move(*result);
  }

private:
  detail::window_impl_t *_window;
  file_dialog_t _options;
  std::shared_ptr<detail::file_dialog_request_t> _request;
};

class display_t
{
public:
  display_t() = default;
  display_t(display_t &&) noexcept = default;
  display_t &operator=(display_t &&) noexcept = default;
  ~display_t() = default;

  static std::expected<display_t, vio::error_t> open(vio::event_loop_t &loop, const display_config_t &config = {});

  [[nodiscard]] explicit operator bool() const noexcept
  {
    return static_cast<bool>(_impl);
  }
  [[nodiscard]] const char *backend_name() const noexcept
  {
    return _impl->backend->name();
  }
  [[nodiscard]] platform_t platform() const noexcept
  {
    return _impl->backend->platform();
  }
  [[nodiscard]] void *native_display() const noexcept
  {
    return _impl->backend->native_display();
  }

  void set_clipboard_text(std::string text)
  {
    _impl->backend->set_clipboard_text(std::move(text));
  }
  [[nodiscard]] clipboard_awaitable_t clipboard_text() noexcept
  {
    return clipboard_awaitable_t(_impl.get());
  }

  // The primary selection (G79): text a program owns while it is selected, which a middle click
  // pastes, on X11 and on Wayland where the compositor offers zwp_primary_selection_device_manager_v1.
  // Elsewhere setting it does nothing and reading it is errc::not_supported.
  [[nodiscard]] bool has_primary_selection() const noexcept
  {
    return _impl->backend->has_primary_selection();
  }
  void set_primary_text(std::string text)
  {
    _impl->backend->set_primary_text(std::move(text));
  }
  [[nodiscard]] clipboard_awaitable_t primary_text() noexcept
  {
    return clipboard_awaitable_t(_impl.get(), detail::selection_t::primary);
  }

  [[nodiscard]] detail::display_impl_t *impl() const noexcept
  {
    return _impl.get();
  }

private:
  struct release_t
  {
    void operator()(detail::display_impl_t *impl) const noexcept
    {
      impl->release();
    }
  };
  std::unique_ptr<detail::display_impl_t, release_t> _impl;
};

// A window's events -- input, resizes and close requests -- filtered to Ts... and buffered for this
// subscriber alone. This is the only way to read them: every subscription sees every matching event
// that arrives after it was made, independently of the others, and an event of a type nobody
// subscribed to is not kept. An await yields std::nullopt once the window has closed or the
// subscription was dropped, so `while (auto event = co_await keys)` ends exactly when the stream
// does.
//
//   subscribe<key_event_t>()                 -> std::optional<key_event_t>
//   subscribe<key_event_t, text_event_t>()   -> std::optional<std::variant<key_event_t, text_event_t>>
//   subscribe<>()                            -> std::optional<window_event_t>
//
// Order is kept within a subscription and not across two: subscribe to keys and text together
// when their interleaving matters, or to keys and close_request_t when a dialog must see both in
// the order they happened. A pointer move, resize or close request that arrives straight after
// another of its kind replaces it, since only the latest is worth anything. A subscription made
// after the window's first size does not see it; size() answers that. One coroutine at a time
// should await a given subscription; several are served in the order they started waiting.
template <typename... Ts>
class window_subscription_t
{
public:
  using event_t = typename detail::subscribed_event<Ts...>::type;
  using awaitable_t = detail::window_subscription_awaitable_t<Ts...>;

  window_subscription_t() = default;
  explicit window_subscription_t(std::unique_ptr<detail::subscription_impl_t> impl) noexcept
    : _impl(std::move(impl))
  {
  }
  window_subscription_t(window_subscription_t &&) noexcept = default;
  window_subscription_t &operator=(window_subscription_t &&) noexcept = default;
  ~window_subscription_t() = default;

  [[nodiscard]] awaitable_t next() noexcept
  {
    return awaitable_t(_impl.get());
  }
  [[nodiscard]] awaitable_t operator co_await() noexcept
  {
    return next();
  }

  // False once the window has closed: every later await yields std::nullopt at once.
  [[nodiscard]] explicit operator bool() const noexcept
  {
    return _impl && _impl->window;
  }
  // Events this subscription lost because nobody took them before its queue reached
  // display_config_t::input_queue_limit. Merged events are not counted.
  [[nodiscard]] std::size_t dropped() const noexcept
  {
    return _impl ? _impl->dropped : 0;
  }

private:
  std::unique_ptr<detail::subscription_impl_t> _impl;
};

class window_t
{
public:
  using frame_awaitable_t = detail::frame_awaitable_t;

  window_t() = default;
  window_t(window_t &&) noexcept = default;
  window_t &operator=(window_t &&) noexcept = default;
  ~window_t() = default;

  static std::expected<window_t, vio::error_t> create(display_t &display, const window_config_t &config = {});
  // On the display behind another window: what a toolkit opens beside the window it was handed.
  static std::expected<window_t, vio::error_t> create(detail::display_impl_t &display, const window_config_t &config = {});

  [[nodiscard]] explicit operator bool() const noexcept
  {
    return _impl && _impl->open();
  }

  // std::optional<frame_t>; std::nullopt once the window has closed.
  [[nodiscard]] frame_awaitable_t frame() noexcept
  {
    return frame_awaitable_t(_impl.get());
  }
  template <typename... Ts>
  [[nodiscard]] window_subscription_t<Ts...> subscribe()
  {
    return window_subscription_t<Ts...>(std::make_unique<detail::subscription_impl_t>(_impl.get(), detail::event_mask<Ts...>()));
  }

  void close() noexcept
  {
    _impl.reset();
  }

  void set_title(std::string_view title);
  std::expected<void, vio::error_t> set_size(extent_t size);
  std::expected<void, vio::error_t> set_position(point_t position);
  [[nodiscard]] std::expected<point_t, vio::error_t> position() const;
  void set_size_limits(extent_t min_size, extent_t max_size);
  void show();
  void hide();
  void set_fullscreen(bool fullscreen);
  void minimize();
  void maximize();
  void restore();
  void focus();
  void set_cursor(cursor_t cursor);
  // The shape last set, the arrow until one is.
  [[nodiscard]] cursor_t cursor() const noexcept;
  // Drag and drop with other programs (G70). start_drag hands files, text or both to the window
  // system to be dragged, while the left button is held; a drag_end_event_t says how it ended.
  // False with no left button held on this window, and where the window system cannot: the web
  // for now. Wayland has no link action with other programs (G105). accept_drop
  // answers what drop_event_t offered: what a drop here would do, `none` to refuse it. It holds
  // until the drag leaves or is dropped.
  bool start_drag(drag_data_t data, drop_action_t allowed);
  bool start_drag(std::vector<std::string> paths, drop_action_t allowed)
  {
    return start_drag(drag_data_t{std::move(paths), {}}, allowed);
  }
  void accept_drop(drop_action_t action) noexcept;
  // The names of the formats (drag_format_t) to read from what another program drags over this
  // window: only these are read, so a drag's other formats cost nothing. A drag from this program
  // arrives with everything it was started with.
  void drop_formats(std::vector<std::string> names);
  // A drag among this program's own windows (G111), while the left button is held on this one:
  // what moves a panel from one window to another. Its windows hear it as any drag, drop_event_t
  // with `data` as it was given, its object included, and answer with accept_drop(); the only
  // action is `move`. No other program sees it or is offered anything. `options.carry`, a window of
  // this program, goes with the pointer and stays where it is let go; it is no target itself.
  // This window hears drag_end_event_t when the button is released: `move` if a window took the
  // drop, `none` if not, which with a carried window is how it comes to rest somewhere. Escape ends
  // it as `none`. False with no left button held on this window.
  //
  // Where the window system tells a program where the pointer and its windows are, vui carries the
  // drag itself. Wayland tells neither, so there it is a wl_data_device drag, and the carried
  // window rides on it through xdg_toplevel_drag_v1 where the compositor has that.
  bool start_local_drag(drag_data_t data, const local_drag_t &options = {});
  // Whether a local drag moves the window it is given to carry. False on Wayland without
  // xdg_toplevel_drag_v1 and in a browser: a panel then stays where it is until it is dropped.
  [[nodiscard]] bool carries_window() const noexcept
  {
    return _impl && _impl->display.backend->carries_window();
  }
  // Have the window system draw the whole window see-through, 0 to 1 and 1 opaque: for a window a
  // drag carries, to show what is under it. It does nothing on Wayland without
  // wp_alpha_modifier_v1, on X11 without a compositing manager, in a browser and on the null
  // backend. On Wayland it shows with the window's next frame.
  void set_opacity(float opacity);
  void request_frame();
  // Say that the frame last taken from frame() is not drawn: nothing is handed to the display for
  // it. Where the next frame waits for the display to have shown this one (Wayland), it would
  // otherwise wait for a picture that never comes.
  void drop_frame();

  [[nodiscard]] extent_t size() const noexcept
  {
    return _impl ? _impl->size : extent_t{};
  }
  [[nodiscard]] extent_t framebuffer_size() const noexcept
  {
    return _impl ? _impl->framebuffer : extent_t{};
  }
  [[nodiscard]] float scale() const noexcept
  {
    return _impl ? _impl->scale : 1.0f;
  }
  [[nodiscard]] bool visible() const noexcept
  {
    return _impl && _impl->visible;
  }
  [[nodiscard]] native_window_t native() const
  {
    return _impl && _impl->backend ? _impl->backend->native() : native_window_t{};
  }

  // The clipboard of the display the window is on, for code that has the window and not the
  // display: a widget (G50). A closed window sets nothing and reads an error.
  void set_clipboard_text(std::string text)
  {
    if (_impl)
      _impl->display.backend->set_clipboard_text(std::move(text));
  }
  [[nodiscard]] clipboard_awaitable_t clipboard_text() noexcept
  {
    return clipboard_awaitable_t(_impl ? &_impl->display : nullptr);
  }
  // The display's primary selection (G79), likewise.
  [[nodiscard]] bool has_primary_selection() const noexcept
  {
    return _impl && _impl->display.backend->has_primary_selection();
  }
  void set_primary_text(std::string text)
  {
    if (_impl)
      _impl->display.backend->set_primary_text(std::move(text));
  }
  [[nodiscard]] clipboard_awaitable_t primary_text() noexcept
  {
    return clipboard_awaitable_t(_impl ? &_impl->display : nullptr, detail::selection_t::primary);
  }

  // The window system's file dialog over this window (G81): Windows' common item dialog, an
  // NSOpenPanel or NSSavePanel sheet on macOS, the desktop portal's FileChooser on X11 and Wayland.
  // errc::not_supported where there is none; vui::file_dialog then draws its own.
  [[nodiscard]] file_dialog_awaitable_t file_dialog(file_dialog_t options) noexcept
  {
    return file_dialog_awaitable_t(_impl.get(), std::move(options));
  }

  [[nodiscard]] detail::window_impl_t *impl() const noexcept
  {
    return _impl.get();
  }

private:
  std::unique_ptr<detail::window_impl_t> _impl;
};
} // namespace vui
