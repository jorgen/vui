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

// The Direct3D 12 renderer (G93): its pixels, against the Vulkan renderer's where there is one, and
// a real window drawn through it. Skipped, with the reason printed, where no D3D12 device is.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

#include <vio/event_loop.h>
#include <vio/operation/sleep.h>
#include <vio/task.h>
#include <vui/ui/ui.h>
#include <vui/vui.h>

#include "gui_test_helpers.h"
#include "ui_renderer.h"
#include "ui_text.h"

using namespace std::chrono_literals;
namespace ui = vui::ui;

namespace
{
constexpr ui::color_t red{1, 0, 0, 1};
constexpr ui::color_t green{0, 1, 0, 1};
constexpr ui::color_t blue{0, 0, 1, 1};
constexpr ui::color_t white{1, 1, 1, 1};
constexpr ui::color_t black{0, 0, 0, 1};

std::array<int, 4> pixel(const ui::detail::offscreen_image_t &image, int x, int y)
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
  std::vector<ui::prim_t> prims;
  std::vector<ui::run_t> runs;
  std::vector<std::uint8_t> coverage;
  vui::extent_t coverage_extent;
  std::uint64_t coverage_generation = 1;
  ui::rect_t coverage_dirty;
  std::vector<std::uint8_t> images;
  vui::extent_t images_extent;
  ui::color_t background = white;
  vui::extent_t logical{60, 40};
  float scale = 2;

  [[nodiscard]] ui::display_list_t list() const
  {
    ui::display_list_t list;
    list.prims = prims;
    list.runs = runs;
    list.background = background;
    list.logical = logical;
    list.framebuffer = {int(std::lround(float(logical.width) * scale)), int(std::lround(float(logical.height) * scale))};
    list.scale = scale;
    if (!coverage.empty())
      list.atlas = {coverage, coverage_extent, coverage_dirty.width > 0 ? coverage_dirty : ui::rect_t{0, 0, coverage_extent.width, coverage_extent.height}, coverage_generation, 1};
    if (!images.empty())
      list.images = {images, images_extent, {0, 0, images_extent.width, images_extent.height}, 1, 4};
    return list;
  }
};

ui::prim_t shape(float x, float y, float width, float height, ui::color_t fill)
{
  ui::prim_t p;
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
    ui::prim_t p;
    p.kind = ui::prim_kind_t::image;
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
  ui::prim_t glyph;
  glyph.kind = ui::prim_kind_t::coverage;
  glyph.x = 5;
  glyph.y = 5;
  glyph.width = 8;
  glyph.height = 8;
  glyph.fill = black;
  s.prims.push_back(glyph);
  ui::prim_t heat;
  heat.kind = ui::prim_kind_t::heatmap;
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
  ui::prim_t block;
  block.kind = ui::prim_kind_t::pixels;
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
  ui::run_t clipped{3, 1, 5, 20};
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
  auto segment = [](float x0, float y0, float x1, float y1, float width, ui::color_t color)
  {
    ui::prim_t p;
    p.kind = ui::prim_kind_t::segment;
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
  ui::prim_t area;
  area.kind = ui::prim_kind_t::area;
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

difference_t compare(const ui::detail::offscreen_image_t &a, const ui::detail::offscreen_image_t &b)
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

std::optional<ui::detail::offscreen_image_t> render_d3d12(const ui::display_list_t &list)
{
  std::string why;
  auto image = ui::detail::render_offscreen_d3d12(std::span<const ui::display_list_t>(&list, 1), why);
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
    auto d3d12 = ui::detail::render_offscreen_d3d12(std::span<const ui::display_list_t>(&list, 1), why);
    if (!d3d12)
    {
      MESSAGE("no Direct3D 12 here, skipped: " << why);
      return;
    }
    auto vulkan = ui::detail::render_offscreen_vulkan(list, why);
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
  const std::vector<ui::display_list_t> lists{first.list(), second.list()};
  std::string why;
  auto image = ui::detail::render_offscreen_d3d12(lists, why);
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
  auto vulkan = ui::detail::render_offscreen_vulkan(lists, why);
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
  auto font = ui::font_t::from_file(std::string(VUI_TEST_FONTS) + "/perf/fonts/Roboto-Regular.ttf");
  // The message is asked for even when the check holds (doctest -s), and there is no error then.
  REQUIRE_MESSAGE(font.has_value(), (font ? std::string() : font.error()));
  ui::detail::text_engine_t engine;
  engine.set_scale(1.5f);
  std::vector<ui::prim_t> prims;
  engine.add_text({.text = "Direct3D 12, glyphs", .size = 18, .color = {0.1f, 0.1f, 0.2f, 1}, .font = *font}, {}, 4, 6, prims);
  engine.add_text({.text = "on a tinted ground", .size = 13, .color = {1, 1, 1, 0.8f}, .font = *font}, {}, 4, 30, prims);
  REQUIRE(!prims.empty());
  const ui::run_t run{0, std::uint32_t(prims.size()), 0.3f, 0.2f};
  ui::display_list_t list;
  list.prims = prims;
  list.runs = std::span<const ui::run_t>(&run, 1);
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
  auto vulkan = ui::detail::render_offscreen_vulkan(list, why);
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
  ui::node_t view() const
  {
    return ui::column_t{.gap = 4,
                        .children = {
                          ui::box_t{.size = {60, 30}, .color = red, .radius = 6},
                          ui::box_t{.size = {40, 20}, .color = blue, .border_width = 2, .border_color = green},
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
        ui::run_config_t config;
        config.api = ui::render_api_t::d3d12;
        config.on_renderer = [&seen](std::string_view what) { seen.renderer = what; };
        config.on_stats = [&seen](const ui::frame_stats_t &stats)
        {
          ++seen.frames;
          seen.render_ms.push_back(std::chrono::duration<double, std::milli>(stats.render).count());
        };
        config.on_display_list = [&seen](const ui::display_list_t &list)
        {
          if (seen.sizes.empty() || seen.sizes.back() != list.framebuffer)
            seen.sizes.push_back(list.framebuffer);
        };
        auto running = ui::run(*window, root, std::move(config));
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
