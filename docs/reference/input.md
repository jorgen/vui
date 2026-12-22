# Input

How a component hears from the user: input sources, the events they send, and the ways to wait for
them.

`#include <vui/ui/ui.h>`, namespace `vui`

## `input_source_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
input_source_t() = default;
explicit input_source_t(focusable_t) noexcept
explicit input_source_t(text_input_t) noexcept
explicit input_source_t(raw_input_t) noexcept

bool hovered() const noexcept
bool held() const noexcept
bool focusable() const noexcept
bool text_input() const noexcept
bool raw_input() const noexcept
bool focused() const noexcept
bool focus_visible() const noexcept
rect_t bounds() const noexcept
rect_t laid_out() const noexcept

void accept_drop(drop_action_t action) noexcept
drop_action_t drop_answer() const noexcept
void take_formats(std::vector<std::string> names);
```

Something the user can act on. An input source is a member of a component, and a
[box](nodes.md#box_t) names it in its `events` field. Input on the box then arrives at the
input source, and a behaviour reads it with [`vui::subscribe`](#vuisubscribe).

```cpp
struct toggle_t
{
  bool on = false;
  vui::input_source_t button;

  vui::node_t view() const
  {
    return vui::box_t{.size = {48, 28}, .color = on ? green : (button.hovered() ? light : grey), .radius = 14, .events = button};
  }

  vui::behaviour_t behave(vui::scope_t &)
  {
    auto presses = vui::subscribe<vui::press_event_t>(button);
    while (co_await presses)
      on = !on;
  }
};
```

Its identity is its address, so it must stay where it is: a member, or an item of a container
that does not move its items.

### State for the view

| Member | True when |
| --- | --- |
| `hovered()` | The pointer is over it. |
| `held()` | The left button went down on it and is still down, even if the pointer has left. |
| `focused()` | It has keyboard focus. |
| `focus_visible()` | It has focus and the keyboard has been used since: when to draw a focus ring. |

A change to any of these runs the view again, so all a view does is read them.

### Where it is

`bounds()` is the box's rectangle in the window as last drawn, cut to whatever clips it.
`laid_out()` is the same box whole, before any clip: how tall a list is that scrolls inside a
smaller box. Both are empty until the box has been drawn once. A view that reads either runs
again when the box moves or changes size.

### Keyboard focus

<!-- from: src/vui/ui/ui.h -->
```cpp
inline constexpr focusable_t focusable{};
inline constexpr text_input_t text_input{};
inline constexpr raw_input_t raw_input{};
```

A plain input source takes no focus. Construct one with a tag to make it take the keyboard:

| Declaration | Behaviour |
| --- | --- |
| `vui::input_source_t button{vui::focusable};` | Takes focus by a press or by Tab. Space presses it. It is sent every key as a `key_event_t`. |
| `vui::input_source_t field{vui::text_input};` | Also sent keys and typed text together, as [`typing_event_t`](#typing_event_t). Space is text. |
| `vui::input_source_t terminal{vui::raw_input};` | A text input that keeps Tab too, so the keyboard cannot move focus off it. |

Tab and Shift+Tab move through the focusable boxes in the order they are drawn.

### `vui::request_focus`

<!-- from: src/vui/ui/ui.h -->
```cpp
void request_focus(scope_t &scope, const input_source_t &source)
```

Gives an input source the keyboard from a behaviour. It takes effect once a box showing the
input source has been drawn, so it works for a field that has only just appeared.

## Waiting for events

### `vui::subscribe`

<!-- from: src/vui/ui/ui.h -->
```cpp
template <typename E, typename... Sources>
subscription_t<E> subscribe(Sources &...sources)

template <typename E, typename Range>
subscription_t<E> subscribe(Range &sources)
```

Makes a subscription to events of type `E` from one source, several, or a container of them.
Awaiting it yields `std::optional<E>`: the next event, or `std::nullopt` once the component is
unmounted.

```cpp
auto presses = vui::subscribe<vui::press_event_t>(inc, dec);
while (auto press = co_await presses)
  count += press->source == &inc ? 1 : -1;
