/*
Copyright (c) 2026 Jørgen Lind

  Permission is hereby granted, free of charge, to any person obtaining a copy of
  this software and associated documentation files (the "Software"), to deal in
  the Software without restriction, including without limitation the rights to
  use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
  of the Software, and to permit persons to whom the Software is furnished to do
  so, subject to the following conditions:

  The above copyright notice and this permission notice shall be included in
  all copies or substantial portions of the Software.

  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
  OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
  THE SOFTWARE.
*/

#pragma once

// The seam between the toolkit and a graphics API. A renderer is handed a whole display list each
// frame and draws all of it (PLAN.md, "Rendering"). It keeps nothing of the toolkit's but, if it
// says so, the prims of chunks it has been shown, by their ids (G114, ui_prim_store.h).

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "vui/ui/ui.h"

namespace vui::internal
{
class renderer_t
{
public:
  virtual ~renderer_t() = default;
  // Draw `list` and present it. Returns false once the renderer cannot draw any more (a lost
  // device, a surface that went away); the frame loop then makes a new one (G88).
  virtual bool render(const display_list_t &list) = 0;
  // What draws, for run_config_t::on_renderer.
  [[nodiscard]] virtual std::string describe() const = 0;
  // Whether it keeps chunks between frames (G114). One that does is given display lists whose prims
  // are left in their chunks (display_list_t::chunks), and sends the GPU only the chunks it does not
  // hold; any other is given every prim in display_list_t::prims, each frame.
  [[nodiscard]] virtual bool keeps_chunks() const noexcept
  {
    return false;
  }
  // The prims the last render() sent to the GPU, for frame_stats_t::sent.
  [[nodiscard]] virtual std::size_t sent() const noexcept
  {
    return 0;
  }
  // How long the last render() spent handing the frame to the display, for frame_stats_t::present:
  // with vsync, mostly waiting. Zero from a renderer that does not measure it.
  [[nodiscard]] virtual std::chrono::nanoseconds presenting() const noexcept
  {
    return {};
  }
  // Whether the last render() that returned true gave the display the frame. One that had nothing
  // to draw into passes the frame over and is still a renderer that can draw: a window with no
  // size, no drawable in time, a swap chain that is out of date or that nothing shows. The display
  // then shows what it showed, and the frame loop must not take the frame for drawn (G120).
  [[nodiscard]] virtual bool presented() const noexcept
  {
    return true;
  }
};

// For tests: when set, the frame loop takes every renderer from here instead of choosing one, so a
// test can have one fail as a lost device does. Empty, the default, chooses as usual.
using renderer_source_t = std::function<std::unique_ptr<renderer_t>(window_t &)>;
void set_renderer_source(renderer_source_t source);

// For tests: when set, every frame of every window checks what the runtime keeps of which component
// mounts which, and of the views that are to run (G115), against the views as they last ran, and
// says here what does not hold. It looks at every component, which is what G115 is there to avoid.
using walk_fault_t = std::function<void(const std::string &)>;
void set_walk_check(walk_fault_t fault);

// Each returns nullptr with `why` filled in when its API is unavailable here.
std::unique_ptr<renderer_t> make_vulkan_renderer(window_t &window, const std::optional<vulkan_device_t> &shared, std::string &why);
// With `lent` it draws with that context, the program's own on the window (G109), and makes none.
std::unique_ptr<renderer_t> make_gl_renderer(window_t &window, gl_context_t *lent, std::string &why);
#if defined(__APPLE__)
// Metal, into the window's CAMetalLayer (G94). Only Apple builds have it.
std::unique_ptr<renderer_t> make_metal_renderer(window_t &window, const std::optional<metal_device_t> &shared, std::string &why);
#endif
// Awaited: a WebGPU adapter and device arrive through callbacks, and in a browser nothing may wait
// for them (WEB_PLAN.md, G85). On the program's device when it lends one (G125). `why` is filled in when it returns nullptr.
vio::task_t<std::unique_ptr<renderer_t>> make_webgpu_renderer(window_t &window, const std::optional<webgpu_device_t> &shared, std::string *why);
#if defined(_WIN32)
// Direct3D 11 through a flip-model DXGI swap chain, on hardware or else WARP (G92).
std::unique_ptr<renderer_t> make_d3d11_renderer(window_t &window, const std::optional<d3d11_device_t> &shared, std::string &why);
// Direct3D 12 the same way, with one frame queued (G93), on the program's device and queue when it
// lends them (G108).
std::unique_ptr<renderer_t> make_d3d12_renderer(window_t &window, const std::optional<d3d12_device_t> &shared, std::string &why);
#endif

// For tests: draw display lists in order into an image with no window, through one pipeline as a
// window would, and read back the last, sRGB-encoded RGBA8, rows top to bottom. Runs wherever a
// Vulkan device does, lavapipe included.
struct offscreen_image_t
{
  std::vector<std::uint8_t> rgba;
  extent_t extent;
  std::string device;
};
// With `shared` it draws on that device, as a program's lent one, so a list can show textures made
// on it (G107).
std::optional<offscreen_image_t> render_offscreen_vulkan(std::span<const display_list_t> lists, std::string &why, const vulkan_device_t *shared = nullptr);
inline std::optional<offscreen_image_t> render_offscreen_vulkan(const display_list_t &list, std::string &why, const vulkan_device_t *shared = nullptr)
{
  return render_offscreen_vulkan(std::span<const display_list_t>(&list, 1), why, shared);
}
// The same through the GL renderer's pipeline (G106), in a GL 4.1 context made on `window`, which
// need not be shown. With `lent` it draws in that context, as a program's lent one, so a list can
// show textures made in it (G107, G109).
std::optional<offscreen_image_t> render_offscreen_gl(window_t &window, std::span<const display_list_t> lists, std::string &why, gl_context_t *lent = nullptr);
#if defined(_WIN32)
// The same through Direct3D 11, the window's pipeline drawing into a texture (G92). With `shared`
// it draws on that device, as a program's lent one, so a list can show textures made on it (G107).
std::optional<offscreen_image_t> render_offscreen_d3d11(std::span<const display_list_t> lists, std::string &why, const d3d11_device_t *shared = nullptr);
inline std::optional<offscreen_image_t> render_offscreen_d3d11(const display_list_t &list, std::string &why, const d3d11_device_t *shared = nullptr)
{
  return render_offscreen_d3d11(std::span<const display_list_t>(&list, 1), why, shared);
}
// The same through Direct3D 12, on a hardware adapter or else WARP. With `shared` it draws on that
// device and queue, as a program's lent ones, so a list can show textures made on it (G107, G108).
std::optional<offscreen_image_t> render_offscreen_d3d12(std::span<const display_list_t> lists, std::string &why, const d3d12_device_t *shared = nullptr);
inline std::optional<offscreen_image_t> render_offscreen_d3d12(const display_list_t &list, std::string &why, const d3d12_device_t *shared = nullptr)
{
  return render_offscreen_d3d12(std::span<const display_list_t>(&list, 1), why, shared);
}
#endif
#if defined(__APPLE__)
// The same through the Metal renderer's pipeline, on the system's default Metal device, or on
// `shared`, as a program's lent one, so a list can show textures made on it (G107).
std::optional<offscreen_image_t> render_offscreen_metal(std::span<const display_list_t> lists, std::string &why, const metal_device_t *shared = nullptr);
inline std::optional<offscreen_image_t> render_offscreen_metal(const display_list_t &list, std::string &why, const metal_device_t *shared = nullptr)
{
  return render_offscreen_metal(std::span<const display_list_t>(&list, 1), why, shared);
}
#endif
} // namespace vui::internal
