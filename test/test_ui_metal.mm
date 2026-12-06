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

// The Metal renderer (G94): its pipeline offscreen, against fixed pixels and against the Vulkan
// renderer's image of the same list, and a window drawn through it. Every test is skipped, with the
// reason printed, where there is no Metal device.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <vio/event_loop.h>
#include <vio/operation/sleep.h>
#include <vio/task.h>
#include <vui/vui.h>
#include <vui/ui/ui.h>

#include "gui_test_helpers.h"
#include "ui_renderer.h"

#include <dlfcn.h>

#import <Cocoa/Cocoa.h>
#import <Metal/Metal.h>

using namespace std::chrono_literals;
namespace ui = vui::ui;

namespace
{
constexpr ui::color_t red{1, 0, 0, 1};
constexpr ui::color_t green{0, 1, 0, 1};
constexpr ui::color_t blue{0, 0, 1, 1};
constexpr std::array<int, 4> white{255, 255, 255, 255};

bool have_metal()
{
  return MTLCreateSystemDefaultDevice() != nil;
}

std::array<int, 4> pixel(const ui::detail::offscreen_image_t &image, int x, int y)
{
  const auto *p = &image.rgba[(std::size_t(y) * std::size_t(image.extent.width) + std::size_t(x)) * 4];
  return {p[0], p[1], p[2], p[3]};
}

bool matches(std::array<int, 4> a, std::array<int, 4> b, int tolerance = 2)
{
  for (int i = 0; i < 4; ++i)
  {
    if (std::abs(a[i] - b[i]) > tolerance)
      return false;
  }
  return true;
}

// Where a Vulkan device is too (MoltenVK), the two images of the same lists agree pixel for pixel
// but for rounding: the same shader, blending and formats.
void compare_with_vulkan(std::span<const ui::display_list_t> lists, const ui::detail::offscreen_image_t &metal)
{
  std::string why;
  auto vulkan = ui::detail::render_offscreen_vulkan(lists, why);
  if (!vulkan)
  {
    MESSAGE("no Vulkan to compare with: " << why);
    return;
  }
  REQUIRE(vulkan->rgba.size() == metal.rgba.size());
  int worst = 0;
  std::size_t different = 0;
  for (std::size_t i = 0; i < metal.rgba.size(); ++i)
  {
    const int d = std::abs(int(metal.rgba[i]) - int(vulkan->rgba[i]));
    worst = std::max(worst, d);
    if (d > 2)
      ++different;
  }
  MESSAGE("metal against vulkan (" << vulkan->device << "): worst channel difference " << worst << ", " << different << " channels off by more than 2");
  // Antialiased edges may round differently on another GPU; a handful of channels, never a shape.
  CHECK(different <= metal.rgba.size() / 200);
}

// The GL renderer (G106) draws the same lists with the same shader, made GLSL: its image agrees
// with Metal's as Metal's does with Vulkan's. Its context needs a window, which is never shown.
void compare_with_gl(std::span<const ui::display_list_t> lists, const ui::detail::offscreen_image_t &metal)
{
  vio::event_loop_t loop;
  std::optional<ui::detail::offscreen_image_t> gl;
  std::string why;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::span<const ui::display_list_t> lists, std::optional<ui::detail::offscreen_image_t> &gl, std::string &why) -> vio::task_t<void> {
    auto display = vui::display_t::open(loop);
    REQUIRE(display.has_value());
    {
      auto window = vui::window_t::create(*display, {.title = "gl offscreen", .size = {64, 64}, .visible = false});
      REQUIRE(window.has_value());
      gl = ui::detail::render_offscreen_gl(*window, lists, why);
    }
    loop.stop();
    co_return;
  }(loop, lists, gl, why));
  REQUIRE_MESSAGE(gl.has_value(), why);
  REQUIRE(gl->rgba.size() == metal.rgba.size());
  int worst = 0;
  std::size_t different = 0;
  for (std::size_t i = 0; i < metal.rgba.size(); ++i)
  {
    const int d = std::abs(int(metal.rgba[i]) - int(gl->rgba[i]));
    worst = std::max(worst, d);
    if (d > 2)
      ++different;
  }
  MESSAGE("gl (" << gl->device << ") against metal: worst channel difference " << worst << ", " << different << " channels off by more than 2");
  CHECK(different <= metal.rgba.size() / 200);
}