```

Every toolkit event has a `source`: the input source it happened on. That is how one subscription
over several input sources tells them apart.

A subscription queues what arrives while nobody waits, so no event is lost while the behaviour
is busy. One coroutine at a time should await it.

### `vui::merge`

<!-- from: src/vui/ui/ui.h -->
```cpp
template <typename... Es>
merged_t<Es...> merge(scope_t &scope, subscription_t<Es> &...subscriptions) noexcept
```

Waits for the first event from any of several subscriptions of different types. It yields an
optional `std::variant` whose index is the position of the subscription in the call:

<!-- from: examples/ui_feed.cpp -->
```cpp
auto presses = vui::subscribe<vui::press_event_t>(clear);
auto clock = vui::every(scope, 1s);
auto lines = vui::lines(scope, *reader);
auto events = vui::merge(scope, presses, clock, lines);
while (auto event = co_await events)
{
  if (event->index() == 0)
    log.clear();
  else if (event->index() == 1)
    seconds = std::get<1>(*event).count;
```

The subscriptions must outlive the merge. When several have events waiting, the merge takes
them in turn, so none starves.

### `vui::every`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct tick_t
{
  std::uint64_t count = 0;
};

subscription_t<tick_t> every(scope_t &scope, std::chrono::nanoseconds period)
```

A timer as a subscription: one tick each `period` for as long as the scope lives. `count` is how
many periods have passed.

```cpp
auto ticks = vui::every(scope, std::chrono::milliseconds(500));
while (co_await ticks)
  caret_shown = !caret_shown;
```

For a single wait, `co_await vio::sleep(scope.loop(), 400ms, scope.token())` does the job.

### `vui::lines`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct line_t
{
  std::string text;
  bool closed = false;
};

template <typename Reader>
subscription_t<line_t> lines(scope_t &scope, Reader &reader)
```

A byte stream as a subscription of lines: a vio TCP or TLS reader. Each event is one line
without its line ending. The last event has `closed` set and holds whatever followed the last
line ending. The reader must outlive the scope, and is cancelled with it.

## Events

Each event below is sent by an input source. Positions are in layout units from the window's top
left; subtract `source->bounds()` for a position inside the box. An event type costs nothing
until something subscribes to it.

### `press_event_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct press_event_t
{
  const input_source_t *source = nullptr;
  point_t position;
};
```

The left button was pressed and released on the same box. Releasing elsewhere abandons the
press. Space on a focused input source presses it too.

### `drag_event_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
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
  drop_action_t dropped = drop_action_t::none;
};
```

The left button on an input source, in full: `begin` when it goes down, `move` for each pointer move
while it stays down, wherever the pointer goes, and `end` on release. Use it for a slider, a
splitter, or selecting text. `clicks` is 2 on a double click and 3 on a triple.

`dropped` is for [drag and drop](drag-and-drop.md): what the target did with a drag this press
became.

### `hover_event_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct hover_event_t
{
  const input_source_t *source = nullptr;
  point_t position;
  bool inside = true;
};
```

Where the pointer is over an input source: sent on each move there, and once with `inside` false
when it leaves. Use it for a value under a chart's crosshair. To colour a box under the pointer,
`hovered()` is enough.

### `wheel_event_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct wheel_event_t
{
  const input_source_t *source = nullptr;
  double dx = 0;
  double dy = 0;
  point_t position;
  modifier_t modifiers = modifier_t::none;
};
```

The wheel, in lines. Positive `dy` is away from the user, which brings what is above into view.
It goes to the topmost input source under the pointer that has a wheel subscriber, so a scrolling
area inside another takes the wheel first.

### `context_event_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct context_event_t
{
  const input_source_t *source = nullptr;
  point_t position;
  modifier_t modifiers = modifier_t::none;
};
```

The right button was pressed: where a [context menu](widgets.md#context_menu_t) opens.

### `key_event_t`

A focused input source is sent every key, as the window layer's
[`key_event_t`](events.md#key_event_t):

```cpp
vui::input_source_t list{vui::focusable};

auto keys = vui::subscribe<vui::key_event_t>(list);
while (auto key = co_await keys)
{
  if (key->pressed && key->key == vui::key_t::down)
    ++selected;
}
```

### `typing_event_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct typing_event_t
{
  std::variant<key_event_t, text_event_t> input;
};
```

What a text input reads: keys and typed text in one queue, in the order they came. Sent to a
focused input source made with `vui::text_input` or `vui::raw_input`.

### `navigate_event_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct navigate_event_t
{
  const input_source_t *source = nullptr;
  bool forward = false;
  point_t position;
  modifier_t modifiers = modifier_t::none;
};
```

The mouse's back or forward button, pressed over an input source.

### `mouse_event_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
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
```

Every mouse button, raw: what a terminal passes to the program running in it. `held` is the
buttons down after the event, one bit per
[`pointer_button_t`](events.md#pointer_button_event_t). These come as well as presses, drags and
context events, not in their place.

### `bounds_event_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct bounds_event_t
{
  const input_source_t *source = nullptr;
  rect_t bounds;
  rect_t laid_out;
};
```

The box that shows an input source moved or changed size, or the window's scale changed. It is for a
behaviour that makes something to fit the box, such as a
[texture](run.md#your-own-gpu-code) drawn at the size it is shown. A view needs no event: it
reads `bounds()`.

### `drop_event_t`

Something was dragged over an input source. See [Drag and drop](drag-and-drop.md#taking-a-drop).

## Window events from a behaviour

For what the toolkit does not wrap, a behaviour can read the window itself:

```cpp
auto resizes = scope.window().subscribe<vui::resize_event_t>();
```

Positions in [window events](events.md) are in the window system's units;
[`scope.to_logical`](components.md#scope_t) turns one into layout units.
