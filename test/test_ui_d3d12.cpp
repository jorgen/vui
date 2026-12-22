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

// The Direct3D 12 renderer (G93): its pixels, against the Vulkan renderer's where there is one, a
// real window drawn through it, a device and queue the program lends (G108) and textures of the
// program's own drawn on them (G107). Skipped, with the reason printed, where no D3D12 device is.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <vio/event_loop.h>
#include <vio/operation/sleep.h>
#include <vio/task.h>
#include <vui/ui/ui.h>
#include <vui/vui.h>

#include "gui_test_helpers.h"
#include "ui_renderer.h"
#include "ui_text.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d3d12.h>
#include <dxgi1_6.h>

using namespace std::chrono_literals;

namespace
{
constexpr vui::color_t red{1, 0, 0, 1};
constexpr vui::color_t green{0, 1, 0, 1};
constexpr vui::color_t blue{0, 0, 1, 1};
constexpr vui::color_t white{1, 1, 1, 1};
constexpr vui::color_t black{0, 0, 0, 1};

std::array<int, 4> pixel(const vui::internal::offscreen_image_t &image, int x, int y)
{
  const auto *p = &image.rgba[(std::size_t(y) * image.extent.width + x) * 4];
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

int srgb_byte(float linear)
{
  const float c = linear <= 0.0031308f ? linear * 12.92f : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
  return int(std::lround(std::clamp(c, 0.0f, 1.0f) * 255.0f));
}

// A display list and everything it points into.
struct scene_t
{
  std::string name;
  std::vector<vui::prim_t> prims;
  std::vector<vui::run_t> runs;
  std::vector<std::uint8_t> coverage;
  vui::extent_t coverage_extent;
  std::uint64_t coverage_generation = 1;
  vui::rect_t coverage_dirty;
  std::vector<std::uint8_t> images;
  vui::extent_t images_extent;
  vui::color_t background = white;
  vui::extent_t logical{60, 40};
  float scale = 2;
  // The program's textures that texture runs name (G107).
  std::vector<vui::native_texture_t> textures;

  [[nodiscard]] vui::display_list_t list() const
  {
    vui::display_list_t list;
    list.prims = prims;
    list.runs = runs;
    list.background = background;
    list.logical = logical;
    list.framebuffer = {int(std::lround(float(logical.width) * scale)), int(std::lround(float(logical.height) * scale))};
    list.scale = scale;
    if (!coverage.empty())
      list.atlas = {coverage, coverage_extent, coverage_dirty.width > 0 ? coverage_dirty : vui::rect_t{0, 0, coverage_extent.width, coverage_extent.height}, coverage_generation, 1};
    if (!images.empty())
      list.images = {images, images_extent, {0, 0, images_extent.width, images_extent.height}, 1, 4};
    list.textures = textures;
    return list;
  }
};

vui::prim_t shape(float x, float y, float width, float height, vui::color_t fill)
{
  vui::prim_t p;
  p.x = x;
  p.y = y;
  p.width = width;
  p.height = height;
  p.fill = fill;
  return p;
}

// Rounded corners, a border, a shadow, in two runs: the Vulkan test's scene.
scene_t shapes_scene()
{
  scene_t s;
  s.name = "shapes";
  s.logical = {50, 50};
  s.prims.push_back(shape(5, 5, 30, 30, red));
  for (auto &r : s.prims[0].radii)
    r = 10;
  auto shadow = shape(0, 20, 10, 10, black);
  shadow.blur = 2;
  s.prims.push_back(shadow);
  auto bordered = shape(0, 5, 10, 10, green);
  bordered.border_width = 2;
  bordered.border_color = blue;
  s.prims.push_back(bordered);
  s.runs = {{0, 1, 0, 0}, {1, 2, 38, 0}};
  return s;
}

// A 4x4 image of four quadrants in a 6x6 atlas with its border, rounded and then faded.
scene_t image_scene()
{
  scene_t s;
  s.name = "image";
  s.logical = {75, 50};
  const std::array<std::array<std::uint8_t, 4>, 4> colours{{{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 0, 255}}};
  s.images.resize(6 * 6 * 4);
  s.images_extent = {6, 6};
  for (int y = 0; y < 6; ++y)
  {
    for (int x = 0; x < 6; ++x)
    {
      const auto &c = colours[std::size_t((std::clamp(y - 1, 0, 3) / 2) * 2 + std::clamp(x - 1, 0, 3) / 2)];
      std::copy(c.begin(), c.end(), s.images.begin() + (std::ptrdiff_t(y) * 6 + x) * 4);
    }
  }
  for (int i = 0; i < 2; ++i)
  {
    vui::prim_t p;
    p.kind = vui::prim_kind_t::image;
    p.radii[0] = 1;
    p.radii[1] = 1;
    p.radii[2] = 4;
    p.radii[3] = 4;
    s.prims.push_back(p);
  }
  s.prims[0].x = 5;
  s.prims[0].y = 5;
  s.prims[0].width = 40;
  s.prims[0].height = 40;
  s.prims[0].border_width = 8;
  s.prims[0].fill = {1, 1, 1, 1};
  s.prims[1].x = 50;
  s.prims[1].y = 5;
  s.prims[1].width = 20;
  s.prims[1].height = 20;
  s.prims[1].fill = {1, 1, 1, 0.5f};
  s.runs = {{0, 2, 0, 0}};
  return s;
}

// An 8x8 glyph atlas: a left-to-right ramp of coverage over the top half, a full block below.
void ramp_atlas(scene_t &s)
{
  s.coverage_extent = {8, 8};
  s.coverage.resize(64);
  for (int y = 0; y < 8; ++y)
  {
    for (int x = 0; x < 8; ++x)
      s.coverage[std::size_t(y * 8 + x)] = y < 4 ? std::uint8_t(x * 255 / 7) : 255;
  }
}

// Coverage from the atlas, a heatmap of it, and pixels prims, in a clipped and a scaled run.
scene_t coverage_scene()
{
  scene_t s;
  s.name = "coverage";
  ramp_atlas(s);
  vui::prim_t glyph;
  glyph.kind = vui::prim_kind_t::coverage;
  glyph.x = 5;
  glyph.y = 5;
  glyph.width = 8;
  glyph.height = 8;
  glyph.fill = black;
  s.prims.push_back(glyph);
  vui::prim_t heat;
  heat.kind = vui::prim_kind_t::heatmap;
  heat.x = 20;
  heat.y = 5;
  heat.width = 16;
  heat.height = 8;
  heat.radii[0] = 0;
  heat.radii[1] = 0;
  heat.radii[2] = 8;
  heat.radii[3] = 8;
  heat.fill = {1, 1, 1, 1};
  s.prims.push_back(heat);
  vui::prim_t block;
  block.kind = vui::prim_kind_t::pixels;
  block.x = 40;
  block.y = 5;
  block.width = 6;
  block.height = 6;
  block.fill = blue;
  s.prims.push_back(block);
  // A second run: a box half cut off by its clip, and a third at 1.5x with a glyph that keeps its
  // pixel size.
  s.prims.push_back(shape(0, 0, 20, 10, red));
  auto rounded = shape(0, 0, 10, 6, green);
  for (auto &r : rounded.radii)
    r = 2;
  s.prims.push_back(rounded);
  s.prims.push_back(glyph);
  vui::run_t clipped{3, 1, 5, 20};
  clipped.clip[0] = 0;
  clipped.clip[1] = 0;
  clipped.clip[2] = 15.25f;
  clipped.clip[3] = 40;
  s.runs = {{0, 3, 0, 0}, clipped, {4, 2, 30, 20, 1.5f}};
  s.runs[2].x = 30;
  s.runs[2].y = 20;
  s.runs[2].scale = 1.5f;
  return s;
}

// Segments, round-ended and mitred into each other, and an area under a slope.
scene_t lines_scene()
{
  scene_t s;
  s.name = "lines";
  auto segment = [](float x0, float y0, float x1, float y1, float width, vui::color_t color)
  {
    vui::prim_t p;
    p.kind = vui::prim_kind_t::segment;
    p.x = x0;
    p.y = y0;
    p.radii[0] = x1;
    p.radii[1] = y1;
    p.border_width = width;
    p.fill = color;
    return p;
  };
  s.prims.push_back(segment(5, 5, 50, 12, 2, blue));
  s.prims.push_back(segment(5, 20, 25, 30, 0.5f, black));
  // Two segments meeting at (40, 30) with a mitre: the join plane's normal halves the turn.
  auto a = segment(30, 20, 40, 30, 1.5f, red);
  auto b = segment(40, 30, 55, 22, 1.5f, red);
  const float nx = 1.0f / std::sqrt(2.0f) + 15.0f / std::sqrt(15.0f * 15.0f + 8.0f * 8.0f);
  const float ny = 1.0f / std::sqrt(2.0f) - 8.0f / std::sqrt(15.0f * 15.0f + 8.0f * 8.0f);
  const float n = std::sqrt(nx * nx + ny * ny);
  a.border_color = {nx / n, ny / n, 0, 0};
  b.radii[2] = nx / n;
  b.radii[3] = ny / n;
  s.prims.push_back(a);
  s.prims.push_back(b);
  vui::prim_t area;
  area.kind = vui::prim_kind_t::area;
  area.x = 2;
  area.y = 34;
  area.radii[0] = 28;
  area.radii[1] = 26;
  area.radii[2] = 39;
  area.fill = {0, 0.5f, 1, 0.6f};
  s.prims.push_back(area);
  s.runs = {{0, std::uint32_t(s.prims.size()), 0, 0}};
  return s;
}

// Translucent shapes over each other at a fractional scale: blending in linear light.
scene_t blend_scene()
{
  scene_t s;
  s.name = "blend";
  s.scale = 1.25f;
  s.background = {0.2f, 0.3f, 0.4f, 1};
  s.prims.push_back(shape(3.3f, 4.1f, 30, 20, {1, 0.5f, 0, 0.5f}));
  s.prims.push_back(shape(15.7f, 10.2f, 30, 20, {0, 0.2f, 1, 0.7f}));
  auto ring = shape(10, 15, 25, 15, {1, 1, 1, 0.25f});
  ring.border_width = 1.5f;
  ring.border_color = {1, 1, 0, 0.8f};
  ring.radii[0] = 7;
  ring.radii[2] = 3;
  s.prims.push_back(ring);
  auto glow = shape(40, 5, 12, 25, {1, 0, 1, 0.9f});
  glow.blur = 3.5f;
  glow.radii[1] = 4;
  s.prims.push_back(glow);
  s.runs = {{0, std::uint32_t(s.prims.size()), 0.4f, 0.3f}};
  return s;
}

std::vector<scene_t> scenes()
{
  return {shapes_scene(), image_scene(), coverage_scene(), lines_scene(), blend_scene()};
}

// The worst per-channel difference between two images and where it is.
struct difference_t
{
  int worst = 0;
  int x = 0;
  int y = 0;
  int channel = 0;
  int differing = 0;
};

difference_t compare(const vui::internal::offscreen_image_t &a, const vui::internal::offscreen_image_t &b)
{
  difference_t d;
  for (int y = 0; y < a.extent.height; ++y)
  {
    for (int x = 0; x < a.extent.width; ++x)
    {
      for (int c = 0; c < 4; ++c)
      {
        const std::size_t i = (std::size_t(y) * a.extent.width + x) * 4 + c;
        const int delta = std::abs(int(a.rgba[i]) - int(b.rgba[i]));
        if (delta > 0)
          ++d.differing;
        if (delta > d.worst)
          d = {delta, x, y, c, d.differing};
      }
    }
  }
  return d;
}

std::optional<vui::internal::offscreen_image_t> render_d3d12(const vui::display_list_t &list)
{
  std::string why;
  auto image = vui::internal::render_offscreen_d3d12(std::span<const vui::display_list_t>(&list, 1), why);
  if (!image)
    MESSAGE("no Direct3D 12 here, skipped: " << why);
  return image;
}

// Sets VUI_D3D12_WARP for as long as it lives.
struct warp_t
{
  warp_t()
  {
    _putenv_s("VUI_D3D12_WARP", "1");
  }
  warp_t(const warp_t &) = delete;
  warp_t &operator=(const warp_t &) = delete;
  ~warp_t()
  {
    _putenv_s("VUI_D3D12_WARP", "");
  }
};

void compare_with_vulkan(const std::string &where)
{
  int worst = 0;
  std::string worst_at;
  for (const auto &scene : scenes())
  {
    const auto list = scene.list();
    std::string why;
    auto d3d12 = vui::internal::render_offscreen_d3d12(std::span<const vui::display_list_t>(&list, 1), why);
    if (!d3d12)
    {
      MESSAGE("no Direct3D 12 here, skipped: " << why);
      return;
    }
    auto vulkan = vui::internal::render_offscreen_vulkan(list, why);
    if (!vulkan)
    {
      MESSAGE("no Vulkan here, skipped: " << why);
      return;
    }
    const auto d = compare(*d3d12, *vulkan);
    MESSAGE(where << " " << scene.name << ": " << d3d12->device << " vs " << vulkan->device << ": worst " << d.worst << " at (" << d.x << ", " << d.y << ") channel " << d.channel << ", "
                  << d.differing << " channels differ");
    CHECK_MESSAGE(d.worst <= 3, scene.name);
    if (d.worst > worst)
    {
      worst = d.worst;
      worst_at = scene.name;
    }
  }
  MESSAGE(where << ": worst difference from Vulkan " << worst << (worst_at.empty() ? "" : " in " + worst_at));
}
} // namespace

TEST_CASE("d3d12: the UI pipeline draws rounded corners, borders and shadows")
{
  const auto scene = shapes_scene();
  auto image = render_d3d12(scene.list());
  if (!image)
    return;
  MESSAGE("rendered on " << image->device);
  CHECK(image->device.starts_with("d3d12: "));
  const std::array<int, 4> white_pixel{255, 255, 255, 255};
  CHECK(matches(pixel(*image, 40, 40), {255, 0, 0, 255}));
  CHECK(matches(pixel(*image, 11, 11), white_pixel));
  CHECK(matches(pixel(*image, 40, 11), {255, 0, 0, 255}));
  CHECK(matches(pixel(*image, 77, 11), {0, 0, 255, 255}));
  CHECK(matches(pixel(*image, 86, 20), {0, 255, 0, 255}));
  const auto shadow = pixel(*image, 86, 50);
  CHECK(shadow[0] < 200);
  CHECK(shadow[0] > 0);
  const auto edge = pixel(*image, 86, 62);
  CHECK(edge[0] > shadow[0]);
  CHECK(edge[0] < 255);
  CHECK(matches(pixel(*image, 50, 95), white_pixel));
}

TEST_CASE("d3d12: an image is sampled from the image atlas, rounded and faded as asked")
{
  const auto scene = image_scene();
  auto image = render_d3d12(scene.list());
  if (!image)
    return;
  CHECK(matches(pixel(*image, 30, 30), {255, 0, 0, 255}));
  CHECK(matches(pixel(*image, 70, 30), {0, 255, 0, 255}));
  CHECK(matches(pixel(*image, 30, 70), {0, 0, 255, 255}));
  CHECK(matches(pixel(*image, 70, 70), {255, 255, 0, 255}));
  CHECK(matches(pixel(*image, 11, 11), {255, 255, 255, 255}));
  CHECK(matches(pixel(*image, 30, 11), {255, 0, 0, 255}, 40));
  const auto faded = pixel(*image, 105, 15);
  CHECK(faded[0] > 240);
  CHECK(faded[1] > 100);
  CHECK(faded[1] < 230);
}

TEST_CASE("d3d12: coverage is read texel for texel and blended in linear light; clips and scaled runs")
{
  const auto scene = coverage_scene();
  auto image = render_d3d12(scene.list());
  if (!image)
    return;
  // The glyph at (10, 10) in pixels: black over white by the ramp's coverage, in linear light.
  for (int x = 0; x < 8; ++x)
  {
    const float coverage = float(x * 255 / 7) / 255.0f;
    const int expected = srgb_byte(1.0f - coverage);
    CHECK_MESSAGE(matches(pixel(*image, 10 + x, 11), {expected, expected, expected, 255}, 1), "texel " << x);
  }
  CHECK(matches(pixel(*image, 13, 16), {0, 0, 0, 255}));
  // The pixels prim: solid blue from its anchor, 6 by 6 pixels.
  CHECK(matches(pixel(*image, 80, 10), {0, 0, 255, 255}));
  CHECK(matches(pixel(*image, 85, 15), {0, 0, 255, 255}));
  CHECK(matches(pixel(*image, 86, 10), {255, 255, 255, 255}));
  // The heatmap: the full block row is viridis at 1, yellow; the ramp's first cell at 0, purple.
  const auto hot = pixel(*image, 45, 22);
  CHECK(hot[0] > 200);
  CHECK(hot[1] > 200);
  CHECK(hot[2] < 80);
  const auto cold = pixel(*image, 41, 11);
  CHECK(cold[2] > cold[1]);
  // The clipped run: red up to the cut at 15.25 units (31 pixels, rounded out), white after.
  CHECK(matches(pixel(*image, 25, 50), {255, 0, 0, 255}));
  CHECK(matches(pixel(*image, 30, 50), {255, 0, 0, 255}));
  CHECK(matches(pixel(*image, 31, 50), {255, 255, 255, 255}));
  // The scaled run at (30, 20) units: the 10x6 box is 30x18 pixels from (60, 40).
  CHECK(matches(pixel(*image, 75, 49), {0, 255, 0, 255}));
  CHECK(matches(pixel(*image, 89, 49), {0, 255, 0, 255}));
  CHECK(matches(pixel(*image, 91, 49), {255, 255, 255, 255}));
}

TEST_CASE("d3d12: segments and an area are drawn")
{
  const auto scene = lines_scene();
  auto image = render_d3d12(scene.list());
  if (!image)
    return;
  // The blue segment's middle, along its line.
  const float t = 0.5f;
  const auto on_line = pixel(*image, int((5 + t * 45) * 2), int((5 + t * 7) * 2));
  CHECK(on_line[2] > 200);
  CHECK(on_line[0] < 120);
  // The area: well under its line it is its colour over white; above it, white.
  const auto under = pixel(*image, 30, 74);
  CHECK(under[0] < 200);
  CHECK(under[2] > 240);
  CHECK(matches(pixel(*image, 30, 40), {255, 255, 255, 255}));
  // The mitred joint is red, with no gap.
  const auto joint = pixel(*image, 80, 59);
  CHECK(joint[0] > 200);
  CHECK(joint[1] < 120);
}

TEST_CASE("d3d12: a second list after a first uploads only its dirty rectangle and draws over")
{
  scene_t first = coverage_scene();
  first.name = "first";
  scene_t second = first;
  // The same atlas generation with its bottom-right quarter cleared: only that rectangle is dirty.
  for (int y = 4; y < 8; ++y)
  {
    for (int x = 4; x < 8; ++x)
      second.coverage[std::size_t(y * 8 + x)] = 0;
  }
  second.coverage_dirty = {4, 4, 4, 4};
  second.background = {0, 0, 0, 1};
  second.prims[0].fill = white;
  const std::vector<vui::display_list_t> lists{first.list(), second.list()};
  std::string why;
  auto image = vui::internal::render_offscreen_d3d12(lists, why);
  if (!image)
  {
    MESSAGE("no Direct3D 12 here, skipped: " << why);
    return;
  }
  // The glyph's lower left is still full; its lower right was cleared by the second upload.
  CHECK(matches(pixel(*image, 11, 16), {255, 255, 255, 255}));
  CHECK(matches(pixel(*image, 16, 16), {0, 0, 0, 255}));
  // The first list's white background is gone under the second's black.
  CHECK(matches(pixel(*image, 2, 2), {0, 0, 0, 255}));
  auto vulkan = vui::internal::render_offscreen_vulkan(lists, why);
  if (vulkan)
  {
    const auto d = compare(*image, *vulkan);
    MESSAGE("two lists vs " << vulkan->device << ": worst " << d.worst);
    CHECK(d.worst <= 3);
  }
}

#if defined(VUI_TEST_FONTS)
TEST_CASE("d3d12: text from the glyph atlas matches Vulkan")
{
  auto font = vui::font_t::from_file(std::string(VUI_TEST_FONTS) + "/perf/fonts/Roboto-Regular.ttf");
  // The message is asked for even when the check holds (doctest -s), and there is no error then.
  REQUIRE_MESSAGE(font.has_value(), (font ? std::string() : font.error()));
  vui::internal::text_engine_t engine;
  engine.set_scale(1.5f);
  std::vector<vui::prim_t> prims;
  engine.add_text({.text = "Direct3D 12, glyphs", .size = 18, .color = {0.1f, 0.1f, 0.2f, 1}, .font = *font}, {}, 4, 6, prims);
  engine.add_text({.text = "on a tinted ground", .size = 13, .color = {1, 1, 1, 0.8f}, .font = *font}, {}, 4, 30, prims);
  REQUIRE(!prims.empty());
  const vui::run_t run{0, std::uint32_t(prims.size()), 0.3f, 0.2f};
  vui::display_list_t list;
  list.prims = prims;
  list.runs = std::span<const vui::run_t>(&run, 1);
  list.background = {0.85f, 0.5f, 0.3f, 1};
  list.logical = {160, 50};
  list.framebuffer = {240, 75};
  list.scale = 1.5f;
  list.atlas = engine.atlas();
  auto image = render_d3d12(list);
  if (!image)
    return;
  // Some pixels are dark ink.
  int ink = 0;
  for (std::size_t i = 0; i < image->rgba.size(); i += 4)
    ink += image->rgba[i] < 80 ? 1 : 0;
  CHECK(ink > 50);
  std::string why;
  auto vulkan = vui::internal::render_offscreen_vulkan(list, why);
  if (!vulkan)
    return;
  const auto d = compare(*image, *vulkan);
  MESSAGE("text vs " << vulkan->device << ": worst " << d.worst << " at (" << d.x << ", " << d.y << ")");
  CHECK(d.worst <= 3);
}
#endif

TEST_CASE("d3d12: every scene matches the Vulkan renderer, on hardware")
{
  compare_with_vulkan("hardware");
}

TEST_CASE("d3d12: every scene matches the Vulkan renderer, on WARP")
{
  warp_t warp;
  // The scene owns what the list points into, so it must outlive the list.
  const auto scene = shapes_scene();
  const auto list = scene.list();
  auto image = render_d3d12(list);
  if (!image)
    return;
  CHECK(image->device.ends_with("(WARP)"));
  compare_with_vulkan("WARP");
}

namespace
{
struct boxes_t
{
  vui::node_t view() const
  {
    return vui::column_t{.gap = 4,
                         .children = {
                           vui::box_t{.size = {60, 30}, .color = red, .radius = 6},
                           vui::box_t{.size = {40, 20}, .color = blue, .border_width = 2, .border_color = green},
                         }};
  }
};

struct window_seen_t
{
  std::string renderer;
  int frames = 0;
  std::vector<vui::extent_t> sizes;
  std::vector<double> render_ms;
  int before_restore = 0;
};
} // namespace

TEST_CASE("d3d12: a window draws and presents through Direct3D 12, and keeps doing so as it is resized")
{
  vio::event_loop_t loop;
  window_seen_t seen;
  run_gui_test(
    loop,
    [](vio::event_loop_t &loop, window_seen_t &seen) -> vio::task_t<void>
    {
      auto display = vui::display_t::open(loop);
      REQUIRE(display.has_value());
      {
        auto window = vui::window_t::create(*display, {.size = {240, 160}});
        REQUIRE(window.has_value());
        boxes_t root;
        vui::run_config_t config;
        config.api = vui::render_api_t::d3d12;
        config.on_renderer = [&seen](std::string_view what) { seen.renderer = what; };
        config.on_stats = [&seen](const vui::frame_stats_t &stats)
        {
          ++seen.frames;
          seen.render_ms.push_back(std::chrono::duration<double, std::milli>(stats.render).count());
        };
        config.on_display_list = [&seen](const vui::display_list_t &list)
        {
          if (seen.sizes.empty() || seen.sizes.back() != list.framebuffer)
            seen.sizes.push_back(list.framebuffer);
        };
        auto running = vui::run(*window, root, std::move(config));
        for (int i = 0; i < 100 && seen.frames < 3; ++i)
          (void)co_await vio::sleep(loop, 10ms);
        const int before = seen.frames;
        for (int step = 1; step <= 4; ++step)
        {
          (void)window->set_size({240 + step * 37, 160 + step * 23});
          for (int i = 0; i < 100 && seen.frames < before + step * 2; ++i)
            (void)co_await vio::sleep(loop, 10ms);
        }
        // Minimised there is nothing to draw into; restored, it draws again.
        window->minimize();
        (void)co_await vio::sleep(loop, 100ms);
        seen.before_restore = seen.frames;
        window->restore();
        for (int i = 0; i < 100 && seen.frames == seen.before_restore; ++i)
          (void)co_await vio::sleep(loop, 10ms);
        (void)co_await vio::sleep(loop, 50ms);
        window->close();
        co_await std::move(running);
      }
      loop.stop();
    }(loop, seen));
  MESSAGE("renderer: " << seen.renderer << ", " << seen.frames << " frames, " << seen.sizes.size() << " sizes, " << seen.before_restore << " before restoring");
  if (!seen.renderer.starts_with("d3d12"))
  {
    CHECK(seen.renderer.starts_with("none: d3d12: "));
    MESSAGE("no Direct3D 12 here, skipped");
    return;
  }
  CHECK(seen.frames >= 6);
  // How long render() held the loop: recording, the frame-latency wait and Present.
  std::sort(seen.render_ms.begin(), seen.render_ms.end());
  if (!seen.render_ms.empty())
    MESSAGE("render ms: median " << seen.render_ms[seen.render_ms.size() / 2] << ", worst " << seen.render_ms.back());
  CHECK(seen.sizes.size() >= 3);
  CHECK(seen.frames > seen.before_restore);
}

// ---- a device the program lends (G108), and textures of the program's own on it (G107).

namespace
{
// A COM reference the test owns.
template <typename Interface>
class ref_t
{
public:
  ref_t() = default;
  ref_t(const ref_t &) = delete;
  ref_t &operator=(const ref_t &) = delete;
  ref_t(ref_t &&other) noexcept
    : _p(std::exchange(other._p, nullptr))
  {
  }
  ref_t &operator=(ref_t &&other) noexcept
  {
    std::swap(_p, other._p);
    return *this;
  }
  ~ref_t()
  {
    if (_p)
      _p->Release();
  }
  void **put()
  {
    return reinterpret_cast<void **>(&_p);
  }
  Interface *get() const
  {
    return _p;
  }
  Interface *operator->() const
  {
    return _p;
  }
  explicit operator bool() const
  {
    return _p != nullptr;
  }

private:
  Interface *_p = nullptr;
};

// How many references `object` has.
template <typename Interface>
ULONG references(Interface *object)
{
  object->AddRef();
  return object->Release();
}

// A device and a direct queue the test makes, as a program would, and what it needs to upload.
struct gpu_t
{
  ref_t<ID3D12Device> device;
  ref_t<ID3D12CommandQueue> queue;
  ref_t<ID3D12CommandAllocator> allocator;
  ref_t<ID3D12GraphicsCommandList> list;
  ref_t<ID3D12Fence> fence;
  UINT64 value = 0;
  HANDLE event = nullptr;
  bool warp = false;

