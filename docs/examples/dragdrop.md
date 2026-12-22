# Drag and drop

Everything drag and drop can do in the toolkit, a panel for each case.

![Panels of chips, drop zones, a list to reorder, files and text](../img/dragdrop.png)

| | |
| --- | --- |
| Source | [`examples/ui_dragdrop.cpp`](../../examples/ui_dragdrop.cpp) |
| Run | `./build/vui_ui_dragdrop` |

| Panel | What it shows |
| --- | --- |
| Chips and drop zones | Zones that take copy only, move only, link only, an answer picked by the keys, and a drop on the left half only. A move takes the chip off the tray. |
| Reorder | A list reordered by dragging its rows, with a marker where the row would go. |
| Files | Paths dropped from the file manager, and three files to drag out to it. |
| Text | Text dragged out to other programs and dropped in from them. |
| Clipped, scrolled | Chips in a scrolled tray, which start their drag on the press itself. |
| Event log | Every drag event as it happens. |

Run it with `--two` for a second window on the same state, to drag between two windows of one
program.

## The source side

A drag starts from a `drag_event_t`. The example waits until the pointer has moved five units
with the button down, so that a click is not a drag:

<!-- from: examples/ui_dragdrop.cpp -->
```cpp
if (drag.phase == vui::drag_phase_t::begin)
{
  pressed_at = drag.position;
  started = false;
  if (kind != flight_t::scrolled)
    continue;
}
```

<!-- from: examples/ui_dragdrop.cpp -->
```cpp
if (started || (kind != flight_t::scrolled && std::hypot(drag.position.x - pressed_at.x, drag.position.y - pressed_at.y) < 5))
  continue;
started = true;
```

Then one call hands the data to the window system:

<!-- from: examples/ui_dragdrop.cpp -->
```cpp
const bool started = vui::start_drag(scope, std::move(data), allowed);
```

`data` is a `vui::drag_data_t`: paths, text, an object of the program's own, or bytes under a
name of its choosing. `allowed` is what the target may do with it.

When the drag ends, the same input source gets its `end`, with what the target did:

<!-- from: examples/ui_dragdrop.cpp -->
```cpp
void ended(const flight_t &flight, drop_action_t result)
{
  if (result == drop_action_t::move)
  {
    if (flight.kind == flight_t::chip)
      std::erase(model->tray, flight.index);
```

A move of text is the source's to finish. Here it takes the chip off the tray.

## The target side

Every zone is an input source, and one subscription hears them all:

<!-- from: examples/ui_dragdrop.cpp -->
```cpp
auto drops = vui::subscribe<vui::drop_event_t>(zones);
```

While something is dragged over a zone, the zone answers with what a drop would do:

<!-- from: examples/ui_dragdrop.cpp -->
```cpp
case vui::drop_phase_t::enter:
case vui::drop_phase_t::over:
{
  const auto answer = answer_for(z, e);
  zones[std::size_t(z)].accept_drop(answer);
```

`answer_for` is where the zones differ. The copy-only zone answers `copy` if the source allows
it and `none` if not. The keys zone asks `by_keys`. The half zone looks at where the pointer
is:

<!-- from: examples/ui_dragdrop.cpp -->
```cpp
return e.position.x < box.x + box.width / 2 ? by_keys(e.modifiers, e.allowed) : drop_action_t::none;
```

The answer may change with every `over`, so a zone can accept on one part of itself and refuse
on another. The window system shows the user the matching cursor.

On the drop, the zone does what the event's `action` says:

<!-- from: examples/ui_dragdrop.cpp -->
```cpp
case vui::drop_phase_t::drop:
{
  // The action the dragging side was told (G95): not the zone's answer now, which may have
  // changed on seeing the drop's own keys.
  const auto action = e.action;
```

## The same code for every kind of drag

The zones do not ask where a drag came from. A chip from this window, a chip from the second
window and text from another program all arrive as the same `drop_event_t`. `from_here` tells
them apart for a target that cares.

Run with `--carried` and the toolkit carries drags inside the window, with the window system
left out. Nothing else in the program changes.

## Without the toolkit

[`examples/drop_echo.cpp`](../../examples/drop_echo.cpp) does the same at the window layer and
prints every event. It is the short way to see what the window system sends.

## Read more

- [Drag and drop](../reference/drag-and-drop.md): both sides, actions, formats.
- [`drag_event_t`](../reference/input.md#drag_event_t).
