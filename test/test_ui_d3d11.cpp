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

// The Direct3D 11 renderer (G92): its pixels on their own, its pixels against the Vulkan
// renderer's for the same display lists, and a window drawn through it. Skipped, with the reason
// printed, where no Direct3D 11 device can be made.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <memory>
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

#include <windows.h>

#include <d3d11.h>

using namespace std::chrono_literals;
namespace ui = vui::ui;

namespace
{
constexpr ui::color_t red{1, 0, 0, 1};
constexpr ui::color_t green{0, 1, 0, 1};
constexpr ui::color_t blue{0, 0, 1, 1};
constexpr ui::color_t black{0, 0, 0, 1};
constexpr ui::color_t white{1, 1, 1, 1};
using rgba_t = std::array<int, 4>;

rgba_t pixel(const ui::detail::offscreen_image_t &image, int x, int y)
{
  const auto *p = &image.rgba[(std::size_t(y) * image.extent.width + x) * 4];
  return {p[0], p[1], p[2], p[3]};
}

bool matches(rgba_t a, rgba_t b, int tolerance = 2)
{
  for (int i = 0; i < 4; ++i)
  {
    if (std::abs(a[i] - b[i]) > tolerance)
      return false;
  }
  return true;
}

// Sets an environment variable for as long as it lives.
struct env_t
{
  const char *name;
  env_t(const char *variable, const char *value)
    : name(variable)
  {
    _putenv_s(name, value);
  }
  ~env_t()
  {
    _putenv_s(name, "");
  }
};

// A display list with the storage behind it.
struct scene_t
{
  std::string name;
  std::vector<ui::prim_t> prims;
  std::vector<ui::run_t> runs;
  std::vector<std::uint8_t> atlas;
  ui::atlas_view_t atlas_view;
  std::vector<std::uint8_t> images;
  ui::atlas_view_t images_view;
  vui::extent_t logical;
  vui::extent_t framebuffer;
  float scale = 1;
  ui::color_t background = white;

