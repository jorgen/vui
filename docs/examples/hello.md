# The smallest program

A window with one component in it: two boxes to press and a count.

![The smallest program: a red box, a green box and a count](../img/hello.png)

| | |
| --- | --- |
| Source | [`examples/ui_hello.cpp`](../../examples/ui_hello.cpp) |
| Run | `./build/vui_ui_hello` |

[Get started](../start.md) reads this program line by line. This page is the short form.

## The component

<!-- from: examples/ui_hello.cpp -->
```cpp
struct counter_t
{
  int count = 0;
  vui::input_source_t inc, dec;

  vui::node_t view() const
  {
    return vui::row_t{.gap = 8,
                      .align = vui::align_t::center,
                      .padding = 16,
                      .children = {
                        vui::box_t{.size = {60, 60}, .color = dec.held() ? dark_red : red, .radius = 8, .events = dec},
                        vui::box_t{.size = {60, 60}, .color = inc.held() ? dark_green : green, .radius = 8, .events = inc},
                        vui::text_t{.text = "count: " + std::to_string(count), .size = 16},
                      }};
  }

  vui::behaviour_t behave(vui::scope_t &)
  {
    auto presses = vui::subscribe<vui::press_event_t>(inc, dec);
    while (auto press = co_await presses)
      count += press->source == &inc ? 1 : -1;
  }
};
```

Three things to see:

- **The state is plain members.** `count` is an `int`. Nothing wraps it and nothing watches it.
- **The view only describes.** It returns a row of two boxes and a text, built from the members
  as they are now.
- **The behaviour is a loop.** It waits for a press, changes `count`, and waits again. Waking up
  is what makes the toolkit run the view again.

## Main

<!-- from: examples/ui_hello.cpp -->
```cpp
auto display = vui::display_t::open(loop);
if (!display)
  co_return 1;
auto window = vui::window_t::create(*display, {.title = "hello", .size = {480, 200}});
if (!window)
  co_return 1;
auto closing = [](vui::window_t &window) -> vio::task_t<void> {
  auto requests = window.subscribe<vui::close_request_t>();
  co_await requests;
  window.close();
}(*window);
co_await vui::run(*window, counter_t{});
co_await std::move(closing);
```

Open a display, open a window, and run the component in it. The `closing` task closes the
window when the user asks, and that ends `vui::run`.

## Try

- Add a third box that sets the count to zero. It needs an input source, a box and one more branch
  in the loop.
- Replace `dec.held()` with `dec.hovered()` and move the pointer over the box.

## Read more

- [Components](../reference/components.md): views, behaviours and scopes.
- [`box_t`](../reference/nodes.md#box_t), [`row_t`](../reference/nodes.md#row_t-and-column_t)
  and [`text_t`](../reference/nodes.md#text_t).
- [`input_source_t`](../reference/input.md#input_source_t) and
  [`vui::subscribe`](../reference/input.md#vuisubscribe).