std::vector<ui::prim_t> shapes()
{
  // A 100x100 target at scale 2: 50x50 logical units, as the Vulkan test of the same draws.
  std::vector<ui::prim_t> prims(3);
  prims[0].x = 5;
  prims[0].y = 5;
  prims[0].width = 30;
  prims[0].height = 30;
  for (auto &r : prims[0].radii)
    r = 10;
  prims[0].fill = red;
  prims[1].x = 0;
  prims[1].y = 20;
  prims[1].width = 10;
  prims[1].height = 10;
  prims[1].fill = {0, 0, 0, 1};
  prims[1].blur = 2;
  prims[2].x = 0;
  prims[2].y = 5;
  prims[2].width = 10;
  prims[2].height = 10;
  prims[2].fill = green;
  prims[2].border_width = 2;
  prims[2].border_color = blue;
  return prims;
}

// The window as the window server composites it, at the display's own resolution: what is on the
// screen, not what the renderer meant to draw. A process may read back its own windows without
// the screen recording permission. CGWindowListCreateImage is gone from the macOS 15 SDK but not
// from the system, so it is looked up; where it is not there either, or the screen is locked, the
// caller skips.
std::optional<ui::detail::offscreen_image_t> capture_window(vui::window_t &window)
{
  using capture_t = CGImageRef (*)(CGRect, CGWindowListOption, CGWindowID, CGWindowImageOption);
  static const auto capture = reinterpret_cast<capture_t>(dlsym(RTLD_DEFAULT, "CGWindowListCreateImage"));
  if (!capture)
    return std::nullopt;
  // A locked screen gives back an empty image for every window.
  NSDictionary *session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
  if ([session[@"CGSSessionScreenIsLocked"] boolValue])
    return std::nullopt;
  NSWindow *ns_window = (__bridge NSWindow *)window.native().handle;
  CGImageRef image = capture(CGRectNull, kCGWindowListOptionIncludingWindow, CGWindowID([ns_window windowNumber]), kCGWindowImageBoundsIgnoreFraming | kCGWindowImageBestResolution);
  if (!image)
    return std::nullopt;
  ui::detail::offscreen_image_t out;
  out.extent = {int(CGImageGetWidth(image)), int(CGImageGetHeight(image))};
  out.rgba.resize(std::size_t(out.extent.width) * std::size_t(out.extent.height) * 4);
  // Drawn into a bitmap of our own layout, whatever the window server's is.
  CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
  CGContextRef context = CGBitmapContextCreate(out.rgba.data(), std::size_t(out.extent.width), std::size_t(out.extent.height), 8, std::size_t(out.extent.width) * 4, srgb,
                                               uint32_t(kCGImageAlphaPremultipliedLast) | uint32_t(kCGBitmapByteOrder32Big));
  CGContextDrawImage(context, CGRectMake(0, 0, out.extent.width, out.extent.height), image);
  CGContextRelease(context);
  CGColorSpaceRelease(srgb);
  CGImageRelease(image);
  return out;
}
} // namespace

TEST_CASE("metal: the UI pipeline draws rounded corners, borders and shadows")
{
  if (!have_metal())
  {
    MESSAGE("no Metal device here, skipped");
    return;
  }
  const auto prims = shapes();
  const std::vector<ui::run_t> runs{{0, 1, 0, 0}, {1, 2, 38, 0}};
  ui::display_list_t list;
  list.prims = prims;
  list.runs = runs;
  list.background = {1, 1, 1, 1};
  list.logical = {50, 50};
  list.framebuffer = {100, 100};
  list.scale = 2;

  std::string why;
  auto image = ui::detail::render_offscreen_metal(list, why);
  REQUIRE_MESSAGE(image.has_value(), why);
  MESSAGE("rendered on " << image->device);
  CHECK(image->extent == vui::extent_t{100, 100});
  REQUIRE(image->rgba.size() == 100u * 100u * 4u);
  // The red box's centre, and a point inside its square bounds but outside the rounded corner.
  CHECK(matches(pixel(*image, 40, 40), {255, 0, 0, 255}));
  CHECK(matches(pixel(*image, 11, 11), white));
  CHECK(matches(pixel(*image, 40, 11), {255, 0, 0, 255}));
  // The green box: its border (blue) at the edge, green in the middle.
  CHECK(matches(pixel(*image, 77, 11), {0, 0, 255, 255}));
  CHECK(matches(pixel(*image, 86, 20), {0, 255, 0, 255}));
  // The shadow is grey, and soft at its edge.
  const auto shadow = pixel(*image, 86, 50);
  CHECK(shadow[0] < 200);
  CHECK(shadow[0] > 0);
  const auto edge = pixel(*image, 86, 62);
  CHECK(edge[0] > shadow[0]);
  CHECK(edge[0] < 255);
  CHECK(matches(pixel(*image, 50, 95), white));
  compare_with_vulkan(std::span<const ui::display_list_t>(&list, 1), *image);
  compare_with_gl(std::span<const ui::display_list_t>(&list, 1), *image);
}