  [[nodiscard]] ui::display_list_t list() const
  {
    ui::display_list_t out;
    out.prims = prims;
    out.runs = runs;
    out.background = background;
    out.logical = logical;
    out.framebuffer = framebuffer;
    out.scale = scale;
    out.atlas = atlas_view;
    out.atlas.pixels = atlas;
    out.images = images_view;
    out.images.pixels = images;
    return out;
  }
};

// The Vulkan test's scene: a rounded red box, and in a second run a shadow and a bordered green box.
scene_t shapes()
{
  scene_t s;
  s.name = "shapes";
  s.prims.resize(3);
  s.prims[0].x = 5;
  s.prims[0].y = 5;
  s.prims[0].width = 30;
  s.prims[0].height = 30;
  for (auto &r : s.prims[0].radii)
    r = 10;
  s.prims[0].fill = red;
  s.prims[1].x = 0;
  s.prims[1].y = 20;
  s.prims[1].width = 10;
  s.prims[1].height = 10;
  s.prims[1].fill = black;
  s.prims[1].blur = 2;
  s.prims[2].x = 0;
  s.prims[2].y = 5;
  s.prims[2].width = 10;
  s.prims[2].height = 10;
  s.prims[2].fill = green;
  s.prims[2].border_width = 2;
  s.prims[2].border_color = blue;
  s.runs = {{0, 1, 0, 0}, {1, 2, 38, 0}};
  s.logical = {50, 50};
  s.framebuffer = {100, 100};
  s.scale = 2;
  return s;
}

// The Vulkan test's image: four quadrants in a 6x6 atlas with their border, drawn rounded, then
// faded.
scene_t image()
{
  const std::array<std::array<std::uint8_t, 4>, 4> colours{{{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 0, 255}}};
  scene_t s;
  s.name = "image";
  s.images.resize(6 * 6 * 4);
  for (int y = 0; y < 6; ++y)
  {
    for (int x = 0; x < 6; ++x)
    {
      const auto &c = colours[std::size_t((std::clamp(y - 1, 0, 3) / 2) * 2 + std::clamp(x - 1, 0, 3) / 2)];
      std::copy(c.begin(), c.end(), s.images.begin() + (std::ptrdiff_t(y) * 6 + x) * 4);
    }
  }
  s.images_view = {{}, {6, 6}, {0, 0, 6, 6}, 1, 4};
  s.prims.resize(2);
  for (auto &p : s.prims)
  {
    p.kind = ui::prim_kind_t::image;
    p.radii[0] = 1;
    p.radii[1] = 1;
    p.radii[2] = 4;
    p.radii[3] = 4;
  }
  s.prims[0].x = 5;
  s.prims[0].y = 5;
  s.prims[0].width = 40;
  s.prims[0].height = 40;
  s.prims[0].border_width = 8;
  s.prims[0].fill = white;
  s.prims[1].x = 50;
  s.prims[1].y = 5;
  s.prims[1].width = 20;
  s.prims[1].height = 20;
  s.prims[1].fill = {1, 1, 1, 0.5f};
  s.runs = {{0, 2, 0, 0}};
  s.logical = {75, 50};
  s.framebuffer = {150, 100};
  s.scale = 2;
  return s;
}

// Text and an icon at 1.5x, black and blue on white: the glyph atlas, read texel for texel.
scene_t text(ui::detail::text_engine_t &engine)
{
  scene_t s;
  s.name = "text";
  engine.set_scale(1.5f);
  auto font = ui::font_t::system_default();
  if (!font)
    FAIL("no system font: " << font.error());
  engine.add_text({.text = "Hello, Direct3D 11", .size = 16, .color = black, .font = *font}, {}, 4, 4, s.prims);
  auto path = std::make_shared<ui::path_t>();
  path->move_to(0, 0).line_to(1, 1).line_to(0, 1).close();
  engine.add_icon({.path = path, .size = 16, .color = blue}, 4, 30, s.prims);
  s.prims.push_back(ui::prim_t{.x = 30, .y = 30, .width = 10, .height = 10, .fill = red});
  s.runs = {{0, std::uint32_t(s.prims.size()), 0, 0}};
  const auto view = engine.atlas();
  s.atlas.assign(view.pixels.begin(), view.pixels.end());
  s.atlas_view = view;
  s.logical = {160, 50};
  s.framebuffer = {240, 75};
  s.scale = 1.5f;
  return s;
}

// A polyline of two segments mitred at their joint, a thin one with round ends, an area under a
// line, and a heatmap of four cells.
scene_t plot()
{
  scene_t s;
  s.name = "plot";
  auto segment = [](float ax, float ay, float bx, float by, float width, std::array<float, 2> n0, std::array<float, 2> n1)
  {
    ui::prim_t p;
    p.kind = ui::prim_kind_t::segment;
    p.x = ax;
    p.y = ay;
    p.radii[0] = bx;
    p.radii[1] = by;
    p.radii[2] = n0[0];
    p.radii[3] = n0[1];
    p.border_color = {n1[0], n1[1], 0, 0};
    p.border_width = width;
    p.fill = blue;
    return p;
  };
  // The joint at (40, 10): its plane's normal halves the turn, as the canvas gives it.
  const float n = 1.0f / std::sqrt(2.0f);
  const float jx = (1.0f + n) / std::hypot(1.0f + n, n);
  const float jy = n / std::hypot(1.0f + n, n);
  s.prims.push_back(segment(10, 10, 40, 10, 3, {0, 0}, {jx, jy}));
  s.prims.push_back(segment(40, 10, 60, 30, 3, {jx, jy}, {0, 0}));
  s.prims.push_back(segment(10, 40, 70, 45, 0.5f, {0, 0}, {0, 0}));
  ui::prim_t area;
  area.kind = ui::prim_kind_t::area;
  area.x = 70;
  area.y = 20;
  area.radii[0] = 95;
  area.radii[1] = 5;
  area.radii[2] = 48;
  area.fill = {0, 0.5f, 0, 0.75f};
  s.prims.push_back(area);
  // A heatmap's cells sit in the glyph atlas: four values in a 4x1 corner of an 8x8 one.
  s.atlas.assign(64, 0);
  s.atlas[1] = 85;
  s.atlas[2] = 170;
  s.atlas[3] = 255;
  s.atlas_view = {{}, {8, 8}, {0, 0, 8, 8}, 7, 1};
  ui::prim_t heat;
  heat.kind = ui::prim_kind_t::heatmap;
  heat.x = 100;
  heat.y = 10;
  heat.width = 40;
  heat.height = 10;
  heat.radii[2] = 4;
  heat.radii[3] = 1;
  heat.fill = white;
  s.prims.push_back(heat);
  s.runs = {{0, std::uint32_t(s.prims.size()), 0, 0}};
  s.logical = {150, 50};
  s.framebuffer = {300, 100};
  s.scale = 2;
  return s;
}

// A run drawn at twice its size, and a run cut by a clipping box.
scene_t scaled_and_clipped()
{
  scene_t s;
  s.name = "scaled and clipped";
  s.prims.push_back(ui::prim_t{.x = 0, .y = 0, .width = 10, .height = 10, .radii = {3, 3, 3, 3}, .fill = red});
  s.prims.push_back(ui::prim_t{.x = 0, .y = 0, .width = 40, .height = 40, .fill = green, .border_color = blue, .border_width = 1});
  ui::run_t scaled{0, 1, 10, 10, 2};
  ui::run_t clipped{1, 1, 50, 5, 1};
  clipped.clip[0] = 55;
  clipped.clip[1] = 10;
  clipped.clip[2] = 75.5f;
  clipped.clip[3] = 30;
  s.runs = {scaled, clipped};
  s.logical = {100, 50};
  s.framebuffer = {100, 50};
  s.background = {0.2f, 0.2f, 0.25f, 1};
  return s;
}

std::vector<scene_t> scenes(ui::detail::text_engine_t &engine)
{
  std::vector<scene_t> out;
  out.push_back(shapes());
  out.push_back(image());
  out.push_back(text(engine));
  out.push_back(plot());
  out.push_back(scaled_and_clipped());
  return out;
}

// The D3D11 image of `scene`, or nothing with the reason printed.
std::optional<ui::detail::offscreen_image_t> draw(const scene_t &scene)
{
  std::string why;
  auto image = ui::detail::render_offscreen_d3d11(scene.list(), why);
  if (!image)
    MESSAGE("no Direct3D 11 device here, skipped: " << why);
  return image;
}

struct difference_t
{
  int worst = 0;
  int x = 0;
  int y = 0;
  int channel = 0;
  std::size_t differing = 0;
};

difference_t compare(const ui::detail::offscreen_image_t &a, const ui::detail::offscreen_image_t &b)
{
  difference_t out;
  for (int y = 0; y < a.extent.height; ++y)
  {
    for (int x = 0; x < a.extent.width; ++x)
    {
      const auto pa = pixel(a, x, y);
      const auto pb = pixel(b, x, y);
      bool differs = false;
      for (int c = 0; c < 4; ++c)
      {
        const int d = std::abs(pa[std::size_t(c)] - pb[std::size_t(c)]);
        differs = differs || d > 0;
        if (d > out.worst)
          out = {d, x, y, c, out.differing};
      }
      out.differing += differs ? 1 : 0;
    }
  }
  return out;
}
} // namespace

