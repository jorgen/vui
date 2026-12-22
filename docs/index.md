<!-- class: hero -->

# vui

vui gives a C++ program windows, input and a UI toolkit. It runs on the
[vio](https://github.com/jorgen/vio) event loop, the loop that already serves the program's
sockets, timers and files. A window is one more thing a coroutine awaits.

<ul class="tiles">
<li><a href="start.md"><strong>Get started</strong><span>Build vui, open a window and show a component in it.</span></a></li>
<li><a href="model.md"><strong>How vui works</strong><span>The few ideas the rest is built from, on one page.</span></a></li>
<li><a href="examples/index.md"><strong>Examples</strong><span>The programs in the repository, each taken apart.</span></a></li>
<li><a href="reference/index.md"><strong>Reference</strong><span>The types and functions, by what you use them for.</span></a></li>
</ul>

## Two layers

vui is two libraries. Use the first alone, or both.

| Library | Header | What it is |
| --- | --- | --- |
| `vui::vui` | `<vui/vui.h>` | Windows and input on X11, Wayland, Win32, Cocoa and the web. You draw with your own GL, Vulkan, Metal or Direct3D code. |
| `vui::ui` | `<vui/ui/ui.h>` | A toolkit on top: components, layout, text, widgets and a renderer. |

## What a program looks like

A component is a struct. Its members are its state, `view()` says what it shows, and `behave()` is
a coroutine that waits for events and changes the state.

<!-- from: examples/ui_hello.cpp -->
```cpp
struct counter_t
{
  int count = 0;
  ui::input_source_t inc, dec;

  ui::node_t view() const
  {
    return ui::row_t{.gap = 8,
                     .align = ui::align_t::center,
                     .padding = 16,
                     .children = {
                       ui::box_t{.size = {60, 60}, .color = dec.held() ? dark_red : red, .radius = 8, .events = dec},
                       ui::box_t{.size = {60, 60}, .color = inc.held() ? dark_green : green, .radius = 8, .events = inc},
                       ui::text_t{.text = "count: " + std::to_string(count), .size = 16},
                     }};
  }

  ui::behaviour_t behave(ui::scope_t &)
  {
    auto presses = ui::subscribe<ui::press_event_t>(inc, dec);
    while (auto press = co_await presses)
      count += press->source == &inc ? 1 : -1;
  }
};
```

`behave()` runs on the event loop like any other coroutine. Between two presses it can await a
timer, a DNS lookup or an HTTPS request, with no second thread and no lock.
[Get started](start.md) builds and runs this program.

## Status

vui is young and its API still changes. The window layer runs on all four window systems and in
the browser. The toolkit draws with Direct3D 11, Direct3D 12, Vulkan, OpenGL, Metal and WebGPU.

The reasons behind the design are in the repository:
[PLAN.md](../PLAN.md) is the design and the roadmap, and [DECISIONS.md](../DECISIONS.md) records
each choice with its reason.