TEST_CASE("metal: a run's clip cuts what it draws to whole pixels")
{
  if (!have_metal())
  {
    MESSAGE("no Metal device here, skipped");
    return;
  }
  std::vector<ui::prim_t> prims(1);
  prims[0].width = 40;
  prims[0].height = 40;
  prims[0].fill = blue;
  // Clipped to x 10..20, y 5..25 in logical units, at scale 2.
  std::vector<ui::run_t> runs(1);
  runs[0].count = 1;
  runs[0].clip[0] = 10;
  runs[0].clip[1] = 5;
  runs[0].clip[2] = 20;
  runs[0].clip[3] = 25;
  ui::display_list_t list;
  list.prims = prims;
  list.runs = runs;
  list.background = {1, 1, 1, 1};
  list.logical = {40, 40};
  list.framebuffer = {80, 80};
  list.scale = 2;
  std::string why;
  auto image = ui::detail::render_offscreen_metal(list, why);
  REQUIRE_MESSAGE(image.has_value(), why);
  CHECK(matches(pixel(*image, 20, 10), {0, 0, 255, 255}));
  CHECK(matches(pixel(*image, 39, 49), {0, 0, 255, 255}));
  CHECK(matches(pixel(*image, 19, 10), white));
  CHECK(matches(pixel(*image, 40, 10), white));
  CHECK(matches(pixel(*image, 20, 9), white));
  CHECK(matches(pixel(*image, 20, 50), white));
  compare_with_vulkan(std::span<const ui::display_list_t>(&list, 1), *image);
  compare_with_gl(std::span<const ui::display_list_t>(&list, 1), *image);
}

TEST_CASE("metal: coverage comes from the glyph atlas texel for texel, and a dirty rectangle reaches it")
{
  if (!have_metal())
  {
    MESSAGE("no Metal device here, skipped");
    return;
  }
  // An 8x8 glyph atlas: the left half full coverage, the right half none.
  std::vector<std::uint8_t> before(8 * 8, 0);
  for (int y = 0; y < 8; ++y)
    for (int x = 0; x < 4; ++x)
      before[std::size_t(y * 8 + x)] = 255;
  // The same atlas a frame later, its right half written too: one generation, one dirty rectangle.
  std::vector<std::uint8_t> after(8 * 8, 255);
  // A black 8x8 coverage prim anchored at (10, 10), reading the atlas from texel (0, 0).
  std::vector<ui::prim_t> prims(1);
  prims[0].kind = ui::prim_kind_t::coverage;
  prims[0].x = 10;
  prims[0].y = 10;
  prims[0].width = 8;
  prims[0].height = 8;
  prims[0].fill = {0, 0, 0, 1};
  const std::vector<ui::run_t> runs{{0, 1, 0, 0}};
  std::vector<ui::display_list_t> lists(2);
  for (auto &list : lists)
  {
    list.prims = prims;
    list.runs = runs;
    list.background = {1, 1, 1, 1};
    list.logical = {32, 32};
    list.framebuffer = {32, 32};
    list.scale = 1;
  }
  lists[0].atlas = {before, {8, 8}, {0, 0, 8, 8}, 7, 1};
  lists[1].atlas = {after, {8, 8}, {4, 0, 4, 8}, 7, 1};

  std::string why;
  auto first = ui::detail::render_offscreen_metal(std::span<const ui::display_list_t>(lists).first(1), why);
  REQUIRE_MESSAGE(first.has_value(), why);
  CHECK(matches(pixel(*first, 11, 12), {0, 0, 0, 255}));
  CHECK(matches(pixel(*first, 13, 17), {0, 0, 0, 255}));
  CHECK(matches(pixel(*first, 14, 12), white));
  CHECK(matches(pixel(*first, 9, 12), white));
  auto second = ui::detail::render_offscreen_metal(lists, why);
  REQUIRE_MESSAGE(second.has_value(), why);
  CHECK(matches(pixel(*second, 11, 12), {0, 0, 0, 255}));
  CHECK(matches(pixel(*second, 16, 12), {0, 0, 0, 255}));
  CHECK(matches(pixel(*second, 18, 12), white));
  compare_with_vulkan(lists, *second);
  compare_with_gl(lists, *second);
}

