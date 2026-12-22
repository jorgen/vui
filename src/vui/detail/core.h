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

#include <chrono>
#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <vio/error.h>
#include <vio/errc.h>
#include <vio/event_loop.h>
#include <vio/loop_hooks.h>
#include <vio/operation/timer.h>

#include "vui/events.h"

namespace vui
{
class window_t;

enum class platform_t : std::uint8_t
{
  x11,
  wayland,
  win32,
  cocoa,
  web
};

struct native_window_t
{
  platform_t platform = platform_t::x11;
  void *display = nullptr;
  void *handle = nullptr;
  std::uintptr_t id = 0;
  void *view = nullptr;
  std::uint32_t visual = 0;
};

// The colours of the frame the system draws round a window: its title bar and border (G58).
// `system` follows the user's light or dark app mode, and changes when they do.
enum class frame_theme_t : std::uint8_t
{
  system,
  light,
  dark,
};

struct window_config_t
{
  std::string title = "vio";
  extent_t size = {640, 480};
  extent_t min_size;
  extent_t max_size;
  bool resizable = true;
  bool visible = true;
  bool decorated = true;
  bool transparent = false;
  bool fullscreen = false;
  // Windows only: macOS follows the system appearance itself, and on Linux the window manager or
  // compositor draws the frame.
  frame_theme_t frame_theme = frame_theme_t::system;
  // The window this one belongs to (G111): a tool window, such as a panel taken out of its window.
  // It stays above its owner and has no entry of its own in the task bar, as far as the window
  // system has those notions: an owned window on Windows, a transient one on X11, a child toplevel
  // on Wayland, a floating one that hides with the application on macOS. The owner stays open for
  // as long as this window does.
  const window_t *owner = nullptr;
};

// What a drag among this program's own windows carries along (window_t::start_local_drag, G111).
struct local_drag_t
{
  // A window of this program that moves with the pointer for as long as the drag lasts, and stays
  // where it is let go. It is no target of the drag: what lies under it is. Where the window system
  // cannot move one with a drag (window_t::carries_window()), it stays where it is.
  window_t *carry = nullptr;
  // Where the pointer holds `carry`: from the top left of its content, in its own units.
  point_t grab;
};

struct display_config_t
{
  std::string backend;
  std::int64_t frame_interval_ns = 0;
  std::size_t input_queue_limit = 4096;
};

// What a file dialog asks for (G81): one file to open, several, a name to save under, or a folder.
enum class file_dialog_mode_t : std::uint8_t
{
  open,
  open_multiple,
  save,
  folder,
};

// A named set of patterns a dialog offers to narrow what it lists: {"Images", {"*.png", "*.jpg"}}.
// A pattern is a glob on the file's name, with `*` and `?`, matched without regard to case.
struct file_filter_t
{
  std::string name;
  std::vector<std::string> patterns;
  friend bool operator==(const file_filter_t &, const file_filter_t &) = default;
};

struct file_dialog_t
{
  file_dialog_mode_t mode = file_dialog_mode_t::open;
  // Empty: the dialog's own, "Open" or "Save".
  std::string title;
  // The folder it opens in. Empty: wherever the system or the dialog chooses.
  std::string folder;
  // The file name it starts with: what a save suggests.
  std::string name;
  // The first is the one in force when it opens. Empty: every file.
  std::vector<file_filter_t> filters;
  friend bool operator==(const file_dialog_t &, const file_dialog_t &) = default;
};

namespace detail
{
// Which selection text is set in or read from (G79): the clipboard, or the primary selection.
enum class selection_t : std::uint8_t
{
  clipboard,
  primary,
};

[[nodiscard]] inline vio::timer_t make_timer(vio::event_loop_t &loop)
{
  return std::move(*vio::timer_create(loop));
}

[[nodiscard]] inline std::int64_t timeout_ns(std::optional<std::chrono::nanoseconds> timeout) noexcept
{
  return timeout ? timeout->count() : -1;
}

class waiter_list_t;

struct waiter_t
{
  std::coroutine_handle<> handle;
  waiter_t *prev = nullptr;
  waiter_t *next = nullptr;
  waiter_list_t *list = nullptr;
  int error = 0;
};

class waiter_list_t
{
public:
  [[nodiscard]] bool empty() const noexcept
  {
    return _head == nullptr;
  }