TEST_CASE("d3d11: the UI pipeline draws rounded corners, borders and shadows")
{
  auto image = draw(shapes());
  if (!image)
    return;
  MESSAGE("rendered on " << image->device);
  const rgba_t white_pixel{255, 255, 255, 255};
  // The red box's centre, a point in its square bounds but outside the rounded corner, and just
  // inside its straight top edge.
  CHECK(matches(pixel(*image, 40, 40), {255, 0, 0, 255}));
  CHECK(matches(pixel(*image, 11, 11), white_pixel));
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
  CHECK(matches(pixel(*image, 50, 95), white_pixel));
}

TEST_CASE("d3d11: a solid colour comes out exactly, blended in linear light")
{
  scene_t s;
  s.prims.push_back(ui::prim_t{.x = 2, .y = 2, .width = 6, .height = 6, .fill = {0.5f, 0.25f, 0.75f, 1}});
  // Half-transparent white over black is half the light: sRGB 188, not 128.
  s.prims.push_back(ui::prim_t{.x = 10, .y = 2, .width = 6, .height = 6, .fill = {1, 1, 1, 0.5f}});
  s.runs = {{0, 2, 0, 0}};
  s.logical = {20, 10};
  s.framebuffer = {20, 10};
  s.background = black;
  auto image = draw(s);
  if (!image)
    return;
  CHECK(matches(pixel(*image, 5, 5), {128, 64, 191, 255}, 1));
  CHECK(matches(pixel(*image, 13, 5), {188, 188, 188, 255}, 1));
  CHECK(matches(pixel(*image, 18, 9), {0, 0, 0, 255}, 0));
}

