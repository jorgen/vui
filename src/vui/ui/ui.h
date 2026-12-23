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

// A declarative toolkit on the window layer. A component is one struct: its state, a const view()
// that describes it as a tree of struct literals, and optionally a behave(scope_t &) coroutine that
// reacts to events for as long as the component is mounted. PLAN.md, "UI toolkit", is the
// design; this header is phase 6 of it.

#include <algorithm>
#include <cassert>
#include <concepts>
#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <vio/cancellation.h>
#include <vio/operation/sleep.h>
#include <vio/task.h>

#include "vui/vui.h"

namespace vui
{
// vui/context.h. Only run_config_t::gl_context names it here.
class gl_context_t;

class scope_t;
class input_source_t;
class behaviour_t;

// What runs a window's components, a mounted component's place in it, and a loaded font: defined
// in the library's sources. This header only points at them.
namespace internal
{
class runtime_t;
struct slot_t;
struct font_data_t;
} // namespace internal

struct color_t
{
  float r = 0;
  float g = 0;
  float b = 0;
  float a = 1;
  friend bool operator==(const color_t &, const color_t &) = default;
};

struct rect_t
{
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  friend bool operator==(const rect_t &, const rect_t &) = default;

  [[nodiscard]] bool contains(point_t p) const noexcept
  {
    return p.x >= x && p.y >= y && p.x < x + width && p.y < y + height;
  }
};

// A point in logical units, for geometry a node carries: a polyline's points.
struct vec2_t
{
  float x = 0;
  float y = 0;
  friend bool operator==(const vec2_t &, const vec2_t &) = default;
};

// Space inside a container's edge, in logical units. `.padding = 8` is all four sides, `{12, 6}`
// horizontal then vertical, `{l, t, r, b}` each.
struct edges_t
{
  int left = 0;
  int top = 0;
  int right = 0;
  int bottom = 0;

  constexpr edges_t() = default;
  constexpr edges_t(int all) noexcept // NOLINT(google-explicit-constructor)
    : left(all)
    , top(all)
    , right(all)
    , bottom(all)
  {
  }
  constexpr edges_t(int horizontal, int vertical) noexcept
    : left(horizontal)
    , top(vertical)
    , right(horizontal)
    , bottom(vertical)
  {
  }
  constexpr edges_t(int left_, int top_, int right_, int bottom_) noexcept
    : left(left_)
    , top(top_)
    , right(right_)
    , bottom(bottom_)
  {
  }
  friend bool operator==(const edges_t &, const edges_t &) = default;
};

// Where a child sits across the space it was given. `baseline` lines up the first baseline of each
// child of a row -- text's, or the first text inside a container -- and a child with none sits on
// it by its bottom edge. Anywhere else baseline means start. `stretch` gives each child the whole
// breadth: a box grows to it, a row or column lays its own children out in it.
enum class align_t : std::uint8_t
{
  start,
  center,
  end,
  baseline,
  stretch,
};

// ---------------------------------------------------------------------------------------------
// Event sources

// A left button pressed and released on the same box. `source` is the input source it was pressed
// on, so one subscription over several sources can tell them apart: `press->source == &inc`. A
// press goes to the topmost input source under the pointer that takes it -- one that is focusable,
// or that something subscribes to presses or drags on -- so an input source that only tracks the
// pointer does not stop a press reaching the one under it (G52).
struct press_event_t
{
  const input_source_t *source = nullptr;
  point_t position;
};

// The left button on an input source, for what a press is too coarse for: placing a caret,
// selecting by dragging. `begin` when it goes down on the input source, `move` for every pointer
// move while it stays down, wherever the pointer is, and `end` when it is released. `clicks` counts
// quick presses in the same place: 2 on a double click, 3 on a triple. Positions are window layout
// units; subtract `source->bounds()` for the box's own.
enum class drag_phase_t : std::uint8_t
{
  begin,
  move,
  end,
};

struct drag_event_t
{
  const input_source_t *source = nullptr;
  drag_phase_t phase = drag_phase_t::begin;
  point_t position;
  modifier_t modifiers = modifier_t::none;
  int clicks = 1;
  // On the `end` of a press that vui::start_drag turned into a drag and drop: what the target did
  // with it, one action, `none` when nothing took it. A `move` of files the target has done; a
  // `move` of text is the source's to finish by deleting what it dragged (G91).
  drop_action_t dropped = drop_action_t::none;
};

// The right button pressed on an input source: where a context menu opens (G53). It goes to the
// topmost input source under the pointer that something subscribes to context events on, so a row
// inside a list can have a menu of its own and the list one for the rest. The position is in window
// layout units.
struct context_event_t
{
  const input_source_t *source = nullptr;
  point_t position;
  modifier_t modifiers = modifier_t::none;
};

// Where the pointer is over an input source, sent on every move while it hovers there and once with
// `inside` false when it leaves (G51): a row under the pointer, a value under a chart's crosshair.
// Only what subscribes pays for it; nothing is rebuilt for a move otherwise.
struct hover_event_t
{
  const input_source_t *source = nullptr;
  point_t position;
  bool inside = true;
};

// The box that shows an input source is somewhere else, or another size, than a frame ago, or the
// window's scale changed and with it the box's size in pixels (G107). Sent after the layout that
// placed it, with what bounds() and laid_out() give from then on. A view that has asked for its
// box is rebuilt for a change of it without this (G113); this is for a behaviour that makes
// something to fit the box, such as a texture drawn at the size it is shown: `laid_out`, the whole
// box, times scope_t::scale(). Only what subscribes pays for it, and it hears of changes from then
// on, not of where the box is.
struct bounds_event_t
{
  const input_source_t *source = nullptr;
  rect_t bounds;
  rect_t laid_out;
};

// What a text input reads: keys and typed text in one queue, in the order they came. A key and the
// text it typed are separate events, and vui::merge over a key subscription and a text one takes
// turns between them rather than keeping that order, so a text input subscribes to this (G50).
struct typing_event_t
{
  std::variant<key_event_t, text_event_t> input;
};

// The wheel, in lines: positive `dy` is away from the user, which brings what is above into view.
// It goes to the topmost input source under the pointer that something subscribes to wheel events
// on, so a scrolling area inside another takes the wheel first.
struct wheel_event_t
{
  const input_source_t *source = nullptr;
  double dx = 0;
  double dy = 0;
  point_t position;
  modifier_t modifiers = modifier_t::none;
};

// The mouse's back or forward button (G60), pressed over an input source. Like the wheel it goes to
// the topmost input source under the pointer that something subscribes to these on, so a view that
// pages can take it before the window around it does.
struct navigate_event_t
{
  const input_source_t *source = nullptr;
  bool forward = false;
  point_t position;
  modifier_t modifiers = modifier_t::none;
};

// Every mouse button on an input source, raw (G78): what a terminal reports to the program in it. A
// press of any button goes to the topmost input source under the pointer that something subscribes
// to mouse events on, and that input source then has the pointer: the button's release goes to it
// wherever the pointer is, and so does every move while a button it took is down. With no button
// down, a move goes to the subscriber under the pointer. `held` is the buttons down after the
// event, a bit per pointer_button_t (`1 << int(pointer_button_t::middle)`); on a move `button` is
// the first of them, or `other` when none is. This comes besides what the buttons do otherwise -- a
// left press still presses, drags and focuses, a right press still opens a context menu -- so an
// input source takes what it wants. Positions are window layout units.
enum class mouse_phase_t : std::uint8_t
{
  press,
  release,
  move,
};

struct mouse_event_t
{
  const input_source_t *source = nullptr;
  mouse_phase_t phase = mouse_phase_t::press;
  pointer_button_t button = pointer_button_t::left;
  point_t position;
  modifier_t modifiers = modifier_t::none;
  std::uint8_t held = 0;
};

namespace detail
{
template <typename E>
class source_t;

// One subscriber's queue over one or more sources. It is the only place events are kept, and like a
// window subscription it sees every event that arrives after it was made.
template <typename E>
class subscription_core_t
{
public:
  subscription_core_t() = default;
  subscription_core_t(const subscription_core_t &) = delete;
  subscription_core_t &operator=(const subscription_core_t &) = delete;
  inline ~subscription_core_t();

  inline void push(const E &event, internal::runtime_t &runtime);
  inline void source_gone(source_t<E> *source) noexcept;

  std::vector<source_t<E> *> sources;
  std::deque<E> queue;
  waiter_list_t waiters;
  // A merge waiting on this queue among others (vui::merge). It is woken, at most once, by an event
  // that no direct awaiter took, and takes the event from the queue itself.
  waiter_t *watcher = nullptr;
};

template <typename E>
class source_t
{
public:
  source_t() = default;
  // A source is identity, and identity cannot be copied. Moving one is allowed only while nothing
  // subscribes to it -- a component is moved into vui::run before any behaviour has started -- and
  // the result is a fresh source.
  source_t(const source_t &) = delete;
  source_t &operator=(const source_t &) = delete;
  source_t(source_t &&other) noexcept
  {
    assert(other._subscribers.empty() && "a source cannot be moved while something subscribes to it");
    (void)other;
  }
  source_t &operator=(source_t &&other) noexcept
  {
    assert(_subscribers.empty() && other._subscribers.empty() && "a source cannot be moved while something subscribes to it");
    (void)other;
    return *this;
  }
  ~source_t()
  {
    for (auto *subscriber : _subscribers)
      subscriber->source_gone(this);
  }

  void emit(const E &event, internal::runtime_t &runtime)
  {
    for (std::size_t i = 0; i < _subscribers.size(); ++i)
      _subscribers[i]->push(event, runtime);
  }

  void add(subscription_core_t<E> *subscriber)
  {
    _subscribers.push_back(subscriber);
  }
  void remove(subscription_core_t<E> *subscriber) noexcept
  {
    std::erase(_subscribers, subscriber);
  }
  [[nodiscard]] bool subscribed() const noexcept
  {
    return !_subscribers.empty();
  }

private:
  std::vector<subscription_core_t<E> *> _subscribers;
};

// What runtime_t does for a header template. Defined in ui.cpp.
void ready(internal::runtime_t &runtime, waiter_t &waiter) noexcept;

template <typename E>
subscription_core_t<E>::~subscription_core_t()
{
  for (auto *source : sources)
    source->remove(this);
}

template <typename E>
void subscription_core_t<E>::push(const E &event, internal::runtime_t &runtime)
{
  if (auto *front = waiters.pop_front())
  {
    static_cast<value_waiter_t<E> *>(front)->value.emplace(event);
    ready(runtime, *front);
    return;
  }
  queue.push_back(event);
  // A merge watching several queues is one waiter: woken by the first, ignored by the rest until it
  // has run, when it stops watching all of them.
  if (watcher && !watcher->list)
    ready(runtime, *std::exchange(watcher, nullptr));
}

template <typename E>
void subscription_core_t<E>::source_gone(source_t<E> *source) noexcept
{
  std::erase(sources, source);
}

// The awaitable of one subscription. A parked await is woken with std::nullopt when the scope of the
// behaviour awaiting it is cancelled; cancel_wait is how the behaviour's await wrapper does that.
template <typename E>
class subscription_awaitable_t : value_waiter_t<E>
{
public:
  explicit subscription_awaitable_t(subscription_core_t<E> *core) noexcept
    : _core(core)
  {
  }
  subscription_awaitable_t(const subscription_awaitable_t &) = delete;
  subscription_awaitable_t &operator=(const subscription_awaitable_t &) = delete;
  ~subscription_awaitable_t()
  {
    if (this->list)
      this->list->remove(*this);
  }

  [[nodiscard]] bool await_ready() noexcept
  {
    if (!_core)
      return true;
    if (_core->waiters.empty() && !_core->queue.empty())
    {
      this->value.emplace(std::move(_core->queue.front()));
      _core->queue.pop_front();
      return true;
    }
    return false;
  }
  void await_suspend(std::coroutine_handle<> continuation) noexcept
  {
    this->handle = continuation;
    _core->waiters.push_back(*this);
  }
  std::optional<E> await_resume() noexcept
  {
    return std::move(this->value);
  }

