# Text

Two line edits, a text editor to type notes into, and a log that a timer and a command line
write to.

![Line edits above a notes editor and a log](../img/text.png)

| | |
| --- | --- |
| Source | [`examples/ui_text.cpp`](../../examples/ui_text.cpp) |
| Run | `./build/vui_ui_text` |

## Line edits are controlled

<!-- from: examples/ui_text.cpp -->
```cpp
struct console_t
{
  std::string host = "localhost";
  std::string port = "8080";
  std::string command;
  int ticks = 0;

  vui::line_edit_t host_edit, port_edit, command_edit;
```

The text of each field is a `std::string` in the component. The field shows what it is given:

<!-- from: examples/ui_text.cpp -->
```cpp
.children = {field("Host", vui::mount(host_edit, {.text = host, .placeholder = "name or address", .columns = 28})),
             field("Port", vui::mount(port_edit, {.text = port, .columns = 6})),
```

Each keystroke sends `changed` with the text the edit would make. The component decides whether
to take it:

<!-- from: examples/ui_text.cpp -->
```cpp
const auto &edit = std::get<0>(*event);
if (edit.source == &host_edit)
  host = edit.text;
else if (edit.source == &command_edit)
  command = edit.text;
else if (edit.text.size() <= 5 && edit.text.find_first_not_of("0123456789") == std::string::npos)
  port = edit.text;
```

The last branch is the whole of "the port takes only digits". An edit that adds a letter is not
applied, so the field goes on showing the old text. No validator, no mask.

## A text editor holds its own text

<!-- from: examples/ui_text.cpp -->
```cpp
vui::text_edit_t notes{"Notes go here.\nType, select with the mouse or Shift and the arrows,\nand Ctrl+C, Ctrl+X, Ctrl+V."};
vui::text_edit_t log;
```

A document is too large to pass down as props and compare each frame. So a `text_edit_t` keeps
its text, and the component reads and changes it through member functions.

## A log

<!-- from: examples/ui_text.cpp -->
```cpp
filling(vui::mount(log, {.read_only = true, .columns = 40, .rows = 8, .follow = true, .max_lines = 5000})),
```

Three props make an editor a log. `read_only` stops edits but leaves selecting and copying.
`follow` keeps the view at the end as lines arrive, until the user scrolls up. `max_lines`
drops the oldest lines.

Writing to it is one call:

<!-- from: examples/ui_text.cpp -->
```cpp
if (submit.source == &command_edit)
{
  log.append_line(scope, "> " + command);
  command.clear();
}
```

Enter in the command field sends `submitted`. The line goes to the log, and clearing `command`
empties the field, because the field shows `command`.

## Filling the window

<!-- from: examples/ui_text.cpp -->
```cpp
vui::node_t filling(vui::node_t child)
{
  return vui::box_t{.color = {0, 0, 0, 0}, .grow = 1, .align_x = vui::align_t::stretch, .align_y = vui::align_t::stretch, .children = {std::move(child)}};
}
```

A box that grows and stretches its child gives the child all the room there is. The two editors
are wrapped in it, so they share the window's width and take its height. Resize the window to
see it.

## Read more

- [`line_edit_t`](../reference/widgets.md#line_edit_t) and
  [`text_edit_t`](../reference/widgets.md#text_edit_t).
- [`label`](../reference/widgets.md#label).
- [Sharing space](../reference/nodes.md#sharing-space).
