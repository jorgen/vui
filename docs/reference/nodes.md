# Nodes

A view returns a tree of nodes. A node describes one thing to lay out and draw: a box, a row, a
line of text. Nodes are plain structs, made new each time a view runs and thrown away after.

`#include <vui/ui/ui.h>`, namespace `vui`

Build them with designated initializers and name only the fields you need:

```cpp
vui::box_t{.size = {120, 40}, .color = blue, .radius = 6, .children = {vui::text_t{.text = "Save"}}}
```

## `node_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct node_t : std::variant<box_t, row_t, column_t, mount_t, text_t, icon_t, at_t, polyline_t, spacer_t, heatmap_t, image_t, grid_t, canvas_t, texture_t>
```

Any one of the nodes below. Each converts to `node_t`, so a view returns whichever it likes and
`children` holds any mix.

## Common types

<!-- from: src/vui/ui/ui.h -->
```cpp
struct color_t
{
  float r = 0;
  float g = 0;
  float b = 0;
  float a = 1;
};

struct rect_t
{
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  bool contains(point_t p) const noexcept
};

struct vec2_t
{
  float x = 0;
  float y = 0;
};
```

A colour is sRGB, each part from 0 to 1, as a colour picker shows it. Alpha is not
premultiplied. Lengths are in layout units.

### `edges_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct edges_t
{
  int left = 0;
  int top = 0;
  int right = 0;
  int bottom = 0;
  constexpr edges_t(int all) noexcept // NOLINT(google-explicit-constructor)
  constexpr edges_t(int horizontal, int vertical) noexcept
  constexpr edges_t(int left_, int top_, int right_, int bottom_) noexcept
};
```

Space inside an edge. `.padding = 8` is all four sides, `{12, 6}` is horizontal then vertical,
and `{l, t, r, b}` names each.

### `align_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
enum class align_t : std::uint8_t
{
  start,
  center,
  end,
  baseline,
  stretch,
};
```

Where a child sits across the space it was given.

| Value | Meaning |
| --- | --- |
| `start`, `center`, `end` | At the left or top, in the middle, at the right or bottom. |
| `baseline` | In a row: line up the first line of text of each child. Elsewhere it means `start`. |
| `stretch` | Give the child the whole breadth. A box grows to it; a row or column lays its children out in it. |

## Layout

### `box_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct box_t
{
  extent_t size;
  color_t color;
  float radius = 0;
  float border_width = 0;
  color_t border_color = {0, 0, 0, 0};
  shadow_t shadow;
  event_ref_t events;
  std::optional<cursor_t> cursor;
  std::function<void()> on_press;
  float grow = 0;
  edges_t padding;
  align_t align_x = align_t::center;
  align_t align_y = align_t::center;
  bool clip = false;
  std::vector<node_t> children;
};
```

A rectangle. It is the one node that has a background, takes input and clips, so most things
are boxes.

| Field | Meaning |
| --- | --- |
| `size` | Its size. With children this is a minimum: the box grows to fit them and its padding. |
| `color` | The fill. The default is opaque black; use `{0, 0, 0, 0}` for none. |
| `radius` | Rounds the corners. |
| `border_width`, `border_color` | A border inside the edge. |
| `shadow` | A soft shadow under the box. |
| `events` | A [`input_source_t`](input.md#input_source_t): where input on this box goes. `.events = inc`. |
| `cursor` | The pointer's shape over the box. |
| `on_press` | A function to run when the box is pressed. Its component's view runs again after. For anything longer than one line, subscribe in `behave()`. |
| `grow` | In a row or column, the share of spare room this box takes. See [Sharing space](#sharing-space). |
| `padding` | Space between the edge and the children. |
| `align_x`, `align_y` | Where each child sits inside the padding. |
| `clip` | Draw and hit-test the children only inside the box. A clipping box does not grow to fit its children, so it is what a scrolling area is made of. |
| `children` | Drawn on the box. They overlap, so a box with several usually holds one row or column. |

<!-- from: src/vui/ui/ui.h -->
```cpp
struct shadow_t
{
  float x = 0;
  float y = 0;
  float blur = 0;
  color_t color = {0, 0, 0, 0};
};
```

The box's shape, moved by `x` and `y` and blurred. A shadow with a clear colour is not drawn.

### `row_t` and `column_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct row_t
{
  int gap = 0;
  align_t align = align_t::start;
  edges_t padding;
  float grow = 0;
  std::vector<node_t> children;
  bool shares = false;
};
```

A row places its children side by side, left to right. A column has the same fields and stacks
them top to bottom.

| Field | Meaning |
| --- | --- |
| `gap` | Space between children. |
| `align` | Where each child sits across the row: up and down in a row, left and right in a column. |
| `padding` | Space around all the children. |
| `grow` | Its own share of spare room, when it is a child of a row or column. |
| `shares` | Children that grow divide the whole length by their `grow`, whatever they hold. See below. |

### Sharing space

A row gives each child the width it needs. Room left over goes to the children with `grow`,
in proportion:

```cpp
vui::row_t{.children = {
   vui::box_t{.size = {80, 30}},               // 80 wide
   vui::box_t{.size = {0, 30}, .grow = 1},     // one third of what is left
   vui::box_t{.size = {0, 30}, .grow = 2},     // two thirds
}}
```

With `.shares = true` the growing children divide the row's whole length by `grow`, and what
each holds does not count. That is what two panes with a divider between them want. Give such a
child `clip`, or its contents decide its size after all.

### `spacer_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct spacer_t
{
  float grow = 1;
  extent_t size;
};
```

Empty space that grows. In a row it pushes what follows to the far end:

```cpp
vui::row_t{.children = {title, vui::spacer_t{}, close_button}}
```

### `grid_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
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
```

Children in `columns` columns of one width, filled row by row from the top left. A column is as
wide as the widest child, or an equal share of the grid's width if that is more. A row is as
tall as its tallest child. `align` places each child in its cell on both axes.

### `at_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct at_t
{
  float x = 0;
  float y = 0;
  std::vector<node_t> children;
};
```

Children at an offset from where the node is placed, overlapping each other. The offset may be
a fraction, so what is drawn moves smoothly. Use it to scroll content inside a clipping box and
to place things freely.

## Text and icons

### `text_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct text_t
{
  std::string text;
  float size = 14;
  color_t color = {1, 1, 1, 1};
  font_t font;
  bool tight = false;
  float advance = 0;
  font_style_t style = font_style_t::regular;
};
```

One line of text. It does not wrap; use a column of them for several lines, or a
[`text_edit_t`](widgets.md#text_edit_t).

| Field | Meaning |
| --- | --- |
| `text` | UTF-8. HarfBuzz shapes it, so ligatures, Arabic and Devanagari come out right. A line that mixes directions does not. |
| `size` | The font size in layout units. |
| `color` | The default is white. |
| `font` | Empty uses [`run_config_t::font`](run.md#run_config_t), else the system's UI font. |
| `tight` | Measure by the ink, not the line. A symbol centred on a button is then centred by what is seen. |
| `advance` | Above 0, a fixed grid: character n starts n advances in, and ligatures are off. For terminals and editors. Give it `font.metrics(size).advance`. |
| `style` | Regular, bold, italic or both. |

### `font_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
class font_t
{
public:
  static std::expected<font_t, std::string> from_file(const std::string &path, unsigned index = 0);
  static std::expected<font_t, std::string> from_memory(std::vector<std::byte> bytes, unsigned index = 0);
  static std::expected<font_t, std::string> system_default();
  static std::expected<font_t, std::string> system_monospace();