  void cancel_wait(internal::runtime_t &runtime) noexcept
  {
    if (this->list != &_core->waiters)
      return;
    _core->waiters.remove(*this);
    ready(runtime, *this);
  }

private:
  subscription_core_t<E> *_core;
};
} // namespace detail

// `vui::input_source_t button{vui::focusable}`: one that takes keyboard focus.
struct focusable_t
{
};
inline constexpr focusable_t focusable{};

// `vui::input_source_t field{vui::text_input}`: a focusable one that takes typed text, to which
// Space is text rather than a press.
struct text_input_t
{
};
inline constexpr text_input_t text_input{};

// `vui::input_source_t terminal{vui::raw_input}`: a text input that keeps every key (G78). Tab and
// Shift+Tab reach it and do not move focus, so the keyboard cannot take focus away from it; only a
// press elsewhere or vui::request_focus can.
struct raw_input_t
{
};
inline constexpr raw_input_t raw_input{};

// Something that can be pressed. It is a member of a component and its identity is its address, so
// the box that shows it may be rebuilt freely. It also carries what the pointer is doing to it, for a
// view to draw.
//
// A focusable one also takes keyboard focus (G46): a press on it, or Tab and Shift+Tab through the
// focusable boxes in the order they are drawn. The focused one is sent every key, as a source of
// key_event_t -- `vui::subscribe<key_event_t>(field)` -- and Space presses it, so whatever a press
// does the keyboard does too. A text input is also sent keys and the window's typed text together,
// in order, as typing_event_t (G50); a raw input keeps Tab as well (G78).
class input_source_t : public detail::source_t<press_event_t>,
                       public detail::source_t<key_event_t>,
                       public detail::source_t<typing_event_t>,
                       public detail::source_t<drag_event_t>,
                       public detail::source_t<wheel_event_t>,
                       public detail::source_t<hover_event_t>,
                       public detail::source_t<context_event_t>,
                       public detail::source_t<navigate_event_t>,
                       public detail::source_t<drop_event_t>,
                       public detail::source_t<mouse_event_t>,
                       public detail::source_t<bounds_event_t>
{
  using presses_t = detail::source_t<press_event_t>;
  using keys_t = detail::source_t<key_event_t>;
  using texts_t = detail::source_t<typing_event_t>;
  using drags_t = detail::source_t<drag_event_t>;
  using wheels_t = detail::source_t<wheel_event_t>;
  using hovers_t = detail::source_t<hover_event_t>;
  using contexts_t = detail::source_t<context_event_t>;
  using navigates_t = detail::source_t<navigate_event_t>;
  using drops_t = detail::source_t<drop_event_t>;
  using mice_t = detail::source_t<mouse_event_t>;
  using bounds_t = detail::source_t<bounds_event_t>;

public:
  input_source_t() = default;
  explicit input_source_t(focusable_t) noexcept
    : _focusable(true)
  {
  }
  explicit input_source_t(text_input_t) noexcept
    : _focusable(true)
    , _text_input(true)
  {
  }
  explicit input_source_t(raw_input_t) noexcept
    : _focusable(true)
    , _text_input(true)
    , _raw_input(true)
  {
  }
  input_source_t(input_source_t &&other) noexcept
    : presses_t(std::move(other))
    , keys_t(std::move(other))
    , texts_t(std::move(other))
    , drags_t(std::move(other))
    , wheels_t(std::move(other))
    , hovers_t(std::move(other))
    , contexts_t(std::move(other))
    , navigates_t(std::move(other))
    , drops_t(std::move(other))
    , mice_t(std::move(other))
    , bounds_t(std::move(other))
    , _focusable(other._focusable)
    , _text_input(other._text_input)
    , _raw_input(other._raw_input)
  {
  }
  input_source_t &operator=(input_source_t &&other) noexcept
  {
    presses_t::operator=(std::move(other));
    keys_t::operator=(std::move(other));
    texts_t::operator=(std::move(other));
    drags_t::operator=(std::move(other));
    wheels_t::operator=(std::move(other));
    hovers_t::operator=(std::move(other));
    contexts_t::operator=(std::move(other));
    navigates_t::operator=(std::move(other));
    drops_t::operator=(std::move(other));
    mice_t::operator=(std::move(other));
    bounds_t::operator=(std::move(other));
    _focusable = other._focusable;
    _text_input = other._text_input;
    _raw_input = other._raw_input;
    return *this;
  }
  // The formats it names are its own, which a move leaves where they are, and it is counted for
  // as long as it names some (G119).
  ~input_source_t()
  {
    if (!_drop_formats.empty())
      take_formats({});
  }

  // The pointer is over it.
  [[nodiscard]] bool hovered() const noexcept
  {
    return _hovered;
  }
  // The left button went down on it and has not been released yet. Stays true while the pointer is
  // dragged off, which is what lets a press be abandoned by releasing elsewhere.
  [[nodiscard]] bool held() const noexcept
  {
    return _held;
  }
  [[nodiscard]] bool focusable() const noexcept
  {
    return _focusable;
  }
  [[nodiscard]] bool text_input() const noexcept
  {
    return _text_input;
  }
  // It keeps Tab and Shift+Tab (G78).
  [[nodiscard]] bool raw_input() const noexcept
  {
    return _raw_input;
  }
  // It has keyboard focus.
  [[nodiscard]] bool focused() const noexcept
  {
    return _focused;
  }
  // It has focus and the keyboard has been used since it got it: when to draw a focus ring. A
  // button clicked with the mouse is focused but shows no ring until a key is pressed.
  [[nodiscard]] bool focus_visible() const noexcept
  {
    return _focus_visible;
  }
  // Where the box showing it was in the last frame, in window layout units and cut to whatever
  // clips it (G50); empty until it has been drawn. A change rebuilds the component that shows it,
  // so a view can fit what it shows to its own box, a frame later -- from the first time anything
  // asks, here or of laid_out(): a box nobody has asked about moves without its view running
  // again (G113).
  [[nodiscard]] rect_t bounds() const noexcept
  {
    _bounds_read = true;
    return _bounds;
  }
  // The same box where layout put it, whole, before any clip cut it (G64): how tall a list is that
  // scrolls inside a smaller box. Its offset follows the scroll; its size is the content's.
  [[nodiscard]] rect_t laid_out() const noexcept
  {
    _bounds_read = true;
    return _laid_out;
  }
  // The answer to a drag over it (G70): what a drop would do, `none` to refuse. Set from a
  // behaviour on drop_event_t `enter` or `over`; the window system is told it with the next event,
  // so it can change with the modifiers or with where over the input source the pointer is.
  void accept_drop(drop_action_t action) noexcept
  {
    _drop_answer = action;
  }
  [[nodiscard]] drop_action_t drop_answer() const noexcept
  {
    return _drop_answer;
  }
  // The names of the formats (drag_format_t) this view takes from a drag another program brings
  // (G102). The window reads, of what such a drag offers, the formats named by the views that are
  // shown and listen for drops, so each view finds its own in drop_event_t::data and answers by
  // them. Said once, where the behaviour starts. A drag of this program's own needs no naming.
  // While any input source names some, shown or not, every frame lists every box to find them
  // (G119): no names takes them back.
  void take_formats(std::vector<std::string> names);

private:
  friend class internal::runtime_t;
  bool _focusable = false;
  bool _text_input = false;
  bool _raw_input = false;
  bool _hovered = false;
  bool _held = false;
  bool _focused = false;
  bool _focus_visible = false;
  drop_action_t _drop_answer = drop_action_t::none;
  std::vector<std::string> _drop_formats;
  rect_t _bounds;
  rect_t _laid_out;
  // Something has asked for either: only then is a change worth running the view again (G113).
  mutable bool _bounds_read = false;
  std::uint64_t _bounds_frame = 0;
  // The component and view whose box last showed it, and that component's count of how many
  // times its boxes had been placed by then (G117): how the runtime finds the box again, and
  // knows whether it is still shown, without going through every box there is.
  void *_lister = nullptr;
  void *_lister_view = nullptr;
  std::uint64_t _listing = 0;
};

// `while (auto event = co_await presses)` -- yields std::nullopt once the awaiting behaviour's scope
// is cancelled. One coroutine at a time should await a given subscription.
template <typename E>
class subscription_t
{
public:
  subscription_t() = default;
  explicit subscription_t(std::unique_ptr<detail::subscription_core_t<E>> core) noexcept
    : _core(std::move(core))
  {
  }
  subscription_t(subscription_t &&) noexcept = default;
  subscription_t &operator=(subscription_t &&) noexcept = default;

  [[nodiscard]] detail::subscription_awaitable_t<E> operator co_await() noexcept
  {
    return detail::subscription_awaitable_t<E>(_core.get());
  }

  [[nodiscard]] detail::subscription_core_t<E> *core() const noexcept
  {
    return _core.get();
  }

private:
  std::unique_ptr<detail::subscription_core_t<E>> _core;
};

template <typename E, typename... Sources>
  requires(sizeof...(Sources) > 0 && (std::derived_from<Sources, detail::source_t<E>> && ...))
[[nodiscard]] subscription_t<E> subscribe(Sources &...sources)
{
  auto core = std::make_unique<detail::subscription_core_t<E>>();
  (
    [&](detail::source_t<E> &source)
    {
      source.add(core.get());
      core->sources.push_back(&source);
    }(sources),
    ...);
  return subscription_t<E>(std::move(core));
}

// Over a container of sources: the rows of a menu, a deque of input sources.
template <typename E, typename Range>
  requires requires(Range &range) {
    { *std::begin(range) } -> std::convertible_to<detail::source_t<E> &>;
  }
[[nodiscard]] subscription_t<E> subscribe(Range &sources)
{
  auto core = std::make_unique<detail::subscription_core_t<E>>();
  for (auto &source : sources)
  {
    detail::source_t<E> &as_source = source;
    as_source.add(core.get());
    core->sources.push_back(&as_source);
  }
  return subscription_t<E>(std::move(core));
}

// A component's own events, for data flowing up: a member the parent subscribes to,
// `vui::subscribe<toggle_event_t>(remember.changed)`, and the component's behaviour emits on with
// vui::emit. Identity is its address, as for an input source.
template <typename E>
using event_source_t = detail::source_t<E>;

// ---------------------------------------------------------------------------------------------
// Nodes

// What a box reports to. Constructible from an input source, so a literal reads `.events = inc`.
struct event_ref_t
{
  const input_source_t *source = nullptr;

  event_ref_t() = default;
  event_ref_t(const input_source_t &input) noexcept // NOLINT(google-explicit-constructor)
    : source(&input)
  {
  }
};

struct node_t;

// A soft shadow under a box: the box's shape, moved by the offset and blurred. `blur` is the
// Gaussian's standard deviation in logical units; a shadow with a transparent color is not drawn.
struct shadow_t
{
  float x = 0;
  float y = 0;
  float blur = 0;
  color_t color = {0, 0, 0, 0};
};

struct box_t
{
  extent_t size;
  // Colors are sRGB, as authored; the renderer blends in linear space (G27).
  color_t color;
  float radius = 0;
  float border_width = 0;
  color_t border_color = {0, 0, 0, 0};
  shadow_t shadow;
  event_ref_t events;
  // The pointer's shape over it (G62): a resize arrow on a splitter, the text beam on a field. It
  // counts on the topmost box under the pointer that takes events, and stays while a press that
  // began on that box is held, so a drag that outruns a thin grip keeps it.
  std::optional<cursor_t> cursor;
  // A one-line handler. It runs when the box is pressed, and its component is rebuilt after it.
  // For anything that spans several events, subscribe in behave() instead.
  std::function<void()> on_press;
  // In a row or column, its share of the space left along it: what remains after every child has
  // its natural size is split between the children in proportion to `grow` (G42).
  float grow = 0;
  // Children are drawn on the box, each placed inside the padding by the two alignments; they
  // overlap, so a box holding several usually holds one row or column. With children, `size` is a
  // minimum: the box grows to fit them and its padding.
  edges_t padding;
  align_t align_x = align_t::center;
  align_t align_y = align_t::center;
  // Draw and hit-test the children only inside the box, less its border (G50): a scrolling area, a
  // field whose text is longer than it. A clipping box does not grow to fit its children along a
  // dimension its `size` or its parent gives it; along one neither gives, it still does. The cut is
  // a rectangle, so children can cover rounded corners.
  bool clip = false;
  std::vector<node_t> children;
};

// ---------------------------------------------------------------------------------------------
// Text and icons (PLAN.md, "Rendering"; G27, G39)

// The four faces of a family (G75). The values are bits: bold is 1, italic 2.
enum class font_style_t : std::uint8_t
{
  regular = 0,
  bold = 1,
  italic = 2,
  bold_italic = 3,
};

// A loaded font: a TrueType or OpenType file, or one face of a collection. Cheap to copy and safe
// to share between threads; what is not (FreeType faces, the atlas) is kept per window.
class font_t
{
public:
  font_t() = default;

  // `index` picks a face of a collection (.ttc); a plain font file has only face 0.
  static std::expected<font_t, std::string> from_file(const std::string &path, unsigned index = 0);
  static std::expected<font_t, std::string> from_memory(std::vector<std::byte> bytes, unsigned index = 0);
  // The platform's UI font, found at a known path: Segoe UI on Windows, the system font on macOS,
  // DejaVu Sans, Noto Sans or Liberation Sans on Linux. No fontconfig lookup (G40).
  static std::expected<font_t, std::string> system_default();
  // The platform's fixed-width font, found the same way: Consolas, Menlo, DejaVu Sans Mono and kin.
  static std::expected<font_t, std::string> system_monospace();

