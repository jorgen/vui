# A plain window

The window layer with no toolkit: a window, a GL context, and one coroutine for each thing the
program waits for.

| | |
| --- | --- |
| Source | [`examples/hello_window.cpp`](../../examples/hello_window.cpp) |
| Run | `./build/vui_hello` |

The window fills with a colour that changes over time. A click shifts the hue, typed text is
printed, and Escape or the close button ends the program.

## Drawing

<!-- from: examples/hello_window.cpp -->
```cpp
vio::task_t<void> draw(vui::window_t &window, state_t &state, int frame_limit)
{
  auto context = vui::gl_context_t::create(window, {.major = 3, .minor = 2});
  if (!context)
  {
    std::fprintf(stderr, "no OpenGL: %s\n", context.error().msg.c_str());
    state.done = true;
    co_return;
  }
  auto viewport = context->proc<void (*)(int, int, int, int)>("glViewport");
  auto clear_color = context->proc<void (*)(float, float, float, float)>("glClearColor");
  auto clear = context->proc<void (*)(unsigned)>("glClear");
  while (auto frame = co_await window.frame())
  {
    context->make_current();
    viewport(0, 0, frame->framebuffer.width, frame->framebuffer.height);
    const float t = static_cast<float>(frame->time_ns % 6'000'000'000) / 6e9f;
    clear_color(0.5f + 0.5f * std::sin(6.283f * (t + state.hue)), 0.3f, 0.6f, 1);
    clear(0x4000);
    context->swap_buffers();
```

`co_await window.frame()` returns once per display refresh. The frame says how large the
framebuffer is and what time it is due, which is all an animation needs. The loop ends when the
window closes.

`context->proc` loads three GL functions by name, so the example needs no GL loader.

## Input

Each kind of input has its own coroutine and its own subscription:

<!-- from: examples/hello_window.cpp -->
```cpp
vio::task_t<void> read_keys(vui::window_t &window, state_t &state)
{
  auto keys = window.subscribe<vui::key_event_t, vui::text_event_t>();
  while (auto event = co_await keys)
  {
    if (auto *key = std::get_if<vui::key_event_t>(&*event); key && key->pressed && key->key == vui::key_t::escape)
      state.done = true;
    else if (auto *text = std::get_if<vui::text_event_t>(&*event))
      std::printf("typed %s\n", text->text.c_str());
  }
}

vio::task_t<void> read_clicks(vui::window_t &window, state_t &state)
{
  auto buttons = window.subscribe<vui::pointer_button_event_t>();
  while (auto button = co_await buttons)
  {
    if (button->pressed)
      state.hue += 0.25f;
  }
}
```

`read_keys` subscribes to two types, so it gets a `std::variant` and the two stay in order.
`read_clicks` subscribes to one and gets the event itself.

Neither loop has a flag to stop it. A subscription yields `std::nullopt` when the window has
closed, and the `while` ends.

## Running them together

<!-- from: examples/hello_window.cpp -->
```cpp
state_t state;
auto drawing = draw(*window, state, frame_limit);
auto keys = read_keys(*window, state);
auto clicks = read_clicks(*window, state);
auto sizes = follow_size(*window);
auto closing = [](vui::window_t &window, state_t &state) -> vio::task_t<void> {
  auto requests = window.subscribe<vui::close_request_t>();
  if (co_await requests)
    state.done = true;
}(*window, state);
while (!state.done)
  co_await vio::sleep(loop, 50ms);
window->close();
co_await std::move(drawing);
co_await std::move(keys);
```

A vio task starts running when it is called. So five coroutines run side by side on one thread,
sharing `state` with no lock. When one of them sets `done`, `main` closes the window, every loop
ends, and `main` awaits each task so that none outlives the window.

## Read more

- [Window](../reference/window.md): frames and subscriptions.
- [Window events](../reference/events.md): what each subscription yields.
- [Graphics](../reference/graphics.md): the GL context, and Vulkan, Metal and Direct3D 12.
