# Mounts

[`vui::mount`](components.md#vuimount) returns a `mount_t`: a child component in its parent's view.
Four members change how the child is shown. Each returns the mount, so they chain onto the call.

`#include <vui/ui/ui.h>`, namespace `vui`

<!-- from: src/vui/ui/ui.h -->
```cpp
mount_t lazy(extent_t size) &&
mount_t dockable(dock_t settings = {}) &&
mount_t dock_space() &&
mount_t scaled(float factor) &&
mount_t on_top(const input_source_t *dismiss_ = nullptr) &&
mount_t on_top(const input_source_t &dismiss_) &&
```

| Call | What it does |
| --- | --- |
| [`vui::mount(child).scaled(2)`](#scaled) | Draws the child at another size: zoom. |
| [`vui::mount(menu).on_top(close)`](#popups) | Shows the child over everything else: a popup. |
| [`vui::mount(page).lazy({800, 1100})`](#lazy-children) | Makes the child only when it comes into view. |
| [`vui::mount(panel).dockable({.title = "Log"})`](#dockable-panels) | Makes the child a panel the user can move and float. |

## Scaled

```cpp
vui::mount(page).scaled(zoom)
```

Draws the child `factor` times its size without laying it out again. The GPU does the scaling:
boxes, corners, borders and lines grow, and hit testing and the room the child takes in its
parent follow.

The child's view does not run when the factor changes, so a zoom gesture costs almost nothing.

Text is the exception. A glyph keeps the pixel size it was laid out at and moves with its place,
so text stays sharp but does not grow. A child with text is therefore laid out again at steps of
the zoom and scaled between them. [The chips example](../examples/chips.md) zooms 400 tiles of chips
this way.

## Popups

```cpp
vui::at_t{.x = menu_x, .y = menu_y, .children = {vui::mount(menu).on_top(close)}}
```

A popup is placed where the parent puts it but takes no room there. It is drawn after everything
else, takes input first, and is moved to stay inside the window.

`on_top` takes an optional input source. With one, a press anywhere outside the popup goes to that
input source and not to what lies under it. That is how a menu closes:

```cpp
vui::input_source_t close;

// in behave():
auto outside = vui::subscribe<vui::press_event_t>(close);
while (co_await outside)
  menu_open = false;
```

Mount the popup only while it is open. The widgets that pop up,
[`combobox_t`](widgets.md#combobox_t) and [`context_menu_t`](widgets.md#context_menu_t), do
this for you.

## Lazy children

```cpp
vui::mount(page).lazy({800, 1100})
```

A lazy child's view does not run, and nothing of it is laid out or drawn, until the place its
parent gave it comes into view. Once that place is well out of view again, what the view made
is let go of, and whatever it mounted is unmounted.

The parent cannot ask a child for its size without running its view, so you give the size: the
`extent_t` passed to `lazy`. The child has that size whatever its view returns.

The child's own behaviours run for as long as it is mounted, in view or not. Only its view
waits.

<!-- from: examples/ui_tree.cpp -->
```cpp
auto row = vui::mount(rows[i], row_t::props_t{hot ? hot_cell : -1, hot ? value : 0});
if (shown->lazy)
  nodes.push_back(std::move(row).lazy({int(rows[i].cells.size()) * cell_width, shown->cell_height}));
```

With this, 100,000 mounted rows cost what the few hundred in view cost.

### `in_view`

<!-- from: src/vui/ui/ui.h -->
```cpp
template <typename C>
concept has_in_view = requires(C &c) {
  { c.in_view } -> std::same_as<rect_t &>;
};
```

One lazy child can also make only the part of itself that is in view. Give it a member
`vui::rect_t in_view`. Before its view runs, the toolkit sets the member to the part of the child
that is in view, with half a view's worth around it, in the child's own units.

```cpp
struct long_list_t
{
  vui::rect_t in_view;
  std::vector<std::string> names;

  vui::node_t view() const
  {
    const int first = std::max(0, in_view.y / row_height);
    const int last = std::min(int(names.size()), (in_view.y + in_view.height) / row_height + 1);
    std::vector<vui::node_t> rows;
    for (int i = first; i < last; ++i)
      rows.push_back(vui::at_t{.y = float(i * row_height), .children = {vui::text_t{.text = names[i]}}});
    return vui::at_t{.children = std::move(rows)};
  }
};

// in the parent's view:
vui::mount(list).lazy({400, int(list.names.size()) * row_height})
```

The view runs again only when what is in view leaves the part it was last given. Scrolling by
less than that moves what was made and runs nothing.

## Dockable panels

```cpp
vui::mount(inspector).dockable({.title = "Inspector"})
```

A dockable child is a panel. It is shown under a tab with its title, and the user drags the tab
to:

- take the panel out into a window of its own,
- drop it on another panel, beside it or as a tab among its tabs,
- drop it on a side of a dock space.

A double click on the tab takes the panel out, and puts it back. The panel's behaviours run on
through all of it: moving a panel unmounts nothing.

Where the parent mounts the panel is its home. While the panel is elsewhere its home takes no
room, and the panel returns there when its floating window is closed.

### `dock_space`

```cpp
vui::box_t{.grow = 1, .children = {vui::mount(document).dock_space()}}
```

Marks a child as what panels are docked around, as the document is in an editor. It stays where
it is mounted and has no tab. A panel dropped on one of its sides stands on that side with a
divider to drag, and the child has the room that is left. Mount it in a box that grows.

<!-- from: examples/ui_dock.cpp -->
```cpp
vui::row_t middle{.align = vui::align_t::stretch, .grow = 1};
middle.children.push_back(vui::mount(files).dockable({.title = "Files"}));
middle.children.push_back(vui::box_t{.color = {0, 0, 0, 0}, .grow = 1, .align_x = vui::align_t::stretch, .align_y = vui::align_t::stretch, .children = {vui::mount(document).dock_space()}});
middle.children.push_back(vui::mount(inspector).dockable({.title = "Inspector"}));
```

### `dock_t` and `dock_style_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct dock_style_t
{
  color_t strip{0, 0, 0, 0};
  color_t tab_shown{0, 0, 0, 0};
  color_t tab_hovered{0, 0, 0, 0};
  color_t tab_dragged{0, 0, 0, 0};
  color_t tab{0, 0, 0, 0};
  color_t text_shown{0, 0, 0, 0};
  color_t text{0, 0, 0, 0};
  float text_size = 0;
  font_t font;
  font_style_t font_style = font_style_t::regular;
  edges_t padding{10, 5, 10, 5};
  float radius = 0;
  color_t line{0, 0, 0, 0};
  int line_width = 0;
};

struct dock_t
{
  std::string title;
  dock_style_t style;
  bool space = false;
};
```

`title` is on the panel's tab, and is the title of the window it floats in. `style` sets how
the tab and its strip are drawn. A colour with no alpha, or a size of 0, means the
[theme's](widgets.md#theme).

| Field | Meaning |
| --- | --- |
| `strip` | The strip behind the tabs. |
| `tab_shown`, `tab_hovered`, `tab_dragged`, `tab` | A tab's fill: of the panel shown, under the pointer, while dragged, and any other. |
| `text_shown`, `text` | The title's colour on the shown panel's tab and on the others. |
| `text_size`, `font`, `font_style` | The title's type. |
| `padding`, `radius` | The room around the title and the tab's corners. |
| `line`, `line_width` | A line along the bottom of the shown panel's tab. 0 for none. |

### `docked`, `undock` and `redock`

<!-- from: src/vui/ui/ui.h -->
```cpp
enum class docked_t : std::uint8_t
{
  none,
  home,
  elsewhere,
  floating,
};

template <component C>
docked_t docked(scope_t &scope, const C &child) noexcept

template <component C>
bool undock(scope_t &scope, const C &child)

template <component C>
void redock(scope_t &scope, const C &child)
```

For a behaviour to ask and to act as the user would. Any component's scope will do.

| Function | Meaning |
| --- | --- |
| `docked` | Where the panel is: `none` if it is not a panel, `home` where its parent mounts it, `elsewhere` in another panel's place, `floating` in a window of its own. |
| `undock` | Takes the panel out into its own window. False if it is not a panel, floats already, or no window can be made. |
| `redock` | Puts the panel back in its home: what a "reset layout" command does for each panel. |

[The dock example](../examples/dock.md) shows all of it.
