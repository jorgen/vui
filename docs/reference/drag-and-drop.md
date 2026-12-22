# Drag and drop

Dragging files and text out of a program, into it, and between its own parts. The toolkit's
side comes first; the window layer's, which it is built on, comes after.

`#include <vui/ui/ui.h>` for the toolkit, `<vui/vui.h>` for the window layer

A drag has two sides. The **source** says what is dragged and what may be done with it. The
**target** answers with what a drop there would do. Both speak in actions:

<!-- from: src/vui/events.h -->
```cpp
enum class drop_action_t : std::uint8_t
{
  none = 0,
  copy = 1,
  move = 2,
  link = 4
};
```

The values are bits. A source allows a set of them, such as
`drop_action_t::copy | drop_action_t::move`; a target answers with one, or with `none` to
refuse.

## What is dragged

<!-- from: src/vui/events.h -->
```cpp
struct drag_format_t
{
  std::string name;
  std::vector<std::byte> bytes;
};

struct drag_data_t
{
  std::vector<std::string> paths;
  std::string text;
  std::any object;
  std::vector<drag_format_t> formats;
  std::vector<std::string> offered;

  bool offers(std::string_view name) const noexcept
  const std::vector<std::byte> *format(std::string_view name) const noexcept
};
```

| Field | Meaning |
| --- | --- |
| `paths` | Files and folders, as UTF-8 paths. |
| `text` | Text. |
| `object` | Any object of your own, for a drop inside this program. It never leaves the process; `std::any_cast` gets it back. |
| `formats` | Bytes under names of your choosing, MIME types by convention. Any program that knows the name can take them. |
| `offered` | For a drag from another program: every name it offers, read or not. |

`offers(name)` says whether the drag offers a format, so a target can answer before it has the
bytes. `format(name)` gives the bytes, or `nullptr`.

## Starting a drag

### `vui::start_drag`

<!-- from: src/vui/ui/ui.h -->
```cpp
bool start_drag(scope_t &scope, drag_data_t data, drop_action_t allowed = drop_action_t::copy | drop_action_t::move)
bool start_drag(scope_t &scope, std::vector<std::string> paths, drop_action_t allowed = drop_action_t::copy | drop_action_t::move)
```

