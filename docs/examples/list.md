# A list

Rows that come and go. Each row counts its own presses and can run a job. The list selects a
row, adds rows at the top and removes any of them.

![A list of three rows, each with its own count and buttons](../img/list.png)

| | |
| --- | --- |
| Source | [`examples/ui_list.cpp`](../../examples/ui_list.cpp) |
| Run | `./build/vui_ui_list` |

It shows four things: children whose number changes, props, a job with a result, and a child
scope that cancels the job.

## A row is a component

<!-- from: examples/ui_list.cpp -->
```cpp
struct row_t
{
  struct props_t
  {
    bool selected = false;
    friend bool operator==(const props_t &, const props_t &) = default;
  };
  props_t props;

  int number = 0;
  int count = 0;
  std::string status;
  vui::input_source_t select, inc, dec, work, remove;
```

A row has its own state, `count` and `status`, which no one else needs. Whether it is selected
is not its own to decide: the list knows, and tells the row through `props`.

## The list holds them

<!-- from: examples/ui_list.cpp -->
```cpp
struct app_t
{
  vui::list_t<row_t> rows;
  vui::input_source_t add;
  int next = 1;
  const row_t *selected = nullptr;

  vui::node_t view() const
  {
    std::vector<vui::node_t> children;
    for (std::size_t i = 0; i < rows.size(); ++i)
      children.push_back(rows.mount(i, row_t::props_t{.selected = &rows[i] == selected}));
```

`vui::list_t` keeps each row at one address for its whole life. That address is the row's
identity, so a row keeps its count when rows are added above it or removed around it. There are
no keys.

`rows.mount(i, props)` puts a row in the view and hands it its props. Only the rows whose
`selected` changed run their view again.

## Who listens to what

A row listens to its own `+`, `-` and `work`. The list listens to each row's label and its `x`,
because selecting and removing are the list's business:

<!-- from: examples/ui_list.cpp -->
```cpp
vui::behaviour_t watch_row(vui::scope_t &, row_t &row)
{
  auto presses = vui::subscribe<vui::press_event_t>(row.select, row.remove);
  while (auto press = co_await presses)
  {
    if (press->source == &row.select)
    {
      selected = &row;
      continue;
    }
    if (selected == &row)
      selected = nullptr;
    break;
  }
  rows.erase(row);
}
```

The list spawns one `watch_row` for each row it adds. Two components subscribing to input sources
of the same row is fine: each subscription has its own queue.

`rows.erase(row)` unmounts the row. Its behaviour stops at its next `co_await`, and the row is
freed once that has happened.

## A job that can be cancelled

<!-- from: examples/ui_list.cpp -->
```cpp
static vui::job_t<int> crunch(vui::scope_t &scope, row_t &row)
{
  int total = 0;
  for (int step = 1; step <= 3; ++step)
  {
    row.status = "working " + std::to_string(step) + "/3";
    if (!co_await vio::sleep(scope.loop(), 400ms, scope.token()))
      co_return total;
    total += step * row.number;
  }
  co_return total;
}
```

`crunch` stands in for real work: three steps with a wait between them. It passes
`scope.token()` to the wait, so cancelling the scope ends the wait at once.

The row runs it in a child scope:

<!-- from: examples/ui_list.cpp -->
```cpp
vui::scope_t sub(scope);
auto result = sub.spawn(crunch(sub, *this));
auto value = co_await result;
co_await sub.join();
status = value ? "done: " + std::to_string(*value) : "cancelled";
```

`co_await result` yields the job's value, or `std::nullopt` if it was cancelled. Press `work`
and then `x` on the same row: the row is unmounted, its scope is cancelled, the child scope
with it, and the job stops mid-step.

## Layout

Each row stretches to the window's width, and a spacer pushes its buttons to the right edge:

<!-- from: examples/ui_list.cpp -->
```cpp
vui::text_t{.text = status, .size = 14, .color = accent},
vui::spacer_t{},
button(dec, "\xE2\x88\x92"),
```

## Read more

- [`list_t`](../reference/components.md#list_t) and [props](../reference/components.md#props).
- [Scopes](../reference/components.md#scopes): jobs, child scopes, cancelling.
- [`spacer_t`](../reference/nodes.md#spacer_t) and [sharing space](../reference/nodes.md#sharing-space).