TEST_CASE("metal: an image is sampled from the image atlas, rounded and faded as asked")
{
  if (!have_metal())
  {
    MESSAGE("no Metal device here, skipped");
    return;
  }
  // A 4x4 image of four 2x2 quadrants, in a 6x6 atlas with the border the engine would give it.
  const std::array<std::array<std::uint8_t, 4>, 4> colours{{{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 0, 255}}};
  std::vector<std::uint8_t> atlas(6 * 6 * 4);
  for (int y = 0; y < 6; ++y)
  {
    for (int x = 0; x < 6; ++x)
    {
      const int ix = std::clamp(x - 1, 0, 3);
      const int iy = std::clamp(y - 1, 0, 3);
      const auto &c = colours[std::size_t((iy / 2) * 2 + ix / 2)];
      std::copy(c.begin(), c.end(), atlas.begin() + (std::ptrdiff_t(y) * 6 + x) * 4);
    }
  }
  std::vector<ui::prim_t> prims(2);
  for (auto &p : prims)
  {
    p.kind = ui::prim_kind_t::image;
    p.radii[0] = 1;
    p.radii[1] = 1;
    p.radii[2] = 4;
    p.radii[3] = 4;
  }
  prims[0].x = 5;
  prims[0].y = 5;
  prims[0].width = 40;
  prims[0].height = 40;
  prims[0].border_width = 8;
  prims[0].fill = {1, 1, 1, 1};
  prims[1].x = 50;
  prims[1].y = 5;
  prims[1].width = 20;
  prims[1].height = 20;
  prims[1].fill = {1, 1, 1, 0.5f};
  const std::vector<ui::run_t> runs{{0, 2, 0, 0}};
  ui::display_list_t list;
  list.prims = prims;
  list.runs = runs;
  list.background = {1, 1, 1, 1};
  list.logical = {75, 50};
  list.framebuffer = {150, 100};
  list.scale = 2;
  list.images = {atlas, {6, 6}, {0, 0, 6, 6}, 1, 4};

  std::string why;
  auto image = ui::detail::render_offscreen_metal(list, why);
  REQUIRE_MESSAGE(image.has_value(), why);
  CHECK(matches(pixel(*image, 30, 30), {255, 0, 0, 255}));
  CHECK(matches(pixel(*image, 70, 30), {0, 255, 0, 255}));
  CHECK(matches(pixel(*image, 30, 70), {0, 0, 255, 255}));
  CHECK(matches(pixel(*image, 70, 70), {255, 255, 0, 255}));
  CHECK(matches(pixel(*image, 11, 11), white));
  CHECK(matches(pixel(*image, 30, 11), {255, 0, 0, 255}, 40));
  const auto faded = pixel(*image, 105, 15);
  CHECK(faded[0] > 240);
  CHECK(faded[1] > 100);
  CHECK(faded[1] < 230);
  compare_with_vulkan(std::span<const ui::display_list_t>(&list, 1), *image);
  compare_with_gl(std::span<const ui::display_list_t>(&list, 1), *image);
}