Begins a drag from the input source the left button is held on. Call it from that input source's
[`drag_event_t`](input.md#drag_event_t), on a `move`, once the pointer has gone far enough to
mean it:

```cpp
auto drags = vui::subscribe<vui::drag_event_t>(chip);
vui::point_t pressed_at;
bool dragging = false;
while (auto drag = co_await drags)
{
  if (drag->phase == vui::drag_phase_t::begin)
  {
    pressed_at = drag->position;
    dragging = false;
  }
  else if (drag->phase == vui::drag_phase_t::move && !dragging
           && std::hypot(drag->position.x - pressed_at.x, drag->position.y - pressed_at.y) >= 5)
  {
    dragging = vui::start_drag(scope, vui::drag_data_t{.text = label});
  }
  else if (drag->phase == vui::drag_phase_t::end && dragging)
  {
    if (drag->dropped == vui::drop_action_t::move)
      remove_chip();                  // a move of text is the source's to finish
  }
}
```

After `start_drag` the input source gets no more moves. Its `end` comes when the drag is over, and
`dropped` says what the target did: one action, or `none` if nothing took it. It returns false
when no button is held there or there is nothing to drag.

The window system carries the drag where it can, so it can be dropped on this window, on
another of the program's windows, or on another program.

## Taking a drop

### `drop_event_t`

<!-- from: src/vui/events.h -->
```cpp
struct drop_event_t
{
  drop_phase_t phase = drop_phase_t::enter;
  point_t position;
  modifier_t modifiers = modifier_t::none;
  drop_action_t allowed = drop_action_t::none;
  std::shared_ptr<const drag_data_t> data;
  drop_action_t action = drop_action_t::none;
  const input_source_t *source = nullptr;
  bool from_here = false;
};
```

<!-- from: src/vui/events.h -->
```cpp
enum class drop_phase_t : std::uint8_t
{
  enter,
  over,
  leave,
  drop
};
```

Something is dragged over an input source. Subscribe to it on the box that takes drops. The events
come as `enter`, then `over` as the pointer moves, then `leave` or `drop`.

On `enter` and `over`, answer with the input source's
[`accept_drop`](input.md#input_source_t). On `drop`, do what `action` says:

```cpp
auto drops = vui::subscribe<vui::drop_event_t>(zone);
while (auto drop = co_await drops)
{
  switch (drop->phase)
  {
  case vui::drop_phase_t::enter:
  case vui::drop_phase_t::over:
    zone.accept_drop(vui::by_keys(drop->allowed, drop->modifiers));
    break;
  case vui::drop_phase_t::drop:
    for (const auto &path : drop->data->paths)
      open(path);
    break;
  case vui::drop_phase_t::leave:
    break;
  }
}
```

| Field | Meaning |
| --- | --- |
| `position` | Where the pointer is, in window layout units. |
| `allowed` | What the dragging side allows. |
| `data` | What is dragged. Some window systems show it only on the drop; until then it is empty. |
| `action` | On `drop`: the one action to do. It is what the dragging side was told, from the answer given before the drop. |
| `source` | The input source the drag is over. |
| `from_here` | The drag began in this window. |

A view can show the answer: `zone.drop_answer()` is what the input source last answered.

### Choosing an action

<!-- from: src/vui/events.h -->
```cpp
constexpr bool has(drop_action_t set, drop_action_t action) noexcept
constexpr drop_action_t one_of(drop_action_t set) noexcept
constexpr drop_action_t by_keys(drop_action_t allowed, modifier_t modifiers) noexcept
```

| Function | Meaning |
| --- | --- |
| `has` | Whether a set holds an action. |
| `one_of` | One action from a set: move, else copy, else link. |
| `by_keys` | The action the held keys ask for, as on Windows: Ctrl copies, Shift moves, Ctrl+Shift or Alt links. With none held, `one_of(allowed)`. `none` if the keys ask for what the source does not allow. |

### Who finishes a move

- A `move` of **files** is the target's to do. The source is told it is done and deletes
  nothing.
- A `move` of **text** asks the source to delete what it dragged, when its drag ends with
  `dropped == move`.

### Formats from other programs

<!-- from: src/vui/ui/ui.h -->
```cpp
void take_formats(std::vector<std::string> names);
```

A member of `input_source_t`. It names the formats this input source wants from a drag another
program brings. Only named formats are read. Say it once, where the behaviour starts:

```cpp
zone.take_formats({"application/x-myapp-clip"});
```

A drag that began in this program arrives with everything it was started with, so it needs no
naming.

### Drags inside the window

[`run_config_t::system_drag`](run.md#run_config_t) decides who carries a drag. On, the window
system does, and other programs can take part. Off, the toolkit carries it inside the window
and Escape cancels it. Your code is the same either way.

## The window layer

A program without the toolkit uses the window's own functions. The toolkit's are built on
these.

<!-- from: src/vui/vui.h -->
```cpp
bool start_drag(drag_data_t data, drop_action_t allowed);
bool start_drag(std::vector<std::string> paths, drop_action_t allowed)
void accept_drop(drop_action_t action) noexcept;
void drop_formats(std::vector<std::string> names);
bool start_local_drag(drag_data_t data, const local_drag_t &options = {});
bool carries_window() const noexcept
```

| Member of `window_t` | Meaning |
| --- | --- |
| `start_drag` | Hands files, text or both to the window system to drag, while the left button is held. A `drag_end_event_t` says how it ended. False with no button held, and in the browser. |
| `accept_drop` | Answers a `drop_event_t`: what a drop here would do. It holds until the drag leaves or is dropped. |
| `drop_formats` | The names of the formats to read from what another program drags over the window. |
| `start_local_drag` | A drag among this program's own windows that no other program sees. It can carry a window along with the pointer: this is how a docked panel is moved. |
| `carries_window` | Whether a local drag can move a window with the pointer. False on Wayland without `xdg_toplevel_drag_v1`, and in the browser. |

### Window drop events

A window reports a drag over it, from another program or from this one, as the same
[`drop_event_t`](#drop_event_t). Subscribe to it like any [window event](events.md) and answer
with `accept_drop`. From a window `position` is in the window system's units, `source` is null
and `from_here` is false: those two are the toolkit's to fill in.

<!-- from: src/vui/events.h -->
```cpp
struct drag_end_event_t
{
  drop_action_t action = drop_action_t::none;
};
```

`drag_end_event_t` tells the window that started a drag how it ended.

### `local_drag_t`

<!-- from: src/vui/detail/core.h -->
```cpp
struct local_drag_t
{
  window_t *carry = nullptr;
  point_t grab;
};
```

`carry` is a window of this program that moves with the pointer for as long as the drag lasts,
and stays where it is let go. `grab` is where the pointer holds it, from the top left of its
content.

## Platform notes

- **Wayland** has no link action between programs.
- **The browser** cannot start a drag to other programs yet.
- [The drag and drop example](../examples/dragdrop.md) exercises every case on this page.
