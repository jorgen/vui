# Running and rendering

`vui::run` shows a component in a window. This page covers it, its settings, the renderers it
can use, how your own GPU code shares a device with it, and what a frame cost.

`#include <vui/ui/ui.h>`, namespace `vui`

## `vui::run`

<!-- from: src/vui/ui/ui.h -->
```cpp
template <component C>
vio::task_t<void> run(window_t &window, C &root, run_config_t config = {})

template <component C>
vio::task_t<void> run(window_t &window, C &&root, run_config_t config = {})
```

Shows `root` in `window` until the window closes. Then it ends every behaviour and returns.
Await it:

<!-- from: examples/ui_hello.cpp -->
```cpp
co_await vui::run(*window, counter_t{});
```

Given a temporary, as above, the task owns the component. Given a variable, you own it and must
keep it alive until the task completes. Do that when the rest of the program needs to reach the
component:

```cpp
app_t app;
auto ui_task = vui::run(*window, app);
// ... app is reachable here ...
co_await std::move(ui_task);
```

One call serves one window. A program with two windows calls it twice.

`vui::run` returns when the window has closed, and a window closes only when the program closes
it. So some task must answer the [close request](window.md#closing), as every example's
`closing` task does.

## `run_config_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct run_config_t
{
  color_t background = {0.12f, 0.12f, 0.14f, 1};
  bool draw = true;
  render_api_t api = render_api_t::automatic;
  std::optional<vulkan_device_t> vulkan_device;
  std::optional<d3d11_device_t> d3d11_device;
  std::optional<metal_device_t> metal_device;
  std::optional<d3d12_device_t> d3d12_device;
  std::optional<webgpu_device_t> webgpu_device;
  gl_context_t *gl_context = nullptr;
  std::size_t chunk_threshold = 128;
  std::size_t chunk_page = 512;
  font_t font;
  std::function<void(std::span<const draw_item_t>)> on_layout;
  std::function<void(const display_list_t &)> on_display_list;
  bool system_drag = true;
  std::function<void(std::string_view)> on_renderer;
  std::function<void(const frame_stats_t &)> on_stats;
};
```

Every field has a working default. The ones a program sets:

| Field | Meaning |
| --- | --- |
| `background` | The window's colour where nothing is drawn. |
| `font` | The font for text that names none. Empty uses the system's UI font. |
| `api` | Which [renderer](#renderers) to use. |
| `vulkan_device`, `d3d11_device`, `d3d12_device`, `metal_device`, `webgpu_device`, `gl_context` | A device of your own for the renderer to share. See [Your own GPU code](#your-own-gpu-code). |
| `on_renderer` | Called with the renderer chosen, such as `"vulkan: <device>"`, or why there is none. |
| `on_stats` | Called after each frame with [what it cost](#frame_stats_t). |
| `system_drag` | Let the window system carry [drags](drag-and-drop.md#drags-inside-the-window). |

The rest are for tests and tools:

| Field | Meaning |
| --- | --- |
| `draw` | False draws nothing. Views, layout, input and behaviours still run. |
| `on_layout` | Called after each layout with every box in the window and where it is. |
| `on_display_list` | Called after each layout with what would be drawn. |
| `chunk_threshold`, `chunk_page` | How drawing commands are grouped for reuse between frames. |

## Renderers

<!-- from: src/vui/ui/ui.h -->
```cpp
enum class render_api_t : std::uint8_t
{
  automatic,
  vulkan,
  gl,
  webgpu,
  d3d11,
  d3d12,
  metal,
};
```

The toolkit draws on the GPU. `automatic` picks by platform:

| Platform | Order tried |
| --- | --- |
| Windows | Direct3D 11, then Vulkan, then GL 4.1 |
| macOS | Metal |
| Linux | Vulkan, then GL 4.1 |
| Browser | WebGPU |

Name one in `api` to insist on it. A program that left `api` at `automatic` can be steered from
outside with the environment variable `VUI_RENDER_API`, set to `vulkan`, `gl`, `d3d11`, `d3d12`,
`metal` or `webgpu`.

vui needs no graphics SDK to build or to run. It loads Vulkan and GL at run time, and if one is
missing it tries the next. Direct3D falls back to WARP, Windows' software device, on a machine
with no GPU driver.

If a renderer fails while running, a lost device for one, the toolkit makes another and goes on.
`on_renderer` hears `"lost: <renderer>"` and then the replacement.

## Your own GPU code

A program that draws with its own GPU code, a 3D view or a video frame, can show the result
inside the toolkit's layout. Three steps:

1. Make your device and lend it to the renderer in `run_config_t`.
2. Draw into a texture on that device.
3. Show the texture with a [`texture_t`](nodes.md#texture_t) node.

### Lending a device

<!-- from: src/vui/ui/ui.h -->
```cpp
struct vulkan_device_t
{
  void *instance = nullptr;
  void *physical_device = nullptr;
  void *device = nullptr;
  void *queue = nullptr;
  std::uint32_t queue_family = 0;
  void (*(*get_instance_proc_addr)(void *instance, const char *name))() = nullptr;
};

struct d3d11_device_t
{
  void *device = nullptr;
};

struct metal_device_t
{
  void *device = nullptr;
};

struct d3d12_device_t
{
  void *device = nullptr;
  void *queue = nullptr;
};

struct webgpu_device_t
{
  void *instance = nullptr;
  void *adapter = nullptr;
  void *device = nullptr;
};
```

Each holds the API's own handles as pointers. Set the matching field of `run_config_t`, and
with `api` left at `automatic` that API is used:

```cpp
vui::run_config_t config;
config.d3d11_device = vui::d3d11_device_t{device.Get()};
co_await vui::run(*window, app, config);
```

The renderer makes its swap chain and buffers on your device and releases only what it made.

For GL you lend a context, not a device: a [`gl_context_t`](graphics.md#gl_context_t) made on
the same window, GL 4.1 or later, in `run_config_t::gl_context`. The renderer then draws with
it and presents. You draw into textures of your own and never to the window.

Each API has rules about threads and state. In short:

| API | What to know |
| --- | --- |
| Direct3D 11 | The renderer draws through the immediate context on the loop thread and leaves its state behind. Set your own state each time you draw. |
| Direct3D 12 | The renderer submits to the queue you lend, so what you submitted before a frame runs before it. |
| Vulkan | Submit what you drew to the lent queue before the frame. The image must be in `SHADER_READ_ONLY_OPTIMAL` when a frame is drawn. |
| Metal | The renderer has its own command queue. Commit what you drew before the frame. |
| WebGPU | In a browser only. Submit what you drew before the frame. A lost device is told to you, in the callback you made it with. |
| GL | Each frame makes the context current and leaves its own state. Set yours each time you draw. |

The comments in [`ui.h`](../../src/vui/ui/ui.h) give each rule in full.

### Wrapping a texture

<!-- from: src/vui/ui/ui.h -->
```cpp
native_texture_t d3d11_texture(void *shader_resource_view);
native_texture_t d3d12_texture(void *resource);
native_texture_t metal_texture(void *texture);
native_texture_t vulkan_texture(std::uint64_t image_view, std::uint32_t format);
native_texture_t gl_texture(std::uint32_t name, std::uint32_t internal_format);
native_texture_t webgpu_texture(void *texture_view, std::uint32_t format);
```

Each takes the API's own object and returns a `native_texture_t` for a `texture_t` to show:

| Function | Takes |
| --- | --- |
| `d3d11_texture` | An `ID3D11ShaderResourceView *` of a 2D texture. |
| `d3d12_texture` | An `ID3D12Resource *`: a 2D texture, one layer, one sample. |
| `metal_texture` | An `id<MTLTexture>`, bridged to a pointer. |
| `vulkan_texture` | A `VkImageView` and its `VkFormat`. |
| `gl_texture` | The name of a `GL_TEXTURE_2D` and its internal format. |
| `webgpu_texture` | A `WGPUTextureView` and its `WGPUTextureFormat`. |

Each reads from the format whether the pixels are sRGB-encoded. Set `alpha` on the result to say
how alpha is read:

<!-- from: src/vui/ui/ui.h -->
```cpp
enum class texture_alpha_t : std::uint8_t
{
  opaque,
  premultiplied,
  straight,
};
```

`opaque` ignores alpha: a video frame. `premultiplied` is what a compositor's own target
usually holds. `straight` keeps colour and alpha apart, as an [image](nodes.md#image_t) does.

Where Direct3D, Metal and WebGPU count references, the wrapper holds one, so you may release yours.
Vulkan and GL count none: destroy the view or delete the texture yourself once nothing shows it.

### Showing it

<!-- from: src/vui/ui/ui.h -->
```cpp
struct texture_region_t
{
  float x = 0;
  float y = 0;
  float width = 1;
  float height = 1;
};

struct texture_t
{
  extent_t size;
  native_texture_t texture;
  texture_region_t source;
  float radius = 0;
  float opacity = 1;
};
```

```cpp
vui::texture_t{.size = {640, 360}, .texture = picture, .radius = 12}
```

`source` is the part of the texture shown, in texture coordinates from 0 to 1. A negative
height turns it over: a GL texture drawn through a framebuffer object holds its bottom row
first, so show it with `{0, 1, 1, -1}`.

The texture is read when a frame is drawn. To show a new picture, draw into the texture and wake
the component: resume its behaviour, or call
[`scope.invalidate()`](components.md#scope_t). The node stays the same.

To draw at the size the texture is shown, give its box an input source. `laid_out()` times
`scope.scale()` is the box in pixels, and a
[`bounds_event_t`](input.md#bounds_event_t) says when that changed.
[The texture example](../examples/texture.md) does all of this with Direct3D 11.

## `frame_stats_t`

<!-- from: src/vui/ui/ui.h -->
```cpp
struct frame_stats_t
{
  std::chrono::nanoseconds views{0};
  std::chrono::nanoseconds layout{0};
  std::chrono::nanoseconds display_list{0};
  std::chrono::nanoseconds render{0};
  std::chrono::nanoseconds present{0};
  std::chrono::nanoseconds interval{0};
  std::size_t prims = 0;
  std::size_t runs = 0;
  std::size_t items = 0;
  std::size_t components = 0;
  std::size_t views_run = 0;
  std::size_t visited = 0;
  std::size_t entries = 0;
  std::size_t sent = 0;
  bool presented = false;
};
```

What one frame cost, given to `run_config_t::on_stats` after each frame. Times are CPU time on
the loop thread.

| Field | Meaning |
| --- | --- |
| `views` | Time in `view()` functions. |
| `layout` | Time laying out what they returned. |
| `display_list` | Time turning the layout into drawing commands. |
| `render` | Time recording and submitting the frame. Not the GPU's own time. |
| `present` | The part of `render` spent handing the frame to the display. With vsync this is mostly waiting. |
| `interval` | From the start of the previous frame to the start of this one. |
| `components` | How many components are mounted. |
| `views_run` | How many views ran this frame. |
| `visited` | How many components the frame looked at to find those views. |
| `prims`, `runs` | The size of what is drawn: primitives, and groups of them. |
| `entries` | How much of the layout the frame went through. It follows what changed and what is in the window, not what is mounted. |
| `sent` | Primitives sent to the GPU this frame. A renderer that keeps them between frames is sent only what changed. |
| `presented` | Whether the frame was drawn. A frame that would show what the last one showed is not. |

```cpp
vui::run_config_t config;
config.on_stats = [](const vui::frame_stats_t &stats) {
  if (stats.presented)
    std::printf("%zu views, %zu prims sent\n", stats.views_run, stats.sent);
};
```

## The display list

`run_config_t::on_display_list` gives a tool or a test what a frame would draw: a
`display_list_t` of runs and primitives. It is the form the renderers themselves read. The
types (`display_list_t`, `run_t`, `prim_t`, `prim_chunk_t`, `atlas_view_t`) and their layout are
described where they are declared, in [`ui.h`](../../src/vui/ui/ui.h). A program that only shows
a UI never needs them.
