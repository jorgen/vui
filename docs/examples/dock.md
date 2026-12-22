# Dockable panels

Four panels around a document. Drag a panel's tab to take it out into a window of its own, to
put it beside another panel or among its tabs, or to stand it on a side of the document.

![Four panels around a document, each under a tab](../img/dock.png)

| | |
| --- | --- |
| Source | [`examples/ui_dock.cpp`](../../examples/ui_dock.cpp) |
| Run | `./build/vui_ui_dock` |

A double click on a tab takes the panel out, and another puts it back. Closing a floating
window sends its panels home. "Reset layout" sends everything home.

## A panel is any component

<!-- from: examples/ui_dock.cpp -->
```cpp
struct app_t
{
  files_t files;
  document_t document;
  console_t console;
  counter_t inspector{.what = "Inspected"};
  counter_t notes{.what = "Notes"};
  vui::button_t reset;
```

The panels are ordinary components: a list of files, a console and two counters. Nothing in
them knows about docking.

## Mount it dockable

<!-- from: examples/ui_dock.cpp -->
```cpp
vui::row_t middle{.align = vui::align_t::stretch, .grow = 1};
middle.children.push_back(vui::mount(files).dockable({.title = "Files"}));
// The document has the room the panels leave, and shares it with the ones dropped on it.
middle.children.push_back(vui::box_t{.color = {0, 0, 0, 0}, .grow = 1, .align_x = vui::align_t::stretch, .align_y = vui::align_t::stretch, .children = {vui::mount(document).dock_space()}});
middle.children.push_back(vui::mount(inspector).dockable({.title = "Inspector"}));
```

`.dockable({.title = ...})` is all it takes to make a child a panel. The toolkit draws the tab,
follows the drag, shows where the panel can be dropped, makes the floating window and moves the
panel into it.

`.dock_space()` marks the document as what panels are docked around. It sits in a box that
grows, so it has the room the panels leave.

Where a panel is mounted is its home. A home whose panel is elsewhere takes no room.

## Panels keep running

<!-- from: examples/ui_dock.cpp -->
```cpp
vui::behaviour_t behave(vui::scope_t &scope)
{
  ++started;
  auto beats = vui::every(scope, 400ms);
  while (co_await beats)
  {
    ++ticks;
    // Asked each time: the window is another one once the panel has been taken out.
    window = &scope.window();
    lines.push_back("[" + std::to_string(ticks) + "] still running");
    if (lines.size() > 64)
      lines.erase(lines.begin());
  }
}
```

The console writes a line every 400 ms. Drag it out, hide it behind another tab, bring it
back: the lines keep coming and the numbers do not skip. Moving a panel does not unmount it, so
its behaviour and its state carry on.

The comment marks the one thing to watch. `scope.window()` is a different window once the panel
floats, so ask for it each time and do not keep it.

## A look of its own

<!-- from: examples/ui_dock.cpp -->
```cpp
vui::dock_style_t log_tabs()
{
  vui::dock_style_t style;
  style.strip = {0.09f, 0.11f, 0.15f, 1};
  style.tab_shown = {0.15f, 0.19f, 0.27f, 1};
  style.tab_hovered = {0.12f, 0.15f, 0.21f, 1};
  style.text_shown = {0.78f, 0.89f, 1.0f, 1};
  style.font = vui::monospace_font();
  style.font_style = vui::font_style_t::bold;
  style.padding = {14, 6, 14, 6};
  style.line = {0.35f, 0.65f, 1.0f, 1};
  style.line_width = 2;
  return style;
}
```

The two bottom panels pass this style. What a style leaves unset is the theme's, as on the two
panels above them.

## Reset from code

<!-- from: examples/ui_dock.cpp -->
```cpp
auto presses = vui::subscribe<vui::press_event_t>(reset.press);
while (co_await presses)
{
  vui::redock(scope, files);
  vui::redock(scope, inspector);
  vui::redock(scope, console);
  vui::redock(scope, notes);
}
```

`vui::redock` puts a panel back in its home from wherever it is. `vui::undock` and `vui::docked`
do and ask the rest.

## Read more

- [Dockable panels](../reference/mounts.md#dockable-panels): `dockable`, `dock_space`, styles.
- [`docked`, `undock` and `redock`](../reference/mounts.md#docked-undock-and-redock).
- [`window_config_t::owner`](../reference/window.md#window_config_t): what a floating panel's
  window is.