TEST_CASE("metal: a window asked for Metal draws its frames through it")
{
  if (!have_metal())
  {
    MESSAGE("no Metal device here, skipped");
    return;
  }
  struct boxes_t
  {
    ui::node_t view() const
    {
      return ui::row_t{.gap = 4, .children = {ui::box_t{.size = {40, 30}, .color = red, .radius = 6}, ui::box_t{.size = {40, 30}, .color = green}}};
    }
  };
  struct seen_t
  {
    std::vector<std::string> reports;
    int frames = 0;
  };
  vio::event_loop_t loop;
  seen_t seen;
  run_gui_test(loop, [](vio::event_loop_t &loop, seen_t &seen) -> vio::task_t<void> {
    auto display = vui::display_t::open(loop);
    REQUIRE(display.has_value());
    {
      auto window = vui::window_t::create(*display, {.title = "metal", .size = {200, 120}});
      REQUIRE(window.has_value());
      boxes_t root;
      ui::run_config_t config;
      config.api = ui::render_api_t::metal;
      config.on_renderer = [&seen](std::string_view what) { seen.reports.emplace_back(what); };
      config.on_stats = [&seen](const ui::frame_stats_t &) { ++seen.frames; };
      auto running = ui::run(*window, root, std::move(config));
      for (int i = 0; i < 100 && seen.frames < 3; ++i)
        (void)co_await vio::sleep(loop, 20ms);
      window->close();
      co_await std::move(running);
    }
    loop.stop();
  }(loop, seen));
  REQUIRE(!seen.reports.empty());
  MESSAGE("renderer: " << seen.reports.front());
  CHECK(seen.reports.front().starts_with("metal: "));
  CHECK(seen.reports.size() == 1);
  CHECK(seen.frames >= 1);
}

// A program that already draws with Metal lends its device (G98), and leaves the API open.
TEST_CASE("metal: a window draws on a device the program lends")
{
  id<MTLDevice> lent = MTLCreateSystemDefaultDevice();
  if (!lent)
  {
    MESSAGE("no Metal device here, skipped");
    return;
  }
  struct boxes_t
  {
    ui::node_t view() const
    {
      return ui::row_t{.gap = 4, .children = {ui::box_t{.size = {40, 30}, .color = red, .radius = 6}, ui::box_t{.size = {40, 30}, .color = green}}};
    }
  };
  struct seen_t
  {
    std::vector<std::string> reports;
    int frames = 0;
  };
  vio::event_loop_t loop;
  seen_t seen;
  void *device = (__bridge void *)lent;
  run_gui_test(loop, [](vio::event_loop_t &loop, seen_t &seen, void *device) -> vio::task_t<void> {
    auto display = vui::display_t::open(loop);
    REQUIRE(display.has_value());
    {
      auto window = vui::window_t::create(*display, {.title = "metal, lent", .size = {200, 120}});
      REQUIRE(window.has_value());
      boxes_t root;
      ui::run_config_t config;
      config.metal_device = ui::metal_device_t{device};
      config.on_renderer = [&seen](std::string_view what) { seen.reports.emplace_back(what); };
      config.on_stats = [&seen](const ui::frame_stats_t &) { ++seen.frames; };
      auto running = ui::run(*window, root, std::move(config));
      for (int i = 0; i < 100 && seen.frames < 3; ++i)
        (void)co_await vio::sleep(loop, 20ms);
      window->close();
      co_await std::move(running);
    }
    loop.stop();
  }(loop, seen, device));
  REQUIRE(!seen.reports.empty());
  MESSAGE("renderer: " << seen.reports.front());
  CHECK(seen.reports.front().starts_with("metal: "));
  CHECK(seen.reports.front().ends_with("(the program's device)"));
  CHECK(seen.frames >= 1);
}

