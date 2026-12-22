# Components

A component is a struct with a `view()`. This page covers what a component is made of, how one
shows another, and how long each lives.

`#include <vui/ui/ui.h>`, namespace `vui`

## What a component is

<!-- from: src/vui/ui/ui.h -->
```cpp
template <typename C>
concept component = requires(const C &c) {
  { c.view() } -> std::convertible_to<node_t>;
};

template <typename C>
concept has_behaviour = requires(C &c, scope_t &scope) {
  { c.behave(scope) } -> std::same_as<behaviour_t>;
};
```

Any struct with a `const` member function `view()` that returns a [`node_t`](nodes.md) is a
component. There is no base class and nothing to register. `behave()` is optional.

```cpp
struct greeting_t
{
  std::string name = "world";

  vui::node_t view() const
  {
    return vui::text_t{.text = "hello, " + name, .size = 18};
  }
};
```

### `view()`

Returns what the component shows now, built from its members. It is `const` and must have no
side effects: the toolkit calls it when the component changed, and may call it at other times.

### `behave()`

<!-- from: src/vui/ui/ui.h -->
```cpp
class behaviour_t
```

A coroutine that returns `vui::behaviour_t` and takes a `vui::scope_t &`. The toolkit starts it
when the component is mounted. It waits for events and changes members:

```cpp
vui::behaviour_t behave(vui::scope_t &)
{
  auto presses = vui::subscribe<vui::press_event_t>(button);
  while (co_await presses)
    ++count;
}
```

**Each time a behaviour wakes from a `co_await`, its component's view runs again** before the
next frame. That is how a change reaches the screen. A behaviour may await anything on the event
loop: a [toolkit event](input.md), a timer, a socket, a file.

When the component is unmounted, the pending `co_await` ends and the coroutine stops there. Its
local variables are destroyed as usual, so clean up with destructors.

## Mounting children

### `vui::mount`

<!-- from: src/vui/ui/ui.h -->
```cpp
template <component C>
mount_t mount(const C &child) noexcept
```

Puts a child component in a view. The child is a member of the parent:

```cpp
struct page_t
{
  greeting_t greeting;
  counter_t counter;

  vui::node_t view() const
  {
    return vui::column_t{.gap = 12, .children = {vui::mount(greeting), vui::mount(counter)}};
  }
};
```

The child's address is its identity. While the parent's view keeps mounting the same member,
the child keeps its state and its behaviour keeps running. When a view no longer mounts it, the
child is unmounted: its scope is cancelled and its behaviours end. Mounted again, it starts
anew.

