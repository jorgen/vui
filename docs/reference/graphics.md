# Graphics

The window layer draws nothing. These functions give your own graphics code something to draw
into: a GL context, a Vulkan surface, a Metal layer or a Direct3D 12 swap chain for a window.

`#include <vui/context.h>`

A toolkit program needs none of this. [`vui::run`](run.md#vuirun) makes its own renderer.

vui links no graphics library and includes none of their headers. Handles cross as `void *` or
integers, and you cast them to the API's own types.

## OpenGL

### `gl_context_t`

<!-- from: src/vui/context.h -->
```cpp
class gl_context_t
{
public:
  static std::expected<gl_context_t, vio::error_t> create(window_t &window, const gl_config_t &config = {});

  std::expected<void, vio::error_t> make_current();
  void release_current();
  std::expected<void, vio::error_t> swap_buffers();
  std::expected<void, vio::error_t> set_swap_interval(int interval);
  void *proc_address(const char *name) const;
  gl_native_t native() const;

  template <typename Function>
  Function proc(const char *name) const
};
```

A GL context for a window: WGL on Windows, EGL on X11 and Wayland, NSOpenGL on macOS.
`create` makes it, `make_current` binds it to the calling thread, and `swap_buffers` shows what
was drawn.

`proc` loads a GL function by name, so a small program needs no loader library. A larger one
gives `proc_address` to glad or a loader like it.

<!-- from: examples/hello_window.cpp -->
```cpp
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

[The window example](../examples/window.md) is this program in full.

### `gl_config_t`

<!-- from: src/vui/context.h -->
```cpp
struct gl_config_t
{
  int major = 3;
  int minor = 3;
  bool core_profile = true;
  bool es = false;
  bool debug = false;
  int depth_bits = 24;
  int stencil_bits = 8;
  int samples = 0;
  bool srgb = false;
  bool vsync = true;
  bool transparent = false;
};
```

| Field | Meaning |
| --- | --- |
| `major`, `minor` | The GL version to ask for. |
| `core_profile` | A core profile context. macOS gives nothing else above GL 2.1. |
| `es` | OpenGL ES in place of desktop GL. |
| `debug` | A debug context, for `glDebugMessageCallback`. |
| `depth_bits`, `stencil_bits` | The size of the depth and stencil buffers. 0 for none. |
| `samples` | Multisampling: samples per pixel, 0 for none. |
| `srgb` | An sRGB framebuffer. |
| `vsync` | Wait for the display in `swap_buffers`. |
| `transparent` | A framebuffer with alpha. Open the window with [`transparent`](window.md#window_config_t) too. |

### `native`

<!-- from: src/vui/context.h -->
```cpp
struct gl_native_t
{
  void *display = nullptr;
  void *context = nullptr;
  void *surface = nullptr;
  void *config = nullptr;
};
```

The window system's own handles for the context, for code that shares it with another library.
With EGL these are the `EGLDisplay`, `EGLContext`, `EGLSurface` and `EGLConfig`. With WGL
`display` is the `HDC` and `context` the `HGLRC`.

## Vulkan

<!-- from: src/vui/context.h -->
```cpp
using vulkan_get_instance_proc_addr_t = void (*(*)(void *instance, const char *name))();

std::vector<const char *> vulkan_required_instance_extensions(const display_t &display);
std::vector<const char *> vulkan_required_instance_extensions(platform_t platform);
std::expected<std::uint64_t, vio::error_t> vulkan_create_surface(window_t &window, void *instance, vulkan_get_instance_proc_addr_t get_instance_proc_addr, const void *allocator = nullptr);
```

You make the instance and the device; those choices are yours. vui does the two parts that
depend on the window system:

1. `vulkan_required_instance_extensions` names the instance extensions a window needs. Add them
   to your `VkInstanceCreateInfo`.
2. `vulkan_create_surface` makes the `VkSurfaceKHR` for a window. It returns the handle as a
   64-bit integer.

```cpp
auto extensions = vui::vulkan_required_instance_extensions(display);
// ... create the VkInstance with them ...
auto surface = vui::vulkan_create_surface(window, instance,
    reinterpret_cast<vui::vulkan_get_instance_proc_addr_t>(&vkGetInstanceProcAddr));
if (surface)
  use(static_cast<VkSurfaceKHR>(*surface));
```

`vulkan_create_surface` takes `vkGetInstanceProcAddr` so that vui need not link the Vulkan
loader.
Rebuild your swapchain on each [`resize_event_t`](events.md#resize_event_t), with
`frame->framebuffer` as its extent.
[`examples/vulkan_clear.cpp`](../../examples/vulkan_clear.cpp) is a whole program.

## Metal

<!-- from: src/vui/context.h -->
```cpp
std::expected<void *, vio::error_t> metal_create_layer(window_t &window);
```

Gives the window a `CAMetalLayer` and returns it. Set its device and pixel format, then take a
drawable from it each frame. vui keeps the layer's size in step with the window. macOS only;
[`examples/metal_clear.mm`](../../examples/metal_clear.mm) is a whole program.

## Direct3D 12

<!-- from: src/vui/context.h -->
```cpp
struct d3d12_swap_chain_config_t
{
  unsigned buffer_count = 2;
  unsigned format = 28;
  bool allow_tearing = false;
};

std::expected<void *, vio::error_t> d3d12_create_swap_chain(window_t &window, void *command_queue, const d3d12_swap_chain_config_t &config = {});
std::expected<void, vio::error_t> d3d12_resize_swap_chain(void *swap_chain, extent_t framebuffer);
```

You make the device and the command queue. `d3d12_create_swap_chain` makes a flip-model
`IDXGISwapChain3` for the window on that queue and returns it. `format` is a `DXGI_FORMAT`; 28 is
`DXGI_FORMAT_R8G8B8A8_UNORM`.

On a resize, release your references to the back buffers, then call `d3d12_resize_swap_chain`
with the new framebuffer size. Windows only;
[`examples/d3d12_clear.cpp`](../../examples/d3d12_clear.cpp) is a whole program.

## Sharing a device with OpenCL or CUDA

A program that computes on the GPU and shows the result wants both on the same device. These
functions identify the device that drives a window. vui loads neither OpenCL nor CUDA.

<!-- from: src/vui/context.h -->
```cpp
std::vector<std::intptr_t> opencl_properties(void *platform = nullptr) const;
std::expected<std::array<std::uint8_t, 16>, vio::error_t> device_uuid() const;
```

Members of `gl_context_t`. `opencl_properties` returns the `cl_context_properties` that make an
OpenCL context share this GL context's objects (`cl_khr_gl_sharing`). `device_uuid` is the
16-byte id of the GPU the context runs on; it needs the GL extension `GL_EXT_memory_object`.

<!-- from: src/vui/context.h -->
```cpp
std::expected<std::array<std::uint8_t, 16>, vio::error_t> vulkan_device_uuid(void *instance, void *physical_device, vulkan_get_instance_proc_addr_t get_instance_proc_addr);
```

`vulkan_device_uuid` is the same id for a `VkPhysicalDevice`. CUDA reports this id for each of
its devices, so comparing them finds the one to use.

<!-- from: src/vui/context.h -->
```cpp
std::expected<std::array<std::uint8_t, 8>, vio::error_t> adapter_luid(window_t &window);
```

The LUID of the DXGI adapter that shows the window, for Direct3D. Windows only.