  metrics_t metrics(float size) const;
  cell_metrics_t cell_metrics(float size, float scale = 1) const;
  font_t styled(font_style_t style) const;
  font_style_t style() const noexcept;
  bool synthetic() const noexcept;
  bool has_glyph(char32_t codepoint) const;
};
```

A loaded TrueType or OpenType font. It is cheap to copy; load it once and keep it.

| Member | Meaning |
| --- | --- |
| `from_file`, `from_memory` | Load a font. `index` picks a face of a collection (`.ttc`). |
| `system_default` | The platform's UI font: Segoe UI on Windows, the system font on macOS, DejaVu Sans or a like font on Linux. |
| `system_monospace` | The platform's fixed-width font: Consolas, Menlo, DejaVu Sans Mono. |
| `metrics` | Ascent, descent, line gap and the advance of "0" at a size, and where an underline goes. |
| `cell_metrics` | One cell of a grid of this font, each measure a whole number of pixels at `scale`. What a terminal sizes its grid by. |
| `styled` | The bold or italic face of the same family. Where the family has none, FreeType emboldens or slants this one. |
| `synthetic` | Whether the style is made that way and is not the font's own. |
| `has_glyph` | Whether the font has a glyph for a code point. |

<!-- from: src/vui/ui/ui.h -->
```cpp
enum class font_style_t : std::uint8_t
{
  regular = 0,
  bold = 1,
  italic = 2,
  bold_italic = 3,
};
```

### `icon_t` and `path_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
class path_t
{
public:
  path_t &move_to(float x, float y);
  path_t &line_to(float x, float y);
  path_t &quad_to(float cx, float cy, float x, float y);
  path_t &cubic_to(float c1x, float c1y, float c2x, float c2y, float x, float y);
  path_t &close();
  bool even_odd = false;
};