  // The vertical metrics and the advance of "0" at `size`, in logical units and unrounded. On a
  // fixed-width font the advance is every character's, which is what text_t::advance wants.
  // The decorations' places are the font's own (post and OS/2 tables), or a share of the size where
  // it has none: `underline_offset` is the middle of an underline below the baseline, and
  // `strikeout_offset` the middle of a line through the text above it (G76).
  struct metrics_t
  {
    float advance = 0;
    float ascent = 0;
    float descent = 0;
    float line_gap = 0;
    float underline_offset = 0;
    float underline_thickness = 0;
    float strikeout_offset = 0;
    float strikeout_thickness = 0;
  };
  [[nodiscard]] metrics_t metrics(float size) const;

  // One cell of a grid of this font at `size`, every measure a whole number of pixels at `scale`
  // pixels per unit and given back in units (G74): what a terminal sizes its grid by. `width` is
  // the advance rounded, `height` the ascent and descent each rounded up, as a text_t's line is,
  // and `baseline` the ascent. The decorations are tops below the cell's top, so a paint_t line
  // drawn at `y + underline` in a cell at `y` sits where the font puts it.
  struct cell_metrics_t
  {
    float width = 0;
    float height = 0;
    float baseline = 0;
    float underline = 0;
    float underline_thickness = 0;
    float strikeout = 0;
    float strikeout_thickness = 0;
  };
  [[nodiscard]] cell_metrics_t cell_metrics(float size, float scale = 1) const;

  // This font's family in `style` (G75): the face in a file beside this one -- consolab.ttf by
  // consola.ttf, DejaVuSansMono-Bold.ttf by DejaVuSansMono.ttf -- or in the same collection, as
  // Menlo.ttc holds all four; where there is none, this face emboldened, slanted or both by
  // FreeType when it is drawn. Looked for once per family and kept, so asking again is cheap. A font
  // made from memory has no folder, so every other style of it is synthetic.
  [[nodiscard]] font_t styled(font_style_t style) const;
  // The style this face draws in, and whether that is synthesized rather than the font's own.
  [[nodiscard]] font_style_t style() const noexcept;
  [[nodiscard]] bool synthetic() const noexcept;

  // Whether the font has a glyph for `codepoint`, without looking further (G77).
  [[nodiscard]] bool has_glyph(char32_t codepoint) const;

  explicit operator bool() const noexcept
  {
    return bool(_data);
  }
  [[nodiscard]] const internal::font_data_t *data() const noexcept
  {
    return _data.get();
  }
  friend bool operator==(const font_t &, const font_t &) = default;

private:
  explicit font_t(std::shared_ptr<const internal::font_data_t> data) noexcept
    : _data(std::move(data))
  {
  }
  std::shared_ptr<const internal::font_data_t> _data;
};

// One line of text, shaped as a single run: HarfBuzz picks the direction and script from the text
// itself, so a line of Arabic or Devanagari is right, but a line mixing directions is not (G40).
// `size` is the font size in logical units.
struct text_t
{
  std::string text;
  float size = 14;
  color_t color = {1, 1, 1, 1};
  // Empty: run_config_t::font, else font_t::system_default().
  font_t font;
  // Measure by the ink rather than the line: the size is the bounds of the glyphs as drawn, not the
  // font's ascent and descent, so a symbol centred on a button is centred by what is seen. A "+"
  // sits on the maths axis, well below the middle of its line, and looks low without this. The
  // baseline moves with the top.
  bool tight = false;
  // Above 0, a grid: the n-th code point starts n advances in, whatever the font says, and the text
  // is that many advances wide (G50). Ligatures are off, so column arithmetic -- a caret, a
  // selection, a slice of a long line -- is exact. Give it the font's own advance,
  // `font.metrics(size).advance`, and a fixed-width font looks as designed. A code point the font
  // has no glyph for is drawn from a fallback font in its cell (G77).
  float advance = 0;
  // Which face of the font's family: `font.styled(style)`, the font's own or synthesized (G75).
  font_style_t style = font_style_t::regular;
};

// A vector shape for an icon, in a unit square with (0, 0) at the top left. Contours close
// themselves. Filled non-zero unless `even_odd`.
class path_t
{
public:
  path_t &move_to(float x, float y);
  path_t &line_to(float x, float y);
  path_t &quad_to(float cx, float cy, float x, float y);
  path_t &cubic_to(float c1x, float c1y, float c2x, float c2y, float x, float y);
  path_t &close();

  bool even_odd = false;

  enum class tag_t : std::uint8_t
  {
    on,
    quad_control,
    cubic_control,
  };
  struct point_t
  {
    float x = 0;
    float y = 0;
    tag_t tag = tag_t::on;
  };
  [[nodiscard]] std::span<const point_t> points() const noexcept
  {
    return _points;
  }
  // The index one past each contour's last point.
  [[nodiscard]] std::span<const std::size_t> ends() const noexcept
  {
    return _ends;
  }

private:
  std::vector<point_t> _points;
  std::vector<std::size_t> _ends;
};

// A path drawn `size` logical units square, rasterized into the glyph atlas like a glyph. The
// pointer is the cache key: share one path_t between every icon showing it.
struct icon_t
{
  std::shared_ptr<const path_t> path;
  float size = 16;
  color_t color = {1, 1, 1, 1};
};

// Children side by side, left to right. `align` places each across the row's height.
struct row_t
{
  int gap = 0;
  align_t align = align_t::start;
  edges_t padding;
  // As box_t::grow, inside a row or column of its own.
  float grow = 0;
  std::vector<node_t> children;
  // The children that grow divide the whole length among them by their `grow`, each taking its
  // share whatever it holds, rather than sharing out what is left over once each has what it needs
  // (G111): two panes with a divider between them. The length is what the row is given, and with
  // nothing given what its children need together. A child that grows should clip, or what it
  // holds decides its size after all.
  bool shares = false;
};

// Children top to bottom. `align` places each across the column's width.
struct column_t
{
  int gap = 0;
  align_t align = align_t::start;
  edges_t padding;
  float grow = 0;
  std::vector<node_t> children;
  // As row_t::shares.
  bool shares = false;
};

// Children in `columns` columns of one width, filled row by row from the top left (G66). A column
// is as wide as the widest child, or as an equal share of the width the grid is given if that is
// more; a row is as tall as its tallest child. A short last row keeps the cells of the rows above
// it. `align` places each child in its cell, on both axes; stretch fills the cell.
struct grid_t
{
  int columns = 1;
  int gap_x = 0;
  int gap_y = 0;
  align_t align = align_t::start;
  edges_t padding;
  float grow = 0;
  std::vector<node_t> children;
};

// The values of a heatmap: `columns * rows` of them, row by row from the top. Shared, because a
// heatmap is uploaded into the glyph atlas once and found again by this object's address: after
// changing `values`, bump `version` so the next layout uploads them again (G44).
struct heatmap_data_t
{
  int columns = 0;
  int rows = 0;
  std::vector<float> values;
  std::uint64_t version = 0;
};

// A grid of values drawn `size` logical units large, each cell coloured through viridis from
// `low` (dark blue) to `high` (yellow): a spectrogram, an occupancy map. Cells are 256 levels
// between low and high, nearest-sampled, so a cell is a sharp rectangle at any size.
struct heatmap_t
{
  extent_t size;
  std::shared_ptr<const heatmap_data_t> data;
  float low = 0;
  float high = 1;
  float opacity = 1;
};

// The pixels of an image_t: `width * height` texels of RGBA, 8 bits each, sRGB with straight alpha,
// rows from the top. Shared, because an image is uploaded into the image atlas once and found again
// by this object's address: after changing `rgba`, bump `version` so the next layout uploads it again
// (G55).
struct image_data_t
{
  int width = 0;
  int height = 0;
  std::vector<std::uint8_t> rgba;
  std::uint64_t version = 0;
};

// Pixels drawn `size` logical units large, filtered bilinearly and blended in linear space (G55): a
// thumbnail, a preview, an avatar. `radius` rounds its corners. An image more than 4096 texels on a
// side, after the 1-texel border every image gets, is not drawn: scale it down first.
struct image_t
{
  extent_t size;
  std::shared_ptr<const image_data_t> data;
  float radius = 0;
  float opacity = 1;
};

enum class render_api_t : std::uint8_t;

// How the alpha of a program's texture is read.
enum class texture_alpha_t : std::uint8_t
{
  // Every texel is opaque, whatever its alpha holds: a video frame.
  opaque,
  // Colour already multiplied by alpha, which is what a compositor's own target usually holds.
  premultiplied,
  // Colour and alpha apart, as an image_t's are.
  straight,
};

// A texture of the program's own (G107), made on the device it lent the renderer through
// run_config_t: what a texture_t shows. `handle` is the graphics API's own object, as a pointer so
// this header needs none of their headers. Make one with d3d11_texture, metal_texture,
// vulkan_texture, d3d12_texture, gl_texture or webgpu_texture below, which read `encoded` off the
// texture's format.
struct native_texture_t
{
  // The renderer that can draw it; any other draws nothing where it is shown. automatic, which is
  // what this is until one of the functions below sets it, is no renderer.
  render_api_t api{};
  void *handle = nullptr;
  texture_alpha_t alpha = texture_alpha_t::opaque;
  // What a sample of it is. False: linear light, which an sRGB format gives, the sampler decoding
  // it, and which a float format is taken to hold. True: still sRGB-encoded, which a plain UNORM
  // format holding a picture for the screen gives, as most video targets do; the shader then
  // decodes it after filtering.
  bool encoded = false;
  // Kept for as long as a view shows the texture, and by the renderer until the frames that drew
  // it are done. The functions below put a reference to the object here where the API counts
  // them, so the program may let go of its own at any time. Vulkan and GL count none: there the
  // program destroys the view or deletes the texture itself, or sets an owner here whose end does.
  std::shared_ptr<const void> keep;

  [[nodiscard]] explicit operator bool() const noexcept
  {
    return handle != nullptr;
  }
  // The same texture read the same way; `keep` is not part of it.
  friend bool operator==(const native_texture_t &a, const native_texture_t &b) noexcept
  {
    return a.api == b.api && a.handle == b.handle && a.alpha == b.alpha && a.encoded == b.encoded;
  }
};

// An ID3D11ShaderResourceView * of a 2D texture on the device lent as run_config_t::d3d11_device,
// in a format a shader can sample. The program draws into the texture on the loop thread, or from
// another inside the device's multithread lock, as d3d11_device_t says, and leaves it bound for
// writing nowhere, as a render target or for unordered access: Direct3D would read it as empty.
// Windows only.
[[nodiscard]] native_texture_t d3d11_texture(void *shader_resource_view);
// An ID3D12Resource *, a 2D texture of one layer and one sample on the device lent as
// run_config_t::d3d12_device, in a state that includes D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
// whenever a frame is drawn: the renderer's frames go on the lent queue, so the program's own
// barriers on that queue order around them. Windows only.
[[nodiscard]] native_texture_t d3d12_texture(void *resource);
// An id<MTLTexture> on the device lent as run_config_t::metal_device, bridged to a pointer: a 2D
// texture with MTLTextureUsageShaderRead. The renderer draws on a command queue of its own, so
// what the program drew into the texture is committed before a frame is drawn. Apple only.
[[nodiscard]] native_texture_t metal_texture(void *texture);
// A VkImageView on the device lent as run_config_t::vulkan_device, and its VkFormat, which a view
// cannot be asked for. The image is in VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL whenever a frame is
// drawn, what the program drew into it was submitted to the lent queue before that, and the view
// outlives the frames that drew it (native_texture_t::keep).
[[nodiscard]] native_texture_t vulkan_texture(std::uint64_t image_view, std::uint32_t format);
// The name of a GL_TEXTURE_2D in the context lent as run_config_t::gl_context (G109), and its
// internal format (GL_RGBA8, GL_SRGB8_ALPHA8, ...), which a name does not say here. The renderer
// reads the first level through a sampler of its own, so the texture's own filters do not matter
// and it needs no mipmaps. A texture drawn into through a framebuffer object holds its bottom row
// first: show it with a `source` of negative height, {0, 1, 1, -1} for all of it. The program
// draws into it on the loop thread, with the context current, and deletes it once nothing shows it.
[[nodiscard]] native_texture_t gl_texture(std::uint32_t name, std::uint32_t internal_format);
// A WGPUTextureView on the device lent as run_config_t::webgpu_device, and its WGPUTextureFormat,
// which a view cannot be asked for: a 2D view of a texture with WGPUTextureUsage_TextureBinding, in
// a format that is sampled as float and can be filtered. What the program drew into it was submitted
// before a frame is drawn. In a browser only.
[[nodiscard]] native_texture_t webgpu_texture(void *texture_view, std::uint32_t format);

// A part of a texture in texture coordinates: 0, 0 is the corner of its first texel and 1, 1 the
// far corner of its last. A negative height shows it turned over, for a target drawn bottom up.
struct texture_region_t
{
  float x = 0;
  float y = 0;
  float width = 1;
  float height = 1;
  friend bool operator==(const texture_region_t &, const texture_region_t &) = default;
};

// A texture of the program's own drawn `size` logical units large (G107): the frame a video
// program composited, a 3D view, anything the program draws with its own GPU code on the device it
// lent. It is filtered bilinearly from its first level and blended in linear light; `radius`
// rounds its corners, and a clipping box, a scaled mount or a popup over it work as they do for
// anything else drawn. Where the renderer is not the texture's own, nothing is drawn.
//
// The texture is read when a frame is drawn, so drawing into it and then waking the component (a
// behaviour that resumes, or scope_t::invalidate) shows the new picture with the same node: a
// frame that shows a texture is drawn even when nothing else in it changed (G118). To
// draw it at the size it is shown, give its box a input_source_t: laid_out() times scope_t::scale()
// is the box's size in pixels, and bounds_event_t says when that changed.
struct texture_t
{
  extent_t size;
  native_texture_t texture;
  texture_region_t source;
  float radius = 0;
  float opacity = 1;
};

// How a decoration line is drawn (G76). A solid, dotted or dashed line is one thickness tall from
// its top; a double or curly one three.
enum class line_style_t : std::uint8_t
{
  solid,
  double_line,
  curly,
  dotted,
  dashed,
};

// What a canvas_t draws (G74): filled rectangles, glyphs found by code point, and decoration lines,
// in the order they were added, in logical units from the canvas's top left. It is the way to draw
// what has too many pieces for a node each -- a terminal's cells -- and nothing in it is laid out
// or shaped. Every rectangle's edges and every baseline land on whole pixels, from one anchor
// rounded for the whole canvas, so two rectangles that share an edge share the pixel boundary with
// no seam and no overlap, and a glyph keeps its place against the cell drawn under it. A glyph is
// the font's own glyph for its code point (cmap, no shaping), from a fallback font where the font
// has none (G77), placed at one of four subpixel positions as text is.
//
// Build one, share it as a shared_ptr<const paint_t> and keep it while it is unchanged: a canvas
// showing the same paint again reuses what it became, so a view that runs again for something else
// costs the paint nothing.
class paint_t
{
public:
  enum class op_t : std::uint8_t
  {
    rect,
    glyph,
    line,
  };
  // One thing to draw. For a glyph, (x, y) is its pen on the baseline; for a line, its top left and
  // `height` its thickness.
  struct command_t
  {
    op_t op = op_t::rect;
    line_style_t style = line_style_t::solid;
    std::uint16_t font = 0;
    char32_t codepoint = 0;
    float x = 0;
    float y = 0;
    float width = 0;
    float height = 0;
    color_t color;
  };
  struct font_ref_t
  {
    font_t font;
    float size = 0;
  };

