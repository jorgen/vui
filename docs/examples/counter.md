# Counters and plots

Two counters, a clock, three live charts and a heatmap. Every part is a small component with a
timer of its own.

![Counters, a clock and scrolling plots](../img/counter.png)

| | |
| --- | --- |
| Source | [`examples/ui_counter.cpp`](../../examples/ui_counter.cpp) |
| Run | `./build/vui_ui_counter` |

<a class="run" href="https://jorgen.github.io/vui/vui_ui_counter.html">Run it in the browser</a>

## A root that only arranges

<!-- from: examples/ui_counter.cpp -->
```cpp
struct app_t
{
  counter_t top;
  counter_t bottom;
  clock_bar_t clock;
  intensity_plot_t intensity;
  events_plot_t events;
  temperature_plot_t temperature;
  spectrum_plot_t spectrum;
  std::shared_ptr<const vui::path_t> icon = star();
```

The root holds its children as members and mounts them in rows and columns. It has no
behaviour. The two counters are the same type, and each keeps its own count because each is its
own member.

## A timer is a loop with a sleep

<!-- from: examples/ui_counter.cpp -->
```cpp
struct clock_bar_t
{
  int seconds = 0;

  vui::node_t view() const
  {
    return vui::row_t{.gap = 8,
                      .align = vui::align_t::center,
                      .children = {
                        vui::box_t{.size = {4 + 4 * (seconds % 60), 20}, .color = blue, .radius = 10},
                        vui::text_t{.text = std::to_string(seconds) + " s", .size = 14, .color = ink},
                      }};
  }

  vui::behaviour_t behave(vui::scope_t &scope)
  {
    while (co_await vio::sleep(scope.loop(), 1s, scope.token()))
      ++seconds;
  }
};
```

The clock's behaviour awaits a vio sleep. Each time it wakes, `seconds` grows and the bar is
drawn one step longer. `scope.token()` ends the sleep when the component is unmounted, and the
`while` ends with it.

Only the clock's view runs each second. The counters and the plots are not touched.

## A plot is a polyline

<!-- from: examples/ui_counter.cpp -->
```cpp
vui::node_t view() const
{
  auto layers = rules({0.0, 0.5, 1.0}, 0, 1);
  layers.push_back(vui::polyline_t{.size = {plot_width, plot_height}, .points = points_of(samples, now, span, 0, 1), .width = 1.5f, .color = cyan, .fill = {0.3f, 0.8f, 0.95f, 0.25f}});
  const double last = samples.empty() ? 0 : samples.back().value;
  return plot_panel("intensity", fixed(last, 2), cyan, std::move(layers), int(span));
}
```

The intensity plot keeps the last ten seconds of samples in a `std::deque`. Its view maps time
to x, with now at the right edge, and hands the points to a `polyline_t`. A `fill` colour makes
it an area chart. The scrolling is nothing more than the view running again with a later `now`.

The behaviour takes a sample every 20 ms and drops the ones that have scrolled off:

<!-- from: examples/ui_counter.cpp -->
```cpp
while (co_await vio::sleep(scope.loop(), 20ms, scope.token()))
{
  now = seconds_since(start);
  const double value = 0.5 + 0.28 * std::sin(now * 1.9) + 0.12 * std::sin(now * 7.3) + noise(random);
  samples.push_back({now, float(std::clamp(value, 0.0, 1.0))});
  // Keep one sample left of the window, for the line to reach the edge.
  while (samples.size() > 2 && samples[1].t < now - span)
    samples.pop_front();
}
```

The other charts use the same node in other ways. The temperature plot draws its readings as
dots, a `polyline_t` with `width = 0` and a `marker`, under a line for their moving average:

<!-- from: examples/ui_counter.cpp -->
```cpp
layers.push_back(vui::polyline_t{.size = {plot_width, plot_height}, .points = std::move(dots), .width = 0, .color = {1.0f, 0.6f, 0.2f, 0.8f}, .marker = 4});
layers.push_back(vui::polyline_t{.size = {plot_width, plot_height}, .points = points_of(average, now, span, low, high), .width = 2, .color = ink});
```

## A heatmap, text and an icon

The spectrum is a [`heatmap_t`](../reference/nodes.md#heatmap_t): a grid of values the GPU
colours. The behaviour writes a new column of values and adds one to the data's `version`.

The line of Arabic shows what shaping does: the letters join and run right to left. The two
texts beside each other share a baseline:

<!-- from: examples/ui_counter.cpp -->
```cpp
vui::row_t{.gap = 8,
           .align = vui::align_t::baseline,
```

The star in the title is an [`icon_t`](../reference/nodes.md#icon_t-and-path_t), made once from
a path and shared.

## Read more

- [`polyline_t`](../reference/nodes.md#polyline_t) and
  [`heatmap_t`](../reference/nodes.md#heatmap_t).
- [`text_t`](../reference/nodes.md#text_t) and [`align_t`](../reference/nodes.md#align_t).
- [Scopes](../reference/components.md#scope_t): `loop()` and `token()`.
