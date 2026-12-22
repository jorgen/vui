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
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>

#include "backends.h"
#include "vui/vui.h"

namespace vui
{
namespace detail
{
namespace
{
constexpr std::int64_t default_frame_interval = 16'666'667;

void cancel_all(waiter_list_t &list, display_impl_t &display) noexcept
{
  while (auto *waiter = list.pop_front())
  {
    waiter->error = vio::errc::canceled;
    display.ready(*waiter);
  }
}

template <typename T>
value_waiter_t<T> &as(waiter_t &waiter) noexcept
{
  return static_cast<value_waiter_t<T> &>(waiter);
}
} // namespace

frame_clock_t::frame_clock_t(vio::event_loop_t &loop, std::int64_t interval_ns, void (*fire)(void *), void *context)
  : _loop(loop)
  , _timer(make_timer(loop))
  , _interval(interval_ns > 0 ? interval_ns : default_frame_interval)
  , _fire(fire)
  , _context(context)
{
  vio::timer_set_keeps_loop_alive(_timer, false);
  vio::timer_on_fire(_timer, [this] { _fire(_context); });
}

void frame_clock_t::request() noexcept
{
  if (vio::timer_is_armed(_timer))
    return;
  // A frame is due one interval after the last, and at once when the last is further back than
  // that: after a pause nothing is gained by waiting, and a grid on the loop's clock, which is not
  // the display's, only added half a refresh on average to everything the user did (G96).
  const auto now = vio::loop_now(_loop).since_origin().count();
  _due = std::max(now, _due + _interval);
  (void)vio::timer_rearm(_timer, std::chrono::nanoseconds(_due - now));
}

window_impl_t::window_impl_t(display_impl_t &display) noexcept
  : display(display)
{
  ++display.windows;
  display.open_windows.push_back(this);
}

window_impl_t::~window_impl_t()
{
  close();
  std::erase(display.open_windows, this);
  --display.windows;
}

window_attachment_t::~window_attachment_t()
{
  if (window)
    window->detach(*this);
}

void file_dialog_request_t::finish(file_dialog_result_t answer) noexcept
{
  if (result)
    return;
  result = std::move(answer);
  abandon = nullptr;
  if (window)
    window->detach(*this);
  if (auto *waiter_ = std::exchange(waiter, nullptr))
    display->ready(*waiter_);
}

void file_dialog_request_t::window_closing() noexcept
{
  auto take_down = std::move(abandon);
  finish(std::unexpected(vio::errc::canceled));
  if (take_down)
    take_down();
}

void window_impl_t::attach(window_attachment_t &attachment)
{
  attachment.window = this;
  attachments.push_back(&attachment);
}

void window_impl_t::detach(window_attachment_t &attachment) noexcept
{
  attachment.window = nullptr;
  std::erase(attachments, &attachment);
}

subscription_impl_t::subscription_impl_t(window_impl_t *window, std::uint32_t mask)
  : mask(mask)
{
  if (!window || !window->open())
    return;
  this->window = window;
  window->subscriptions.push_back(this);
}

subscription_impl_t::~subscription_impl_t()
{
  if (!window)
    return;
  std::erase(window->subscriptions, this);
  end();
}

void subscription_impl_t::push(const window_event_t &event, std::size_t limit)
{
  // Only the latest pointer position, size or close request is worth anything, so one that arrives
  // straight after another of its kind replaces it rather than queueing behind it.
  const bool merges = std::holds_alternative<pointer_move_event_t>(event) || std::holds_alternative<resize_event_t>(event) || std::holds_alternative<close_request_t>(event);
  if (merges && !queue.empty() && queue.back().index() == event.index())
  {
    queue.back() = event;
    return;
  }
  if (queue.size() >= limit)
  {
    queue.pop_front();
    ++dropped;
  }
  queue.push_back(event);
}

void subscription_impl_t::end() noexcept
{
  if (!window)
    return;
  auto &display = window->display;
  window = nullptr;
  queue.clear();
  cancel_all(waiters, display);
}

void window_impl_t::close() noexcept
{
  if (!backend)
    return;
  closing = true;
  for (auto *attachment : std::exchange(attachments, {}))
  {
    attachment->window = nullptr;
    attachment->window_closing();
  }
  for (auto *subscription : std::exchange(subscriptions, {}))
    subscription->end();
  backend.reset();
  cancel_all(frame_waiters, display);
  display.forget(*this);
  visible = false;
  // A window that belonged to this one belongs to none now.
  for (auto *other : display.open_windows)
  {
    if (other->owner == this)
      other->owner = nullptr;
  }
}

void window_impl_t::on_resize(extent_t new_size, extent_t new_framebuffer, float new_scale)
{
  if (new_size == size && new_framebuffer == framebuffer && new_scale == scale)
    return;
  size = new_size;
  framebuffer = new_framebuffer;
  scale = new_scale;
  on_input(resize_event_t{size, framebuffer, scale});
  damaged = true;
  mark_dirty();
}

void window_impl_t::on_input(const window_event_t &event)
{
  if (const auto *move = std::get_if<pointer_move_event_t>(&event))
    pointer = move->position;
  else if (const auto *button = std::get_if<pointer_button_event_t>(&event))
  {
    pointer = button->position;
    if (button->button == pointer_button_t::left)
      left_held = button->pressed;
  }
  else if (const auto *focus = std::get_if<focus_event_t>(&event); focus && focus->focused)
    focus_stamp = ++display.focus_counter;
  // A drag among the program's windows has the pointer of the window it began on (G111).
  if (display.local_drag_active() && display.local_drag_input(*this, event))
    return;
  bool taken = false;
  for (auto *subscription : subscriptions)
  {
    if (!subscription->wants(event))
      continue;
    subscription->push(event, display.config.input_queue_limit);
    taken = true;
  }
  if (taken)
    mark_dirty();
  // Whoever answered this drag answers the next one afresh.
  if (const auto *drop = std::get_if<drop_event_t>(&event); drop && (drop->phase == drop_phase_t::leave || drop->phase == drop_phase_t::drop))
    drop_answer = drop_action_t::none;
}

void window_impl_t::on_close_request()
{
  on_input(close_request_t{});
}

void window_impl_t::on_damage() noexcept
{
  damaged = true;
  on_input(expose_event_t{});
  mark_dirty();
}

void window_impl_t::on_frame(std::int64_t time_ns) noexcept
{
  frame_tick = true;
  frame_time = time_ns;
  mark_dirty();
}

void window_impl_t::on_visible(bool now_visible) noexcept
{
  if (visible == now_visible)
    return;
  visible = now_visible;
  if (visible)
  {
    damaged = true;
    on_input(expose_event_t{});
  }
  mark_dirty();
}

bool window_impl_t::frame_ready_now() const noexcept
{
  return backend && visible && (damaged || frame_tick);
}

frame_t window_impl_t::take_frame() noexcept
{
  frame_t frame{size, framebuffer, scale, ++frames, frame_tick ? frame_time : now_ns(*this), damaged};
  damaged = false;
  frame_tick = false;
  backend->frame_delivered();
  return frame;
}

void window_impl_t::add_frame_waiter(value_waiter_t<frame_t> &waiter)
{
  frame_waiters.push_back(waiter);
  if (frame_ready_now())
    mark_dirty();
  else
    backend->frame_wanted();
}

void window_impl_t::mark_dirty() noexcept
{
  if (!dirty && backend)
    display.mark_dirty(*this);
}

void window_impl_t::deliver() noexcept
{
  dirty = false;
  if (!backend)
    return;
  for (auto *subscription : subscriptions)
  {
    while (!subscription->waiters.empty() && !subscription->queue.empty())
    {
      auto &waiter = as<window_event_t>(*subscription->waiters.pop_front());
      waiter.value.emplace(std::move(subscription->queue.front()));
      subscription->queue.pop_front();
      display.ready(waiter);
    }
  }
  if (!frame_waiters.empty() && frame_ready_now())
  {
    const auto frame = take_frame();
    while (auto *raw = frame_waiters.pop_front())
    {
      auto &waiter = as<frame_t>(*raw);
      waiter.value = frame;
      display.ready(waiter);
    }
  }
}

display_impl_t::display_impl_t(vio::event_loop_t &loop, const display_config_t &config)
  : loop(&loop)
  , config(config)
  , _dispatch_hook(loop, [this] { backend->dispatch(); })
  , _pump_hook(loop, [this] { pump(); })
  , _finish(loop, [this] { finish(); })
{
}

display_impl_t::~display_impl_t() = default;

int display_impl_t::start(backend_factory_t factory)
{
  auto made = factory(*this);
  if (!made)
    return made.error();
  backend = std::move(*made);
  _dispatch_hook.start();
  _pump_hook.start();
  _started = true;
  return 0;
}

void display_impl_t::release() noexcept
{
  if (windows > 0)
  {
    std::fprintf(stderr, "vui: a display was released while %zu window(s) were open; close them first\n", windows);
    std::abort();
  }
  if (!_started)
  {
    delete this;
    return;
  }
  _dispatch_hook.stop();
  _pump_hook.stop();
  _finish.schedule();
}

void display_impl_t::finish()
{
  cancel_all(_clipboard_waiters[0], *this);
  cancel_all(_clipboard_waiters[1], *this);
  while (auto *waiter = _ready.pop_front())
    waiter->handle.resume();
  backend->close();
  loop->run_in_loop([this] { delete this; });
}

void display_impl_t::mark_dirty(window_impl_t &window)
{
  window.dirty = true;
  _dirty.push_back(&window);
}

void display_impl_t::forget(window_impl_t &window) noexcept
{
  window.dirty = false;
  std::erase(_dirty, &window);
  if (!_local_drag)
    return;
  // A window of a local drag closed under it. Without the window the pointer is held on there is
  // nobody to tell how it ended, so it just ends.
  if (_local_drag->carry == &window)
    _local_drag->carry = nullptr;
  if (_local_drag->over == &window)
    _local_drag->over = nullptr;
  if (_local_drag->source == &window)
  {
    auto *over = _local_drag->over;
    const auto data = _local_drag->data;
    _local_drag.reset();
    if (over)
      over->on_input(drop_event_t{drop_phase_t::leave, {}, modifier_t::none, drop_action_t::move, data});
  }
}

// ---- a drag among the program's own windows (G111)

bool display_impl_t::start_local_drag(window_impl_t &source, std::shared_ptr<const drag_data_t> data, window_impl_t *carry, point_t grab)
{
  // The drag is the pointer's for as long as the left button is down on `source`, which is what
  // keeps its moves and the release coming wherever the pointer goes.
  if (_local_drag || !source.open() || !source.left_held)
    return false;
  _local_drag = local_drag_state_t{&source, carry && backend->carries_window() ? carry : nullptr, grab, std::move(data)};
  // Where the pointer is now: the carried window is under it from the start, and what it is over
  // hears of the drag before the pointer next moves.
  local_drag_moved(source.pointer, modifier_t::none);
  return true;
}

// The pointer on the screen. The backend's word where it has one; otherwise from the window the
// pointer is held on, which is right for as long as that window is not the one being carried.
point_t display_impl_t::local_drag_pointer(point_t in_source) const
{
  if (auto at = backend->pointer_position())
    return *at;
  // A window system that places no windows (a browser's one canvas) has them all at the origin.
  const auto origin = _local_drag->source->backend->content_position().value_or(point_t{});
  return {origin.x + in_source.x, origin.y + in_source.y};
}

// The window the drag is over: the topmost of the program's windows there, the carried one left out.
window_impl_t *display_impl_t::local_drag_target(point_t screen) const
{
  if (auto known = backend->window_at(screen, _local_drag->carry))
    return *known;
  // By what the windows say of themselves. A window is above the one it belongs to; between two
  // that are neither's, the one that had the focus last is taken to be on top.
  const auto depth = [](const window_impl_t *window)
  {
    int n = 0;
    for (auto *owner = window->owner; owner && n < 16; owner = owner->owner)
      ++n;
    return n;
  };
  window_impl_t *best = nullptr;
  for (auto *window : open_windows)
  {
    if (window == _local_drag->carry || !window->open() || !window->visible)
      continue;
    const auto origin = window->backend->content_position().value_or(point_t{});
    const double x = screen.x - origin.x;
    const double y = screen.y - origin.y;
    if (x < 0 || y < 0 || x >= window->size.width || y >= window->size.height)
      continue;
    if (!best || depth(window) > depth(best) || (depth(window) == depth(best) && window->focus_stamp > best->focus_stamp))
      best = window;
  }
  return best;
}

void display_impl_t::local_drag_moved(point_t in_source, modifier_t modifiers)
{
  auto &drag = *_local_drag;
  drag.modifiers = modifiers;
  const auto screen = local_drag_pointer(in_source);
  if (drag.carry && drag.carry->open())
    (void)drag.carry->backend->move_content_to({screen.x - drag.grab.x, screen.y - drag.grab.y});
  auto *target = local_drag_target(screen);
  const bool entered = target != drag.over;
  if (entered)
  {
    if (auto *left = std::exchange(drag.over, target))
      left->on_input(drop_event_t{drop_phase_t::leave, {}, modifiers, drop_action_t::move, drag.data});
  }
  if (!target)
    return;
  const auto origin = target->backend->content_position().value_or(point_t{});
  target->on_input(drop_event_t{entered ? drop_phase_t::enter : drop_phase_t::over, {screen.x - origin.x, screen.y - origin.y}, modifiers, drop_action_t::move, drag.data});
}

// The button was let go, or Escape pressed. The answer is the one given to the last move, as with
// every other drag (G95): what the pointer was over had its say before the button came up.
void display_impl_t::local_drag_ended(bool dropped)
{
  const auto screen = local_drag_pointer(_local_drag->source->pointer);
  auto drag = std::move(*_local_drag);
  _local_drag.reset();
  drop_action_t action = drop_action_t::none;
  if (drag.over && drag.over->open())
  {
    if (dropped)
      action = drag.over->drop_answer & drop_action_t::move;
    const auto origin = drag.over->backend->content_position().value_or(point_t{});
    const point_t at{screen.x - origin.x, screen.y - origin.y};
    drag.over->on_input(drop_event_t{action != drop_action_t::none ? drop_phase_t::drop : drop_phase_t::leave, at, drag.modifiers, drop_action_t::move, drag.data, action});
  }
  if (drag.source->open())
    drag.source->on_input(drag_end_event_t{action});
}

bool display_impl_t::local_drag_input(window_impl_t &window, const window_event_t &event)
{
  if (const auto *key = std::get_if<key_event_t>(&event); key && key->key == key_t::escape)
  {
    // Escape ends it, whichever window has the keyboard, and its press is nothing else's. The
    // release that follows finds no drag and reaches the window, a release with no press.
    if (key->pressed)
      local_drag_ended(false);
    return true;
  }
  // A left press while the drag is on means its release never came (the pointer was taken from
  // the window it was held on): the drag is over, and the press is what it would have been.
  if (const auto *button = std::get_if<pointer_button_event_t>(&event); button && button->button == pointer_button_t::left && button->pressed)
  {
    local_drag_ended(false);
    return false;
  }
  if (&window != _local_drag->source)
    return false;
  if (const auto *move = std::get_if<pointer_move_event_t>(&event))
  {
    local_drag_moved(move->position, move->modifiers);
    return true;
  }
  if (const auto *button = std::get_if<pointer_button_event_t>(&event); button && button->button == pointer_button_t::left && !button->pressed)
  {
    _local_drag->modifiers = button->modifiers;
    // The end of the drag first, then the release it came with, as a drag the window system
    // carried reports them.
    local_drag_ended(true);
    return false;
  }
  return false;
}

void display_impl_t::add_clipboard_waiter(value_waiter_t<std::string> &waiter, selection_t which)
{
  const auto i = std::size_t(which);
  if (which == selection_t::primary && !backend->has_primary_selection())
  {
    // Windows and macOS have no primary selection: the answer is known at once.
    waiter.error = vio::errc::not_supported;
    ready(waiter);
    return;
  }
  _clipboard_waiters[i].push_back(waiter);
  if (_clipboard_requested[i])
    return;
  _clipboard_requested[i] = true;
  if (which == selection_t::primary)
    backend->request_primary_text();
  else
    backend->request_clipboard_text();
}

void display_impl_t::clipboard_arrived(std::expected<std::string, int> text, selection_t which) noexcept
{
  const auto i = std::size_t(which);
  _clipboard_requested[i] = false;
  while (auto *raw = _clipboard_waiters[i].pop_front())
  {
    auto &waiter = as<std::string>(*raw);
    if (text)
      waiter.value = *text;
    else
      waiter.error = text.error();
    ready(waiter);
  }
}

void display_impl_t::pump()
{
  for (;;)
  {
    auto dirty = std::exchange(_dirty, {});
    for (auto *window : dirty)
    {
      if (window->dirty)
        window->deliver();
    }
    if (!_ready.empty())
    {
      while (auto *waiter = _ready.pop_front())
        waiter->handle.resume();
      continue;
    }
    backend->flush();
    if (!backend->dispatch_queued())
      break;
  }
}
} // namespace detail

namespace internal
{
using namespace detail;

namespace
{
class null_window_t final : public window_backend_t
{
public:
  null_window_t(window_impl_t &window, const window_config_t &config)
    : _window(window)
    , _clock(*window.display.loop, window.display.config.frame_interval_ns, &null_window_t::tick, this)
    , _title(config.title)
  {
  }