TEST_CASE("d3d11: an image is sampled from the image atlas, rounded and faded as asked")
{
  auto image = draw(::image());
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

TEST_CASE("d3d11: text and an icon reach the screen")
{
  ui::detail::text_engine_t engine;
  auto image = draw(text(engine));
  if (!image)
    return;
  // In the text's line there is black ink, and grey at its edges.
  int dark = 0;
  int partial = 0;
  for (int y = 6; y < 36; ++y)
  {
    for (int x = 6; x < 200; ++x)
    {
      const auto p = pixel(*image, x, y);
      dark += p[0] < 60 && p[2] < 60 ? 1 : 0;
      partial += p[0] > 60 && p[0] < 200 && p[0] == p[2] ? 1 : 0;
    }
  }
  CHECK(dark > 50);
  CHECK(partial > 20);
  // The icon, 24 pixels from (6, 45): its triangle fills the lower left, blue; the upper right is
  // background.
  const auto icon_low = pixel(*image, 10, 65);
  CHECK(icon_low[2] > 200);
  CHECK(icon_low[0] < 60);
  CHECK(matches(pixel(*image, 26, 48), {255, 255, 255, 255}));
  CHECK(matches(pixel(*image, 52, 52), {255, 0, 0, 255}));
  CHECK(matches(pixel(*image, 200, 70), {255, 255, 255, 255}));
}

TEST_CASE("d3d11: segments, an area and a heatmap")
{
  auto image = draw(plot());
  if (!image)
    return;
  // The first segment's middle is blue; well off its side, white.
  CHECK(matches(pixel(*image, 50, 20), {0, 0, 255, 255}, 8));
  CHECK(matches(pixel(*image, 50, 28), {255, 255, 255, 255}));
  // The diagonal's middle, (50, 20) in units.
  CHECK(pixel(*image, 100, 40)[0] < 60);
  // The thin line is a faded blue, neither white nor blue.
  const auto thin = pixel(*image, 80, 85);
  CHECK(thin[0] < 250);
  CHECK(thin[0] > 60);
  // Under the area's line: its green over white; above it, white.
  const auto under = pixel(*image, 170, 80);
  CHECK(under[1] > under[0]);
  CHECK(under[0] < 150);
  CHECK(matches(pixel(*image, 150, 20), {255, 255, 255, 255}));
  // The heatmap's cells go from viridis's dark purple to its yellow.
  const auto first = pixel(*image, 210, 30);
  const auto last = pixel(*image, 275, 30);
  CHECK(first[2] > first[1]);
  CHECK(last[0] > 200);
  CHECK(last[1] > 200);
  CHECK(last[2] < 100);
}

TEST_CASE("d3d11: a scaled run is drawn at its size, and a clipped one only inside its cut")
{
  auto image = draw(scaled_and_clipped());
  if (!image)
    return;
  const rgba_t background{51, 51, 64, 255};
  // The scaled box: 20x20 pixels from (10, 10), its corners rounded by 6.
  CHECK(matches(pixel(*image, 20, 20), {255, 0, 0, 255}));
  CHECK(matches(pixel(*image, 26, 26), {255, 0, 0, 255}));
  CHECK(matches(pixel(*image, 10, 10), background, 3));
  CHECK(matches(pixel(*image, 33, 20), background));
  // The clipped box covers 50..90 x 5..45 but is cut to 55..76 x 10..30.
  CHECK(matches(pixel(*image, 60, 20), {0, 255, 0, 255}));
  CHECK(matches(pixel(*image, 75, 20), {0, 255, 0, 255}));
  CHECK(matches(pixel(*image, 76, 20), background));
  CHECK(matches(pixel(*image, 52, 20), background));
  CHECK(matches(pixel(*image, 60, 9), background));
  CHECK(matches(pixel(*image, 60, 30), background));
}

TEST_CASE("d3d11: a second list draws over the first, with only its atlas changes uploaded")
{
  // The first list carries a whole atlas; the second the same generation and a dirty rectangle,
  // as the text engine sends when a glyph is added. Outside that rectangle the second's texels
  // read 0, which a renderer that uploaded it whole would draw.
  scene_t first;
  first.atlas.assign(16 * 16, 255);
  first.atlas_view = {{}, {16, 16}, {0, 0, 16, 16}, 3, 1};
  ui::prim_t glyph;
  glyph.kind = ui::prim_kind_t::coverage;
  glyph.width = 8;
  glyph.height = 8;
  glyph.fill = black;
  first.prims = {glyph};
  first.runs = {{0, 1, 2, 2}};
  first.logical = {32, 16};
  first.framebuffer = {32, 16};
  scene_t second = first;
  for (int y = 0; y < 16; ++y)
  {
    for (int x = 0; x < 16; ++x)
      second.atlas[std::size_t(y) * 16 + std::size_t(x)] = x < 8 ? 0 : 128;
  }
  second.atlas_view.dirty = {8, 0, 8, 16};
  ui::prim_t right = glyph;
  right.x = 12;
  right.radii[0] = 8;
  second.prims = {glyph, right};
  second.runs = {{0, 2, 2, 2}};
  const std::vector<ui::display_list_t> lists{first.list(), second.list()};
  std::string why;
  auto image = ui::detail::render_offscreen_d3d11(lists, why);
  if (!image)
  {
    MESSAGE("no Direct3D 11 device here, skipped: " << why);
    return;
  }
  // Full coverage where the first upload stands; half (in linear light) where the dirty
  // rectangle replaced it.
  CHECK(matches(pixel(*image, 5, 5), {0, 0, 0, 255}));
  CHECK(matches(pixel(*image, 18, 5), {188, 188, 188, 255}, 2));
  CHECK(matches(pixel(*image, 30, 14), {255, 255, 255, 255}));
}

namespace
{
// Every scene through both renderers, each image required to match the other's.
void compare_with_vulkan(const char *what)
{
  ui::detail::text_engine_t engine;
  const auto all = scenes(engine);
  int worst = 0;
  for (const auto &scene : all)
  {
    std::string why;
    auto d3d = ui::detail::render_offscreen_d3d11(scene.list(), why);
    if (!d3d)
    {
      MESSAGE("no Direct3D 11 device here, skipped: " << why);
      return;
    }
    auto vk = ui::detail::render_offscreen_vulkan(scene.list(), why);
    if (!vk)
    {
      MESSAGE("no Vulkan to compare with, skipped: " << why);
      return;
    }
    REQUIRE(d3d->extent == vk->extent);
    const auto d = compare(*d3d, *vk);
    MESSAGE(std::string(what) << " " << scene.name << ": " << d3d->device << " against " << vk->device << ": worst " << d.worst << " at (" << d.x << ", " << d.y << ") channel " << d.channel
                 << ", D3D11 " << pixel(*d3d, d.x, d.y)[std::size_t(d.channel)] << " Vulkan " << pixel(*vk, d.x, d.y)[std::size_t(d.channel)] << "; " << d.differing << " of "
                 << d3d->extent.width * d3d->extent.height << " pixels differ");
    CHECK_MESSAGE(d.worst <= 3, scene.name);
    worst = std::max(worst, d.worst);
  }
  MESSAGE(std::string(what) << ": worst difference over every scene " << worst);
}
} // namespace

TEST_CASE("d3d11: every scene matches the Vulkan renderer's pixels")
{
  compare_with_vulkan("hardware");
}

TEST_CASE("d3d11: every scene matches the Vulkan renderer's pixels on WARP too")
{
  env_t warp("VUI_D3D11_WARP", "1");
  compare_with_vulkan("warp");
}

TEST_CASE("d3d11: WARP is chosen when asked for, and named")
{
  env_t warp("VUI_D3D11_WARP", "1");
  auto image = draw(shapes());
  if (!image)
    return;
  CHECK(image->device.find("(WARP)") != std::string::npos);
  CHECK(matches(pixel(*image, 40, 40), {255, 0, 0, 255}));
}

// ---- a real window.

namespace
{
struct boxes_t
{
  ui::node_t view() const
  {
    return ui::column_t{.gap = 5,
                        .children = {
                          ui::box_t{.size = {60, 30}, .color = red, .radius = 6, .border_width = 2, .border_color = blue},
                          ui::box_t{.size = {80, 20}, .color = green, .shadow = {.x = 1, .y = 2, .blur = 3, .color = {0, 0, 0, 0.5f}}},
                          ui::text_t{.text = "Direct3D 11", .size = 16, .color = black},
                        }};
  }
};

struct window_seen_t
{
  std::vector<std::string> reports;
  std::vector<vui::extent_t> drawn; // the framebuffer of each frame drawn
  std::vector<std::chrono::nanoseconds> render;
};

vio::task_t<void> wait_for(vio::event_loop_t &loop, std::function<bool()> done)
{
  for (int i = 0; i < 200 && !done(); ++i)
    (void)co_await vio::sleep(loop, 10ms);
}

void run_window(window_seen_t &seen, bool resize, ui::render_api_t api = ui::render_api_t::d3d11)
{
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, window_seen_t &seen, bool resize, ui::render_api_t api) -> vio::task_t<void>
               {
                 auto display = vui::display_t::open(loop);
                 REQUIRE(display.has_value());
                 {
                   auto window = vui::window_t::create(*display, {.title = "d3d11", .size = {240, 160}});
                   REQUIRE(window.has_value());
                   boxes_t root;
                   vui::extent_t latest;
                   ui::run_config_t config;
                   config.api = api;
                   config.on_renderer = [&seen](std::string_view what) { seen.reports.emplace_back(what); };
                   config.on_display_list = [&latest](const ui::display_list_t &list) { latest = list.framebuffer; };
                   config.on_stats = [&seen, &latest](const ui::frame_stats_t &stats)
                   {
                     if (stats.prims > 0)
                     {
                       seen.drawn.push_back(latest);
                       seen.render.push_back(stats.render);
                     }
                   };
                   auto running = ui::run(*window, root, std::move(config));
                   co_await wait_for(loop, [&] { return !seen.drawn.empty(); });
                   if (resize && !seen.drawn.empty())
                   {
                     const auto before = seen.drawn.back();
                     REQUIRE(window->set_size({400, 300}).has_value());
                     co_await wait_for(loop, [&] { return seen.drawn.back() != before; });
                     REQUIRE(window->set_size({180, 120}).has_value());
                     co_await wait_for(loop, [&] { return seen.drawn.back().width < before.width; });
                   }
                   (void)co_await vio::sleep(loop, 50ms);
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, seen, resize, api));
}
} // namespace