  // A font at a size, for glyph(): its index in this paint, the same one for the same font and size.
  std::uint16_t font(const font_t &font, float size)
  {
    for (std::size_t i = 0; i < _fonts.size(); ++i)
    {
      if (_fonts[i].font == font && _fonts[i].size == size)
        return std::uint16_t(i);
    }
    _fonts.push_back({font, size});
    return std::uint16_t(_fonts.size() - 1);
  }
  // A filled rectangle, its edges rounded to whole pixels. One thinner than a pixel is a pixel.
  void rect(float x, float y, float width, float height, color_t color)
  {
    _commands.push_back({op_t::rect, line_style_t::solid, 0, 0, x, y, width, height, color});
  }
  // The glyph for `codepoint` in `font` (an index from font()), its pen at x on the baseline at y.
  void glyph(std::uint16_t font, float x, float baseline, char32_t codepoint, color_t color)
  {
    _commands.push_back({op_t::glyph, line_style_t::solid, font, codepoint, x, baseline, 0, 0, color});
  }
  // Each code point of UTF-8 `text` as a glyph, the n-th n advances from x: a line of a grid.
  void text(std::uint16_t font, float x, float baseline, std::string_view text, float advance, color_t color);
  // A decoration from x to x + width with its top at y (G76): an underline, a strikethrough, an
  // overline. Dots, dashes and waves are laid from the canvas's left edge, not from x, so a line
  // drawn a cell at a time continues across the cells unbroken.
  void line(line_style_t style, float x, float y, float width, float thickness, color_t color)
  {
    _commands.push_back({op_t::line, style, 0, 0, x, y, width, thickness, color});
  }

  void reserve(std::size_t commands)
  {
    _commands.reserve(commands);
  }
  void clear() noexcept
  {
    _commands.clear();
    _fonts.clear();
  }
  [[nodiscard]] bool empty() const noexcept
  {
    return _commands.empty();
  }
  [[nodiscard]] std::span<const command_t> commands() const noexcept
  {
    return _commands;
  }
  [[nodiscard]] std::span<const font_ref_t> fonts() const noexcept
  {
    return _fonts;
  }

private:
  std::vector<font_ref_t> _fonts;
  std::vector<command_t> _commands;
};

// A paint_t drawn where this node is placed (G74). `size` is the room it takes in layout; what the
// paint draws is not cut to it, so put it in a box_t{.clip = true} if it can spill. One canvas of
// tens of thousands of cells is fine; a component whose canvas did not change is not converted
// again, and one that keeps its paint while its view runs again for something else is not either.
struct canvas_t
{
  extent_t size;
  std::shared_ptr<const paint_t> paint;
};

// Empty space that grows: `row_t{.children = {label, vui::spacer_t{}, button}}` puts the button at
// the far end of a row that was given more room than it needs.
struct spacer_t
{
  float grow = 1;
  extent_t size;
};

// Children at an offset from where this node is placed, overlapping. The offset may be fractional:
// what is drawn moves smoothly, which is what a scrolling plot needs; hit testing rounds. Its size
// reaches from its own origin to the far edge of its farthest child.
struct at_t
{
  float x = 0;
  float y = 0;
  std::vector<node_t> children;
};

// A line through `points`, in logical units from the top left of `size`, which is the room it
// takes in layout. Joins and ends are round. Drawn on the GPU per segment (G41): a translucent line
// darkens where segments meet, so draw lines opaque.
struct polyline_t
{
  extent_t size;
  std::vector<vec2_t> points;
  // Line width in logical units; 0 draws no line.
  float width = 1.5f;
  color_t color = {1, 1, 1, 1};
  // With alpha above 0, the area between the line and the bottom of `size` is filled. Where x
  // runs backwards between two points that stretch is not filled.
  color_t fill = {0, 0, 0, 0};
  // With a diameter above 0, a round marker in `color` at every point: a scatter plot when
  // `width` is 0.
  float marker = 0;
};

// How a panel's tab is drawn, and the strip the tab stands in, which is the title bar of what is
// docked (G111). A colour with no alpha, and a size of 0, is the theme's. One style given to every
// panel is a look for all of them; a strip several panels share is drawn as the one it shows asks.
struct dock_style_t
{
  // The strip behind the tabs.
  color_t strip{0, 0, 0, 0};
  // A tab: of the panel that is shown, under the pointer, while it is dragged, and any other,
  // which the theme leaves without a fill.
  color_t tab_shown{0, 0, 0, 0};
  color_t tab_hovered{0, 0, 0, 0};
  color_t tab_dragged{0, 0, 0, 0};
  color_t tab{0, 0, 0, 0};
  // The title: on the tab of the panel that is shown, and on the others.
  color_t text_shown{0, 0, 0, 0};
  color_t text{0, 0, 0, 0};
  float text_size = 0;
  // Empty for the window's font; and which face of its family.
  font_t font;
  font_style_t font_style = font_style_t::regular;
  // The room around the title, and how round the tab's corners are.
  edges_t padding{10, 5, 10, 5};
  float radius = 0;
  // A line along the bottom of the tab of the panel that is shown, this thick; 0 for none. Every
  // tab is that much taller, so that they stay in line.
  color_t line{0, 0, 0, 0};
  int line_width = 0;
  friend bool operator==(const dock_style_t &, const dock_style_t &) = default;
};

// What makes a mounted child a panel the user can take out of its window (G111): mount_t::dockable.
struct dock_t
{
  // On the panel's tab, and the title of the window it floats in.
  std::string title;
  // `vui::mount(log).dockable({.title = "Log", .style = {.tab_shown = blue, .line_width = 2}})`
  dock_style_t style;
  // Not a panel but somewhere to dock them (mount_t::dock_space): the child stays where it is
  // mounted, with no tab, and gives the panels dropped on its sides room beside it.
  bool space = false;
  friend bool operator==(const dock_t &, const dock_t &) = default;
};

// A child component in its parent's output. It refers to the child; it does not hold its nodes, so
// rebuilding the parent does not rebuild the child.
struct mount_t
{
  void *component = nullptr;
  node_t (*view)(const void *component) = nullptr;
  behaviour_t (*behave)(void *component, scope_t &scope) = nullptr;
  // Shares ownership of a list_t item, so an erased item lives until its behaviours have ended.
  std::shared_ptr<void> keep;
  // Props (vui::mount(child, props)): compared with the child's own each frame and, when unequal,
  // copied into it, which rebuilds it.
  std::shared_ptr<const void> props;
  bool (*props_equal)(const void *component, const void *props) = nullptr;
  void (*apply_props)(void *component, const void *props) = nullptr;
  // Draw the child this many times its size without laying it out again: zoom. Its layout, hit
  // testing and what it takes up in its parent all scale with it; its text keeps its pixel size.
  float scale = 1;
  // A popup (G46): placed where the parent puts it, but taking no room there, drawn and hit-tested
  // after everything else, and moved to stay inside the window. With `dismiss`, a press anywhere
  // outside it goes to that input source instead of to what lies under it -- how a menu closes.
  bool popup = false;
  const input_source_t *dismiss = nullptr;
  // A panel (G111): the child is shown under a tab with its title, and the tab is dragged to take
  // the child, with everything it mounts, out of the window into one of its own, or onto another
  // panel to share its place, beside it or as a tab among its tabs. Its behaviours run on through
  // all of it. Where the parent mounts it is its home: it holds nothing and takes no room while
  // the panel is elsewhere, and is where the panel returns when its floating window is closed. A
  // double click on the tab takes the panel out too, and back to where it was last docked.
  // A panel dragged over the window is shown where it can go in squares drawn over it: five over
  // the panel under the pointer, four over a dock space, and, in a window that shows no dock
  // space, one for each home that holds nothing.
  std::shared_ptr<const dock_t> dock;
  // Lazy (G112): set, the child's view is not run, and nothing of it is laid out or drawn, before
  // the place its parent gave it comes into view, in the frame that brings it there; and what its
  // view made is let go of once that place is well out of view again, so what it mounted is
  // unmounted. Its own behaviours run for as long as it is mounted, in view or not. Its parent's
  // layout cannot ask it for a size, so this is its size, in the child's own units, whatever its
  // view puts in it. What it draws up to 64 units outside that is still seen in time.
  std::optional<extent_t> lazy_size;
  // For a lazy child that has an `in_view` member (vui::has_in_view): how the runtime sets it.
  void (*set_in_view)(void *component, const rect_t &part) = nullptr;

  // `vui::mount(page).lazy({800, 1100})`
  [[nodiscard]] mount_t lazy(extent_t size) &&
  {
    lazy_size = size;
    return std::move(*this);
  }
  // `vui::mount(inspector).dockable({.title = "Inspector"})`
  [[nodiscard]] mount_t dockable(dock_t settings = {}) &&
  {
    dock = std::make_shared<const dock_t>(std::move(settings));
    return std::move(*this);
  }
  // `vui::mount(document).dock_space()`: the child is what panels are docked around, as a document
  // is in an editor (G111). It stays where it is mounted and has no tab. A panel dragged over it
  // is shown a square for each of its sides, and one dropped there stands on that side of it, as
  // large as the panel was, with a divider to drag; the child has what is left, and what a
  // window that grows adds. Give it the room in its parent that the panels are to share with it:
  // mount it in a box that grows.
  [[nodiscard]] mount_t dock_space() &&
  {
    dock_t settings;
    settings.space = true;
    dock = std::make_shared<const dock_t>(std::move(settings));
    return std::move(*this);
  }
  // `vui::mount(child).scaled(2)`
  [[nodiscard]] mount_t scaled(float factor) &&
  {
    scale = factor;
    return std::move(*this);
  }
  // `vui::mount(menu).on_top(close)`
  [[nodiscard]] mount_t on_top(const input_source_t *dismiss_ = nullptr) &&
  {
    popup = true;
    dismiss = dismiss_;
    return std::move(*this);
  }
  [[nodiscard]] mount_t on_top(const input_source_t &dismiss_) &&
  {
    return std::move(*this).on_top(&dismiss_);
  }