  gpu_t() = default;
  gpu_t(const gpu_t &) = delete;
  gpu_t &operator=(const gpu_t &) = delete;
  ~gpu_t()
  {
    if (queue && fence)
      wait();
    if (event)
      CloseHandle(event);
  }
  [[nodiscard]] vui::d3d12_device_t lent() const
  {
    return {device.get(), queue.get()};
  }
  void wait()
  {
    queue->Signal(fence.get(), ++value);
    if (fence->GetCompletedValue() < value)
    {
      fence->SetEventOnCompletion(value, event);
      WaitForSingleObject(event, INFINITE);
    }
  }
};

// The hardware adapter the renderer would pick, or WARP. Null with `why` where there is none.
std::unique_ptr<gpu_t> make_gpu(bool warp, std::string &why)
{
  const HMODULE d3d12 = LoadLibraryW(L"d3d12.dll");
  const HMODULE dxgi = LoadLibraryW(L"dxgi.dll");
  if (!d3d12 || !dxgi)
  {
    why = "no d3d12.dll or dxgi.dll";
    return nullptr;
  }
  const auto create_device = reinterpret_cast<PFN_D3D12_CREATE_DEVICE>(reinterpret_cast<void (*)()>(GetProcAddress(d3d12, "D3D12CreateDevice")));
  const auto debug_interface = reinterpret_cast<PFN_D3D12_GET_DEBUG_INTERFACE>(reinterpret_cast<void (*)()>(GetProcAddress(d3d12, "D3D12GetDebugInterface")));
  using create_factory_t = HRESULT(WINAPI *)(UINT, REFIID, void **);
  const auto create_factory = reinterpret_cast<create_factory_t>(reinterpret_cast<void (*)()>(GetProcAddress(dxgi, "CreateDXGIFactory2")));
  if (!create_device || !create_factory)
  {
    why = "no D3D12CreateDevice or CreateDXGIFactory2";
    return nullptr;
  }
  // A program turns the debug layer on before its first device, as the renderer does for its own.
  const char *debug = std::getenv("VUI_D3D12_DEBUG");
  if (debug && debug[0] == '1' && debug_interface)
  {
    ref_t<ID3D12Debug> layer;
    if (SUCCEEDED(debug_interface(__uuidof(ID3D12Debug), layer.put())))
      layer->EnableDebugLayer();
  }
  ref_t<IDXGIFactory6> factory;
  if (FAILED(create_factory(0, __uuidof(IDXGIFactory6), factory.put())))
  {
    why = "no DXGI 1.6 factory";
    return nullptr;
  }
  auto gpu = std::make_unique<gpu_t>();
  if (warp)
  {
    ref_t<IDXGIAdapter1> adapter;
    if (SUCCEEDED(factory->EnumWarpAdapter(__uuidof(IDXGIAdapter1), adapter.put())))
      create_device(adapter.get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), gpu->device.put());
    gpu->warp = true;
  }
  else
  {
    for (UINT i = 0; !gpu->device; ++i)
    {
      ref_t<IDXGIAdapter1> adapter;
      if (FAILED(factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, __uuidof(IDXGIAdapter1), adapter.put())))
        break;
      DXGI_ADAPTER_DESC1 description{};
      adapter->GetDesc1(&description);
      if (!(description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
        create_device(adapter.get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), gpu->device.put());
    }
  }
  if (!gpu->device)
  {
    why = warp ? "WARP makes no Direct3D 12 device" : "no hardware adapter makes a Direct3D 12 device";
    return nullptr;
  }
  D3D12_COMMAND_QUEUE_DESC queue{};
  queue.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  if (FAILED(gpu->device->CreateCommandQueue(&queue, __uuidof(ID3D12CommandQueue), gpu->queue.put())) ||
      FAILED(gpu->device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), gpu->allocator.put())) ||
      FAILED(gpu->device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, gpu->allocator.get(), nullptr, __uuidof(ID3D12GraphicsCommandList), gpu->list.put())) ||
      FAILED(gpu->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), gpu->fence.put())))
  {
    why = "the queue, command list or fence could not be made";
    return nullptr;
  }
  gpu->list->Close();
  gpu->event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  return gpu;
}