TEST_CASE("d3d11: a window draws through it and presents")
{
  window_seen_t seen;
  run_window(seen, false);
  REQUIRE(!seen.reports.empty());
  if (seen.reports.front().starts_with("none: d3d11:"))
  {
    MESSAGE("no Direct3D 11 device here, skipped: " << seen.reports.front());
    return;
  }
  MESSAGE(seen.reports.front());
  CHECK(seen.reports.front().starts_with("d3d11: "));
  // One renderer the whole time: none was lost.
  CHECK(seen.reports.size() == 1);
  REQUIRE(!seen.drawn.empty());
  CHECK(seen.drawn.front().width > 0);
}

// A program that leaves the API open takes the one the environment names, so any program can be
// tried on any renderer without building it again.
TEST_CASE("d3d11: VUI_RENDER_API picks the renderer for a program that left the choice open")
{
  REQUIRE(_putenv_s("VUI_RENDER_API", "d3d11") == 0);
  window_seen_t seen;
  run_window(seen, false, ui::render_api_t::automatic);
  REQUIRE(_putenv_s("VUI_RENDER_API", "") == 0);
  REQUIRE(!seen.reports.empty());
  // Named, it is tried alone: no other renderer stands in when it is not there.
  const bool chosen = seen.reports.front().starts_with("d3d11: ") || seen.reports.front().starts_with("none: d3d11:");
  CHECK_MESSAGE(chosen, seen.reports.front());

  // A program that names an API keeps it, whatever the environment says.
  REQUIRE(_putenv_s("VUI_RENDER_API", "gl") == 0);
  window_seen_t named;
  run_window(named, false);
  REQUIRE(_putenv_s("VUI_RENDER_API", "") == 0);
  REQUIRE(!named.reports.empty());
  const bool kept = named.reports.front().starts_with("d3d11: ") || named.reports.front().starts_with("none: d3d11:");
  CHECK_MESSAGE(kept, named.reports.front());
}