  // Whether mounting the one where the other was mounted leaves everything as it is: the same
  // child, mounted the same way, with no props it does not already have. It is what lets a
  // component take a child among its own props, a drawer's content (G110): the props compare equal
  // until the child or what the child is given changes, and the component is not rebuilt before.
  friend bool operator==(const mount_t &a, const mount_t &b)
  {
    const auto has_them = [](const mount_t &m) { return !m.props || (m.props_equal && m.props_equal(m.component, m.props.get())); };
    const bool docked_alike = a.dock == b.dock || (a.dock && b.dock && *a.dock == *b.dock);
    return a.component == b.component && a.view == b.view && a.keep == b.keep && a.scale == b.scale && a.popup == b.popup && a.dismiss == b.dismiss && a.lazy_size == b.lazy_size && docked_alike && has_them(a) &&
           has_them(b);
  }
};

struct node_t : std::variant<box_t, row_t, column_t, mount_t, text_t, icon_t, at_t, polyline_t, spacer_t, heatmap_t, image_t, grid_t, canvas_t, texture_t>
{
  using variant::variant;
};

// ---------------------------------------------------------------------------------------------
// Behaviours

namespace detail
{
template <typename A>
decltype(auto) get_awaiter(A &&awaitable)
{
  if constexpr (requires { std::forward<A>(awaitable).operator co_await(); })
    return std::forward<A>(awaitable).operator co_await();
  else if constexpr (requires { operator co_await(std::forward<A>(awaitable)); })
    return operator co_await(std::forward<A>(awaitable));
  else
    return std::forward<A>(awaitable);
}

template <typename T>
concept ui_cancellable = requires(T &awaiter, internal::runtime_t &runtime) { awaiter.cancel_wait(runtime); };

// An await a cancelled scope does not refuse: joining a child scope.
template <typename T>
concept ui_uninterruptible = requires { requires std::remove_cvref_t<T>::uninterruptible; };

// Implemented in ui.cpp, so the templates below need only declarations.
[[nodiscard]] bool scope_cancelled(const scope_t &scope) noexcept;
// Where a mounted component is: the runtime of the window it is shown in. Asked each time and never
// kept, since a panel taken out of its window goes on in another window's runtime with its
// behaviours running (G111); what must outlast a suspension holds the home_t, which is told.
struct home_t
{
  internal::runtime_t *runtime = nullptr;
};
[[nodiscard]] internal::runtime_t &scope_runtime(scope_t &scope) noexcept;
[[nodiscard]] std::shared_ptr<home_t> scope_home(scope_t &scope) noexcept;
[[nodiscard]] vio::cancellation_t &scope_token(scope_t &scope) noexcept;
void scope_woke(scope_t &scope) noexcept;
void scope_refused(scope_t &scope, std::coroutine_handle<> frame) noexcept;
void scope_finished(scope_t &scope, std::coroutine_handle<> frame) noexcept;

// `co_await detail::quiet_t{}` at the top of a behaviour: its later wake-ups do not rebuild the
// component. For the toolkit's own adapters, whose consumers are woken -- and rebuilt -- anyway.
struct quiet_t
{
};

// Every co_await in a behaviour goes through this. Resuming marks the component dirty -- a
// behaviour that woke up rebuilds its view. A cancelled scope is refused at the suspension point:
// the operation is never armed, nothing else holds the frame, and the scope destroys it later.
// An awaitable the toolkit owns (a subscription) is also woken by cancellation, with nothing.
template <typename Awaiter>
class guarded_t
{
public:
  template <typename A>
  guarded_t(A &&awaitable, scope_t &scope)
    : _inner(get_awaiter(std::forward<A>(awaitable)))
    , _scope(&scope)
  {
  }

  bool await_ready()
  {
    if (!ui_uninterruptible<Awaiter> && scope_cancelled(*_scope))
      return false;
    return _inner.await_ready();
  }

  template <typename Promise>
  std::coroutine_handle<> await_suspend(std::coroutine_handle<Promise> frame)
  {
    _quiet = frame.promise().quiet;
    if (!ui_uninterruptible<Awaiter> && scope_cancelled(*_scope))
    {
      scope_refused(*_scope, frame);
      return std::noop_coroutine();
    }
    if constexpr (ui_cancellable<std::remove_reference_t<Awaiter>>)
    {
      auto *inner = &_inner;
      auto *scope = _scope;
      _cancel = scope_token(*_scope).register_callback([inner, scope] { inner->cancel_wait(scope_runtime(*scope)); });
    }
    // Nothing of this object may be touched after the inner await_suspend: an operation that
    // completes inside it can resume the frame, run it on, and end this await.
    using result_t = decltype(_inner.await_suspend(frame));
    if constexpr (std::is_void_v<result_t>)
    {
      _inner.await_suspend(frame);
      return std::noop_coroutine();
    }
    else if constexpr (std::is_same_v<result_t, bool>)
    {
      if (_inner.await_suspend(frame))
        return std::noop_coroutine();
      return frame;
    }
    else
      return _inner.await_suspend(frame);
  }

  decltype(auto) await_resume()
  {
    _cancel.reset();
    if (!_quiet)
      scope_woke(*_scope);
    return _inner.await_resume();
  }

private:
  Awaiter _inner;
  scope_t *_scope;
  bool _quiet = false;
  vio::registration_t _cancel;
};

template <typename A>
guarded_t(A &&, scope_t &) -> guarded_t<decltype(get_awaiter(std::declval<A>()))>;
} // namespace detail

namespace detail
{
// What every coroutine run in a scope shares: it is lazy, finds its scope among its parameters --
// the first, or the second after a member function's object -- so one without a scope_t &
// parameter does not compile, goes through guarded_t at every co_await, and hands its frame back
// to the scope when it ends.
struct promise_base_t
{
  template <typename... Rest>
  explicit promise_base_t(scope_t &scope, Rest &...) noexcept
    : scope(&scope)
  {
  }
  template <typename Self, typename... Rest>
    requires(!std::same_as<std::remove_cvref_t<Self>, scope_t>)
  promise_base_t(Self &, scope_t &scope, Rest &...) noexcept
    : scope(&scope)
  {
  }

  std::suspend_always initial_suspend() noexcept
  {
    return {};
  }
  struct final_t
  {
    [[nodiscard]] bool await_ready() const noexcept
    {
      return false;
    }
    template <typename Promise>
    void await_suspend(std::coroutine_handle<Promise> frame) noexcept
    {
      scope_finished(*frame.promise().scope, frame);
    }
    void await_resume() const noexcept
    {
    }
  };
  final_t final_suspend() noexcept
  {
    return {};
  }
  void unhandled_exception() noexcept
  {
    std::terminate();
  }

  template <typename A>
  auto await_transform(A &&awaitable)
  {
    return guarded_t(std::forward<A>(awaitable), *scope);
  }
  std::suspend_never await_transform(quiet_t) noexcept
  {
    quiet = true;
    return {};
  }

  scope_t *scope;
  bool quiet = false;
};

// Where a job's result waits for whoever awaits it. Outside the frame, because the scope destroys
// the frame in the beat after it ends; finished when the frame is destroyed, with a value if the
// job returned one and without if its scope was cancelled first.
template <typename T>
struct job_state_t
{
  std::optional<T> value;
  bool done = false;
  std::shared_ptr<home_t> home;
  waiter_t *waiter = nullptr;

  void finish() noexcept
  {
    done = true;
    if (auto *w = std::exchange(waiter, nullptr))
      ready(*home->runtime, *w);
  }
};
} // namespace detail

// The coroutine type of behave() and of everything spawned into a scope. Unlike task_t it is lazy:
// scope_t::spawn starts it.
class behaviour_t
{
public:
  struct promise_type : detail::promise_base_t
  {
    using promise_base_t::promise_base_t;

    behaviour_t get_return_object() noexcept
    {
      return behaviour_t(std::coroutine_handle<promise_type>::from_promise(*this));
    }
    void return_void() noexcept
    {
    }
  };

  behaviour_t(behaviour_t &&other) noexcept
    : _frame(std::exchange(other._frame, {}))
  {
  }
  behaviour_t &operator=(behaviour_t &&other) noexcept
  {
    if (this != &other)
    {
      if (_frame)
        _frame.destroy();
      _frame = std::exchange(other._frame, {});
    }
    return *this;
  }
  behaviour_t(const behaviour_t &) = delete;
  behaviour_t &operator=(const behaviour_t &) = delete;
  // A behaviour never spawned is still at its initial suspension, so destroying it is safe.
  ~behaviour_t()
  {
    if (_frame)
      _frame.destroy();
  }

  [[nodiscard]] std::coroutine_handle<promise_type> release() noexcept
  {
    return std::exchange(_frame, {});
  }

private:
  explicit behaviour_t(std::coroutine_handle<promise_type> frame) noexcept
    : _frame(frame)
  {
  }
  std::coroutine_handle<promise_type> _frame;
};

template <typename T>
class spawned_t;

// A behaviour with a result: `vui::job_t<int> fetch(vui::scope_t &scope)`. Spawned like any other,
// it gives back a spawned_t<T> to await the result with.
template <typename T>
class job_t
{
public:
  struct promise_type : detail::promise_base_t
  {
    using promise_base_t::promise_base_t;
    promise_type(const promise_type &) = delete;
    promise_type &operator=(const promise_type &) = delete;
    ~promise_type()
    {
      state->finish();
    }

    job_t get_return_object()
    {
      state->home = detail::scope_home(*scope);
      return job_t(std::coroutine_handle<promise_type>::from_promise(*this));
    }
    template <typename V>
    void return_value(V &&value)
    {
      state->value.emplace(std::forward<V>(value));
    }

    std::shared_ptr<detail::job_state_t<T>> state = std::make_shared<detail::job_state_t<T>>();
  };

  job_t(job_t &&other) noexcept
    : _frame(std::exchange(other._frame, {}))
  {
  }
  job_t(const job_t &) = delete;
  job_t &operator=(const job_t &) = delete;
  job_t &operator=(job_t &&) = delete;
  ~job_t()
  {
    if (_frame)
      _frame.destroy();
  }

  [[nodiscard]] std::coroutine_handle<promise_type> release() noexcept
  {
    return std::exchange(_frame, {});
  }

private:
  explicit job_t(std::coroutine_handle<promise_type> frame) noexcept
    : _frame(frame)
  {
  }
  std::coroutine_handle<promise_type> _frame;
};

// A spawned job's result: `if (auto value = co_await spawned)`. std::nullopt when the job's scope
// was cancelled before it returned. Dropping it does not stop the job, which belongs to its scope.
template <typename T>
class spawned_t
{
public:
  explicit spawned_t(std::shared_ptr<detail::job_state_t<T>> state) noexcept
    : _state(std::move(state))
  {
  }

  [[nodiscard]] bool done() const noexcept
  {
    return _state->done;
  }

  struct awaitable_t : detail::waiter_t
  {
    // Not refused by a cancelled scope: the job is cancelled whenever the awaiting scope is, so
    // the wait is bounded, and refusing it could end a child scope's owner before the job.
    static constexpr bool uninterruptible = true;
    std::shared_ptr<detail::job_state_t<T>> state;
    awaitable_t(std::shared_ptr<detail::job_state_t<T>> s) noexcept
      : state(std::move(s))
    {
    }
    awaitable_t(const awaitable_t &) = delete;
    awaitable_t &operator=(const awaitable_t &) = delete;
    ~awaitable_t()
    {
      if (state->waiter == this)
        state->waiter = nullptr;
    }
    [[nodiscard]] bool await_ready() const noexcept
    {
      return state->done;
    }
    void await_suspend(std::coroutine_handle<> continuation) noexcept
    {
      handle = continuation;
      state->waiter = this;
    }
    std::optional<T> await_resume() noexcept
    {
      return std::move(state->value);
    }
  };
  [[nodiscard]] awaitable_t operator co_await() const noexcept
  {
    return awaitable_t(_state);
  }

private:
  std::shared_ptr<detail::job_state_t<T>> _state;
};

// The lifetime of a mounted component. Every behaviour of the component runs in it: behave() first,
// then whatever is spawned. Unmounting cancels it; the component's storage is released only once no
// behaviour is left running, since every one of them holds `this`.
class scope_t
{
public:
  scope_t(internal::runtime_t &runtime, internal::slot_t *slot)
    : _home(std::make_shared<detail::home_t>(detail::home_t{&runtime}))
    , _slot(slot)
  {
  }
  // A child scope, for work shorter than the component's life. It is cancelled with its parent or
  // on its own with cancel(), and `co_await join()` resolves once nothing in it runs -- which its
  // owner must await before the scope goes out of scope, since what runs in it holds it.
  explicit scope_t(scope_t &parent);
  scope_t(const scope_t &) = delete;
  scope_t &operator=(const scope_t &) = delete;
  ~scope_t()
  {
    assert(_running.empty() && "a scope was destroyed with behaviours still running: co_await join() first");
  }

