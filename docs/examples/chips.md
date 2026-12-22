# 200,000 chips

A scene of 200,000 chips to zoom and pan. Each chip can be moved, selected and renamed. Zoomed
in, a chip shows a die, pins and a label.

![A field of coloured chips, zoomed out](../img/chips.png)

| | |
| --- | --- |
| Source | [`examples/ui_chips.cpp`](../../examples/ui_chips.cpp) |
| Run | `./build/vui_ui_chips` |

<a class="run" href="https://jorgen.github.io/vui/vui_ui_chips.html">Run it in the browser</a>

Scroll to zoom about the pointer. Drag the background to pan and a chip to move it. Click a
chip and type to change its label.

This example is a stress test. It shows how to keep a frame cheap when the scene is large and
little of it changes.

## Tiles, not chips

A component per chip would be 200,000 components. The chips are plain data instead, grouped in
400 tiles of 500. Each tile is one component:

<!-- from: examples/ui_chips.cpp -->
```cpp
struct tile_t
{
  struct props_t
  {
    float zoom = 1;
    std::uint64_t version = 0;
    std::uint32_t selected = 0; // a chip id, 0 for none (ids start at 1)
    friend bool operator==(const props_t &, const props_t &) = default;
  };
  props_t props;
  std::vector<chip_t> chips;
```

The props say everything that can change how a tile looks: the zoom it is laid out at, a
version that its chips bump when they change, and which chip is selected. If none of the three
changed, the tile's view does not run.

## Lazy and scaled

<!-- from: examples/ui_chips.cpp -->
```cpp
placed.push_back(vui::at_t{.x = (tile.origin_x - hang_x) * zoom, .y = (tile.origin_y - hang_y) * zoom, .children = {vui::mount(tile, props).lazy(tile_t::box(level)).scaled(zoom / level)}});
```

This one line carries the design.

**`.lazy(size)`** tells the toolkit how large a tile is and lets it decide which tiles are in
view. A tile's view runs when the tile comes into view, and what it made is let go of when the
tile is well out of view. The scene never asks which tiles are visible.

**`.scaled(factor)`** draws the tile at a zoom it was not laid out at. Tiles are laid out only
at steps:

<!-- from: examples/ui_chips.cpp -->
```cpp
static float layout_zoom(float z)
{
  return std::exp2(std::round(std::log2(z) * 2) / 2);
}
```

The steps are a factor of the square root of two apart. Between two steps the GPU scales what
is already there, and no view runs.

So:

| When you | What runs |
| --- | --- |
| pan | The views of tiles that come into view. The rest only move. |
| zoom within a step | Nothing. The GPU scales. |
| zoom across a step | The views of the tiles in view. |
| move or edit a chip | The view of its tile. |
| do nothing | Nothing. No frame is drawn. |

## Detail by zoom

A tile's view draws each chip with as much detail as the zoom can show: a plain box when small,
then pins and a die, then a label, then small print.

<!-- from: examples/ui_chips.cpp -->
```cpp
if (z >= 2.5f)
  die.children.push_back(vui::text_t{.text = shown(chip), .size = 1.35f * z, .color = ink});
```

This is why text disappears as you zoom out. The view decides, by an ordinary `if`.

## Input from the window

<!-- from: examples/ui_chips.cpp -->
```cpp
auto events = scope.window().subscribe<vui::pointer_button_event_t, vui::scroll_event_t, vui::key_event_t, vui::text_event_t>();
```

An input source per chip would cost too much, so the scene reads the window's own events and finds
the chip under the pointer itself. `scope.to_logical` turns the event's position into layout
units.

It subscribes to pointer moves only while a button is held. Each event a behaviour receives
wakes it and runs its view, so the scene does not listen to a pointer that only crosses the
window.

## Measure it

Run `vui_ui_chips --bench` for five workloads and what each frame cost. The bar at the top
shows the same figures live, from
[`run_config_t::on_stats`](../reference/run.md#frame_stats_t).

## Read more

- [Lazy children](../reference/mounts.md#lazy-children) and [Scaled](../reference/mounts.md#scaled).
- [What a frame costs](../model.md#what-a-frame-costs).
- [`frame_stats_t`](../reference/run.md#frame_stats_t).