// On Windows a program that leaves the choice open draws through Direct3D 11 (G99).
TEST_CASE("d3d11: automatic is Direct3D 11 on Windows")
{
  REQUIRE(_putenv_s("VUI_RENDER_API", "") == 0);
  window_seen_t seen;
  run_window(seen, false, ui::render_api_t::automatic);
  REQUIRE(!seen.reports.empty());
  CHECK_MESSAGE(seen.reports.front().starts_with("d3d11: "), seen.reports.front());
}

TEST_CASE("d3d11: a window resized while it runs draws at each new size")
{
  window_seen_t seen;
  run_window(seen, true);
  REQUIRE(!seen.reports.empty());
  if (seen.reports.front().starts_with("none: d3d11:"))
  {
    MESSAGE("no Direct3D 11 device here, skipped: " << seen.reports.front());
    return;
  }
  CHECK(seen.reports.size() == 1);
  REQUIRE(seen.drawn.size() >= 3);
  const auto first = seen.drawn.front();
  bool larger = false;
  for (const auto &each : seen.drawn)
    larger = larger || (each.width > first.width && each.height > first.height);
  CHECK(larger);
  CHECK(seen.drawn.back().width < first.width);
  std::chrono::nanoseconds longest{0};
  for (const auto &each : seen.render)
    longest = std::max(longest, each);
  MESSAGE(seen.drawn.size() << " frames; the longest render (draw and present) took " << std::chrono::duration<double, std::milli>(longest).count() << " ms");
}