  // Start a behaviour in this scope. It runs to its first suspension before spawn returns, and it
  // belongs to the scope, not to whoever spawned it.
  void spawn(behaviour_t behaviour);
  template <typename T>
  spawned_t<T> spawn(job_t<T> job)
  {
    auto frame = job.release();
    auto state = frame.promise().state;
    start(frame);
    return spawned_t<T>(std::move(state));
  }

  // End everything running in this scope: operations started with its token resolve as cancelled,
  // and each behaviour stops at its next co_await.
  void cancel();

  class join_awaitable_t : detail::waiter_t
  {
  public:
    // Exempt from the refusal a cancelled scope gives every other await: the owner of a child scope
    // must outlive what runs in it, cancelled or not.
    static constexpr bool uninterruptible = true;

    explicit join_awaitable_t(scope_t &scope) noexcept
      : _scope(&scope)
    {
    }
    [[nodiscard]] bool await_ready() const noexcept
    {
      return _scope->_running.empty();
    }
    void await_suspend(std::coroutine_handle<> continuation) noexcept
    {
      handle = continuation;
      _scope->_joiner = this;
    }
    void await_resume() const noexcept
    {
    }

  private:
    scope_t *_scope;
  };
  [[nodiscard]] join_awaitable_t join() noexcept
  {
    return join_awaitable_t(*this);
  }

  // Rebuild this component's view at the next frame. Resuming a behaviour already does this; call
  // it for a change made where no behaviour woke up.
  void invalidate() noexcept;

  [[nodiscard]] vio::event_loop_t &loop() const noexcept;
  // The window the component is shown in, for what the toolkit does not wrap: keys, text, the
  // pointer itself. Its positions are in the window system's units; to_logical() makes them layout
  // units, which is what everything in a view is in.
  [[nodiscard]] vui::window_t &window() const noexcept;
  [[nodiscard]] point_t to_logical(point_t position) const noexcept;
  // The window's size in layout units, as of the last frame.
  [[nodiscard]] extent_t viewport() const noexcept;
  // Framebuffer pixels per layout unit, as of the last frame: what font_t::cell_metrics snaps to
  // (G74). It changes with the window's resize_event_t::scale.
  [[nodiscard]] float scale() const noexcept;

  // Pass to operations a behaviour starts, so unmounting resolves them as cancelled.
  [[nodiscard]] vio::cancellation_t *token() noexcept
  {
    return &_token;
  }
  [[nodiscard]] bool cancelled() const noexcept
  {
    return _token.is_cancelled();
  }

  // For a reader, which takes no token: cancel it when this scope is cancelled. Keep the returned
  // registration for as long as the reader is awaited.
  template <typename Reader>
  [[nodiscard]] vio::registration_t bind(Reader &reader)
  {
    if (_token.is_cancelled())
    {
      reader.cancel();
      return {};
    }
    return _token.register_callback([&reader] { reader.cancel(); });
  }

  [[nodiscard]] std::size_t running() const noexcept
  {
    return _running.size();
  }

private:
  friend class internal::runtime_t;
  friend bool detail::scope_cancelled(const scope_t &) noexcept;
  friend internal::runtime_t &detail::scope_runtime(scope_t &) noexcept;
  friend std::shared_ptr<detail::home_t> detail::scope_home(scope_t &) noexcept;
  friend vio::cancellation_t &detail::scope_token(scope_t &) noexcept;
  friend void detail::scope_woke(scope_t &) noexcept;
  friend void detail::scope_refused(scope_t &, std::coroutine_handle<>) noexcept;
  friend void detail::scope_finished(scope_t &, std::coroutine_handle<>) noexcept;

  void start(std::coroutine_handle<> frame);
  void forget(std::coroutine_handle<> frame) noexcept;

  // Shared with every scope made under this one, so all of them move together (G111).
  std::shared_ptr<detail::home_t> _home;
  internal::slot_t *_slot;
  vio::cancellation_t _token;
  vio::registration_t _on_parent;
  detail::waiter_t *_joiner = nullptr;
  std::vector<std::coroutine_handle<>> _running;
};

// ---------------------------------------------------------------------------------------------
// Components

template <typename C>
concept component = requires(const C &c) {
  { c.view() } -> std::convertible_to<node_t>;
};

template <typename C>
concept has_behaviour = requires(C &c, scope_t &scope) {
  { c.behave(scope) } -> std::same_as<behaviour_t>;
};

// A component that makes only the part of itself that is in view (G112): a `vui::rect_t in_view`
// member its view reads, for a child mounted lazy. Before its view runs the runtime sets it to a
// part of the child, in the child's own units: what is in view and half a view's worth around
// it. The view runs again when what is in view is no longer inside what it was last told, so
// scrolling by less than that moves what the view made and runs nothing. A long list is one such
// child, as tall as all its rows, whose view makes the rows `in_view` touches.
template <typename C>
concept has_in_view = requires(C &c) {
  { c.in_view } -> std::same_as<rect_t &>;
};

// A child component in a view. The child must be a member of the component whose view mounts it,
// or otherwise outlive it: identity is its address. A view is const, but mounting starts the
// child's behaviour, which is why the reference is taken as const and used as mutable -- the
// component itself is never const, only the view's access to it.
template <component C>
[[nodiscard]] mount_t mount(const C &child) noexcept
{
  mount_t node;
  node.component = const_cast<C *>(&child);
  node.view = [](const void *component) -> node_t { return static_cast<const C *>(component)->view(); };
  if constexpr (has_behaviour<C>)
    node.behave = [](void *component, scope_t &scope) -> behaviour_t { return static_cast<C *>(component)->behave(scope); };
  if constexpr (has_in_view<C>)
    node.set_in_view = [](void *component, const rect_t &part) { static_cast<C *>(component)->in_view = part; };
  return node;
}

// A component that takes props: a `props_t` with operator==, and a `props` member its view reads.
template <typename C>
concept has_props = component<C> && requires(C &c, const typename C::props_t &p) {
  c.props = p;
  { c.props == p } -> std::convertible_to<bool>;
};

// A child mounted with props: data flowing down from the parent's view. The child is rebuilt when
// they differ from what it has, and not otherwise -- so a parent rebuilding with the same props
// costs the child nothing.
template <has_props C>
[[nodiscard]] mount_t mount(const C &child, typename C::props_t props)
{
  using props_t = typename C::props_t;
  mount_t node = mount(child);
  node.props = std::make_shared<const props_t>(std::move(props));
  node.props_equal = [](const void *component, const void *p) -> bool { return static_cast<const C *>(component)->props == *static_cast<const props_t *>(p); };
  node.apply_props = [](void *component, const void *p) { static_cast<C *>(component)->props = *static_cast<const props_t *>(p); };
  return node;
}

// Send `event` to whatever subscribes to `source`, from a behaviour of the component that owns it.
template <typename E>
void emit(event_source_t<E> &source, const E &event, scope_t &scope)
{
  source.emit(event, detail::scope_runtime(scope));
}

namespace detail
{
void invalidate_component(internal::runtime_t &runtime, void *component, node_t (*view)(const void *)) noexcept;
void request_focus(internal::runtime_t &runtime, const input_source_t *source) noexcept;
bool start_drag(internal::runtime_t &runtime, drag_data_t data, drop_action_t allowed);
} // namespace detail

// Begin dragging files, text or both from the input source the left button is held on (G70), from
// its drag_event_t `move` once the pointer has gone far enough to mean it. Where the backend can,
// the window system carries the drag from the start, over this window and every other (G72), and
// input sources subscribed to drop_event_t hear it as the window system's drop events; elsewhere
// the runtime carries it inside the window, and Escape cancels it. The input source gets no more
// moves; its `end` comes when the drag is over, with `dropped` saying what the target did. False
// when no button is held there, or nothing is given to drag.
inline bool start_drag(scope_t &scope, drag_data_t data, drop_action_t allowed = drop_action_t::copy | drop_action_t::move)
{
  return detail::start_drag(detail::scope_runtime(scope), std::move(data), allowed);
}
inline bool start_drag(scope_t &scope, std::vector<std::string> paths, drop_action_t allowed = drop_action_t::copy | drop_action_t::move)
{
  return start_drag(scope, drag_data_t{std::move(paths), {}}, allowed);
}

// Where a dockable child is (G111): vui::docked.
enum class docked_t : std::uint8_t
{
  // Not a panel: not mounted, or not mounted with mount_t::dockable.
  none,
  // Where its parent mounts it.
  home,
  // In another panel's place, beside it or among its tabs, or beside a dock space.
  elsewhere,
  // In a window of its own, alone or with other panels.
  floating,
};

namespace detail
{
[[nodiscard]] docked_t docked(internal::runtime_t &runtime, void *component, node_t (*view)(const void *)) noexcept;
bool undock(internal::runtime_t &runtime, void *component, node_t (*view)(const void *));
void redock(internal::runtime_t &runtime, void *component, node_t (*view)(const void *));
} // namespace detail

// Where a child mounted with dockable() is now, asked from a behaviour of the program's: any
// component's scope will do, the panels of one vui::run are known to all of it.
template <component C>
[[nodiscard]] docked_t docked(scope_t &scope, const C &child) noexcept
{
  const auto node = mount(child);
  return detail::docked(detail::scope_runtime(scope), node.component, node.view);
}
// Take a dockable child out into a window of its own, as dragging its tab out does; the window
// system places the window. False when it is no panel (a dock space is none), floats already, or
// no window can be made.
template <component C>
bool undock(scope_t &scope, const C &child)
{
  const auto node = mount(child);
  return detail::undock(detail::scope_runtime(scope), node.component, node.view);
}
// Put a dockable child back where its parent mounts it, from wherever it is: what a "reset the
// layout" command does for each panel.
template <component C>
void redock(scope_t &scope, const C &child)
{
  const auto node = mount(child);
  detail::redock(detail::scope_runtime(scope), node.component, node.view);
}

// Give `source` keyboard focus, from a behaviour, as soon as a box showing it has been drawn: a field
// that has just appeared is not on screen until the next frame (G56). The focus shows its ring, as
// focus given by the keyboard does.
inline void request_focus(scope_t &scope, const input_source_t &source)
{
  detail::request_focus(detail::scope_runtime(scope), &source);
}

// Rebuild `component` at the next frame, from a behaviour of any component in its window: for state
// changed from outside it, which no behaviour of its own woke up for -- a text edit a parent appended
// to (G50). Nothing happens if it is not mounted.
template <component C>
void invalidate(scope_t &scope, const C &component)
{
  const auto node = mount(component);
  detail::invalidate_component(detail::scope_runtime(scope), node.component, node.view);
}

// Mount a child the parent shares ownership of, like a list_t item: it lives until its behaviours
// have ended, even after the parent drops it. For a popup the parent creates when it opens.
template <component C>
[[nodiscard]] mount_t mount(const std::shared_ptr<C> &child)
{
  mount_t node = mount(*child);
  node.keep = child;
  return node;
}
template <has_props C>
[[nodiscard]] mount_t mount(const std::shared_ptr<C> &child, typename C::props_t props)
{
  mount_t node = mount(*child, std::move(props));
  node.keep = child;
  return node;
}

// Dynamic children at stable addresses. Identity is the item itself, so there are no keys: an item
// keeps its state and its behaviours however the list around it changes. Erasing one ends its
// behaviours and frees it once they have stopped, which is a frame or so later, not at erase().
template <component T>
class list_t
{
  using items_t = std::vector<std::shared_ptr<T>>;

public:
  list_t() = default;
  list_t(list_t &&) noexcept = default;
  list_t &operator=(list_t &&) noexcept = default;
  list_t(const list_t &) = delete;
  list_t &operator=(const list_t &) = delete;

  template <typename... A>
  T &emplace_back(A &&...args)
  {
    _items.push_back(std::make_shared<T>(std::forward<A>(args)...));
    return *_items.back();
  }
  template <typename... A>
  T &emplace(std::size_t index, A &&...args)
  {
    auto it = _items.insert(_items.begin() + std::ptrdiff_t(std::min(index, _items.size())), std::make_shared<T>(std::forward<A>(args)...));
    return **it;
  }
  void erase(const T &item)
  {
    std::erase_if(_items, [&](const std::shared_ptr<T> &p) { return p.get() == &item; });
  }
  void erase_at(std::size_t index)
  {
    _items.erase(_items.begin() + std::ptrdiff_t(index));
  }
  void clear() noexcept
  {
    _items.clear();
  }
  // Move the item at `from` to `to`; nothing is rebuilt but the parent's order.
  void move(std::size_t from, std::size_t to)
  {
    auto item = std::move(_items[from]);
    _items.erase(_items.begin() + std::ptrdiff_t(from));
    _items.insert(_items.begin() + std::ptrdiff_t(std::min(to, _items.size())), std::move(item));
  }

