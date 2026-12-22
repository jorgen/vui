# Widgets

A settings form: checkboxes, comboboxes and buttons, and under it four buttons that open file
dialogs.

![A settings form with checkboxes, comboboxes and buttons](../img/widgets.png)

| | |
| --- | --- |
| Source | [`examples/ui_widgets.cpp`](../../examples/ui_widgets.cpp) |
| Run | `./build/vui_ui_widgets` |

<a class="run" href="https://jorgen.github.io/vui/vui_ui_widgets.html">Run it in the browser</a>

Tab moves between the widgets, Space presses, and the arrows work a combobox.

## Values in the form, widgets beside them

<!-- from: examples/ui_widgets.cpp -->
```cpp
struct form_t
{
  // The values.
  bool notify = true;
  bool autosave = false;
  bool advanced = false;
  bool beta = false;
  int quality = 2;
  int fruit = -1;
  int theme = 0;
  bool drawn_dialog = false;
  std::string status = "Nothing changed yet.";

  // The widgets that show them.
  vui::checkbox_t notify_box, autosave_box, advanced_box, beta_box;
  vui::combobox_t quality_box, fruit_box, theme_box;
  vui::button_t save, reset, remove;
```

Every value is a plain member of the form. The widgets hold none of them.

## Down as props

<!-- from: examples/ui_widgets.cpp -->
```cpp
vui::mount(notify_box, {.label = "Notify me when a render finishes", .checked = notify}),
vui::mount(autosave_box, {.label = "Save automatically", .checked = autosave}),
vui::mount(advanced_box, {.label = "Show advanced settings", .checked = advanced}),
vui::mount(beta_box, {.label = "Beta features (needs advanced)", .checked = beta, .enabled = advanced}),
```

The view mounts each widget with the value it shows. The last line shows why this is handy:
"Beta features" is enabled only while `advanced` is true, and that takes no code but the prop.

## Up as events

<!-- from: examples/ui_widgets.cpp -->
```cpp
auto toggles = vui::subscribe<vui::toggle_event_t>(notify_box.changed, autosave_box.changed, advanced_box.changed, beta_box.changed);
auto selections = vui::subscribe<vui::select_event_t>(quality_box.changed, fruit_box.changed, theme_box.changed);
auto presses = vui::subscribe<vui::press_event_t>(save.press, reset.press, remove.press);
auto events = vui::merge(scope, toggles, selections, presses);
while (auto event = co_await events)
{
  if (event->index() == 0)
  {
    const auto &toggle = std::get<0>(*event);
    if (toggle.source == &notify_box)
      notify = toggle.checked;
```

One behaviour hears every widget. There is one subscription for each kind of event, and
`vui::merge` waits for whichever comes first. Each event names its `source`, so the form knows
which value to change.

"Reset" then needs no widget code at all. It assigns the members, and the next view shows them:

<!-- from: examples/ui_widgets.cpp -->
```cpp
notify = true;
autosave = false;
advanced = false;
beta = false;
quality = 2;
fruit = -1;
theme = 0;
status = "Reset to the defaults.";
```

## File dialogs

<!-- from: examples/ui_widgets.cpp -->
```cpp
vui::behaviour_t ask(vui::scope_t &scope, vui::file_dialog_t options)
{
  auto paths = co_await vui::file_dialog(scope.window(), std::move(options), !drawn_dialog);
  if (!paths)
    status = "No dialog: " + paths.error().msg;
  else if (paths->empty())
    status = "Cancelled.";
```

A file dialog is one `co_await`. Each is spawned as a behaviour of its own, so the form keeps
answering while the dialog is open:

<!-- from: examples/ui_widgets.cpp -->
```cpp
scope.spawn(ask(scope, {.mode = vui::file_dialog_mode_t::save, .name = "settings.txt", .filters = filters}));
```

Tick "Draw the dialog in vui" to see the dialog the toolkit draws where the window system has
none.

## Read more

- [Widgets](../reference/widgets.md): each widget's props and events.
- [`vui::merge`](../reference/input.md#vuimerge).
- [`vui::file_dialog`](../reference/widgets.md#vuifile_dialog) and
  [`file_dialog_t`](../reference/window.md#file_dialog_t).