// The test's device, on hardware where there is any, else WARP; null with a message where neither is.
std::unique_ptr<gpu_t> test_gpu()
{
  std::string why;
  auto gpu = make_gpu(false, why);
  if (!gpu)
    gpu = make_gpu(true, why);
  if (!gpu)
    MESSAGE("no Direct3D 12 device here, skipped: " << why);
  return gpu;
}

using texel_t = std::array<std::uint8_t, 4>;
// Four distinct texels, top left, top right, bottom left, bottom right; the last half transparent
// and valid as premultiplied colour too.
constexpr std::array<texel_t, 4> texels{{{200, 40, 40, 255}, {40, 200, 90, 255}, {60, 90, 220, 255}, {100, 50, 120, 128}}};

// A 2x2 texture holding `colours`, uploaded and left in PIXEL_SHADER_RESOURCE, as the renderer
// expects a program to keep it.
ref_t<ID3D12Resource> make_texture(gpu_t &gpu, DXGI_FORMAT format, const std::array<texel_t, 4> &colours = texels)
{
  ref_t<ID3D12Resource> texture;
  D3D12_HEAP_PROPERTIES heap{};
  heap.Type = D3D12_HEAP_TYPE_DEFAULT;
  D3D12_RESOURCE_DESC desc{};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = 2;
  desc.Height = 2;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.Format = format;
  desc.SampleDesc.Count = 1;
  REQUIRE(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, __uuidof(ID3D12Resource), texture.put())));
  constexpr UINT pitch = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
  ref_t<ID3D12Resource> upload;
  heap.Type = D3D12_HEAP_TYPE_UPLOAD;
  D3D12_RESOURCE_DESC buffer{};
  buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  buffer.Width = pitch * 2;
  buffer.Height = 1;
  buffer.DepthOrArraySize = 1;
  buffer.MipLevels = 1;
  buffer.SampleDesc.Count = 1;
  buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  REQUIRE(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, __uuidof(ID3D12Resource), upload.put())));
  std::uint8_t *mapped = nullptr;
  REQUIRE(SUCCEEDED(upload->Map(0, nullptr, reinterpret_cast<void **>(&mapped))));
  for (std::size_t i = 0; i < 4; ++i)
    std::memcpy(mapped + (i / 2) * pitch + (i % 2) * 4, colours[i].data(), 4);
  upload->Unmap(0, nullptr);
  gpu.allocator->Reset();
  gpu.list->Reset(gpu.allocator.get(), nullptr);
  D3D12_TEXTURE_COPY_LOCATION to{};
  to.pResource = texture.get();
  to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  D3D12_TEXTURE_COPY_LOCATION from{};
  from.pResource = upload.get();
  from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  from.PlacedFootprint.Footprint = {format, 2, 2, 1, pitch};
  gpu.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition.pResource = texture.get();
  barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
  barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  gpu.list->ResourceBarrier(1, &barrier);
  REQUIRE(SUCCEEDED(gpu.list->Close()));
  ID3D12CommandList *lists[] = {gpu.list.get()};
  gpu.queue->ExecuteCommandLists(1, lists);
  gpu.wait();
  return texture;
}