  [[nodiscard]] std::size_t size() const noexcept
  {
    return _items.size();
  }
  [[nodiscard]] bool empty() const noexcept
  {
    return _items.empty();
  }
  [[nodiscard]] T &operator[](std::size_t i) noexcept
  {
    return *_items[i];
  }
  [[nodiscard]] const T &operator[](std::size_t i) const noexcept
  {
    return *_items[i];
  }
  // The index of an item, or size() if it is not here.
  [[nodiscard]] std::size_t index_of(const T &item) const noexcept
  {
    for (std::size_t i = 0; i < _items.size(); ++i)
    {
      if (_items[i].get() == &item)
        return i;
    }
    return _items.size();
  }

  template <typename Item, typename Base>
  class iterator_t
  {
  public:
    using value_type = T;
    using difference_type = std::ptrdiff_t;
    iterator_t() = default;
    explicit iterator_t(Base it) noexcept
      : _it(it)
    {
    }
    Item &operator*() const noexcept
    {
      return **_it;
    }
    Item *operator->() const noexcept
    {
      return _it->get();
    }
    iterator_t &operator++() noexcept
    {
      ++_it;
      return *this;
    }
    iterator_t operator++(int) noexcept
    {
      auto copy = *this;
      ++_it;
      return copy;
    }
    friend bool operator==(const iterator_t &, const iterator_t &) = default;

  private:
    Base _it{};
  };
  using iterator = iterator_t<T, typename items_t::iterator>;
  using const_iterator = iterator_t<const T, typename items_t::const_iterator>;
  iterator begin() noexcept
  {
    return iterator(_items.begin());
  }
  iterator end() noexcept
  {
    return iterator(_items.end());
  }
  const_iterator begin() const noexcept
  {
    return const_iterator(_items.begin());
  }
  const_iterator end() const noexcept
  {
    return const_iterator(_items.end());
  }

  // An item in a view. Use this rather than vui::mount(item): it shares the item's ownership, so an
  // item erased while its behaviours still run is not freed under them.
  [[nodiscard]] mount_t mount(std::size_t index) const
  {
    auto node = vui::mount(*_items[index]);
    node.keep = _items[index];
    return node;
  }
  template <typename P>
    requires has_props<T>
  [[nodiscard]] mount_t mount(std::size_t index, P &&props) const
  {
    auto node = vui::mount(*_items[index], typename T::props_t(std::forward<P>(props)));
    node.keep = _items[index];
    return node;
  }
  // Every item, in order, for a row or column's children.
  [[nodiscard]] std::vector<node_t> mount_all() const
  {
    std::vector<node_t> nodes;
    nodes.reserve(_items.size());
    for (std::size_t i = 0; i < _items.size(); ++i)
      nodes.push_back(mount(i));
    return nodes;
  }

private:
  items_t _items;
};

// ---------------------------------------------------------------------------------------------
// Several sources at once (PLAN.md, "Several events at once"; G43)

namespace detail
{
template <typename... Es>
class merge_awaitable_t : public waiter_t
{
public:
  using value_type = std::variant<Es...>;

  merge_awaitable_t(std::tuple<subscription_core_t<Es> *...> cores, std::size_t &next, internal::runtime_t &runtime) noexcept
    : _cores(cores)
    , _next(&next)
    , _runtime(&runtime)
  {
  }
  merge_awaitable_t(const merge_awaitable_t &) = delete;
  merge_awaitable_t &operator=(const merge_awaitable_t &) = delete;
  ~merge_awaitable_t()
  {
    unwatch();
  }

  [[nodiscard]] bool await_ready()
  {
    return take();
  }
  void await_suspend(std::coroutine_handle<> continuation) noexcept
  {
    handle = continuation;
    std::apply([this](auto *...core) { ((core ? (void)(core->watcher = this) : void()), ...); }, _cores);
  }
  std::optional<value_type> await_resume()
  {
    unwatch();
    if (!_value && !_cancelled)
      take();
    return std::move(_value);
  }

  // The scope was cancelled: wake with nothing.
  void cancel_wait(internal::runtime_t &runtime) noexcept
  {
    if (list)
      return;
    unwatch();
    _cancelled = true;
    ready(runtime, *this);
  }

private:
  void unwatch() noexcept
  {
    std::apply([this](auto *...core) { ((core && core->watcher == this ? (void)(core->watcher = nullptr) : void()), ...); }, _cores);
  }

  // The first queue with something in it, starting after the one taken from last, so a busy
  // source cannot starve a quiet one.
  bool take()
  {
    constexpr std::size_t n = sizeof...(Es);
    for (std::size_t k = 0; k < n && !_value; ++k)
    {
      const std::size_t i = (*_next + k) % n;
      take_from(i, std::index_sequence_for<Es...>{});
      if (_value)
        *_next = i + 1;
    }
    return bool(_value);
  }
  template <std::size_t... I>
  void take_from(std::size_t i, std::index_sequence<I...>)
  {
    ((I == i ? take_at<I>() : void()), ...);
  }
  template <std::size_t I>
  void take_at()
  {
    auto *core = std::get<I>(_cores);
    if (!core || core->queue.empty() || !core->waiters.empty())
      return;
    _value.emplace(std::in_place_index<I>, std::move(core->queue.front()));
    core->queue.pop_front();
  }

