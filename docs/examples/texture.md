# Your own texture

A moving picture that the program draws with its own Direct3D 11 code, shown between ordinary
widgets with rounded corners and a caption over it.

![A picture drawn by the program's own shader, under a row of widgets](../img/texture.png)

| | |
| --- | --- |
| Source | [`examples/ui_texture.cpp`](../../examples/ui_texture.cpp) |
| Run | `./build/vui_ui_texture` (Windows) |

This is what a video player, a 3D editor or a game's tools need: their own rendering, laid out
by the toolkit like any other node.

## Lend the device

<!-- from: examples/ui_texture.cpp -->
```cpp
vui::run_config_t config;
// The device the picture is drawn with is the one the toolkit draws with: lending it is what
// makes the texture the toolkit's to read. Lending selects Direct3D 11; it is named as well,
// so the environment's VUI_RENDER_API cannot pick a renderer that shows an empty box.
config.api = vui::render_api_t::d3d11;
config.d3d11_device = vui::d3d11_device_t{painter.device()};
```

The program makes a Direct3D 11 device and gives it to `vui::run`. The toolkit's renderer then
draws on that device, so a texture made on it can be shown with no copy.

## Wrap the texture

<!-- from: examples/ui_texture.cpp -->
```cpp
_shown = vui::d3d11_texture(view.Get());
```

The program's painter draws into a texture and wraps its shader resource view. The result is a
`vui::native_texture_t`, a value the view can use.

## Show it

<!-- from: examples/ui_texture.cpp -->
```cpp
vui::texture_t{.size = {room.width, room.height}, .texture = picture, .radius = rounded ? 18.0f : 0.0f},
```

A `texture_t` is a node like an image. It takes part in layout, its corners can be rounded, a
clipping box cuts it, and other nodes are drawn over it. The caption in the screenshot is an
ordinary box and text placed after it.

## Draw at the size shown

<!-- from: examples/ui_texture.cpp -->
```cpp
void draw(vui::scope_t &scope)
{
  const auto room = area.laid_out();
  const float pixels = scope.scale() * (half ? 0.5f : 1.0f);
  picture = painter->draw({int(std::lround(float(room.width) * pixels)), int(std::lround(float(room.height) * pixels))}, float(seconds), bars);
  ++drawn;
}
```

`area` is an input source on the box the picture fills. `area.laid_out()` is that box in layout
units, and times `scope.scale()` it is the box in pixels. Drawing at that size keeps the picture
sharp.

When the user resizes the window, the box changes and the program must draw the picture again:

<!-- from: examples/ui_texture.cpp -->
```cpp
auto resizes = vui::subscribe<vui::bounds_event_t>(area);
```

Tick "Half size" to draw at half the pixels. The toolkit stretches the texture to the box, so
the two need not match.

## A new picture each frame

<!-- from: examples/ui_texture.cpp -->
```cpp
while (co_await vio::sleep(scope.loop(), 16ms, scope.token()))
{
  if (!playing || run != mine)
    break;
  const auto now = std::chrono::steady_clock::now();
  seconds += std::chrono::duration<double>(now - before).count();
  before = now;
  draw(scope);
```

While it plays, a behaviour draws a new picture every 16 ms. Waking the behaviour is what makes
the toolkit draw a frame. Press "Pause" and the loop ends: nothing runs and nothing is drawn
until something changes.

## Other APIs

The same works with Direct3D 12, Vulkan, Metal and OpenGL. Lend the matching device, or for GL
the context, and wrap the texture with `d3d12_texture`, `vulkan_texture`, `metal_texture` or
`gl_texture`.

## Read more

- [Your own GPU code](../reference/run.md#your-own-gpu-code): lending a device, wrapping a
  texture, the rules for each API.
- [`texture_t`](../reference/nodes.md#texture_t).
- [`bounds_event_t`](../reference/input.md#bounds_event_t).