// A program that already draws with Direct3D 11 lends its device (G98) and leaves the API open:
// the window draws on that device, and the device is the program's alone again afterwards.
TEST_CASE("d3d11: a window draws on a device the program lends, and gives it back")
{
  const HMODULE library = LoadLibraryW(L"d3d11.dll");
  REQUIRE(library);
  const auto create = reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(reinterpret_cast<void (*)()>(GetProcAddress(library, "D3D11CreateDevice")));
  REQUIRE(create);
  ID3D11Device *device = nullptr;
  ID3D11DeviceContext *context = nullptr;
  const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
  HRESULT made = create(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &level, 1, D3D11_SDK_VERSION, &device, nullptr, &context);
  if (FAILED(made))
    made = create(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &level, 1, D3D11_SDK_VERSION, &device, nullptr, &context);
  if (FAILED(made))
  {
    MESSAGE("no Direct3D 11 device here, skipped");
    return;
  }
  const auto references = [device] {
    device->AddRef();
    return device->Release();
  };
  const ULONG before = references();

  struct lent_seen_t
  {
    std::vector<std::string> reports;
    int frames = 0;
    ULONG references = 0;
  } seen;
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, lent_seen_t &seen, ID3D11Device *device) -> vio::task_t<void>
               {
                 auto display = vui::display_t::open(loop);
                 REQUIRE(display.has_value());
                 {
                   auto window = vui::window_t::create(*display, {.title = "d3d11, lent", .size = {240, 160}});
                   REQUIRE(window.has_value());
                   boxes_t root;
                   ui::run_config_t config;
                   config.d3d11_device = ui::d3d11_device_t{device};
                   config.on_renderer = [&seen](std::string_view what) { seen.reports.emplace_back(what); };
                   config.on_stats = [&seen, device](const ui::frame_stats_t &stats)
                   {
                     if (stats.prims > 0)
                     {
                       ++seen.frames;
                       device->AddRef();
                       seen.references = device->Release();
                     }
                   };
                   auto running = ui::run(*window, root, std::move(config));
                   co_await wait_for(loop, [&] { return seen.frames >= 1; });
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, seen, device));
  REQUIRE(!seen.reports.empty());
  MESSAGE(seen.reports.front());
  CHECK(seen.reports.front().starts_with("d3d11: "));
  CHECK(seen.reports.front().ends_with("(the program's device)"));
  CHECK(seen.reports.size() == 1);
  CHECK(seen.frames >= 1);
  // While it drew, the renderer held the device; it is not another one.
  CHECK(seen.references > before);
  // What the renderer made is released, and the device still works for the program.
  context->Flush();
  CHECK(references() <= before);
  CHECK(device->GetDeviceRemovedReason() == S_OK);
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = desc.Height = 4;
  desc.MipLevels = desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  ID3D11Texture2D *texture = nullptr;
  CHECK(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture)));
  if (texture)
    texture->Release();
  context->Release();
  device->Release();
}