// A texture prim, as texture_prim in ui.cpp makes it.
vui::prim_t texture_prim(float x, float y, float width, float height, const vui::native_texture_t &texture, vui::texture_region_t source = {}, float radius = 0, float opacity = 1)
{
  vui::prim_t p;
  p.kind = vui::prim_kind_t::texture;
  p.x = x;
  p.y = y;
  p.width = width;
  p.height = height;
  p.radii[0] = source.x;
  p.radii[1] = source.y;
  p.radii[2] = source.width;
  p.radii[3] = source.height;
  p.border_width = radius;
  p.fill = {1, 1, 1, opacity};
  p.border_color = {float(texture.alpha), texture.encoded ? 1.0f : 0.0f, 0, 0};
  return p;
}

// A run of the one prim `prim` that shows textures[`texture`].
vui::run_t texture_run(std::uint32_t prim, std::uint32_t texture)
{
  vui::run_t run{prim, 1, 0, 0};
  run.texture = texture + 1;
  return run;
}

// Adds a 100x100 texture prim at (x, y) in its own run, showing `texture`.
void add_texture(scene_t &s, float x, float y, const vui::native_texture_t &texture, vui::texture_region_t source = {}, float radius = 0, float opacity = 1)
{
  s.textures.push_back(texture);
  s.prims.push_back(texture_prim(x, y, 100, 100, texture, source, radius, opacity));
  s.runs.push_back(texture_run(std::uint32_t(s.prims.size() - 1), std::uint32_t(s.textures.size() - 1)));
}

