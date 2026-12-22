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
// renderer's image of the same list, a window drawn through it, and a texture of the program's own
// shown on a lent device (G107). Every test is skipped, with the reason printed, where there is no
// Metal device.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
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

namespace
{
constexpr vui::color_t red{1, 0, 0, 1};
constexpr vui::color_t green{0, 1, 0, 1};
constexpr vui::color_t blue{0, 0, 1, 1};
constexpr std::array<int, 4> white{255, 255, 255, 255};

bool have_metal()
{
  return MTLCreateSystemDefaultDevice() != nil;
}

std::array<int, 4> pixel(const vui::internal::offscreen_image_t &image, int x, int y)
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
void compare_with_vulkan(std::span<const vui::display_list_t> lists, const vui::internal::offscreen_image_t &metal)
{
  std::string why;
  auto vulkan = vui::internal::render_offscreen_vulkan(lists, why);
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
void compare_with_gl(std::span<const vui::display_list_t> lists, const vui::internal::offscreen_image_t &metal)
{
  vio::event_loop_t loop;
  std::optional<vui::internal::offscreen_image_t> gl;
  std::string why;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::span<const vui::display_list_t> lists, std::optional<vui::internal::offscreen_image_t> &gl, std::string &why) -> vio::task_t<void> {
    auto display = vui::display_t::open(loop);
    REQUIRE(display.has_value());
    {
      auto window = vui::window_t::create(*display, {.title = "gl offscreen", .size = {64, 64}, .visible = false});
      REQUIRE(window.has_value());
      gl = vui::internal::render_offscreen_gl(*window, lists, why);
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
  if (different > metal.rgba.size() / 200)
  {
    // Where the two disagree, for whoever reads this in a CI log with no Mac at hand.
    int left = metal.extent.width, top = metal.extent.height, right = -1, bottom = -1;
    std::size_t pixels = 0;
    std::string first;
    for (int y = 0; y < metal.extent.height; ++y)
    {
      for (int x = 0; x < metal.extent.width; ++x)
      {
        const auto m = pixel(metal, x, y);
        const auto g = pixel(*gl, x, y);
        if (matches(m, g))
          continue;
        left = std::min(left, x);
        top = std::min(top, y);
        right = std::max(right, x);
        bottom = std::max(bottom, y);
        if (++pixels <= 4)
        {
          first += " (" + std::to_string(x) + "," + std::to_string(y) + ") metal";
          for (const int c : m)
            first += " " + std::to_string(c);
          first += " gl";
          for (const int c : g)
            first += " " + std::to_string(c);
        }
      }
    }
    MESSAGE("they differ in " << pixels << " pixels, all inside x " << left << ".." << right << ", y " << top << ".." << bottom << "; the first:" << first);
  }
  CHECK(different <= metal.rgba.size() / 200);
}

std::vector<vui::prim_t> shapes()
{
  // A 100x100 target at scale 2: 50x50 logical units, as the Vulkan test of the same draws.
  std::vector<vui::prim_t> prims(3);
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
std::optional<vui::internal::offscreen_image_t> capture_window(vui::window_t &window)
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
  vui::internal::offscreen_image_t out;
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
  const std::vector<vui::run_t> runs{{0, 1, 0, 0}, {1, 2, 38, 0}};
  vui::display_list_t list;
  list.prims = prims;
  list.runs = runs;
  list.background = {1, 1, 1, 1};
  list.logical = {50, 50};
  list.framebuffer = {100, 100};
  list.scale = 2;

  std::string why;
  auto image = vui::internal::render_offscreen_metal(list, why);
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
  compare_with_vulkan(std::span<const vui::display_list_t>(&list, 1), *image);
  compare_with_gl(std::span<const vui::display_list_t>(&list, 1), *image);
}

TEST_CASE("metal: a run's clip cuts what it draws to whole pixels")
{
  if (!have_metal())
  {
    MESSAGE("no Metal device here, skipped");
    return;
  }
  std::vector<vui::prim_t> prims(1);
  prims[0].width = 40;
  prims[0].height = 40;
  prims[0].fill = blue;
  // Clipped to x 10..20, y 5..25 in logical units, at scale 2.
  std::vector<vui::run_t> runs(1);
  runs[0].count = 1;
  runs[0].clip[0] = 10;
  runs[0].clip[1] = 5;
  runs[0].clip[2] = 20;
  runs[0].clip[3] = 25;
  vui::display_list_t list;
  list.prims = prims;
  list.runs = runs;
  list.background = {1, 1, 1, 1};
  list.logical = {40, 40};
  list.framebuffer = {80, 80};
  list.scale = 2;
  std::string why;
  auto image = vui::internal::render_offscreen_metal(list, why);
  REQUIRE_MESSAGE(image.has_value(), why);
  CHECK(matches(pixel(*image, 20, 10), {0, 0, 255, 255}));
  CHECK(matches(pixel(*image, 39, 49), {0, 0, 255, 255}));
  CHECK(matches(pixel(*image, 19, 10), white));
  CHECK(matches(pixel(*image, 40, 10), white));
  CHECK(matches(pixel(*image, 20, 9), white));
  CHECK(matches(pixel(*image, 20, 50), white));
  compare_with_vulkan(std::span<const vui::display_list_t>(&list, 1), *image);
  compare_with_gl(std::span<const vui::display_list_t>(&list, 1), *image);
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
  std::vector<vui::prim_t> prims(1);
  prims[0].kind = vui::prim_kind_t::coverage;
  prims[0].x = 10;
  prims[0].y = 10;
  prims[0].width = 8;
  prims[0].height = 8;
  prims[0].fill = {0, 0, 0, 1};
  const std::vector<vui::run_t> runs{{0, 1, 0, 0}};
  std::vector<vui::display_list_t> lists(2);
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
  auto first = vui::internal::render_offscreen_metal(std::span<const vui::display_list_t>(lists).first(1), why);
  REQUIRE_MESSAGE(first.has_value(), why);
  CHECK(matches(pixel(*first, 11, 12), {0, 0, 0, 255}));
  CHECK(matches(pixel(*first, 13, 17), {0, 0, 0, 255}));
  CHECK(matches(pixel(*first, 14, 12), white));
  CHECK(matches(pixel(*first, 9, 12), white));
  auto second = vui::internal::render_offscreen_metal(lists, why);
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
  std::vector<vui::prim_t> prims(2);
  for (auto &p : prims)
  {
    p.kind = vui::prim_kind_t::image;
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
  const std::vector<vui::run_t> runs{{0, 2, 0, 0}};
  vui::display_list_t list;
  list.prims = prims;
  list.runs = runs;
  list.background = {1, 1, 1, 1};
  list.logical = {75, 50};
  list.framebuffer = {150, 100};
  list.scale = 2;
  list.images = {atlas, {6, 6}, {0, 0, 6, 6}, 1, 4};

  std::string why;
  auto image = vui::internal::render_offscreen_metal(list, why);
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
  compare_with_vulkan(std::span<const vui::display_list_t>(&list, 1), *image);
  compare_with_gl(std::span<const vui::display_list_t>(&list, 1), *image);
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
    vui::node_t view() const
    {
      return vui::row_t{.gap = 4, .children = {vui::box_t{.size = {40, 30}, .color = red, .radius = 6}, vui::box_t{.size = {40, 30}, .color = green}}};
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
      vui::run_config_t config;
      config.api = vui::render_api_t::metal;
      config.on_renderer = [&seen](std::string_view what) { seen.reports.emplace_back(what); };
      config.on_stats = [&seen](const vui::frame_stats_t &) { ++seen.frames; };
      auto running = vui::run(*window, root, std::move(config));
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
    vui::node_t view() const
    {
      return vui::row_t{.gap = 4, .children = {vui::box_t{.size = {40, 30}, .color = red, .radius = 6}, vui::box_t{.size = {40, 30}, .color = green}}};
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
      vui::run_config_t config;
      config.metal_device = vui::metal_device_t{device};
      config.on_renderer = [&seen](std::string_view what) { seen.reports.emplace_back(what); };
      config.on_stats = [&seen](const vui::frame_stats_t &) { ++seen.frames; };
      auto running = vui::run(*window, root, std::move(config));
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
void check_on_screen(vui::render_api_t api, std::string_view drawn_by)
{
  struct scene_t
  {
    vui::node_t view() const
    {
      return vui::row_t{.gap = 10,
                        .padding = {10, 10},
                        .children = {vui::box_t{.size = {60, 60}, .color = red, .radius = 12}, vui::text_t{.text = "Hello", .size = 40, .color = {0, 0, 0, 1}}}};
    }
  };
  struct seen_t
  {
    std::vector<std::string> reports;
    int frames = 0;
    std::optional<vui::internal::offscreen_image_t> image;
    float scale = 1;
  };
  vio::event_loop_t loop;
  seen_t seen;
  run_gui_test(loop, [](vio::event_loop_t &loop, seen_t &seen, vui::render_api_t api) -> vio::task_t<void> {
    auto display = vui::display_t::open(loop);
    REQUIRE(display.has_value());
    {
      auto window = vui::window_t::create(*display, {.title = "on the screen", .size = {240, 80}});
      REQUIRE(window.has_value());
      scene_t root;
      vui::run_config_t config;
      config.api = api;
      config.background = {1, 1, 1, 1};
      config.on_renderer = [&seen](std::string_view what) { seen.reports.emplace_back(what); };
      config.on_stats = [&seen](const vui::frame_stats_t &) { ++seen.frames; };
      auto running = vui::run(*window, root, std::move(config));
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
  check_on_screen(vui::render_api_t::automatic, "metal: ");
}

// The GL renderer draws the same, text included, which the stopgap before it never did (G106).
TEST_CASE("gl: a window asked for GL draws text and boxes on the screen")
{
  check_on_screen(vui::render_api_t::gl, "gl: ");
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
    vui::node_t view() const
    {
      return vui::box_t{.color = red, .radius = 12};
    }
  };
  struct seen_t
  {
    int frames = 0;
    int frames_drawn = 0;
    int frames_resizing = 0;
    // How far the test has come, for when it does not finish.
    const char *stage = "opening the window";
    std::vector<std::string> reports;
    vui::extent_t before;
    vui::extent_t after;
    std::optional<vui::internal::offscreen_image_t> image;
    float scale = 1;
  };
  vio::event_loop_t loop;
  seen_t seen;
  INFO("stopped while " << seen.stage << ", after " << seen.frames << " frames, " << seen.frames_drawn << " of them drawn and " << seen.frames_resizing << " during the resize");
  run_gui_test(loop, [](vio::event_loop_t &loop, seen_t &seen) -> vio::task_t<void> {
    auto display = vui::display_t::open(loop);
    REQUIRE(display.has_value());
    {
      auto window = vui::window_t::create(*display, {.title = "metal, resized", .size = {200, 120}});
      REQUIRE(window.has_value());
      NSWindow *ns_window = (__bridge NSWindow *)window->native().handle;
      NSView *view = (__bridge NSView *)window->native().view;
      scene_t root;
      vui::run_config_t config;
      config.api = vui::render_api_t::metal;
      config.background = {1, 1, 1, 1};
      config.on_renderer = [&seen](std::string_view what) { seen.reports.emplace_back(what); };
      config.on_stats = [&seen, view](const vui::frame_stats_t &stats) {
        ++seen.frames;
        if (stats.presented)
          ++seen.frames_drawn;
        if ([view inLiveResize])
          ++seen.frames_resizing;
      };
      auto running = vui::run(*window, root, std::move(config));
      seen.stage = "waiting for the first frames";
      for (int i = 0; i < 100 && seen.frames < 3; ++i)
        (void)co_await vio::sleep(loop, 20ms);
      seen.before = window->size();
      seen.stage = "holding the window's edge";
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
      seen.stage = "waiting for the resize to end";
      post(NSEventTypeLeftMouseUp, at);
      for (int i = 0; i < 50 && !(window->size() != seen.before && ![view inLiveResize]); ++i)
        (void)co_await vio::sleep(loop, 20ms);
      seen.stage = "waiting after the resize";
      for (int i = 0; i < 10; ++i)
        (void)co_await vio::sleep(loop, 20ms);
      seen.after = window->size();
      seen.stage = "reading the window back";
      seen.image = capture_window(*window);
      seen.scale = window->scale();
      seen.stage = "closing the window";
      window->close();
      co_await std::move(running);
      seen.stage = "closing the display";
    }
    loop.stop();
  }(loop, seen));
  MESSAGE("size " << seen.before.width << "x" << seen.before.height << " -> " << seen.after.width << "x" << seen.after.height << ", frames " << seen.frames << " (" << seen.frames_drawn << " drawn), during the resize " << seen.frames_resizing);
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

// ---- a texture of the program's own (G107).

namespace
{
double to_linear(double c)
{
  return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

// Linear light as the byte an sRGB target stores.
int encoded8(double linear)
{
  const double c = linear <= 0.0031308 ? linear * 12.92 : 1.055 * std::pow(linear, 1.0 / 2.4) - 0.055;
  return int(std::lround(std::clamp(c, 0.0, 1.0) * 255.0));
}

// A texture of `texels` on `device`, four bytes each and rows from the top, that a shader can read.
id<MTLTexture> texture_of(id<MTLDevice> device, MTLPixelFormat format, NSUInteger width, NSUInteger height, const std::vector<std::uint8_t> &texels)
{
  MTLTextureDescriptor *info = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:width height:height mipmapped:NO];
  info.usage = MTLTextureUsageShaderRead;
  id<MTLTexture> texture = [device newTextureWithDescriptor:info];
  [texture replaceRegion:MTLRegionMake2D(0, 0, width, height) mipmapLevel:0 withBytes:texels.data() bytesPerRow:width * 4];
  return texture;
}

// Red and green over blue and a brown no channel of which survives a wrong decode.
const std::vector<std::uint8_t> four_texels{255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 128, 64, 32, 255};
constexpr std::array<int, 4> red_texel{255, 0, 0, 255};
constexpr std::array<int, 4> green_texel{0, 255, 0, 255};
constexpr std::array<int, 4> blue_texel{0, 0, 255, 255};
constexpr std::array<int, 4> brown_texel{128, 64, 32, 255};

// A texture prim as the toolkit makes one: the whole texture, opaque, its colour encoded.
vui::prim_t texture_prim(float x, float y, float width, float height, vui::texture_alpha_t alpha = vui::texture_alpha_t::opaque, bool is_encoded = true)
{
  vui::prim_t p;
  p.kind = vui::prim_kind_t::texture;
  p.x = x;
  p.y = y;
  p.width = width;
  p.height = height;
  p.radii[2] = 1;
  p.radii[3] = 1;
  p.fill = {1, 1, 1, 1};
  p.border_color = {float(alpha), is_encoded ? 1.0f : 0.0f, 0, 0};
  return p;
}

// Draw `prims`, each a run of its own showing the texture of the same index, 50 by 50 at twice the
// size on white, on the device the textures were made on.
std::optional<vui::internal::offscreen_image_t> draw_textures(id<MTLDevice> device, const std::vector<vui::prim_t> &prims, const std::vector<vui::native_texture_t> &textures)
{
  std::vector<vui::run_t> runs;
  for (std::uint32_t i = 0; i < prims.size(); ++i)
  {
    vui::run_t run{i, 1, 0, 0};
    run.texture = i + 1;
    runs.push_back(run);
  }
  vui::display_list_t list;
  list.prims = prims;
  list.runs = runs;
  list.textures = textures;
  list.background = {1, 1, 1, 1};
  list.logical = {50, 50};
  list.framebuffer = {100, 100};
  list.scale = 2;
  const vui::metal_device_t lent{(__bridge void *)device};
  std::string why;
  auto image = vui::internal::render_offscreen_metal(list, why, &lent);
  if (!image)
    FAIL("the program's device did not draw: " << why);
  return image;
}
} // namespace

TEST_CASE("metal: a texture of the program's own is drawn texel for texel")
{
  id<MTLDevice> device = MTLCreateSystemDefaultDevice();
  if (!device)
  {
    MESSAGE("no Metal device here, skipped");
    return;
  }
  // The same bytes in a plain format, which the shader decodes, and in an sRGB one, which the
  // sampler does: one picture.
  for (const MTLPixelFormat format : {MTLPixelFormatRGBA8Unorm, MTLPixelFormatRGBA8Unorm_sRGB})
  {
    CAPTURE(int(format));
    id<MTLTexture> made = texture_of(device, format, 2, 2, four_texels);
    const bool was_made = made != nil;
    REQUIRE(was_made);
    const auto texture = vui::metal_texture((__bridge void *)made);
    REQUIRE(bool(texture));
    CHECK(texture.api == vui::render_api_t::metal);
    CHECK(texture.encoded == (format == MTLPixelFormatRGBA8Unorm));
    auto image = draw_textures(device, {texture_prim(5, 5, 40, 40, texture.alpha, texture.encoded)}, {texture});
    REQUIRE(image.has_value());
    // Pixels 10 to 90. The filter blends between the centres of two texels, so each is read in
    // its outer quarter, where it alone reaches.
    CHECK(matches(pixel(*image, 20, 20), red_texel));
    CHECK(matches(pixel(*image, 80, 20), green_texel));
    CHECK(matches(pixel(*image, 20, 80), blue_texel));
    CHECK(matches(pixel(*image, 80, 80), brown_texel));
    CHECK(matches(pixel(*image, 10, 10), red_texel));
    CHECK(matches(pixel(*image, 89, 89), brown_texel));
    CHECK(matches(pixel(*image, 9, 20), white));
    CHECK(matches(pixel(*image, 90, 80), white));
  }
  // Told that plain bytes are linear light, the shader does not decode them: brighter.
  id<MTLTexture> made = texture_of(device, MTLPixelFormatRGBA8Unorm, 2, 2, four_texels);
  auto image = draw_textures(device, {texture_prim(5, 5, 40, 40, vui::texture_alpha_t::opaque, false)}, {vui::metal_texture((__bridge void *)made)});
  REQUIRE(image.has_value());
  CHECK(matches(pixel(*image, 80, 80), {encoded8(128 / 255.0), encoded8(64 / 255.0), encoded8(32 / 255.0), 255}));
}

TEST_CASE("metal: a texture's alpha is ignored, straight or premultiplied, as it says")
{
  id<MTLDevice> device = MTLCreateSystemDefaultDevice();
  if (!device)
  {
    MESSAGE("no Metal device here, skipped");
    return;
  }
  // One texel, half red at half alpha.
  id<MTLTexture> made = texture_of(device, MTLPixelFormatRGBA8Unorm, 1, 1, {128, 0, 0, 128});
  const auto texture = vui::metal_texture((__bridge void *)made);
  auto image = draw_textures(device,
                             {texture_prim(0, 0, 10, 10, vui::texture_alpha_t::opaque), texture_prim(10, 0, 10, 10, vui::texture_alpha_t::straight),
                              texture_prim(20, 0, 10, 10, vui::texture_alpha_t::premultiplied)},
                             {texture, texture, texture});
  REQUIRE(image.has_value());
  const double alpha = 128 / 255.0;
  const int rest = encoded8(1.0 - alpha);
  CHECK(matches(pixel(*image, 10, 10), {128, 0, 0, 255}));
  // Straight: half red in linear light over white.
  CHECK(matches(pixel(*image, 30, 10), {encoded8(to_linear(alpha) * alpha + 1.0 - alpha), rest, rest, 255}));
  // Premultiplied: 128 at alpha 128 is full red.
  CHECK(matches(pixel(*image, 50, 10), {255, rest, rest, 255}));
}

TEST_CASE("metal: a part of a texture, turned over, and a texture that is not this renderer's")
{
  id<MTLDevice> device = MTLCreateSystemDefaultDevice();
  if (!device)
  {
    MESSAGE("no Metal device here, skipped");
    return;
  }
  id<MTLTexture> made = texture_of(device, MTLPixelFormatRGBA8Unorm, 2, 2, four_texels);
  const auto texture = vui::metal_texture((__bridge void *)made);
  {
    // The right half: green over brown, and no red or blue even at its left edge.
    auto prim = texture_prim(5, 5, 40, 40);
    prim.radii[0] = 0.5f;
    prim.radii[2] = 0.5f;
    auto image = draw_textures(device, {prim}, {texture});
    REQUIRE(image.has_value());
    CHECK(matches(pixel(*image, 10, 20), green_texel));
    CHECK(matches(pixel(*image, 80, 20), green_texel));
    CHECK(matches(pixel(*image, 10, 80), brown_texel));
    CHECK(matches(pixel(*image, 80, 80), brown_texel));
  }
  {
    // Turned over: the bottom row on top.
    auto prim = texture_prim(5, 5, 40, 40);
    prim.radii[1] = 1;
    prim.radii[3] = -1;
    auto image = draw_textures(device, {prim}, {texture});
    REQUIRE(image.has_value());
    CHECK(matches(pixel(*image, 20, 20), blue_texel));
    CHECK(matches(pixel(*image, 80, 20), brown_texel));
    CHECK(matches(pixel(*image, 20, 80), red_texel));
    CHECK(matches(pixel(*image, 80, 80), green_texel));
  }
  {
    // Made for another renderer, or nothing at all: the background shows.
    auto for_vulkan = texture;
    for_vulkan.api = vui::render_api_t::vulkan;
    auto image = draw_textures(device, {texture_prim(5, 5, 20, 40), texture_prim(25, 5, 20, 40)}, {for_vulkan, vui::native_texture_t{}});
    REQUIRE(image.has_value());
    CHECK(matches(pixel(*image, 20, 20), white));
    CHECK(matches(pixel(*image, 80, 80), white));
  }
}

TEST_CASE("metal: metal_texture reads the texture's format and holds the texture")
{
  id<MTLDevice> device = MTLCreateSystemDefaultDevice();
  if (!device)
  {
    MESSAGE("no Metal device here, skipped");
    return;
  }
  CHECK(!vui::metal_texture(nullptr));
  __weak id<MTLTexture> watch = nil;
  @autoreleasepool
  {
    vui::native_texture_t held;
    @autoreleasepool
    {
      id<MTLTexture> made = texture_of(device, MTLPixelFormatBGRA8Unorm, 2, 2, four_texels);
      watch = made;
      held = vui::metal_texture((__bridge void *)made);
      CHECK(held.handle == (__bridge void *)made);
      CHECK(held.encoded);
      CHECK(held.alpha == vui::texture_alpha_t::opaque);
    }
    // The program has let go; the texture lives by what `held` keeps.
    const bool kept = watch != nil;
    CHECK(kept);
  }
  const bool gone = watch == nil;
  CHECK(gone);
  @autoreleasepool
  {
    // A float format is taken to hold linear light.
    MTLTextureDescriptor *floats = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float width:2 height:2 mipmapped:NO];
    floats.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> linear = [device newTextureWithDescriptor:floats];
    const bool have_linear = linear != nil;
    REQUIRE(have_linear);
    CHECK(!vui::metal_texture((__bridge void *)linear).encoded);
    // A texture no shader may read is no texture to show.
    MTLTextureDescriptor *target = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:2 height:2 mipmapped:NO];
    target.usage = MTLTextureUsageRenderTarget;
    target.storageMode = MTLStorageModePrivate;
    id<MTLTexture> unread = [device newTextureWithDescriptor:target];
    const bool have_unread = unread != nil;
    REQUIRE(have_unread);
    CHECK(!vui::metal_texture((__bridge void *)unread));
    // Nor one of integers, which the shader's float sampler cannot read.
    MTLTextureDescriptor *integers = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Uint width:2 height:2 mipmapped:NO];
    integers.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> counted = [device newTextureWithDescriptor:integers];
    const bool have_counted = counted != nil;
    REQUIRE(have_counted);
    CHECK(!vui::metal_texture((__bridge void *)counted));
  }
}

// The whole way: a node in a view, the device lent, the window drawn, and the same display list
// read back through the offscreen pipeline on the same device.
TEST_CASE("metal: a view shows a texture the program made on the device it lent")
{
  id<MTLDevice> lent = MTLCreateSystemDefaultDevice();
  if (!lent)
  {
    MESSAGE("no Metal device here, skipped");
    return;
  }
  struct shows_texture_t
  {
    vui::native_texture_t texture;
    vui::node_t view() const
    {
      return vui::column_t{.children = {
                             vui::box_t{.size = {40, 10}, .color = blue},
                             vui::texture_t{.size = {40, 40}, .texture = texture},
                             vui::box_t{.size = {40, 10}, .color = blue},
                           }};
    }
  };
  struct seen_t
  {
    std::vector<std::string> reports;
    int frames = 0;
    bool shape_checked = false;
    float pixels_per_unit = 1;
    std::optional<vui::internal::offscreen_image_t> image;
  };
  id<MTLTexture> made = texture_of(lent, MTLPixelFormatRGBA8Unorm, 2, 2, four_texels);
  const bool was_made = made != nil;
  REQUIRE(was_made);
  vio::event_loop_t loop;
  seen_t seen;
  void *device = (__bridge void *)lent;
  void *texture = (__bridge void *)made;
  run_gui_test(loop, [](vio::event_loop_t &loop, seen_t &seen, void *device, void *texture) -> vio::task_t<void> {
    auto display = vui::display_t::open(loop);
    REQUIRE(display.has_value());
    {
      auto window = vui::window_t::create(*display, {.title = "metal, a texture", .size = {200, 120}});
      REQUIRE(window.has_value());
      shows_texture_t root;
      root.texture = vui::metal_texture(texture);
      vui::run_config_t config;
      config.metal_device = vui::metal_device_t{device};
      config.on_renderer = [&seen](std::string_view what) { seen.reports.emplace_back(what); };
      config.on_display_list = [&seen, device, texture](const vui::display_list_t &list) {
        if (seen.shape_checked || list.textures.size() != 1)
          return;
        // The box, the texture alone in a run that names it, the box.
        seen.shape_checked = true;
        REQUIRE(list.runs.size() == 3);
        CHECK(list.runs[1].texture == 1);
        CHECK(list.runs[1].count == 1);
        CHECK(list.textures[0].handle == texture);
        seen.pixels_per_unit = float(list.framebuffer.width) / float(list.logical.width);
        const vui::metal_device_t shared{device};
        std::string why;
        seen.image = vui::internal::render_offscreen_metal(list, why, &shared);
      };
      config.on_stats = [&seen](const vui::frame_stats_t &) { ++seen.frames; };
      auto running = vui::run(*window, root, std::move(config));
      for (int i = 0; i < 100 && seen.frames < 3; ++i)
        (void)co_await vio::sleep(loop, 20ms);
      window->close();
      co_await std::move(running);
    }
    loop.stop();
  }(loop, seen, device, texture));
  REQUIRE(!seen.reports.empty());
  MESSAGE("renderer: " << seen.reports.front());
  CHECK(seen.reports.front().starts_with("metal: "));
  CHECK(seen.reports.front().ends_with("(the program's device)"));
  CHECK(seen.reports.size() == 1);
  CHECK(seen.frames >= 1);
  CHECK(seen.shape_checked);
  REQUIRE(seen.image.has_value());
  // The texture is 40 by 40 under a box 10 tall: each texel where it alone reaches.
  const auto at = [&seen](float x, float y) { return std::pair{int(x * seen.pixels_per_unit), int(y * seen.pixels_per_unit)}; };
  const auto [x0, y0] = at(5, 15);
  const auto [x1, y1] = at(35, 45);
  CHECK(matches(pixel(*seen.image, x0, y0), red_texel));
  CHECK(matches(pixel(*seen.image, x1, y0), green_texel));
  CHECK(matches(pixel(*seen.image, x0, y1), blue_texel));
  CHECK(matches(pixel(*seen.image, x1, y1), brown_texel));
}