namespace
{
// A window drawn through `api` shows text, a rounded box and its colour on the screen, read back
// from the window server; the renderer that drew it describes itself starting with `drawn_by`.
void check_on_screen(ui::render_api_t api, std::string_view drawn_by)
{
  struct scene_t
  {
    ui::node_t view() const
    {
      return ui::row_t{.gap = 10,
                       .padding = {10, 10},
                       .children = {ui::box_t{.size = {60, 60}, .color = red, .radius = 12}, ui::text_t{.text = "Hello", .size = 40, .color = {0, 0, 0, 1}}}};
    }
  };
  struct seen_t
  {
    std::vector<std::string> reports;
    int frames = 0;
    std::optional<ui::detail::offscreen_image_t> image;
    float scale = 1;
  };
  vio::event_loop_t loop;
  seen_t seen;
  run_gui_test(loop, [](vio::event_loop_t &loop, seen_t &seen, ui::render_api_t api) -> vio::task_t<void> {
    auto display = vui::display_t::open(loop);
    REQUIRE(display.has_value());
    {
      auto window = vui::window_t::create(*display, {.title = "on the screen", .size = {240, 80}});
      REQUIRE(window.has_value());
      scene_t root;
      ui::run_config_t config;
      config.api = api;
      config.background = {1, 1, 1, 1};
      config.on_renderer = [&seen](std::string_view what) { seen.reports.emplace_back(what); };
      config.on_stats = [&seen](const ui::frame_stats_t &) { ++seen.frames; };
      auto running = ui::run(*window, root, std::move(config));
      for (int i = 0; i < 100 && seen.frames < 3; ++i)
        (void)co_await vio::sleep(loop, 20ms);
      // A frame presented is on the screen by the next refresh or two.
      (void)co_await vio::sleep(loop, 100ms);
      seen.image = capture_window(*window);
      seen.scale = window->scale();
      window->close();
      co_await std::move(running);
    }
    loop.stop();
  }(loop, seen, api));
  REQUIRE(!seen.reports.empty());
  MESSAGE("renderer: " << seen.reports.front());
  CHECK(seen.reports.front().starts_with(drawn_by));
  REQUIRE(seen.frames >= 1);
  if (!seen.image)
  {
    MESSAGE("the window could not be read back from the window server (is the screen locked?), skipped");
    return;
  }
  const auto &image = *seen.image;
  const float s = seen.scale;
  // The image is the whole window, title bar and all; the content is its lower part.
  REQUIRE(image.extent.width == int(240 * s));
  REQUIRE(image.extent.height >= int(80 * s));
  const int top = image.extent.height - int(80 * s);
  const auto at = [&](float x, float y) { return pixel(image, int(x * s), top + int(y * s)); };
  // The box's middle is red, its rounded corner is the white background, and so is the margin.
  CHECK(matches(at(40, 40), {255, 0, 0, 255}, 8));
  CHECK(matches(at(11, 11), white, 8));
  CHECK(matches(at(5, 40), white, 2));
  // The text is to the right of the box: dark ink there, and nothing past its end.
  int ink = 0;
  int stray = 0;
  // From below the title bar's dark bottom line, which the window server draws over the
  // content's first row.
  for (int y = top + int(2 * s); y < image.extent.height; ++y)
  {
    for (int x = int(80 * s); x < image.extent.width; ++x)
    {
      // The window's own rounded corners are transparent, not ink.
      const auto p = pixel(image, x, y);
      if (p[3] == 255 && p[0] < 100)
        (x < int(200 * s) ? ink : stray) += 1;
    }
  }
  MESSAGE("dark pixels of the text: " << ink);
  CHECK(ink > int(200 * s * s));
  CHECK(stray == 0);
}
} // namespace

// Metal is what a program that leaves the API open gets on a Mac (G103), and what it draws reaches
// the screen.
TEST_CASE("metal: a window left at automatic draws text and boxes on the screen through Metal")
{
  if (!have_metal())
  {
    MESSAGE("no Metal device here, skipped");
    return;
  }
  if (const char *asked = std::getenv("VUI_RENDER_API"); asked && *asked)
  {
    MESSAGE("VUI_RENDER_API is set, skipped");
    return;
  }
  check_on_screen(ui::render_api_t::automatic, "metal: ");
}

// The GL renderer draws the same, text included, which the stopgap before it never did (G106).
TEST_CASE("gl: a window asked for GL draws text and boxes on the screen")
{
  check_on_screen(ui::render_api_t::gl, "gl: ");
}