scene_t texture_scene(vui::extent_t logical, vui::color_t background)
{
  scene_t s;
  s.name = "texture";
  s.logical = logical;
  s.scale = 1;
  s.background = background;
  return s;
}

float linear(std::uint8_t c)
{
  const float v = float(c) / 255.0f;
  return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

std::array<int, 4> opaque(const texel_t &t)
{
  return {t[0], t[1], t[2], 255};
}

// A 100x100 prim at (x, y) of a 2x2 texture: points within a pixel of each quadrant's centre whose
// samples are clamped to the texel's own centre, so they read it alone, unfiltered.
std::array<std::array<int, 2>, 4> quadrants(int x, int y)
{
  return {{{x + 24, y + 24}, {x + 75, y + 24}, {x + 24, y + 75}, {x + 75, y + 75}}};
}

std::optional<vui::internal::offscreen_image_t> render_lent(const scene_t &s, gpu_t &gpu)
{
  std::string why;
  const auto lent = gpu.lent();
  auto image = vui::internal::render_offscreen_d3d12(s.list(), why, &lent);
  if (!image)
    FAIL_CHECK("the lent device did not draw: " << why);
  return image;
}
} // namespace

TEST_CASE("d3d12: a texture of the program's own is drawn texel for texel, encoded UNORM or sRGB")
{
  auto gpu = test_gpu();
  if (!gpu)
    return;
  const auto unorm = make_texture(*gpu, DXGI_FORMAT_R8G8B8A8_UNORM);
  const auto srgb = make_texture(*gpu, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
  const auto as_unorm = vui::d3d12_texture(unorm.get());
  const auto as_srgb = vui::d3d12_texture(srgb.get());
  REQUIRE(as_unorm);
  REQUIRE(as_srgb);
  CHECK(as_unorm.api == vui::render_api_t::d3d12);
  CHECK(as_unorm.encoded);
  CHECK_FALSE(as_srgb.encoded);
  auto s = texture_scene({200, 100}, black);
  add_texture(s, 0, 0, as_unorm);
  add_texture(s, 100, 0, as_srgb);
  auto image = render_lent(s, *gpu);
  if (!image)
    return;
  MESSAGE("rendered on " << image->device);
  CHECK(image->device.ends_with("(the program's device)"));
  for (int x : {0, 100})
  {
    const auto points = quadrants(x, 0);
    for (std::size_t i = 0; i < 4; ++i)
      CHECK_MESSAGE(matches(pixel(*image, points[i][0], points[i][1]), opaque(texels[i])), (x == 0 ? "UNORM" : "sRGB") << " texel " << i);
  }
}

TEST_CASE("d3d12: a program's texture's alpha is read as opaque, straight or premultiplied")
{
  auto gpu = test_gpu();
  if (!gpu)
    return;
  const auto texture = make_texture(*gpu, DXGI_FORMAT_R8G8B8A8_UNORM);
  auto as_opaque = vui::d3d12_texture(texture.get());
  auto as_straight = as_opaque;
  as_straight.alpha = vui::texture_alpha_t::straight;
  auto as_premultiplied = as_opaque;
  as_premultiplied.alpha = vui::texture_alpha_t::premultiplied;
  // The same texture three times in one frame, each in its own table.
  auto s = texture_scene({300, 100}, white);
  add_texture(s, 0, 0, as_opaque);
  add_texture(s, 100, 0, as_straight);
  add_texture(s, 200, 0, as_premultiplied);
  auto image = render_lent(s, *gpu);
  if (!image)
    return;
  // Over white, in linear light: straight is colour times alpha, premultiplied is the colour as
  // stored, which already is; both decoded from sRGB first, premultiplied with alpha taken out.
  const auto &t = texels[3];
  const float a = float(t[3]) / 255.0f;
  std::array<int, 4> straight{0, 0, 0, 255};
  std::array<int, 4> premultiplied{0, 0, 0, 255};
  for (std::size_t c = 0; c < 3; ++c)
  {
    straight[c] = srgb_byte(linear(t[c]) * a + (1 - a));
    const float unmultiplied = float(t[c]) / 255.0f / a;
    const float decoded = unmultiplied <= 0.04045f ? unmultiplied / 12.92f : std::pow((unmultiplied + 0.055f) / 1.055f, 2.4f);
    premultiplied[c] = srgb_byte(decoded * a + (1 - a));
  }
  CHECK(matches(pixel(*image, 75, 75), opaque(t)));
  CHECK(matches(pixel(*image, 175, 75), straight));
  CHECK(matches(pixel(*image, 275, 75), premultiplied));
  // An opaque texel is itself whichever way alpha is read.
  CHECK(matches(pixel(*image, 124, 24), opaque(texels[0])));
  CHECK(matches(pixel(*image, 224, 24), opaque(texels[0])));
  MESSAGE("straight " << straight[0] << " " << straight[1] << " " << straight[2] << ", premultiplied " << premultiplied[0] << " " << premultiplied[1] << " " << premultiplied[2]);
}

TEST_CASE("d3d12: a part of a program's texture is shown, turned over for a negative height")
{
  auto gpu = test_gpu();
  if (!gpu)
    return;
  const auto texture = make_texture(*gpu, DXGI_FORMAT_R8G8B8A8_UNORM);
  const auto shown = vui::d3d12_texture(texture.get());
  auto s = texture_scene({200, 100}, black);
  add_texture(s, 0, 0, shown, {0.5f, 0, 0.5f, 1});
  add_texture(s, 100, 0, shown, {0.5f, 1, 0.5f, -1});
  auto image = render_lent(s, *gpu);
  if (!image)
    return;
  // The right half only: the right texels across the whole width.
  const auto right = quadrants(0, 0);
  CHECK(matches(pixel(*image, right[0][0], right[0][1]), opaque(texels[1])));
  CHECK(matches(pixel(*image, right[1][0], right[1][1]), opaque(texels[1])));
  CHECK(matches(pixel(*image, right[2][0], right[2][1]), opaque(texels[3])));
  CHECK(matches(pixel(*image, right[3][0], right[3][1]), opaque(texels[3])));
  // Turned over: the bottom row on top.
  const auto over = quadrants(100, 0);
  CHECK(matches(pixel(*image, over[0][0], over[0][1]), opaque(texels[3])));
  CHECK(matches(pixel(*image, over[1][0], over[1][1]), opaque(texels[3])));
  CHECK(matches(pixel(*image, over[2][0], over[2][1]), opaque(texels[1])));
  CHECK(matches(pixel(*image, over[3][0], over[3][1]), opaque(texels[1])));
}

TEST_CASE("d3d12: a program's texture is rounded and faded as asked")
{
  auto gpu = test_gpu();
  if (!gpu)
    return;
  const auto texture = make_texture(*gpu, DXGI_FORMAT_R8G8B8A8_UNORM);
  const auto shown = vui::d3d12_texture(texture.get());
  auto s = texture_scene({200, 100}, black);
  add_texture(s, 0, 0, shown, {}, 20);
  add_texture(s, 100, 0, shown, {}, 0, 0.5f);
  auto image = render_lent(s, *gpu);
  if (!image)
    return;
  CHECK(matches(pixel(*image, 0, 0), {0, 0, 0, 255}));
  CHECK(matches(pixel(*image, 99, 99), {0, 0, 0, 255}));
  CHECK(matches(pixel(*image, 24, 24), opaque(texels[0])));
  // Past the corner, the top edge is inside.
  CHECK(matches(pixel(*image, 24, 1), opaque(texels[0])));
  // Half of it over black, in linear light.
  const auto &t = texels[0];
  CHECK(matches(pixel(*image, 124, 24), {srgb_byte(linear(t[0]) * 0.5f), srgb_byte(linear(t[1]) * 0.5f), srgb_byte(linear(t[2]) * 0.5f), 255}));
}

TEST_CASE("d3d12: runs before and after a program's texture are drawn under and over it")
{
  auto gpu = test_gpu();
  if (!gpu)
    return;
  const auto texture = make_texture(*gpu, DXGI_FORMAT_R8G8B8A8_UNORM);
  auto s = texture_scene({100, 120}, white);
  s.prims.push_back(shape(0, 90, 100, 30, green));
  s.runs.push_back({0, 1, 0, 0});
  add_texture(s, 0, 0, vui::d3d12_texture(texture.get()));
  s.prims.push_back(shape(60, 60, 20, 20, blue));
  s.runs.push_back({2, 1, 0, 0});
  auto image = render_lent(s, *gpu);
  if (!image)
    return;
  CHECK(matches(pixel(*image, 50, 110), {0, 255, 0, 255}));
  CHECK(matches(pixel(*image, 24, 95), opaque(texels[2])));
  CHECK(matches(pixel(*image, 70, 70), {0, 0, 255, 255}));
  CHECK(matches(pixel(*image, 24, 24), opaque(texels[0])));
}

TEST_CASE("d3d12: a texture that is not this renderer's is not drawn")
{
  auto gpu = test_gpu();
  if (!gpu)
    return;
  const auto texture = make_texture(*gpu, DXGI_FORMAT_R8G8B8A8_UNORM);
  // Tagged for Direct3D 11: the handle would do, but the tag says it is not ours.
  auto tagged = vui::d3d12_texture(texture.get());
  tagged.api = vui::render_api_t::d3d11;
  {
    auto s = texture_scene({100, 100}, black);
    add_texture(s, 0, 0, tagged);
    auto image = render_lent(s, *gpu);
    if (!image)
      return;
    CHECK(matches(pixel(*image, 24, 24), {0, 0, 0, 255}));
  }
  CHECK(vui::d3d12_texture(nullptr).handle == nullptr);

  // Another device. Direct3D 12 has one device for an adapter, so it is WARP's where the test's is
  // the hardware's; with only WARP there is no other.
  if (gpu->warp)
  {
    MESSAGE("only WARP here: no other device to make a texture on, skipped");
    return;
  }
  std::string why;
  auto other = make_gpu(true, why);
  if (!other)
  {
    MESSAGE("no WARP device for another device's texture, skipped: " << why);
    return;
  }
  const auto foreign = make_texture(*other, DXGI_FORMAT_R8G8B8A8_UNORM);
  auto s = texture_scene({200, 100}, black);
  add_texture(s, 0, 0, vui::d3d12_texture(foreign.get()));
  add_texture(s, 100, 0, vui::d3d12_texture(texture.get()));
  auto image = render_lent(s, *gpu);
  if (!image)
    return;
  CHECK(matches(pixel(*image, 24, 24), {0, 0, 0, 255}));
  CHECK(matches(pixel(*image, 124, 24), opaque(texels[0])));

  // Drawn on the renderer's own device, which is the hardware's: WARP's texture is not drawn, and
  // nothing fails.
  auto own = texture_scene({100, 100}, black);
  add_texture(own, 0, 0, vui::d3d12_texture(foreign.get()));
  auto unlent = vui::internal::render_offscreen_d3d12(own.list(), why);
  REQUIRE_MESSAGE(unlent, why);
  CHECK_FALSE(unlent->device.ends_with("(the program's device)"));
  CHECK(matches(pixel(*unlent, 24, 24), {0, 0, 0, 255}));
}

TEST_CASE("d3d12: frames show different textures, many in one frame, and let go of them after")
{
  auto gpu = test_gpu();
  if (!gpu)
    return;
  const std::array<texel_t, 4> reds{{{255, 0, 0, 255}, {255, 0, 0, 255}, {255, 0, 0, 255}, {255, 0, 0, 255}}};
  const auto first = make_texture(*gpu, DXGI_FORMAT_R8G8B8A8_UNORM, reds);
  const auto second = make_texture(*gpu, DXGI_FORMAT_R8G8B8A8_UNORM);
  const ULONG first_before = references(first.get());
  const ULONG second_before = references(second.get());
  {
    // One frame shows the first texture; the next the second, twelve times, more than the
    // renderer has tables for at first.
    auto one = texture_scene({400, 300}, black);
    add_texture(one, 0, 0, vui::d3d12_texture(first.get()));
    auto two = texture_scene({400, 300}, black);
    const auto shown = vui::d3d12_texture(second.get());
    for (int i = 0; i < 12; ++i)
      add_texture(two, float(i % 4) * 100, float(i / 4) * 100, shown);
    const std::vector<vui::display_list_t> lists{one.list(), two.list()};
    std::string why;
    const auto lent = gpu->lent();
    auto image = vui::internal::render_offscreen_d3d12(lists, why, &lent);
    REQUIRE_MESSAGE(image, why);
    for (int i = 0; i < 12; ++i)
    {
      const auto points = quadrants((i % 4) * 100, (i / 4) * 100);
      for (std::size_t q = 0; q < 4; ++q)
        CHECK_MESSAGE(matches(pixel(*image, points[q][0], points[q][1]), opaque(texels[q])), "copy " << i << " texel " << q);
    }
  }
  // The renderer and the views are gone: no reference of theirs is left.
  CHECK(references(first.get()) == first_before);
  CHECK(references(second.get()) == second_before);
}

namespace
{
vio::task_t<void> settle(vio::event_loop_t &loop, const std::function<bool()> &done)
{
  for (int i = 0; i < 200 && !done(); ++i)
    (void)co_await vio::sleep(loop, 10ms);
}

struct lent_seen_t
{
  std::vector<std::string> reports;
  int frames = 0;
  ULONG device_references = 0;
  std::size_t textures = 0;
};

// A window drawn on `gpu`'s device and queue, with `api` left at automatic, resized a few times so
// that it draws a few frames.
template <typename View>
void run_lent_window(gpu_t &gpu, View &root, lent_seen_t &seen)
{
  REQUIRE(_putenv_s("VUI_RENDER_API", "") == 0);
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, gpu_t &gpu, View &root, lent_seen_t &seen) -> vio::task_t<void>
               {
                 auto display = vui::display_t::open(loop);
                 REQUIRE(display.has_value());
                 {
                   auto window = vui::window_t::create(*display, {.title = "d3d12, lent", .size = {240, 160}});
                   REQUIRE(window.has_value());
                   vui::run_config_t config;
                   config.d3d12_device = gpu.lent();
                   config.on_renderer = [&seen](std::string_view what) { seen.reports.emplace_back(what); };
                   config.on_display_list = [&seen](const vui::display_list_t &list) { seen.textures = std::max(seen.textures, list.textures.size()); };
                   config.on_stats = [&seen, &gpu](const vui::frame_stats_t &stats)
                   {
                     if (stats.prims > 0)
                     {
                       ++seen.frames;
                       seen.device_references = references(gpu.device.get());
                     }
                   };
                   auto running = vui::run(*window, root, std::move(config));
                   co_await settle(loop, [&] { return seen.frames >= 1; });
                   for (int step = 1; step <= 3; ++step)
                   {
                     const int before = seen.frames;
                     (void)window->set_size({240 + step * 30, 160 + step * 20});
                     co_await settle(loop, [&] { return seen.frames > before; });
                   }
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, gpu, root, seen));
}

struct texture_view_t
{
  vui::native_texture_t texture;
  vui::node_t view() const
  {
    return vui::column_t{.gap = 4,
                         .children = {
                           vui::box_t{.size = {60, 20}, .color = red, .radius = 4},
                           vui::texture_t{.size = {64, 64}, .texture = texture, .radius = 6},
                         }};
  }
};
} // namespace