  void start(const window_config_t &config)
  {
    _window.on_resize(config.size, config.size, 1.0f);
    _window.on_visible(config.visible);
  }

  void set_title(std::string_view title) override
  {
    _title = title;
  }
  int set_size(extent_t size) override
  {
    _window.on_resize(size, size, 1.0f);
    return 0;
  }
  int set_position(point_t position) override
  {
    _position = position;
    return 0;
  }
  [[nodiscard]] std::expected<point_t, int> position() const override
  {
    return _position;
  }
  void set_size_limits(extent_t, extent_t) override
  {
  }
  void set_visible(bool visible) override
  {
    _window.on_visible(visible);
  }
  void set_fullscreen(bool) override
  {
  }
  void minimize() override
  {
    _window.on_visible(false);
  }
  void maximize() override
  {
  }
  void restore() override
  {
    _window.on_visible(true);
  }
  void focus() override
  {
  }
  void set_cursor(cursor_t) override
  {
  }
  void frame_wanted() override
  {
    _clock.request();
  }
  [[nodiscard]] native_window_t native() const override
  {
    return {};
  }

private:
  static void tick(void *context)
  {
    auto *self = static_cast<null_window_t *>(context);
    self->_window.on_frame(now_ns(self->_window));
  }

  window_impl_t &_window;
  frame_clock_t _clock;
  std::string _title;
  point_t _position;
};

class null_display_t final : public display_backend_t
{
public:
  explicit null_display_t(display_impl_t &display)
    : _display(display)
  {
  }