  void push_back(waiter_t &waiter) noexcept
  {
    waiter.list = this;
    waiter.next = nullptr;
    waiter.prev = _tail;
    if (_tail)
      _tail->next = &waiter;
    else
      _head = &waiter;
    _tail = &waiter;
  }

  void remove(waiter_t &waiter) noexcept
  {
    if (waiter.prev)
      waiter.prev->next = waiter.next;
    else
      _head = waiter.next;
    if (waiter.next)
      waiter.next->prev = waiter.prev;
    else
      _tail = waiter.prev;
    waiter.prev = nullptr;
    waiter.next = nullptr;
    waiter.list = nullptr;
  }

  waiter_t *pop_front() noexcept
  {
    auto *waiter = _head;
    if (waiter)
      remove(*waiter);
    return waiter;
  }

  [[nodiscard]] waiter_t *front() const noexcept
  {
    return _head;
  }

private:
  waiter_t *_head = nullptr;
  waiter_t *_tail = nullptr;
};

template <typename T>
struct value_waiter_t : waiter_t
{
  std::optional<T> value;
};

class display_impl_t;
class window_impl_t;

template <typename T, typename... Ts>
constexpr std::size_t event_index(std::variant<Ts...> *) noexcept
{
  constexpr bool matches[] = {std::is_same_v<T, Ts>...};
  for (std::size_t i = 0; i < sizeof...(Ts); ++i)
  {
    if (matches[i])
      return i;
  }
  return sizeof...(Ts);
}

template <typename T>
inline constexpr std::size_t event_index_v = event_index<T>(static_cast<window_event_t *>(nullptr));

template <typename... Ts>
constexpr std::uint32_t event_mask() noexcept
{
  static_assert(std::variant_size_v<window_event_t> <= 32);
  if constexpr (sizeof...(Ts) == 0)
    return (std::uint32_t(1) << std::variant_size_v<window_event_t>) - 1;
  else
  {
    static_assert(((event_index_v<Ts> < std::variant_size_v<window_event_t>) && ...), "subscribe<> takes window event types only");
    return ((std::uint32_t(1) << event_index_v<Ts>) | ...);
  }
}

// One subscriber's view of a window's events, and the only place they are queued. The window copies
// each event into every subscription whose mask names its type, so subscriptions never take events
// from one another, and an event nobody subscribed to is never stored at all.
class subscription_impl_t
{
public:
  subscription_impl_t(window_impl_t *window, std::uint32_t mask);
  subscription_impl_t(const subscription_impl_t &) = delete;
  subscription_impl_t &operator=(const subscription_impl_t &) = delete;
  ~subscription_impl_t();

  [[nodiscard]] bool wants(const window_event_t &event) const noexcept
  {
    return (mask & (std::uint32_t(1) << event.index())) != 0;
  }
  void push(const window_event_t &event, std::size_t limit);
  void end() noexcept;

  window_impl_t *window = nullptr;
  std::uint32_t mask = 0;
  std::size_t dropped = 0;
  std::deque<window_event_t> queue;
  waiter_list_t waiters;
};

class window_attachment_t
{
public:
  window_attachment_t() = default;
  window_attachment_t(const window_attachment_t &) = delete;
  window_attachment_t &operator=(const window_attachment_t &) = delete;
  virtual ~window_attachment_t();

  virtual void window_closing() noexcept = 0;