struct icon_t
{
  std::shared_ptr<const path_t> path;
  float size = 16;
  color_t color = {1, 1, 1, 1};
};
```

A path is a vector shape in a unit square, with (0, 0) at the top left. An icon draws one
`size` units square, in one colour, as sharp as text at any scale.

```cpp
auto check = std::make_shared<vui::path_t>();
check->move_to(0.15f, 0.55f).line_to(0.4f, 0.8f).line_to(0.85f, 0.25f)
      .line_to(0.75f, 0.15f).line_to(0.4f, 0.6f).line_to(0.25f, 0.45f).close();

vui::icon_t{.path = check, .size = 16, .color = green}
```

Make each path once and share it. The renderer keeps the drawn shape by the path's address.

## Pictures and plots

### `image_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct image_data_t
{
  int width = 0;
  int height = 0;
  std::vector<std::uint8_t> rgba;
  std::uint64_t version = 0;
};

struct image_t
{
  extent_t size;
  std::shared_ptr<const image_data_t> data;
  float radius = 0;
  float opacity = 1;
};
```

Pixels drawn `size` units large. `rgba` holds `width * height` pixels of four bytes each, sRGB
with straight alpha, rows from the top. vui decodes no image files; bring the pixels.

The image is sent to the GPU once and found again by the data's address. After changing `rgba`,
add one to `version` so it is sent again. An image over 4094 pixels on a side is not drawn.

### `heatmap_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct heatmap_data_t
{
  int columns = 0;
  int rows = 0;
  std::vector<float> values;
  std::uint64_t version = 0;
};

struct heatmap_t
{
  extent_t size;
  std::shared_ptr<const heatmap_data_t> data;
  float low = 0;
  float high = 1;
  float opacity = 1;
};
```

A grid of values drawn as colours, from dark blue at `low` to yellow at `high`: a spectrogram, an
occupancy map. Each cell is a sharp rectangle at any size. As with an image, add one to
`version` after changing `values`.

### `polyline_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct polyline_t
{
  extent_t size;
  std::vector<vec2_t> points;
  float width = 1.5f;
  color_t color = {1, 1, 1, 1};
  color_t fill = {0, 0, 0, 0};
  float marker = 0;
};
```

A line through `points`, measured from the top left of `size`. It is how to draw a chart.

| Field | Meaning |
| --- | --- |
| `size` | The room it takes in layout. |
| `width` | The line's width. 0 draws no line. |
| `color` | Draw lines opaque: a see-through line darkens where its segments meet. |
| `fill` | With alpha above 0, fills between the line and the bottom of `size`: an area chart. |
| `marker` | Above 0, a round dot of that diameter at each point. With `width` 0, a scatter plot. |

### `canvas_t` and `paint_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
class paint_t
{
public:
  std::uint16_t font(const font_t &font, float size)
  void rect(float x, float y, float width, float height, color_t color)
  void glyph(std::uint16_t font, float x, float baseline, char32_t codepoint, color_t color)
  void text(std::uint16_t font, float x, float baseline, std::string_view text, float advance, color_t color);
  void line(line_style_t style, float x, float y, float width, float thickness, color_t color)
  void reserve(std::size_t commands)
  void clear() noexcept
};

struct canvas_t
{
  extent_t size;
  std::shared_ptr<const paint_t> paint;
};
```

A canvas draws a list of rectangles, glyphs and lines that you place yourself. Use it for what
has too many pieces for a node each: the cells of a terminal, a hex view, a piano roll. Nothing
in it is laid out or shaped.

```cpp
auto paint = std::make_shared<vui::paint_t>();
const auto mono = paint->font(font, 14);
paint->rect(0, 0, 200, 20, background);
paint->text(mono, 4, 15, "ready", cell_width, ink);

vui::canvas_t{.size = {200, 20}, .paint = paint}
```

Every edge lands on a whole pixel, so two rectangles that share an edge show no seam. Keep the
`paint_t` while it is unchanged: a canvas shown again with the same paint costs nothing.
`size` is the room the canvas takes; the paint is not cut to it, so put it in a clipping box if
it can spill.

<!-- from: src/vui/ui/ui.h -->
```cpp
enum class line_style_t : std::uint8_t
{
  solid,
  double_line,
  curly,
  dotted,
  dashed,
};
```

[The cells example](../examples/cells.md) draws a terminal grid this way.

### `texture_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct texture_t
{
  extent_t size;
  native_texture_t texture;
  texture_region_t source;
  float radius = 0;
  float opacity = 1;
};
```

A texture that your own GPU code draws into, shown `size` units large: a 3D view, a video frame.
The toolkit and your code must share a device. [Your own GPU code](run.md#your-own-gpu-code) says
how.

## Other nodes

`mount_t` shows a child component: see [Components](components.md#mounting-children) and
[Mounts](mounts.md). `dock_t` is covered under [Dockable panels](mounts.md#dockable-panels).