  [[nodiscard]] const char *name() const noexcept override
  {
    return "null";
  }
  [[nodiscard]] platform_t platform() const noexcept override
  {
    return platform_t::x11;
  }
  std::expected<std::unique_ptr<window_backend_t>, int> create_window(window_impl_t &window, const window_config_t &config) override
  {
    auto made = std::make_unique<null_window_t>(window, config);
    made->start(config);
    return made;
  }
  void dispatch() override
  {
  }
  void set_clipboard_text(std::string text) override
  {
    _clipboard = std::move(text);
  }
  void request_clipboard_text() override
  {
    _display.clipboard_arrived(_clipboard);
  }
  // The null backend keeps a primary selection, as X11 and Wayland have, so the plumbing is tested
  // everywhere.
  [[nodiscard]] bool has_primary_selection() const noexcept override
  {
    return true;
  }
  void set_primary_text(std::string text) override
  {
    _primary = std::move(text);
  }
  void request_primary_text() override
  {
    _display.clipboard_arrived(_primary, selection_t::primary);
  }
  [[nodiscard]] void *native_display() const noexcept override
  {
    return nullptr;
  }
private:
  display_impl_t &_display;
  std::string _clipboard;
  std::string _primary;
};
} // namespace

std::expected<std::unique_ptr<display_backend_t>, int> make_null_backend(display_impl_t &display)
{
  return std::make_unique<null_display_t>(display);
}

namespace
{
backend_factory_t choose_backend(std::string_view name, int &error)
{
  if (name.empty())
  {
    const char *forced = std::getenv("VUI_BACKEND");
    name = forced ? forced : "";
  }
  if (name == "null")
    return &make_null_backend;
#if defined(VUI_HAVE_WAYLAND)
  if (name == "wayland")
    return &make_wayland_backend;
#endif
#if defined(VUI_HAVE_X11)
  if (name == "x11")
    return &make_x11_backend;
#endif
  if (!name.empty())
  {
    error = vio::errc::not_supported;
    return nullptr;
  }
#if defined(_WIN32)
  return &make_win32_backend;
#elif defined(__EMSCRIPTEN__)
  return &make_web_backend;
#elif defined(__APPLE__)
  return &make_cocoa_backend;
#else
#if defined(VUI_HAVE_WAYLAND)
  if (const char *wayland = std::getenv("WAYLAND_DISPLAY"); wayland && *wayland)
    return &make_wayland_backend;
#endif
#if defined(VUI_HAVE_X11)
  return &make_x11_backend;
#else
  error = vio::errc::not_supported;
  return nullptr;
#endif
#endif
}
} // namespace
} // namespace internal

std::expected<display_t, vio::error_t> display_t::open(vio::event_loop_t &loop, const display_config_t &config)
{
  int error = 0;
  auto factory = internal::choose_backend(config.backend, error);
  if (!factory)
    return std::unexpected(vio::make_error(error));
  display_t display;
  display._impl.reset(new detail::display_impl_t(loop, config));
  if (int result = display._impl->start(factory); result < 0)
  {
#if defined(VUI_HAVE_WAYLAND) && defined(VUI_HAVE_X11)
    if (factory == &internal::make_wayland_backend && config.backend.empty() && !std::getenv("VUI_BACKEND"))
    {
      display._impl.reset(new detail::display_impl_t(loop, config));
      if (display._impl->start(&internal::make_x11_backend) == 0)
        return display;
    }
#endif
    return std::unexpected(vio::make_error(result));
  }
  return display;
}

std::expected<window_t, vio::error_t> window_t::create(display_t &display, const window_config_t &config)
{
  if (!display)
    return std::unexpected(vio::make_error(vio::errc::invalid_argument));
  return create(*display.impl(), config);
}

std::expected<window_t, vio::error_t> window_t::create(detail::display_impl_t &display, const window_config_t &config)
{
  window_t window;
  window._impl = std::make_unique<detail::window_impl_t>(display);
  if (config.owner && *config.owner)
    window._impl->owner = config.owner->impl();
  auto backend = display.backend->create_window(*window._impl, config);
  if (!backend)
    return std::unexpected(vio::make_error(backend.error()));
  window._impl->backend = std::move(*backend);
  return window;
}

void window_t::set_title(std::string_view title)
{
  if (*this)
    _impl->backend->set_title(title);
}

std::expected<void, vio::error_t> window_t::set_size(extent_t size)
{
  if (!*this)
    return std::unexpected(vio::make_error(vio::errc::canceled));
  if (size.width <= 0 || size.height <= 0)
    return std::unexpected(vio::make_error(vio::errc::invalid_argument));
  if (int result = _impl->backend->set_size(size); result < 0)
    return std::unexpected(vio::make_error(result));
  return {};
}

std::expected<void, vio::error_t> window_t::set_position(point_t position)
{
  if (!*this)
    return std::unexpected(vio::make_error(vio::errc::canceled));
  if (int result = _impl->backend->set_position(position); result < 0)
    return std::unexpected(vio::make_error(result));
  return {};
}

std::expected<point_t, vio::error_t> window_t::position() const
{
  if (!*this)
    return std::unexpected(vio::make_error(vio::errc::canceled));
  auto position = _impl->backend->position();
  if (!position)
    return std::unexpected(vio::make_error(position.error()));
  return *position;
}

void window_t::set_size_limits(extent_t min_size, extent_t max_size)
{
  if (*this)
    _impl->backend->set_size_limits(min_size, max_size);
}

void window_t::show()
{
  if (*this)
    _impl->backend->set_visible(true);
}

void window_t::hide()
{
  if (*this)
    _impl->backend->set_visible(false);
}

void window_t::set_fullscreen(bool fullscreen)
{
  if (*this)
    _impl->backend->set_fullscreen(fullscreen);
}

void window_t::minimize()
{
  if (*this)
    _impl->backend->minimize();
}

void window_t::maximize()
{
  if (*this)
    _impl->backend->maximize();
}

void window_t::restore()
{
  if (*this)
    _impl->backend->restore();
}

void window_t::focus()
{
  if (*this)
    _impl->backend->focus();
}

void window_t::set_cursor(cursor_t cursor)
{
  if (!*this)
    return;
  _impl->cursor = cursor;
  _impl->backend->set_cursor(cursor);
}

cursor_t window_t::cursor() const noexcept
{
  return *this ? _impl->cursor : cursor_t::arrow;
}

bool window_t::start_drag(drag_data_t data, drop_action_t allowed)
{
  if (!*this || (data.paths.empty() && data.text.empty() && !data.object.has_value() && data.formats.empty()))
    return false;
  return _impl->backend->start_drag(std::move(data), allowed);
}

bool window_t::start_local_drag(drag_data_t data, const local_drag_t &options)
{
  if (!*this)
    return false;
  auto shared = std::make_shared<const drag_data_t>(std::move(data));
  auto *carry = options.carry && *options.carry ? options.carry->impl() : nullptr;
  if (auto done = _impl->backend->start_local_drag(shared, carry, options.grab))
    return *done;
  return _impl->display.start_local_drag(*_impl, std::move(shared), carry, options.grab);
}

void window_t::drop_formats(std::vector<std::string> names)
{
  if (!*this || _impl->drop_formats == names)
    return;
  _impl->drop_formats = std::move(names);
  _impl->backend->drop_formats_changed();
}

void window_t::accept_drop(drop_action_t action) noexcept
{
  if (!*this || _impl->drop_answer == action)
    return;
  _impl->drop_answer = action;
  _impl->backend->drop_answer_changed();
}

void window_t::set_opacity(float opacity)
{
  if (!*this)
    return;
  // NaN counts as opaque.
  opacity = !(opacity <= 1.0f) ? 1.0f : opacity < 0.0f ? 0.0f : opacity;
  if (_impl->opacity == opacity)
    return;
  _impl->opacity = opacity;
  _impl->backend->set_opacity(opacity);
}

void window_t::request_frame()
{
  if (*this)
    _impl->on_damage();
}

void window_t::drop_frame()
{
  if (*this)
    _impl->backend->frame_dropped();
}
} // namespace vui