  window_impl_t *window = nullptr;
};

// The paths a file dialog chose; none when it was cancelled.
using file_dialog_result_t = std::expected<std::vector<std::string>, int>;

// One file dialog on its way through a backend (G81). The awaitable and the backend share it: the
// backend may still be showing the dialog after whoever awaited it has gone, so it lives until both
// let go. The first answer wins, and closing the window is an answer, errc::canceled, which also
// asks the backend through `abandon` to take the dialog down if it can.
class file_dialog_request_t final : public window_attachment_t
{
public:
  explicit file_dialog_request_t(file_dialog_t options) noexcept
    : options(std::move(options))
  {
  }

  void finish(file_dialog_result_t answer) noexcept;
  void window_closing() noexcept override;

  file_dialog_t options;
  std::optional<file_dialog_result_t> result;
  // Who awaits the answer, readied on the display when it comes.
  waiter_t *waiter = nullptr;
  display_impl_t *display = nullptr;
  // Set by a backend that can close its dialog early.
  std::function<void()> abandon;
};

class window_backend_t
{
public:
  virtual ~window_backend_t() = default;

  virtual void set_title(std::string_view title) = 0;
  virtual int set_size(extent_t size) = 0;
  virtual int set_position(point_t position) = 0;
  [[nodiscard]] virtual std::expected<point_t, int> position() const = 0;
  virtual void set_size_limits(extent_t min_size, extent_t max_size) = 0;
  virtual void set_visible(bool visible) = 0;
  virtual void set_fullscreen(bool fullscreen) = 0;
  virtual void minimize() = 0;
  virtual void maximize() = 0;
  virtual void restore() = 0;
  virtual void focus() = 0;
  virtual void set_cursor(cursor_t cursor) = 0;
  virtual void frame_wanted() = 0;
  virtual void frame_delivered()
  {
  }
  // The frame last delivered is not drawn: nothing is handed to the display for it.
  virtual void frame_dropped()
  {
  }
  [[nodiscard]] virtual native_window_t native() const = 0;
  // Hand a drag to the window system, while the left button is held (G70). False where this
  // backend cannot; true means a drag_end_event_t will follow.
  virtual bool start_drag(drag_data_t data, drop_action_t allowed)
  {
    (void)data;
    (void)allowed;
    return false;
  }
  // window_impl_t::drop_answer changed. Windows asks for the answer on every move and needs no
  // telling; a window system that is told only when it changes is told from here (G91), as X11
  // and Wayland are (G104, G105).
  virtual void drop_answer_changed()
  {
  }
  // window_impl_t::drop_formats changed. A window system that delivers a drag only to a window
  // registered for one of the kinds it offers (Cocoa) registers the new names from here.
  virtual void drop_formats_changed()
  {
  }
  // Show the system's file dialog for this window and finish the request when it is answered
  // (G81). A backend without one finishes it with errc::not_supported, at once.
  virtual void open_file_dialog(std::shared_ptr<file_dialog_request_t> request)
  {
    request->finish(std::unexpected(vio::errc::not_supported));
  }
  // Where the top left of the window's content is on the screen, in the units of position(): what
  // a pointer position in the window is added to (G111). position() is the frame's corner where
  // the window has one.
  [[nodiscard]] virtual std::expected<point_t, int> content_position() const
  {
    return position();
  }
  // Move the window so that its content's top left is at `screen`.
  virtual int move_content_to(point_t screen)
  {
    const auto outer = position();
    const auto content = content_position();
    if (!outer || !content)
      return set_position(screen);
    return set_position({screen.x - (content->x - outer->x), screen.y - (content->y - outer->y)});
  }
  // Carry a drag among this program's windows through the window system (G111): Wayland, where a
  // program cannot see the pointer outside its windows nor place one, so the drag is a
  // wl_data_device one. std::nullopt where the display does it itself, from the pointer and the
  // windows' places (display_impl_t::start_local_drag); false when it cannot start.
  virtual std::optional<bool> start_local_drag(std::shared_ptr<const drag_data_t> data, window_impl_t *carry, point_t grab)
  {
    (void)data;
    (void)carry;
    (void)grab;
    return std::nullopt;
  }
  // How see-through the window system draws the whole window, 0 to 1, 1 opaque (G111: a window a
  // drag carries). Nothing where the window system has no way.
  virtual void set_opacity(float opacity)
  {
    (void)opacity;
  }
};

class display_backend_t
{
public:
  virtual ~display_backend_t() = default;

