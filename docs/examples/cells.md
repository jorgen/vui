# Cells

A grid of styled cells, drawn the way a terminal draws them: colours, bold and italic, every
kind of underline, glyphs from fallback fonts, a selection and a blinking cursor.

![A terminal-like grid of coloured, styled cells](../img/cells.png)

| | |
| --- | --- |
| Source | [`examples/ui_cells.cpp`](../../examples/ui_cells.cpp) |
| Run | `./build/vui_ui_cells` |

<a class="run" href="https://jorgen.github.io/vui/vui_ui_cells.html">Run it in the browser</a>

A grid of a few thousand cells is too many for a node each. This example draws them all on one
[canvas](../reference/nodes.md#canvas_t-and-paint_t).

## Size the grid by the font

<!-- from: examples/ui_cells.cpp -->
```cpp
void repaint(float scale)
{
  cell = font.cell_metrics(font_size, scale);
  cells = paint(grid, font, cell);
}
```

`cell_metrics` gives one cell of the font: its width, height and baseline, each a whole number
of pixels at the window's scale. Cells sized this way meet edge to edge with no seam.

## Paint in three passes

<!-- from: examples/ui_cells.cpp -->
```cpp
std::shared_ptr<const vui::paint_t> paint(const grid_t &grid, const vui::font_t &font, const vui::font_t::cell_metrics_t &cell)
{
  auto paint = std::make_shared<vui::paint_t>();
  paint->reserve(grid.cells.size() * 2);
  std::uint16_t faces[4];
  for (int i = 0; i < 4; ++i)
    faces[i] = paint->font(font.styled(vui::font_style_t(i)), font_size);
```

A `paint_t` is a list of things to draw. The function first registers the four faces of the
font, then adds every background, then every glyph, then every underline:

<!-- from: examples/ui_cells.cpp -->
```cpp
paint->rect(x, y, cell.width, cell.height, c.style.bg);
```

<!-- from: examples/ui_cells.cpp -->
```cpp
paint->glyph(faces[int(c.style.face)], x, y + cell.baseline, c.cp, c.style.fg);
```

<!-- from: examples/ui_cells.cpp -->
```cpp
paint->line(c.style.underline_style, x, y + cell.underline, cell.width, cell.underline_thickness, c.style.underline_color.a > 0 ? c.style.underline_color : c.style.fg);
```

Backgrounds go first so that a glyph's tail is never covered by the row below.

## Keep the paint

<!-- from: examples/ui_cells.cpp -->
```cpp
vui::node_t view() const
{
  auto cursor = std::make_shared<vui::paint_t>();
  if (cursor_on)
    cursor->rect(cell.width * 21, cell.height * 17, cell.width, cell.height, {0.85f, 0.86f, 0.88f, 0.85f});
```

The grid's paint is built once and kept in the member `cells`. The view hands the same pointer
to the canvas each time, and a canvas given the same paint again costs nothing.

The cursor is a second canvas over the first, with a paint of one rectangle. It blinks twice a
second, and each blink rebuilds only that.

<!-- from: examples/ui_cells.cpp -->
```cpp
.children = {vui::box_t{.color = {0, 0, 0, 0}, .children = {vui::canvas_t{size, cells}, vui::canvas_t{size, cursor}}}}},
```

## Raw input

<!-- from: examples/ui_cells.cpp -->
```cpp
vui::input_source_t input{vui::raw_input};
```

A terminal wants every key, Tab included, and every mouse button. An input source made with
`vui::raw_input` gets them:

<!-- from: examples/ui_cells.cpp -->
```cpp
auto blink = vui::every(scope, 530ms);
auto keys = vui::subscribe<vui::typing_event_t>(input);
auto mice = vui::subscribe<vui::mouse_event_t>(input);
auto wheels = vui::subscribe<vui::wheel_event_t>(input);
auto events = vui::merge(scope, blink, keys, mice, wheels);
```

The example prints each event on its status line.

## Follow the scale

<!-- from: examples/ui_cells.cpp -->
```cpp
if (scope.scale() != scale)
{
  scale = scope.scale();
  repaint(scale);
}
```

Move the window to a display with another scale and a cell is a different number of pixels.
The paint is then built again.

## Read more

- [`canvas_t` and `paint_t`](../reference/nodes.md#canvas_t-and-paint_t).
- [`font_t`](../reference/nodes.md#font_t): `cell_metrics` and `styled`.
- [Keyboard focus](../reference/input.md#keyboard-focus) and
  [`mouse_event_t`](../reference/input.md#mouse_event_t).