// A program that draws with Direct3D 12 lends its device and queue (G108) and leaves the API open:
// the window draws on them, and they are the program's alone again afterwards.
TEST_CASE("d3d12: a window draws on a device and queue the program lends, and gives them back")
{
  auto gpu = test_gpu();
  if (!gpu)
    return;
  const ULONG device_before = references(gpu->device.get());
  const ULONG queue_before = references(gpu->queue.get());
  boxes_t root;
  lent_seen_t seen;
  run_lent_window(*gpu, root, seen);
  REQUIRE(!seen.reports.empty());
  MESSAGE(seen.reports.front());
  // Automatic with a lent Direct3D 12 device is Direct3D 12.
  CHECK(seen.reports.front().starts_with("d3d12: "));
  CHECK(seen.reports.front().ends_with("(the program's device)"));
  CHECK(seen.reports.size() == 1);
  CHECK(seen.frames >= 1);
  CHECK(seen.device_references > device_before);
  // What the renderer made is released, and the device and queue still work for the program.
  CHECK(references(gpu->device.get()) == device_before);
  CHECK(references(gpu->queue.get()) == queue_before);
  CHECK(gpu->device->GetDeviceRemovedReason() == S_OK);
  const auto texture = make_texture(*gpu, DXGI_FORMAT_R8G8B8A8_UNORM);
  CHECK(texture);
}