  [[nodiscard]] virtual const char *name() const noexcept = 0;
  [[nodiscard]] virtual platform_t platform() const noexcept = 0;
  [[nodiscard]] virtual std::expected<std::unique_ptr<window_backend_t>, int> create_window(window_impl_t &window, const window_config_t &config) = 0;
  virtual void dispatch() = 0;
  virtual bool dispatch_queued()
  {
    return false;
  }
  virtual void flush()
  {
  }
  virtual void set_clipboard_text(std::string text) = 0;
  virtual void request_clipboard_text() = 0;
  // The primary selection (G79): what was last selected, which a middle click pastes. Only X11 and
  // Wayland have one; a backend without it is never asked for it.
  [[nodiscard]] virtual bool has_primary_selection() const noexcept
  {
    return false;
  }
  virtual void set_primary_text(std::string)
  {
  }
  virtual void request_primary_text()
  {
  }
  [[nodiscard]] virtual void *native_display() const noexcept = 0;
  virtual void close() noexcept
  {
  }
  // Where the pointer is on the screen, in the units of window_backend_t::position(), wherever it
  // is (G111). std::nullopt where the backend does not know: it is then taken from where the window
  // that has the pointer is and where in it the pointer was last reported.
  [[nodiscard]] virtual std::optional<point_t> pointer_position() const
  {
    return std::nullopt;
  }
  // The topmost of this program's windows at a place on the screen, `except` left out, nullptr when
  // another program's window is over them all there. std::nullopt where the backend cannot say:
  // the display then goes by which window was focused last.
  [[nodiscard]] virtual std::optional<window_impl_t *> window_at(point_t screen, const window_impl_t *except) const
  {
    (void)screen;
    (void)except;
    return std::nullopt;
  }
  // Whether a local drag can move a window with the pointer (local_drag_t::carry).
  [[nodiscard]] virtual bool carries_window() const noexcept
  {
    return true;
  }
};

using backend_factory_t = std::expected<std::unique_ptr<display_backend_t>, int> (*)(display_impl_t &display);

class frame_clock_t
{
public:
  frame_clock_t(vio::event_loop_t &loop, std::int64_t interval_ns, void (*fire)(void *), void *context);
  frame_clock_t(const frame_clock_t &) = delete;
  frame_clock_t &operator=(const frame_clock_t &) = delete;

  void request() noexcept;
  void set_interval(std::int64_t interval_ns) noexcept
  {
    _interval = interval_ns;
  }

private:
  vio::event_loop_t &_loop;
  vio::timer_t _timer;
  std::int64_t _interval;
  // When the last tick was due, on the loop's clock; far in the past before the first.
  std::int64_t _due = -(std::int64_t(1) << 62);
  void (*_fire)(void *);
  void *_context;
};

class window_impl_t
{
public:
  window_impl_t(display_impl_t &display) noexcept;
  window_impl_t(const window_impl_t &) = delete;
  window_impl_t &operator=(const window_impl_t &) = delete;
  ~window_impl_t();

  void close() noexcept;
  [[nodiscard]] bool open() const noexcept
  {
    return static_cast<bool>(backend);
  }

  void on_resize(extent_t size, extent_t framebuffer, float scale);
  void on_input(const window_event_t &event);
  void on_close_request();
  void on_damage() noexcept;
  void on_frame(std::int64_t time_ns) noexcept;
  void on_visible(bool visible) noexcept;

  void add_frame_waiter(value_waiter_t<frame_t> &waiter);
  [[nodiscard]] bool frame_ready_now() const noexcept;
  [[nodiscard]] frame_t take_frame() noexcept;

