# Window events

What a window reports, and what [`window_t::subscribe`](window.md#subscribe) yields. Each event is
a plain struct.

`#include <vui/events.h>` (included by `<vui/vui.h>`)

A toolkit program seldom reads these. It reads the [toolkit's events](input.md#events), which say
which box was pressed and not only where the pointer was.

## Sizes and points

<!-- from: src/vui/events.h -->
```cpp
struct extent_t
{
  int width = 0;
  int height = 0;
};

struct point_t
{
  double x = 0;
  double y = 0;
};
```

Both are in layout units unless a name says `framebuffer`. A point is measured from the window's
top left corner, x to the right and y down.

## Keyboard

### `key_event_t`

<!-- from: src/vui/events.h -->
```cpp
struct key_event_t
{
  key_t key = key_t::unknown;
  std::uint32_t scancode = 0;
  modifier_t modifiers = modifier_t::none;
  bool pressed = false;
  bool repeat = false;
};
```

A key went down or came up. `key` is the key as the keyboard layout names it, without Shift: the
key marked A is `key_t::a` wherever the layout puts it. `scancode` is the window system's number
for the physical key, the same whatever the layout. `repeat` is true for the presses the system
makes while a key is held.

Use key events for shortcuts and controls. For text the user types, read
[`text_event_t`](#text_event_t): a key event knows nothing of Shift, dead keys or an input
method.

### `key_t`

<!-- from: src/vui/events.h -->
```cpp
enum class key_t : std::uint16_t
{
  unknown,
  a, b, c, d, e, f, g, h, i, j, k, l, m, n, o, p, q, r, s, t, u, v, w, x, y, z,
  digit_0, digit_1, digit_2, digit_3, digit_4, digit_5, digit_6, digit_7, digit_8, digit_9,
  space, apostrophe, comma, minus, period, slash, semicolon, equal, left_bracket, backslash,
  right_bracket, grave_accent,
  escape, enter, tab, backspace, insert, delete_key, right, left, down, up, page_up, page_down,
  home, end, caps_lock, scroll_lock, num_lock, print_screen, pause,
  f1, f2, f3, f4, f5, f6, f7, f8, f9, f10, f11, f12,
  keypad_0, keypad_1, keypad_2, keypad_3, keypad_4, keypad_5, keypad_6, keypad_7, keypad_8,
  keypad_9, keypad_decimal, keypad_divide, keypad_multiply, keypad_subtract, keypad_add,
  keypad_enter, keypad_equal,
  left_shift, left_control, left_alt, left_super, right_shift, right_control, right_alt,
  right_super, menu
};
```

### `modifier_t`

<!-- from: src/vui/events.h -->
```cpp
enum class modifier_t : std::uint8_t
{
  none = 0,
  shift = 1,
  control = 2,
  alt = 4,
  super = 8,
  caps_lock = 16,
  num_lock = 32
};

constexpr bool has(modifier_t set, modifier_t flag) noexcept
```

The modifier keys held when an event happened, as a set of bits. Test one with `has`:

```cpp
if (key->pressed && key->key == vui::key_t::s && vui::has(key->modifiers, vui::modifier_t::control))
  save();
```

`super` is the Windows key, and Command on a Mac.

### `text_event_t`

<!-- from: src/vui/events.h -->
```cpp
struct text_event_t
{
  std::string text;
};
```

Text the user typed, in UTF-8, after the keyboard layout and any input method have done their
work. One event can hold more than one character.

## Pointer

### `pointer_move_event_t`

<!-- from: src/vui/events.h -->
```cpp
struct pointer_move_event_t
{
  point_t position;
  modifier_t modifiers = modifier_t::none;
};
```

The pointer moved over the window. Moves that pile up are merged: a slow reader gets the latest
position, not every one on the way.

### `pointer_button_event_t`

<!-- from: src/vui/events.h -->
```cpp
enum class pointer_button_t : std::uint8_t
{
  left,
  right,
  middle,
  back,
  forward,
  other
};

struct pointer_button_event_t
{
  pointer_button_t button = pointer_button_t::left;
  bool pressed = false;
  point_t position;
  modifier_t modifiers = modifier_t::none;
};
```

A mouse button went down or came up at `position`.

### `scroll_event_t`

<!-- from: src/vui/events.h -->
```cpp
struct scroll_event_t
{
  double dx = 0;
  double dy = 0;
  point_t position;
  modifier_t modifiers = modifier_t::none;
};
```

The wheel or a touchpad scrolled. `dy` is 1 for one notch of a wheel away from the user; a
touchpad sends fractions. `dx` is the same sideways.

### `pointer_enter_event_t`

<!-- from: src/vui/events.h -->
```cpp
struct pointer_enter_event_t
{
  bool entered = false;
  point_t position;
};
```

The pointer came onto the window or left it.

## Window state

### `focus_event_t`

<!-- from: src/vui/events.h -->
```cpp
struct focus_event_t
{
  bool focused = false;
};
```

The window gained or lost the keyboard.

### `resize_event_t`

<!-- from: src/vui/events.h -->
```cpp
struct resize_event_t
{
  extent_t size;
  extent_t framebuffer;
  float scale = 1.0f;
};
```

The window's size or scale changed: by the user, by the program, or because the window moved to
a display with another scale. Resizes that pile up are merged into the latest.

### `close_request_t`

<!-- from: src/vui/events.h -->
```cpp
struct close_request_t
{
};
```

The user asked to close the window, by its close button, Alt+F4 or the like. The window stays
open until the program calls [`close()`](window.md#closing).

### `expose_event_t`

<!-- from: src/vui/events.h -->
```cpp
struct expose_event_t
{
};
```

The window lost what it showed and must be drawn again, though nothing in the program changed.
The next [frame](window.md#frame_t) has `damaged` set. A program that draws only when something
changed needs this one.

## Drag and drop

`drop_event_t`, `drag_end_event_t`, `drag_data_t` and `drop_action_t` are on the
[Drag and drop](drag-and-drop.md#the-window-layer) page.

## `window_event_t`

<!-- from: src/vui/events.h -->
```cpp
using window_event_t = std::variant<key_event_t, text_event_t, pointer_move_event_t, pointer_button_event_t, scroll_event_t, pointer_enter_event_t, focus_event_t, resize_event_t, close_request_t, expose_event_t,
                                    drop_event_t, drag_end_event_t>;
```

Every event a window reports. `subscribe<>()` with no types yields this:

```cpp
auto events = window.subscribe<>();
while (auto event = co_await events)
{
  if (std::holds_alternative<vui::close_request_t>(*event))
    window.close();
}
```