TEST_CASE("d3d12: a lent device and queue that will not do are refused with a reason")
{
  auto gpu = test_gpu();
  if (!gpu)
    return;
  std::string why;
  const vui::d3d12_device_t no_queue{gpu->device.get(), nullptr};
  CHECK_FALSE(vui::internal::render_offscreen_d3d12(shapes_scene().list(), why, &no_queue));
  CHECK(why == "d3d12_device_t has no queue");
  ref_t<ID3D12CommandQueue> copy;
  D3D12_COMMAND_QUEUE_DESC desc{};
  desc.Type = D3D12_COMMAND_LIST_TYPE_COPY;
  REQUIRE(SUCCEEDED(gpu->device->CreateCommandQueue(&desc, __uuidof(ID3D12CommandQueue), copy.put())));
  const vui::d3d12_device_t copy_queue{gpu->device.get(), copy.get()};
  CHECK_FALSE(vui::internal::render_offscreen_d3d12(shapes_scene().list(), why, &copy_queue));
  CHECK(why == "the program's queue is not a direct queue");
}

// A texture_t in a real view on the lent device, drawn for a few frames. Run with VUI_D3D12_DEBUG=1
// the debug layer says nothing about it.
TEST_CASE("d3d12: a window shows a texture_t of the program's own on the lent device")
{
  auto gpu = test_gpu();
  if (!gpu)
    return;
  const auto texture = make_texture(*gpu, DXGI_FORMAT_R8G8B8A8_UNORM);
  const ULONG before = references(texture.get());
  {
    texture_view_t root{vui::d3d12_texture(texture.get())};
    lent_seen_t seen;
    run_lent_window(*gpu, root, seen);
    REQUIRE(!seen.reports.empty());
    CHECK(seen.reports.front().starts_with("d3d12: "));
    CHECK(seen.reports.size() == 1);
    CHECK(seen.frames >= 4);
    CHECK(seen.textures == 1);
  }
  // The renderer held it only while frames that drew it were in flight.
  CHECK(references(texture.get()) == before);
  CHECK(gpu->device->GetDeviceRemovedReason() == S_OK);
}