  void mark_dirty() noexcept;
  void deliver() noexcept;
  void attach(window_attachment_t &attachment);
  void detach(window_attachment_t &attachment) noexcept;

  display_impl_t &display;
  std::unique_ptr<window_backend_t> backend;
  // window_config_t::owner, while it is open.
  window_impl_t *owner = nullptr;
  // Where the pointer was last reported in this window, and when the window last took the keyboard
  // focus, counted per display: what a local drag goes by where the backend knows no better (G111).
  point_t pointer;
  std::uint64_t focus_stamp = 0;
  bool left_held = false;
  extent_t size;
  extent_t framebuffer;
  float scale = 1.0f;
  cursor_t cursor = cursor_t::arrow;
  // How see-through the window is drawn (window_t::set_opacity), 1 opaque.
  float opacity = 1.0f;
  // The answer to a drag over the window, which the backend tells the dragging program (G70). Back
  // to `none` when the drag leaves or is dropped.
  drop_action_t drop_answer = drop_action_t::none;
  // The names of the formats to read from a drag another program brings (G101).
  std::vector<std::string> drop_formats;
  bool visible = false;
  bool damaged = true;
  bool frame_tick = false;
  bool dirty = false;
  bool closing = false;
  std::uint64_t frames = 0;
  std::int64_t frame_time = 0;

  waiter_list_t frame_waiters;
  std::vector<window_attachment_t *> attachments;
  std::vector<subscription_impl_t *> subscriptions;
};

class display_impl_t
{
public:
  display_impl_t(vio::event_loop_t &loop, const display_config_t &config);
  display_impl_t(const display_impl_t &) = delete;
  display_impl_t &operator=(const display_impl_t &) = delete;
  ~display_impl_t();

  int start(backend_factory_t factory);
  void release() noexcept;

  void ready(waiter_t &waiter) noexcept
  {
    _ready.push_back(waiter);
  }
  void mark_dirty(window_impl_t &window);
  void forget(window_impl_t &window) noexcept;

  void clipboard_arrived(std::expected<std::string, int> text, selection_t which = selection_t::clipboard) noexcept;
  void add_clipboard_waiter(value_waiter_t<std::string> &waiter, selection_t which = selection_t::clipboard);

  // A drag among this program's windows that the display carries itself (G111), for every window
  // system that tells a program where the pointer and its windows are: all but Wayland. `source`
  // has the pointer, by the button held on it, so its moves and the release are the drag's;
  // `carry` follows the pointer; the window under the pointer hears drop_event_t, and `source`
  // drag_end_event_t when the button is let go or Escape is pressed.
  bool start_local_drag(window_impl_t &source, std::shared_ptr<const drag_data_t> data, window_impl_t *carry, point_t grab);
  // An event on its way into `window`: true when the drag took it and the window is not to hear it.
  bool local_drag_input(window_impl_t &window, const window_event_t &event);
  [[nodiscard]] bool local_drag_active() const noexcept
  {
    return static_cast<bool>(_local_drag);
  }

  vio::event_loop_t *loop;
  display_config_t config;
  std::unique_ptr<display_backend_t> backend;
  std::shared_ptr<void> gl_state;
  std::size_t windows = 0;
  // Every window that is open, for a local drag to find the one under the pointer.
  std::vector<window_impl_t *> open_windows;
  std::uint64_t focus_counter = 0;

private:
  struct local_drag_state_t
  {
    window_impl_t *source = nullptr;
    window_impl_t *carry = nullptr;
    point_t grab;
    std::shared_ptr<const drag_data_t> data;
    window_impl_t *over = nullptr;
    modifier_t modifiers = modifier_t::none;
  };
  [[nodiscard]] point_t local_drag_pointer(point_t in_source) const;
  [[nodiscard]] window_impl_t *local_drag_target(point_t screen) const;
  void local_drag_moved(point_t in_source, modifier_t modifiers);
  void local_drag_ended(bool dropped);
  std::optional<local_drag_state_t> _local_drag;