  std::tuple<subscription_core_t<Es> *...> _cores;
  std::size_t *_next;
  internal::runtime_t *_runtime;
  std::optional<value_type> _value;
  bool _cancelled = false;
};
} // namespace detail

// The first event from any of several subscriptions, as a variant indexed by argument position:
// `while (auto event = co_await merged) switch (event->index()) ...`. Over sources only, which queue
// what arrives while nobody waits; a one-shot operation joins through an adapter (every, lines).
// The subscriptions must outlive it. Yields std::nullopt once the awaiting scope is cancelled.
template <typename... Es>
class merged_t
{
public:
  explicit merged_t(scope_t &scope, subscription_t<Es> &...subscriptions) noexcept
    : _cores(subscriptions.core()...)
    , _runtime(&detail::scope_runtime(scope))
  {
  }
  [[nodiscard]] detail::merge_awaitable_t<Es...> operator co_await() noexcept
  {
    return detail::merge_awaitable_t<Es...>(_cores, _next, *_runtime);
  }

private:
  std::tuple<detail::subscription_core_t<Es> *...> _cores;
  std::size_t _next = 0;
  internal::runtime_t *_runtime;
};

template <typename... Es>
[[nodiscard]] merged_t<Es...> merge(scope_t &scope, subscription_t<Es> &...subscriptions) noexcept
{
  return merged_t<Es...>(scope, subscriptions...);
}

// One tick of vui::every: how many periods have passed.
struct tick_t
{
  std::uint64_t count = 0;
};

// One line of vui::lines, without its line ending. The last event of a stream has `closed` set and
// carries whatever followed the last line ending, which may be nothing.
struct line_t
{
  std::string text;
  bool closed = false;
};

namespace detail
{
inline behaviour_t ticker(scope_t &scope, std::shared_ptr<source_t<tick_t>> source, std::chrono::nanoseconds period)
{
  co_await quiet_t{};
  std::uint64_t count = 0;
  while (co_await vio::sleep(scope.loop(), period, scope.token()))
    source->emit(tick_t{++count}, scope_runtime(scope));
}

template <typename Reader>
behaviour_t line_reader(scope_t &scope, std::shared_ptr<source_t<line_t>> source, Reader &reader)
{
  co_await quiet_t{};
  auto bound = scope.bind(reader);
  std::string pending;
  for (;;)
  {
    auto chunk = co_await reader;
    if (!chunk || chunk->size() == 0)
      break;
    pending.append(chunk->chars(), chunk->size());
    std::size_t start = 0;
    for (std::size_t end; (end = pending.find('\n', start)) != std::string::npos; start = end + 1)
    {
      std::size_t stop = end;
      if (stop > start && pending[stop - 1] == '\r')
        --stop;
      source->emit(line_t{pending.substr(start, stop - start)}, scope_runtime(scope));
    }
    pending.erase(0, start);
  }
  source->emit(line_t{std::move(pending), true}, scope_runtime(scope));
}
} // namespace detail

// A timer as a source: a tick every `period` for as long as the scope lives. Ticks arriving while
// nothing awaits queue up, so a slow consumer sees each one.
[[nodiscard]] inline subscription_t<tick_t> every(scope_t &scope, std::chrono::nanoseconds period)
{
  auto source = std::make_shared<detail::source_t<tick_t>>();
  auto subscription = subscribe<tick_t>(*source);
  scope.spawn(detail::ticker(scope, source, period));
  return subscription;
}

// A byte stream as a source of lines: anything whose `co_await reader` gives an expected buffer with
// chars() and size(), a TCP or TLS reader. The reader must outlive the scope; it is cancelled with it.
template <typename Reader>
[[nodiscard]] subscription_t<line_t> lines(scope_t &scope, Reader &reader)
{
  auto source = std::make_shared<detail::source_t<line_t>>();
  auto subscription = subscribe<line_t>(*source);
  scope.spawn(detail::line_reader(scope, source, reader));
  return subscription;
}

// What layout produced: a box, where it is, and whom it reports to. This is the hit-test list,
// one entry per box in logical units; a renderer reads display_list_t instead (G24).
struct draw_item_t
{
  rect_t rect;
  color_t color;
  const box_t *box = nullptr;
  internal::slot_t *slot = nullptr;
  int ordinal = 0;
  // `rect` before clipping.
  rect_t whole;
};

// ---------------------------------------------------------------------------------------------
// The display list (PLAN.md, "Rendering")

enum class prim_kind_t : std::uint32_t
{
  // A rounded rectangle with an optional border, or with `blur` > 0 a Gaussian-blurred one, which
  // is a shadow. x, y, width and height are logical units.
  shape = 0,
  // A rectangle of the glyph atlas, copied texel for texel and tinted with `fill`: a glyph or an
  // icon (G39). x and y are a logical anchor, which the shader rounds to a whole pixel; width and
  // height are pixels; radii are the atlas texel the rectangle starts at (0, 1) and the pixel
  // offset of its top left from the rounded anchor (2, 3). Every glyph of one text node shares the
  // anchor, so they all round the same way and the spacing HarfBuzz gave them survives.
  coverage = 1,
  // A line segment: from (x, y) to (radii[0], radii[1]), `border_width` wide, in `fill`; all logical
  // units. At each end either a join plane -- its normal in radii[2..3] at the start and in
  // border_color[0..1] at the end, pointing along the line -- which the neighbouring segment shares
  // exactly, so every pixel of a mitred joint is drawn once; or a zero normal, for a round end. A
  // polyline is one per segment (G41, G44).
  segment = 2,
  // The area under a segment: from x to radii[0] across, below the line from (x, y) to
  // (radii[0], radii[1]) and down to radii[2]. Antialiased along the line only, so the areas of
  // neighbouring segments, which share an x exactly, meet without a seam or an overlap.
  area = 3,
  // A heatmap's cells: x, y, width and height in logical units; radii[0..1] the atlas texel of its
  // first cell and radii[2..3] its columns and rows; `fill`'s alpha its opacity (G44).
  heatmap = 4,
  // An image: x, y, width and height in logical units; radii[0..1] the image atlas texel it starts
  // at and radii[2..3] its size in texels; `border_width` its corner radius in logical units;
  // `fill`'s alpha its opacity (G55).
  image = 5,
  // A rectangle on whole pixels, filled with `fill` and not antialiased (G74): x and y a logical
  // anchor, rounded by the shader as a coverage prim's is; radii[2..3] the pixel offset of its top
  // left from the rounded anchor and width and height its size in pixels. A canvas's cells, so that
  // neighbours meet on a pixel boundary exactly. Like a glyph it keeps its pixel size in a scaled run.
  pixels = 6,
  // A texture of the program's own (G107): x, y, width and height in logical units; radii the part
  // of it shown, in texture coordinates, x, y, width and height; `border_width` its corner radius
  // in logical units; `fill`'s alpha its opacity; border_color[0] how its alpha is read, a
  // texture_alpha_t, and border_color[1] 1 when its texels are sRGB-encoded. It is the only prim
  // of its run, and the run names the texture, which is bound where the image atlas otherwise is.
  texture = 7,
};

// One primitive: an instanced quad whose shape the fragment shader computes. Relative to the origin
// of the run it is drawn in. 80 bytes, laid out for a vertex buffer read at instance rate.
struct prim_t
{
  float x = 0;
  float y = 0;
  float width = 0;
  float height = 0;
  // Top-left, top-right, bottom-right, bottom-left; for coverage, see prim_kind_t.
  float radii[4] = {0, 0, 0, 0};
  color_t fill;
  color_t border_color = {0, 0, 0, 0};
  float border_width = 0;
  float blur = 0;
  prim_kind_t kind = prim_kind_t::shape;
  float reserved = 0;
};
static_assert(sizeof(prim_t) == 80);

// An atlas as a renderer sees it, rows top to bottom: the glyph atlas, one byte of coverage per
// texel, or the image atlas, four bytes of sRGB RGBA. A renderer that last saw `generation` uploads
// only `dirty`; any other generation is a new atlas and is uploaded whole.
struct atlas_view_t
{
  std::span<const std::uint8_t> pixels;
  extent_t extent;
  rect_t dirty;
  std::uint64_t generation = 0;
  int bytes_per_texel = 1;
};

// A range of prims drawn at one origin. Moving a chunk changes its origin and nothing else (G29).
struct run_t
{
  std::uint32_t first = 0;
  std::uint32_t count = 0;
  float x = 0;
  float y = 0;
  // Drawn this many times its layout size about its origin: a scaled mount (G45). Glyphs keep
  // their pixel size and move with their anchor.
  float scale = 1;
  // Nothing of it is drawn outside this rectangle -- left, top, right, bottom in window layout
  // units -- which a clipping box sets (G50). Unclipped, it is larger than any window.
  static constexpr float clip_none = 1e9f;
  float clip[4] = {-clip_none, -clip_none, clip_none, clip_none};
  // For a run of one texture prim, one more than the index in display_list_t::textures of what it
  // shows; 0 for every other run (G107).
  std::uint32_t texture = 0;
  // Which prims `first` counts in: 0 for display_list_t::prims, else one more than the index in
  // display_list_t::chunks of the chunk they are in (G114).
  std::uint32_t chunk = 0;
};

// Prims that outlive a frame (G114). The same `id` is the same prims, in every display list for as
// long as the process runs: a renderer that holds them need not be sent them again, and one that
// does not finds them here. 0 is no id: prims for this list alone.
struct prim_chunk_t
{
  std::uint64_t id = 0;
  std::span<const prim_t> prims;
};

// One frame's worth of drawing, in painter's order: `runs`, each a range of prims and where to draw
// it. The prims are in `prims`, assembled afresh every frame from the cached chunks, or, for a
// renderer that keeps chunks between frames, left in the chunks themselves, which `chunks` names
// (G114); a run says which. Only what changed was regenerated either way.
struct display_list_t
{
  std::span<const prim_t> prims;
  std::span<const run_t> runs;
  color_t background;
  // Layout units. framebuffer / logical is the scale the renderer applies.
  extent_t logical;
  extent_t framebuffer;
  float scale = 1;
  atlas_view_t atlas;
  // What image prims sample (G55).
  atlas_view_t images;
  // The program's own textures that this frame shows, named by the runs that draw them (G107).
  std::span<const native_texture_t> textures;
  // The chunks this frame draws from, named by the runs (G114). Empty when everything is in `prims`.
  std::span<const prim_chunk_t> chunks;
};

// The prims a run draws, wherever the list has them; none for a run that names what is not there.
[[nodiscard]] inline std::span<const prim_t> run_prims(const display_list_t &list, const run_t &run) noexcept
{
  if (run.chunk > list.chunks.size())
    return {};
  const auto prims = run.chunk == 0 ? list.prims : list.chunks[run.chunk - 1].prims;
  return std::uint64_t(run.first) + run.count <= prims.size() ? prims.subspan(run.first, run.count) : std::span<const prim_t>{};
}

// A Vulkan device the program already has, for the renderer to share rather than create its own
// (G31). Handles are the Vulkan ones, passed as pointers so this header needs no vulkan.h.
struct vulkan_device_t
{
  void *instance = nullptr;
  void *physical_device = nullptr;
  void *device = nullptr;
  void *queue = nullptr;
  std::uint32_t queue_family = 0;
  void (*(*get_instance_proc_addr)(void *instance, const char *name))() = nullptr;
};

// A Direct3D 11 device the program already has, lent as vulkan_device_t is (G98): the
// ID3D11Device *, as a pointer so this header needs no d3d11.h. The renderer makes its swap chain,
// pipeline and buffers on it and releases only those. It draws through the device's immediate
// context from the loop thread and leaves that context's state as it last set it, so the program
// sets its own state when it draws, and must not use the immediate context from another thread
// while the loop draws. Unless the device is multithread-protected (ID3D11Multithread): the
// renderer then draws each frame inside that lock, and a program that draws inside it too
// (Enter, its state, its draws, Leave) may do so from any thread (G107). The device must be at
// feature level 11_0 or above.
struct d3d11_device_t
{
  void *device = nullptr;
};

// A Metal device the program already has (G98): the id<MTLDevice>, bridged to a pointer. The
// renderer makes its own command queue on it.
struct metal_device_t
{
  void *device = nullptr;
};

// A Direct3D 12 device the program already has (G108): the ID3D12Device * and a direct
// ID3D12CommandQueue * on it. The renderer makes its swap chain on that queue and submits its
// frames to it, so what the program submitted to the queue before a frame runs before it. The
// renderer releases only what it made; on a resize and at its end it waits for the queue, the
// program's work on it included. The device must be at feature level 11_0 or above, and the
// debug layer is the program's to turn on, before it makes the device.
struct d3d12_device_t
{
  void *device = nullptr;
  void *queue = nullptr;
};

// A WebGPU device the program already has (G125), in a browser: the WGPUDevice, the WGPUAdapter it
// was made from and the WGPUInstance that was asked for both, as pointers so this header needs no
// webgpu.h. A device has one queue, which the program and the renderer both submit to, so what the
// program submitted before a frame runs before it. The renderer holds a reference to each and
// releases those. That the device was lost is told to the program, in the callback it made the
// device with; the renderer then stops, and the program lends another to a new vui::run.
struct webgpu_device_t
{
  void *instance = nullptr;
  void *adapter = nullptr;
  void *device = nullptr;
};

enum class render_api_t : std::uint8_t
{
  // Vulkan when it can be loaded and a device made, else GL 4.1 (G106), else nothing; on Windows
  // Direct3D 11 before either (G99), and on Apple Metal (G103). The environment's VUI_RENDER_API, set to one of the names
  // below, picks for a program that left this at automatic.
  automatic,
  vulkan,
  gl,
  // WebGPU: in a browser, the only one there is (WEB_PLAN.md).
  webgpu,
  // Direct3D 11, on Windows only: the GPU's driver, or else WARP, Windows' own software device (G92).
  d3d11,
  // Direct3D 12, on Windows only: a hardware adapter, else WARP (G93).
  d3d12,
  // Metal, on Apple platforms only (G94); elsewhere it reports that there is none.
  metal,
};

// What one frame cost, for a program measuring itself. Times are CPU time on the loop thread:
// `render` is recording and submitting, not the GPU's own time.
struct frame_stats_t
{
  std::chrono::nanoseconds views{0};
  std::chrono::nanoseconds layout{0};
  std::chrono::nanoseconds display_list{0};
  std::chrono::nanoseconds render{0};
  // The part of `render` spent handing the frame to the display, and waiting for one before it to
  // be done with: with vsync that is mostly waiting, and it is not work. What is left of `render`
  // is. Zero where it is not measured: Metal and WebGPU.
  std::chrono::nanoseconds present{0};
  // From the start of the previous frame to the start of this one.
  std::chrono::nanoseconds interval{0};
  std::size_t prims = 0;
  std::size_t runs = 0;
  // The boxes whose place in the window the frame worked out: those of the input sources in what
  // moved or changed, or every box there is when something asked for them all (G117).
  std::size_t items = 0;
  std::size_t components = 0;
  std::size_t views_run = 0;
  // The components the frame looked at to find the views to run and what was no longer mounted:
  // those that had changed, and what the views that ran mount (G115).
  std::size_t visited = 0;
  // The entries of components' layouts, each a prim or a mounted child, and the pages of their
  // chunks, that were gone through once the views had run: to lay out, to bring the pages up to
  // the entries, to draw, to place the input sources' boxes, and to find what is under the pointer,
  // in this frame and at the events since the one before (G117). It follows what changed and
  // what is in the window, not what is mounted.
  std::size_t entries = 0;
  // The prims the renderer was sent for this frame: all of them, or with a renderer that keeps
  // chunks between frames only those it did not hold (G114). 0 with no renderer.
  std::size_t sent = 0;
  // Whether the frame was drawn and handed to the display. One that would show what the last one
  // drawn shows is not (G118): it was worked out, and `render`, `present` and `sent` are 0. A
  // frame that shows a texture_t is always drawn. False with no renderer.
  bool presented = false;
};

struct run_config_t
{
  color_t background = {0.12f, 0.12f, 0.14f, 1};
  // Draw at all. Without a renderer (the null backend has none) nothing is drawn, and everything
  // else -- views, layout, input, behaviours -- still runs.
  bool draw = true;
  render_api_t api = render_api_t::automatic;
  // Share the program's Vulkan device. Without one the renderer creates and owns its own.
  std::optional<vulkan_device_t> vulkan_device;
  // The same for Direct3D 11 and for Metal (G98), and for Direct3D 12 (G108). A program that lends
  // one and leaves `api` at automatic gets that API. A texture_t shows a texture made on the lent
  // device (G107).
  std::optional<d3d11_device_t> d3d11_device;
  std::optional<metal_device_t> metal_device;
  std::optional<d3d12_device_t> d3d12_device;
  // And for WebGPU, in a browser (G125).
  std::optional<webgpu_device_t> webgpu_device;
  // The same for GL (G109), where what is lent is the context: one the program made on this
  // window, GL 4.1 or later. The renderer then makes none of its own and draws with this one, and
  // a texture_t shows a texture made in it (gl_texture). The renderer presents: it copies its
  // frame to the window's framebuffer and swaps, so the program draws into textures of its own and
  // never to the window. Every frame makes the context current and leaves it current, with the
  // state as the frame set it: framebuffer 0 bound, blending and the depth, stencil, scissor and
  // cull tests off, the viewport the window's, and its own program, vertex array, buffers and
  // textures bound. So the program sets its own state each time it draws, as on a lent Direct3D 11
  // device, and makes the context current first if it has another. The context stays where it is,
  // and lives until the task vui::run returned has finished.
  gl_context_t *gl_context = nullptr;
  // Commands per chunk before a subtree holds its own (G29). Tests lower it.
  std::size_t chunk_threshold = 128;
  // A chunk is kept in pages of about this many prims and child chunks (G116): what changes is
  // flattened again, and sent to the renderer again, a page at a time. Tests lower it.
  std::size_t chunk_page = 512;
  // The font for text that names none. Empty: font_t::system_default(), looked up once.
  font_t font;
  // Called after every layout with the hit-test list it produced: every box that is in the
  // window. Nothing else needs that list each frame (G117), so setting this is what makes it.
  std::function<void(std::span<const draw_item_t>)> on_layout;
  // Called after every layout with the display list, whether or not anything draws it. With a
  // renderer that keeps chunks the prims are in display_list_t::chunks (G114): run_prims() finds a
  // run's either way.
  std::function<void(const display_list_t &)> on_display_list;
  // Drags begun with vui::start_drag go to the window system where it can take them (G72). Off, the
  // runtime carries them inside the window: for a test that drives the window through its input
  // queue, where the system's drag would follow the real pointer and drop wherever it is.
  bool system_drag = true;
  // Called with which renderer was chosen ("vulkan: <device>", "gl") or why none was ("none: ...").
  // When one fails -- a lost device, say -- it is called with "lost: <renderer>" and again with its
  // replacement. It is replaced at most three times with no frame drawn between, then drawing stops
  // (G88). A shared `vulkan_device` that was lost is the program's to make again.
  std::function<void(std::string_view)> on_renderer;
  // Called after every frame with what it cost, whether or not it was drawn
  // (frame_stats_t::presented).
  std::function<void(const frame_stats_t &)> on_stats;
};

namespace detail
{
vio::task_t<void> run_root(window_t &window, mount_t root, run_config_t config);

template <component C>
vio::task_t<void> run_owned(window_t &window, C root, run_config_t config)
{
  co_await run_root(window, mount(root), std::move(config));
}
} // namespace detail

// Show `root` in `window` until the window closes, then end every behaviour and return. Taking an
// lvalue, the caller owns the component and must keep it alive until the task completes; taking an
// rvalue, the task owns it.
template <component C>
[[nodiscard]] vio::task_t<void> run(window_t &window, C &root, run_config_t config = {})
{
  return detail::run_root(window, mount(root), std::move(config));
}

template <component C>
  requires(!std::is_lvalue_reference_v<C>)
[[nodiscard]] vio::task_t<void> run(window_t &window, C &&root, run_config_t config = {})
{
  return detail::run_owned<std::remove_cvref_t<C>>(window, std::move(root), std::move(config));
}
} // namespace vui