// A live resize, driven by events posted to the application's own queue (the real pointer is not
// moved): the window's edge is pressed, dragged, held and let go. Metal presents inside the Core
// Animation transaction while the size changes, and frames go on being drawn at the new sizes.
TEST_CASE("metal: frames are drawn through a live resize, and the window ends at its new size")
{
  if (!have_metal())
  {
    MESSAGE("no Metal device here, skipped");
    return;
  }
  struct scene_t
  {
    ui::node_t view() const
    {
      return ui::box_t{.color = red, .radius = 12};
    }
  };
  struct seen_t
  {
    int frames = 0;
    int frames_resizing = 0;
    std::vector<std::string> reports;
    vui::extent_t before;
    vui::extent_t after;
    std::optional<ui::detail::offscreen_image_t> image;
    float scale = 1;
  };
  vio::event_loop_t loop;
  seen_t seen;
  run_gui_test(loop, [](vio::event_loop_t &loop, seen_t &seen) -> vio::task_t<void> {
    auto display = vui::display_t::open(loop);
    REQUIRE(display.has_value());
    {
      auto window = vui::window_t::create(*display, {.title = "metal, resized", .size = {200, 120}});
      REQUIRE(window.has_value());
      NSWindow *ns_window = (__bridge NSWindow *)window->native().handle;
      NSView *view = (__bridge NSView *)window->native().view;
      scene_t root;
      ui::run_config_t config;
      config.api = ui::render_api_t::metal;
      config.background = {1, 1, 1, 1};
      config.on_renderer = [&seen](std::string_view what) { seen.reports.emplace_back(what); };
      config.on_stats = [&seen, view](const ui::frame_stats_t &) {
        ++seen.frames;
        if ([view inLiveResize])
          ++seen.frames_resizing;
      };
      auto running = ui::run(*window, root, std::move(config));
      for (int i = 0; i < 100 && seen.frames < 3; ++i)
        (void)co_await vio::sleep(loop, 20ms);
      seen.before = window->size();
      // The lower right corner, in the window's own coordinates (origin at the lower left).
      const NSRect frame = [ns_window frame];
      NSPoint at = NSMakePoint(frame.size.width - 2, 2);
      const auto post = [&](NSEventType type, NSPoint where) {
        NSEvent *event = [NSEvent mouseEventWithType:type location:where modifierFlags:0 timestamp:[[NSProcessInfo processInfo] systemUptime] windowNumber:[ns_window windowNumber] context:nil eventNumber:0 clickCount:1 pressure:type == NSEventTypeLeftMouseUp ? 0 : 1];
        [NSApp postEvent:event atStart:NO];
      };
      post(NSEventTypeLeftMouseDown, at);
      for (int i = 0; i < 20; ++i)
      {
        at.x += 3;
        at.y -= 2;
        post(NSEventTypeLeftMouseDragged, at);
      }
      // Held there a while, as a hand holds the edge: the loop turns inside AppKit's resize
      // tracking, and draws, until the release.
      for (int i = 0; i < 10; ++i)
        (void)co_await vio::sleep(loop, 20ms);
      post(NSEventTypeLeftMouseUp, at);
      for (int i = 0; i < 50 && !(window->size() != seen.before && ![view inLiveResize]); ++i)
        (void)co_await vio::sleep(loop, 20ms);
      for (int i = 0; i < 10; ++i)
        (void)co_await vio::sleep(loop, 20ms);
      seen.after = window->size();
      seen.image = capture_window(*window);
      seen.scale = window->scale();
      window->close();
      co_await std::move(running);
    }
    loop.stop();
  }(loop, seen));
  MESSAGE("size " << seen.before.width << "x" << seen.before.height << " -> " << seen.after.width << "x" << seen.after.height << ", frames " << seen.frames << ", during the resize " << seen.frames_resizing);
  CHECK(seen.after.width > seen.before.width);
  CHECK(seen.after.height > seen.before.height);
  CHECK(seen.frames_resizing > 0);
  if (!seen.image)
  {
    MESSAGE("the window could not be read back from the window server (is the screen locked?)");
    return;
  }
  // The box fills the window at its new size: red well inside its new lower right corner, which
  // lies outside the size it had.
  const auto &image = *seen.image;
  const float s = seen.scale;
  REQUIRE(image.extent.width == int(float(seen.after.width) * s));
  const int top = image.extent.height - int(float(seen.after.height) * s);
  CHECK(matches(pixel(image, int(float(seen.after.width - 20) * s), top + int(float(seen.after.height - 20) * s)), {255, 0, 0, 255}, 8));
  CHECK(matches(pixel(image, int(float(seen.after.width / 2) * s), top + int(float(seen.after.height / 2) * s)), {255, 0, 0, 255}, 8));
}