So a child must stay where it is for as long as it is mounted. Members and
[`list_t`](#list_t) items do. An element of a `std::vector` that grows does not.

A [`mount_t`](mounts.md) can also be scaled, shown on top as a popup, made lazily, or docked.

### Props

<!-- from: src/vui/ui/ui.h -->
```cpp
template <typename C>
concept has_props = component<C> && requires(C &c, const typename C::props_t &p) {
  c.props = p;
  { c.props == p } -> std::convertible_to<bool>;
};

template <has_props C>
mount_t mount(const C &child, typename C::props_t props)
```

Props are how a parent hands data to a child. The child declares a `props_t` with `operator==`
and a member named `props`:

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
```

The parent passes them when it mounts the child:

<!-- from: examples/ui_list.cpp -->
```cpp
children.push_back(rows.mount(i, row_t::props_t{.selected = &rows[i] == selected}));
```

The toolkit compares the new props with the ones the child has. If they differ it stores them
and runs the child's view again. If they are equal the child costs nothing, however often the
parent's view runs.

### Events up: `event_source_t` and `emit`

<!-- from: src/vui/ui/ui.h -->
```cpp
template <typename E>
using event_source_t = detail::source_t<E>;

template <typename E>
void emit(event_source_t<E> &source, const E &event, scope_t &scope)
```

A child tells its parent something by sending an event. The child has a source as a public
member and emits from its behaviour:

```cpp
struct stepper_t
{
  vui::event_source_t<int> stepped;       // the parent subscribes to this
  vui::input_source_t up, down;

  vui::behaviour_t behave(vui::scope_t &scope)
  {
    auto presses = vui::subscribe<vui::press_event_t>(up, down);
    while (auto press = co_await presses)
      vui::emit(stepped, press->source == &up ? 1 : -1, scope);
  }
  // ...
};
```

The parent subscribes as it does to anything else:

```cpp
auto steps = vui::subscribe<int>(stepper.stepped);
while (auto step = co_await steps)
  value += *step;
```

The event type can be any type. The [widgets](widgets.md) are built this way.

### Shared children

<!-- from: src/vui/ui/ui.h -->
```cpp
template <component C>
mount_t mount(const std::shared_ptr<C> &child)

template <has_props C>
mount_t mount(const std::shared_ptr<C> &child, typename C::props_t props)
```

Mounts a child the parent holds by `std::shared_ptr`. The mount shares ownership, so the child
lives until its behaviours have ended even if the parent drops it first. Use it for a child the
parent makes when it is needed, such as a popup.

## `list_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
template <component T>
class list_t
{
public:
  template <typename... A>
  T &emplace_back(A &&...args)
  template <typename... A>
  T &emplace(std::size_t index, A &&...args)
  void erase(const T &item)
  void erase_at(std::size_t index)
  void clear() noexcept
  void move(std::size_t from, std::size_t to)

  std::size_t size() const noexcept
  bool empty() const noexcept
  T &operator[](std::size_t i) noexcept
  std::size_t index_of(const T &item) const noexcept

  mount_t mount(std::size_t index) const
  mount_t mount(std::size_t index, P &&props) const
  std::vector<node_t> mount_all() const
};
```

A list of child components whose number changes. Each item stays at one address for its whole
life, so it keeps its state and its behaviours however the list around it changes. There are no
keys to invent.

```cpp
vui::list_t<row_t> rows;

vui::node_t view() const
{
  return vui::column_t{.gap = 6, .children = rows.mount_all()};
}
```

| Member | Meaning |
| --- | --- |
| `emplace_back`, `emplace` | Make an item at the end or at `index`. Returns it. |
| `erase`, `erase_at`, `clear` | Remove items. An item's behaviours end, and it is freed once they have stopped, a frame or so later. |
| `move` | Move an item to another place. No view runs but the parent's. |
| `index_of` | An item's index, or `size()` if it is not in the list. |
| `mount`, `mount_all` | One item or every item, for a view. Use these and not `vui::mount(item)`: they keep an erased item alive until its behaviours have stopped. |

The list also iterates: `for (auto &row : rows)`. [The list example](../examples/list.md) uses
all of it.

## Scopes

### `scope_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
class scope_t
{
public:
  explicit scope_t(scope_t &parent);

  void spawn(behaviour_t behaviour);
  template <typename T>
  spawned_t<T> spawn(job_t<T> job)
  void cancel();
  join_awaitable_t join() noexcept
  void invalidate() noexcept;

  vio::event_loop_t &loop() const noexcept;
  vui::window_t &window() const noexcept;
  point_t to_logical(point_t position) const noexcept;
  extent_t viewport() const noexcept;
  float scale() const noexcept;

  vio::cancellation_t *token() noexcept
  bool cancelled() const noexcept
  template <typename Reader>
  vio::registration_t bind(Reader &reader)
  std::size_t running() const noexcept
};
```

The lifetime of a mounted component. `behave()` receives it. Everything the component runs, runs
in its scope, and unmounting the component cancels the scope.

| Member | Meaning |
| --- | --- |
| `spawn` | Start another behaviour in this scope. It runs to its first `co_await` before `spawn` returns, and it belongs to the scope, not to the caller. |
| `cancel` | End everything running in the scope. Each behaviour stops at its next `co_await`. |
| `join` | Awaited: resolves when nothing runs in the scope. |
| `invalidate` | Run this component's view again before the next frame. A behaviour that wakes does this already; call it for a change made where none woke. |
| `loop` | The event loop, for vio operations. |
| `window` | The window the component is in, for what the toolkit does not wrap. |
| `to_logical` | A position from a [window event](events.md) in layout units. |
| `viewport` | The window's size in layout units, as of the last frame. |
| `scale` | Framebuffer pixels per layout unit. |
| `token` | Pass it to a vio operation, and unmounting cancels the operation. |
| `bind` | For a vio reader, which takes no token: cancels the reader when the scope is cancelled. Keep what it returns for as long as you await the reader. |
| `cancelled` | Whether the scope has been cancelled. |

A cancelled scope refuses every await but `join()`. A behaviour cannot outlive its component by
accident.

### Several behaviours

A component with two things to wait for spawns a second behaviour:

```cpp
vui::behaviour_t behave(vui::scope_t &scope)
{
  scope.spawn(watch_clock(scope));

  auto presses = vui::subscribe<vui::press_event_t>(button);
  while (co_await presses)
    ++count;
}

vui::behaviour_t watch_clock(vui::scope_t &scope)
{
  auto ticks = vui::every(scope, std::chrono::seconds(1));
  while (co_await ticks)
    ++seconds;
}
```

[`vui::merge`](input.md#vuimerge) is the other way: one behaviour that waits for either.

### Jobs: `job_t` and `spawned_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
template <typename T>
class job_t

template <typename T>
class spawned_t
```

A job is a behaviour with a result. Write it as a coroutine that returns `vui::job_t<T>`. `spawn`
returns a `spawned_t<T>`, and awaiting that yields `std::optional<T>`: the result, or
`std::nullopt` if the scope was cancelled first.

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

### Child scopes

<!-- from: src/vui/ui/ui.h -->
```cpp
explicit scope_t(scope_t &parent);
```

A child scope is for work shorter than the component's life: something the user can cancel
without unmounting anything. It is cancelled with its parent, or on its own by `cancel()`.

<!-- from: examples/ui_list.cpp -->
```cpp
vui::scope_t sub(scope);
auto result = sub.spawn(crunch(sub, *this));
auto value = co_await result;
co_await sub.join();
status = value ? "done: " + std::to_string(*value) : "cancelled";
```

Always `co_await sub.join()` before the child scope goes out of scope. What runs in it holds it.

## Rebuilding from outside

### `vui::invalidate`

<!-- from: src/vui/ui/ui.h -->
```cpp
template <component C>
void invalidate(scope_t &scope, const C &component)
```

Runs `component`'s view again before the next frame. It is for state changed from outside the
component, where no behaviour of its own woke up: a parent that appends to a child's text, say.
It does nothing if the component is not mounted.

You seldom need it. A component that changes its own state in its own behaviour never does.
