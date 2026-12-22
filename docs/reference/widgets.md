# Widgets

The controls a form is made of. Each is an ordinary [component](components.md), written with
nothing that your own components cannot use.

`#include <vui/ui/widgets.h>`, namespace `vui`

## How widgets work

A widget does not hold its value. The parent holds it, passes it down as
[props](components.md#props), and applies the change the widget asks for:

```cpp
struct settings_t
{
  bool notify = true;                  // the value lives here
  vui::checkbox_t notify_box;

  vui::node_t view() const
  {
    return vui::mount(notify_box, {.label = "Notify me", .checked = notify});
  }

  vui::behaviour_t behave(vui::scope_t &)
  {
    auto changes = vui::subscribe<vui::toggle_event_t>(notify_box.changed);
    while (auto change = co_await changes)
      notify = change->checked;        // apply it, or do not
  }
};
```

So the value is in one place. To set it from code, assign the member. To refuse a change, do not
apply it: a field that takes only digits ignores the edits that add anything else.

A widget keeps only what no parent cares about: whether its menu is open, where its caret is.

Every widget event has a `source`, the widget that sent it, so one subscription can serve many:

<!-- from: examples/ui_widgets.cpp -->
```cpp
auto toggles = vui::subscribe<vui::toggle_event_t>(notify_box.changed, autosave_box.changed, advanced_box.changed, beta_box.changed);
```

## `label`

<!-- from: src/vui/ui/widgets.h -->
```cpp
struct label_props_t
{
  std::string text;
  bool muted = false;
  bool monospace = false;
  bool enabled = true;
  float size = 0;
  color_t color{0, 0, 0, 0};
};

node_t label(label_props_t props);
node_t label(std::string text);
```

Text that is only read, in the theme's colours. Each line of `text` is a line of the label. It
has no state, so it is a function and not a component:

```cpp
vui::label("Name")
vui::label({.text = "3 files", .muted = true})
```

| Field | Meaning |
| --- | --- |
| `muted` | The theme's quieter colour, for what is secondary. |
| `monospace` | The fixed-width font: a path, a column of numbers. |
| `size` | 0 for the theme's size. |
| `color` | With alpha above 0, this colour and not the theme's. |

## `button_t`

<!-- from: src/vui/ui/widgets.h -->
```cpp
class button_t
{
public:
  struct props_t
  {
    std::string label;
    bool primary = false;
    bool enabled = true;
  };
  props_t props;
  input_source_t press{focusable};
  node_t view() const;
};
```

A push button. Subscribe to its `press`. It takes focus, and Space presses it. `primary` gives
it the accent colour: the button a dialog expects you to press.

```cpp
vui::button_t save;

// in view():
vui::mount(save, {.label = "Save", .primary = true})

// in behave():
auto presses = vui::subscribe<vui::press_event_t>(save.press);
while (co_await presses)
  write_file();
```

## `checkbox_t`

<!-- from: src/vui/ui/widgets.h -->
```cpp
struct toggle_event_t
{
  const checkbox_t *source = nullptr;
  bool checked = false;
};

class checkbox_t
{
public:
  struct props_t
  {
    std::string label;
    bool checked = false;
    bool enabled = true;
  };
  props_t props;
  event_source_t<toggle_event_t> changed;
};
```

A box that is ticked or not, with a label that is part of what is pressed. A press sends
`changed` with the opposite of `checked`.

## `combobox_t`

<!-- from: src/vui/ui/widgets.h -->
```cpp
struct select_event_t
{
  const combobox_t *source = nullptr;
  std::size_t index = 0;
};

class combobox_t
{
public:
  struct props_t
  {
    std::vector<std::string> options;
    int selected = -1;
    std::string placeholder;
    bool enabled = true;
  };
  props_t props;
  event_source_t<select_event_t> changed;
  bool open() const noexcept
};
```

One of a list of strings, picked from a menu that opens under it. `selected` is the index
shown; -1 shows `placeholder`. It is as wide as its widest option, so it keeps its size as the
choice changes.

<!-- from: examples/ui_widgets.cpp -->
```cpp
line("Favourite fruit", vui::mount(fruit_box, {.options = fruits, .selected = fruit, .placeholder = "Pick one"})),
```

Keys: Space, Enter or Alt+Down open it. Up and Down move through the options, open or closed.
Enter or Space picks. Escape and Tab close.

## `line_edit_t`

<!-- from: src/vui/ui/widgets.h -->
```cpp
struct line_edit_event_t
{
  const line_edit_t *source = nullptr;
  std::string text;
};

class line_edit_t
{
public:
  struct props_t
  {
    std::string text;
    std::string placeholder;
    int columns = 20;
    bool enabled = true;
    bool read_only = false;
  };
  props_t props;
  event_source_t<line_edit_event_t> changed;
  event_source_t<line_edit_event_t> submitted;

  const input_source_t &field() const noexcept
  std::size_t caret() const noexcept
  void select_all() noexcept
  void select(std::size_t from, std::size_t to) noexcept
};
```

One line of editable text. Each edit sends `changed` with the text it would make; apply it and
the field shows it. Enter sends `submitted`.

```cpp
std::string name;
vui::line_edit_t name_edit;

// in view():
vui::mount(name_edit, {.text = name, .placeholder = "Your name"})

// in behave():
auto edits = vui::subscribe<vui::line_edit_event_t>(name_edit.changed);
while (auto edit = co_await edits)
  name = edit->text;
```

| Member | Meaning |
| --- | --- |
| `placeholder` | Shown dimmed while the text is empty. |
| `columns` | Its width in characters when nothing gives it more room. |
| `field()` | Its input source, for [`vui::request_focus`](input.md#vuirequest_focus). |
| `caret()` | The caret's byte offset in the text. |
| `select_all()` | Select the whole text when it is next shown, so typing replaces it. |
| `select(from, to)` | Select a byte range: a file's name without its extension, say. |

Keys: the arrows, Home and End; Ctrl (Alt on macOS) to move by word; Shift to select; Backspace
and Delete; Ctrl+A; Ctrl or Cmd with C, X and V. A double click selects a word.

## `text_edit_t`

<!-- from: src/vui/ui/widgets.h -->
```cpp
class text_edit_t
{
public:
  struct props_t
  {
    bool read_only = false;
    bool enabled = true;
    int columns = 60;
    int rows = 12;
    bool follow = false;
    std::size_t max_lines = 0;
  };
  props_t props;
  event_source_t<text_edit_event_t> changed;

  text_edit_t() = default;
  explicit text_edit_t(std::string_view text);

  std::string text() const
  std::size_t line_count() const noexcept
  const std::string &line(std::size_t index) const
  std::string selected_text() const

  void set_text(scope_t &scope, std::string_view text);
  void append(scope_t &scope, std::string_view text);
  void append_line(scope_t &scope, std::string_view line);
  void clear(scope_t &scope);
};
```

Many lines of text in the fixed-width font, scrolled both ways: an input pane, or a log.

This is the one widget that holds its own value. A document copied down as props and compared
each frame would cost as much as the document. So the parent reads the text with `text()` and
`line()`, and changes it with `set_text`, `append`, `append_line` and `clear`. Those take the
scope of the behaviour that calls them. A user's edit sends `changed`.

| Prop | Meaning |
| --- | --- |
| `read_only` | The user can select and copy but not edit. |
| `columns`, `rows` | Its size in characters when nothing gives it more room. In a box that stretches its children it fills the box. |
| `follow` | While scrolled to the end, stay there as lines arrive. Scrolling up stops it; scrolling back to the end starts it again. |
| `max_lines` | Drop the oldest lines past this many. 0 keeps all. |

A log is `{.read_only = true, .follow = true, .max_lines = 5000}` and a call to `append_line`
for each line. [The text example](../examples/text.md) has one.

## `context_menu_t`

<!-- from: src/vui/ui/widgets.h -->
```cpp
struct menu_item_t
{
  enum class kind_t : std::uint8_t
  {
    item,
    separator,
    header,
    submenu,
  };
  std::string label;
  std::string detail;
  bool enabled = true;
  kind_t kind = kind_t::item;
  std::vector<menu_item_t> items;
};

struct menu_choice_t
{
  const context_menu_t *source = nullptr;
  std::size_t index = 0;
  std::size_t sub = top;
  static constexpr std::size_t top = std::size_t(-1);
};

class context_menu_t
{
public:
  struct props_t
  {
    std::vector<menu_item_t> items;
  };
  props_t props;
  event_source_t<menu_choice_t> chosen;
  input_source_t dismiss;
  bool key(const key_event_t &event, scope_t &scope);
};
```

A menu that opens where the parent places it, over everything else. The parent decides when it
is open: it mounts the menu at the pointer on a
[`context_event_t`](input.md#context_event_t), and stops mounting it on `chosen` or on a press
on `dismiss`, which is everywhere outside the menu.

```cpp
std::optional<vui::point_t> menu_at;
vui::context_menu_t menu;

// in view(), last among the children of the outermost box:
if (menu_at)
  nodes.push_back(vui::at_t{.x = float(menu_at->x), .y = float(menu_at->y),
                            .children = {vui::mount(menu, {.items = items}).on_top(menu.dismiss)}});
```

| Item field | Meaning |
| --- | --- |
| `label` | The row's text. |
| `detail` | Shown at the right, quieter: a shortcut. |
| `kind` | An item, a thin rule between groups, a quiet title over a group, or a row that opens `items` beside it. Submenus go one level deep. |

`menu_choice_t::index` is the row chosen. For a row in a submenu, `index` is the submenu's row
and `sub` the row within it; otherwise `sub` is `top`.

The menu does not take focus from what opened it. Hand it the keys that component receives
while the menu is open: `key()` returns true if it used one.

## `drawer_t`

<!-- from: src/vui/ui/widgets.h -->
```cpp
struct drawer_event_t
{
  const drawer_t *source = nullptr;
  bool open = true;
  int width = 0;
};

class drawer_t
{
public:
  struct props_t
  {
    mount_t content;
    bool open = true;
    int width = 320;
    int height = 0;
    int min_width = 160;
    int max_width = 0;
    color_t color{0, 0, 0, 0};
  };
  props_t props;
  event_source_t<drawer_event_t> changed;
  float edge() const noexcept;
};
```

A panel over the left edge of a box, which slides out of the way and back: the controls beside
a picture, a sidebar. Its content is another component of the parent's, passed as a mount. A
handle shuts and opens it, and its edge is dragged to change its width. Both ask through
`changed`, and the parent applies `open` and `width`.

```cpp
vui::box_t{.size = {1, 1}, .events = area, .grow = 1,
           .align_x = vui::align_t::start, .align_y = vui::align_t::start, .clip = true,
           .children = {picture,
                        vui::mount(drawer, {.content = vui::mount(controls), .open = open, .width = width,
                                            .height = area.laid_out().height})}}
```

Put it last in a box that clips and places its children at its top left. It is drawn over what
comes before it and takes the pointer there. `edge()` is where the panel's edge is now, for
what you place beside it.

## File dialogs

### `vui::file_dialog`

<!-- from: src/vui/ui/widgets.h -->
```cpp
vio::task_t<std::expected<std::vector<std::string>, vio::error_t>> file_dialog(vui::window_t &parent, vui::file_dialog_t options, bool native = true);
```

Asks the user for a file or folder. It shows the window system's own dialog where there is one,
and otherwise one the toolkit draws, in a window of its own. Awaiting it yields the chosen
paths, or none if the user cancelled. The options are a
[`file_dialog_t`](window.md#file_dialog_t).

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

Spawn it as a behaviour of its own, as here, and the rest of the component keeps answering
while the dialog is open. `native = false` goes straight to the drawn dialog.

### `file_picker_t`

<!-- from: src/vui/ui/widgets.h -->
```cpp
struct file_chosen_event_t
{
  const file_picker_t *source = nullptr;
  std::vector<std::string> paths;
};

class file_picker_t
{
public:
  using props_t = vui::file_dialog_t;
  props_t props;
  event_source_t<file_chosen_event_t> chosen;
};
```

The dialog the toolkit draws, as a component, for a program that wants it inside its own
window. Its props are the dialog's options, read when it is mounted. It answers once through
`chosen`; no paths means it was cancelled.

## Theme

<!-- from: src/vui/ui/widgets.h -->
```cpp
const theme_t &theme() noexcept;
const font_t &monospace_font();
```

`theme()` is the colours and sizes every widget draws with: `text`, `text_muted`, `control`,
`accent`, `border`, `field`, `menu`, `text_size`, `radius` and more. Read it to make your own
components match. There is one dark theme, and it cannot yet be changed.

`monospace_font()` is the fixed-width font the text widgets use.