  void pump();
  void finish();

  vio::before_block_hook_t _dispatch_hook;
  vio::before_block_hook_t _pump_hook;
  vio::deferred_call_t _finish;
  waiter_list_t _ready;
  // Per selection_t: who waits for its text, and whether the backend has been asked for it.
  waiter_list_t _clipboard_waiters[2];
  std::vector<window_impl_t *> _dirty;
  bool _clipboard_requested[2] = {false, false};
  bool _started = false;
};

[[nodiscard]] inline std::int64_t now_ns(const window_impl_t &window) noexcept
{
  return vio::loop_now(*window.display.loop).since_origin().count();
}

// Awaiting a frame is what asks for one, which is why frames are not a subscription: a subscription
// would want frames for as long as it lived, and a queued frame is a stale one. Every coroutine
// waiting in the same turn gets the same frame. Yields std::nullopt once the window has closed.
class frame_awaitable_t : value_waiter_t<frame_t>
{
public:
  explicit frame_awaitable_t(window_impl_t *window) noexcept
    : _window(window)
  {
  }
  frame_awaitable_t(const frame_awaitable_t &) = delete;
  frame_awaitable_t &operator=(const frame_awaitable_t &) = delete;
  ~frame_awaitable_t()
  {
    if (list)
      list->remove(*this);
  }

  [[nodiscard]] bool await_ready() noexcept
  {
    if (!_window || !_window->open())
      return true;
    if (_window->frame_waiters.empty() && _window->frame_ready_now())
    {
      value.emplace(_window->take_frame());
      return true;
    }
    return false;
  }

  void await_suspend(std::coroutine_handle<> continuation)
  {
    handle = continuation;
    _window->add_frame_waiter(*this);
  }

  std::optional<frame_t> await_resume() noexcept
  {
    return std::move(value);
  }

private:
  window_impl_t *_window;
};

// What one await on a subscription yields: every window event for subscribe<>(), the event itself
// for one type, a variant of exactly the subscribed types for several.
template <typename... Ts>
struct subscribed_event
{
  using type = std::variant<Ts...>;
};
template <>
struct subscribed_event<>
{
  using type = window_event_t;
};
template <typename T>
struct subscribed_event<T>
{
  using type = T;
};

template <typename... Ts>
class window_subscription_awaitable_t : value_waiter_t<window_event_t>
{
public:
  using event_t = typename subscribed_event<Ts...>::type;

  explicit window_subscription_awaitable_t(subscription_impl_t *subscription) noexcept
    : _subscription(subscription)
  {
  }
  window_subscription_awaitable_t(const window_subscription_awaitable_t &) = delete;
  window_subscription_awaitable_t &operator=(const window_subscription_awaitable_t &) = delete;
  ~window_subscription_awaitable_t()
  {
    if (list)
      list->remove(*this);
  }

  [[nodiscard]] bool await_ready() noexcept
  {
    if (!_subscription || !_subscription->window)
      return true;
    if (_subscription->waiters.empty() && !_subscription->queue.empty())
    {
      value.emplace(std::move(_subscription->queue.front()));
      _subscription->queue.pop_front();
      return true;
    }
    return false;
  }

  void await_suspend(std::coroutine_handle<> continuation) noexcept
  {
    handle = continuation;
    _subscription->waiters.push_back(*this);
  }

  std::optional<event_t> await_resume()
  {
    if (!value)
      return std::nullopt;
    if constexpr (sizeof...(Ts) == 0)
      return std::move(*value);
    else
      return std::visit(
        [](auto &&event) -> std::optional<event_t> {
          using type_t = std::remove_cvref_t<decltype(event)>;
          if constexpr ((std::is_same_v<type_t, Ts> || ...))
            return event_t(std::move(event));
          else
            return std::nullopt;
        },
        std::move(*value));
  }

private:
  subscription_impl_t *_subscription;
};

} // namespace detail
} // namespace vui
