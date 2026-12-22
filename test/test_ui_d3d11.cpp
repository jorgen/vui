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
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <thread>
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
#include <d3d11_4.h>

using namespace std::chrono_literals;

namespace
{
constexpr vui::color_t red{1, 0, 0, 1};
constexpr vui::color_t green{0, 1, 0, 1};
constexpr vui::color_t blue{0, 0, 1, 1};
constexpr vui::color_t black{0, 0, 0, 1};
constexpr vui::color_t white{1, 1, 1, 1};
using rgba_t = std::array<int, 4>;

rgba_t pixel(const vui::internal::offscreen_image_t &image, int x, int y)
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
  std::vector<vui::prim_t> prims;
  std::vector<vui::run_t> runs;
  std::vector<std::uint8_t> atlas;
  vui::atlas_view_t atlas_view;
  std::vector<std::uint8_t> images;
  vui::atlas_view_t images_view;
  std::vector<vui::native_texture_t> textures;
  vui::extent_t logical;
  vui::extent_t framebuffer;
  float scale = 1;
  vui::color_t background = white;

  [[nodiscard]] vui::display_list_t list() const
  {
    vui::display_list_t out;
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
    out.textures = textures;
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
    p.kind = vui::prim_kind_t::image;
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
scene_t text(vui::internal::text_engine_t &engine)
{
  scene_t s;
  s.name = "text";
  engine.set_scale(1.5f);
  auto font = vui::font_t::system_default();
  if (!font)
    FAIL("no system font: " << font.error());
  engine.add_text({.text = "Hello, Direct3D 11", .size = 16, .color = black, .font = *font}, {}, 4, 4, s.prims);
  auto path = std::make_shared<vui::path_t>();
  path->move_to(0, 0).line_to(1, 1).line_to(0, 1).close();
  engine.add_icon({.path = path, .size = 16, .color = blue}, 4, 30, s.prims);
  s.prims.push_back(vui::prim_t{.x = 30, .y = 30, .width = 10, .height = 10, .fill = red});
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
    vui::prim_t p;
    p.kind = vui::prim_kind_t::segment;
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
  vui::prim_t area;
  area.kind = vui::prim_kind_t::area;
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
  vui::prim_t heat;
  heat.kind = vui::prim_kind_t::heatmap;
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
  s.prims.push_back(vui::prim_t{.x = 0, .y = 0, .width = 10, .height = 10, .radii = {3, 3, 3, 3}, .fill = red});
  s.prims.push_back(vui::prim_t{.x = 0, .y = 0, .width = 40, .height = 40, .fill = green, .border_color = blue, .border_width = 1});
  vui::run_t scaled{0, 1, 10, 10, 2};
  vui::run_t clipped{1, 1, 50, 5, 1};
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

std::vector<scene_t> scenes(vui::internal::text_engine_t &engine)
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
std::optional<vui::internal::offscreen_image_t> draw(const scene_t &scene)
{
  std::string why;
  auto image = vui::internal::render_offscreen_d3d11(scene.list(), why);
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

difference_t compare(const vui::internal::offscreen_image_t &a, const vui::internal::offscreen_image_t &b)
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
  s.prims.push_back(vui::prim_t{.x = 2, .y = 2, .width = 6, .height = 6, .fill = {0.5f, 0.25f, 0.75f, 1}});
  // Half-transparent white over black is half the light: sRGB 188, not 128.
  s.prims.push_back(vui::prim_t{.x = 10, .y = 2, .width = 6, .height = 6, .fill = {1, 1, 1, 0.5f}});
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
  vui::internal::text_engine_t engine;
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
  vui::prim_t glyph;
  glyph.kind = vui::prim_kind_t::coverage;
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
  vui::prim_t right = glyph;
  right.x = 12;
  right.radii[0] = 8;
  second.prims = {glyph, right};
  second.runs = {{0, 2, 2, 2}};
  const std::vector<vui::display_list_t> lists{first.list(), second.list()};
  std::string why;
  auto image = vui::internal::render_offscreen_d3d11(lists, why);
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
  vui::internal::text_engine_t engine;
  const auto all = scenes(engine);
  int worst = 0;
  for (const auto &scene : all)
  {
    std::string why;
    auto d3d = vui::internal::render_offscreen_d3d11(scene.list(), why);
    if (!d3d)
    {
      MESSAGE("no Direct3D 11 device here, skipped: " << why);
      return;
    }
    auto vk = vui::internal::render_offscreen_vulkan(scene.list(), why);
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
  vui::node_t view() const
  {
    return vui::column_t{.gap = 5,
                         .children = {
                           vui::box_t{.size = {60, 30}, .color = red, .radius = 6, .border_width = 2, .border_color = blue},
                           vui::box_t{.size = {80, 20}, .color = green, .shadow = {.x = 1, .y = 2, .blur = 3, .color = {0, 0, 0, 0.5f}}},
                           vui::text_t{.text = "Direct3D 11", .size = 16, .color = black},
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

void run_window(window_seen_t &seen, bool resize, vui::render_api_t api = vui::render_api_t::d3d11)
{
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, window_seen_t &seen, bool resize, vui::render_api_t api) -> vio::task_t<void>
               {
                 auto display = vui::display_t::open(loop);
                 REQUIRE(display.has_value());
                 {
                   auto window = vui::window_t::create(*display, {.title = "d3d11", .size = {240, 160}});
                   REQUIRE(window.has_value());
                   boxes_t root;
                   vui::extent_t latest;
                   vui::run_config_t config;
                   config.api = api;
                   config.on_renderer = [&seen](std::string_view what) { seen.reports.emplace_back(what); };
                   config.on_display_list = [&latest](const vui::display_list_t &list) { latest = list.framebuffer; };
                   config.on_stats = [&seen, &latest](const vui::frame_stats_t &stats)
                   {
                     if (stats.prims > 0)
                     {
                       seen.drawn.push_back(latest);
                       seen.render.push_back(stats.render);
                     }
                   };
                   auto running = vui::run(*window, root, std::move(config));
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
  run_window(seen, false, vui::render_api_t::automatic);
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
  run_window(seen, false, vui::render_api_t::automatic);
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
                   vui::run_config_t config;
                   config.d3d11_device = vui::d3d11_device_t{device};
                   config.on_renderer = [&seen](std::string_view what) { seen.reports.emplace_back(what); };
                   config.on_stats = [&seen, device](const vui::frame_stats_t &stats)
                   {
                     if (stats.prims > 0)
                     {
                       ++seen.frames;
                       device->AddRef();
                       seen.references = device->Release();
                     }
                   };
                   auto running = vui::run(*window, root, std::move(config));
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

// A Direct3D 11 device of the test's own, standing in for a program's: with the debug layer where
// it is installed, on hardware or else WARP.
struct program_device_t
{
  ID3D11Device *device = nullptr;
  ID3D11DeviceContext *context = nullptr;
  ID3D11InfoQueue *messages = nullptr;

  program_device_t()
  {
    const HMODULE library = LoadLibraryW(L"d3d11.dll");
    const auto create = library ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(reinterpret_cast<void (*)()>(GetProcAddress(library, "D3D11CreateDevice"))) : nullptr;
    if (!create)
      return;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    for (const UINT flags : {UINT(D3D11_CREATE_DEVICE_DEBUG), UINT(0)})
    {
      for (const D3D_DRIVER_TYPE type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP})
      {
        if (SUCCEEDED(create(nullptr, type, nullptr, flags, &level, 1, D3D11_SDK_VERSION, &device, nullptr, &context)))
        {
          if (flags != 0)
            device->QueryInterface(__uuidof(ID3D11InfoQueue), reinterpret_cast<void **>(&messages));
          return;
        }
      }
    }
  }
  program_device_t(const program_device_t &) = delete;
  program_device_t &operator=(const program_device_t &) = delete;
  ~program_device_t()
  {
    if (messages)
      messages->Release();
    if (context)
      context->Release();
    if (device)
      device->Release();
  }
  explicit operator bool() const
  {
    return device != nullptr;
  }
  [[nodiscard]] vui::d3d11_device_t lent() const
  {
    return {device};
  }

  // A texture of `texels`, four bytes each and rows from the top, and a view of it, which the
  // caller releases.
  [[nodiscard]] ID3D11ShaderResourceView *texture(int width, int height, DXGI_FORMAT format, const std::vector<std::uint8_t> &texels) const
  {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = UINT(width);
    desc.Height = UINT(height);
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA data{texels.data(), UINT(width * 4), 0};
    ID3D11Texture2D *made = nullptr;
    ID3D11ShaderResourceView *view = nullptr;
    if (SUCCEEDED(device->CreateTexture2D(&desc, &data, &made)))
    {
      device->CreateShaderResourceView(made, nullptr, &view);
      made->Release();
    }
    return view;
  }

  // What the debug layer complained of since it was last asked: warnings and worse.
  [[nodiscard]] std::vector<std::string> complaints() const
  {
    std::vector<std::string> out;
    if (!messages)
      return out;
    const UINT64 count = messages->GetNumStoredMessages();
    for (UINT64 i = 0; i < count; ++i)
    {
      SIZE_T bytes = 0;
      messages->GetMessage(i, nullptr, &bytes);
      std::vector<std::byte> storage(bytes);
      auto *message = reinterpret_cast<D3D11_MESSAGE *>(storage.data());
      if (SUCCEEDED(messages->GetMessage(i, message, &bytes)) && message->Severity <= D3D11_MESSAGE_SEVERITY_WARNING)
        out.emplace_back(message->pDescription, message->DescriptionByteLength);
    }
    messages->ClearStoredMessages();
    return out;
  }
};

ULONG references(IUnknown *object)
{
  object->AddRef();
  return object->Release();
}

// Red and green over blue and a brown no channel of which survives a wrong decode.
const std::vector<std::uint8_t> four_texels{255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 128, 64, 32, 255};
constexpr rgba_t red_texel{255, 0, 0, 255};
constexpr rgba_t green_texel{0, 255, 0, 255};
constexpr rgba_t blue_texel{0, 0, 255, 255};
constexpr rgba_t brown_texel{128, 64, 32, 255};
constexpr rgba_t white_pixel{255, 255, 255, 255};
constexpr rgba_t black_pixel{0, 0, 0, 255};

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
  p.fill = white;
  p.border_color = {float(alpha), is_encoded ? 1.0f : 0.0f, 0, 0};
  return p;
}

// A scene 50 by 50 at twice the size, white, showing `prim` as the texture `texture`.
scene_t showing(const vui::native_texture_t &texture, vui::prim_t prim)
{
  scene_t s;
  s.prims.push_back(prim);
  s.textures.push_back(texture);
  vui::run_t run{0, 1, 0, 0};
  run.texture = 1;
  s.runs = {run};
  s.logical = {50, 50};
  s.framebuffer = {100, 100};
  s.scale = 2;
  return s;
}

std::optional<vui::internal::offscreen_image_t> draw_on(const program_device_t &program, const scene_t &scene)
{
  std::string why;
  const auto lent = program.lent();
  auto image = vui::internal::render_offscreen_d3d11(scene.list(), why, &lent);
  if (!image)
    FAIL("the program's device did not draw: " << why);
  return image;
}

// Nothing the debug layer minds, where there is one.
void check_quiet(const program_device_t &program)
{
  for (const auto &complaint : program.complaints())
    FAIL_CHECK("d3d11 debug: " << complaint);
}
} // namespace

TEST_CASE("d3d11: a texture of the program's own is drawn texel for texel")
{
  program_device_t program;
  if (!program)
  {
    MESSAGE("no Direct3D 11 device here, skipped");
    return;
  }
  MESSAGE(std::string(program.messages ? "with" : "without") << " the debug layer");
  // The same bytes in a plain format, which the shader decodes, and in an sRGB one, which the
  // sampler does: one picture.
  for (const DXGI_FORMAT format : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB})
  {
    CAPTURE(int(format));
    auto *view = program.texture(2, 2, format, four_texels);
    REQUIRE(view);
    const auto texture = vui::d3d11_texture(view);
    CHECK(texture.api == vui::render_api_t::d3d11);
    CHECK(texture.encoded == (format == DXGI_FORMAT_R8G8B8A8_UNORM));
    auto image = draw_on(program, showing(texture, texture_prim(5, 5, 40, 40, texture.alpha, texture.encoded)));
    REQUIRE(image);
    // Pixels 10 to 90. The filter blends between the centres of two texels, so each is read in
    // its outer quarter, where it alone reaches.
    CHECK(matches(pixel(*image, 20, 20), red_texel));
    CHECK(matches(pixel(*image, 80, 20), green_texel));
    CHECK(matches(pixel(*image, 20, 80), blue_texel));
    CHECK(matches(pixel(*image, 80, 80), brown_texel));
    // Between them it is filtered: at the middle, some of each.
    const auto middle = pixel(*image, 50, 50);
    CHECK(middle[0] > 60);
    CHECK(middle[0] < 200);
    CHECK(middle[1] > 60);
    CHECK(middle[2] > 60);
    // Its edge is the texel's own colour, not a blend with anything past it, and outside is the
    // background.
    CHECK(matches(pixel(*image, 10, 10), red_texel));
    CHECK(matches(pixel(*image, 89, 89), brown_texel));
    CHECK(matches(pixel(*image, 9, 20), white_pixel));
    CHECK(matches(pixel(*image, 90, 80), white_pixel));
    view->Release();
  }
  // Told that plain bytes are linear light, the shader does not decode them: brighter.
  auto *view = program.texture(2, 2, DXGI_FORMAT_R8G8B8A8_UNORM, four_texels);
  REQUIRE(view);
  auto image = draw_on(program, showing(vui::d3d11_texture(view), texture_prim(5, 5, 40, 40, vui::texture_alpha_t::opaque, false)));
  REQUIRE(image);
  CHECK(matches(pixel(*image, 80, 80), {encoded8(128 / 255.0), encoded8(64 / 255.0), encoded8(32 / 255.0), 255}));
  view->Release();
  check_quiet(program);
}

TEST_CASE("d3d11: a texture's alpha is ignored, straight or premultiplied, as it says")
{
  program_device_t program;
  if (!program)
  {
    MESSAGE("no Direct3D 11 device here, skipped");
    return;
  }
  // One texel, half red at half alpha.
  auto *view = program.texture(1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {128, 0, 0, 128});
  REQUIRE(view);
  const auto texture = vui::d3d11_texture(view);
  scene_t s;
  s.prims.push_back(texture_prim(0, 0, 10, 10, vui::texture_alpha_t::opaque));
  s.prims.push_back(texture_prim(10, 0, 10, 10, vui::texture_alpha_t::straight));
  s.prims.push_back(texture_prim(20, 0, 10, 10, vui::texture_alpha_t::premultiplied));
  for (std::uint32_t i = 0; i < 3; ++i)
  {
    vui::run_t run{i, 1, 0, 0};
    s.textures.push_back(texture);
    run.texture = i + 1;
    s.runs.push_back(run);
  }
  s.logical = {30, 10};
  s.framebuffer = {30, 10};
  auto image = draw_on(program, s);
  REQUIRE(image);
  const double alpha = 128 / 255.0;
  const int rest = encoded8(1.0 - alpha);
  CHECK(matches(pixel(*image, 5, 5), {128, 0, 0, 255}));
  // Straight: half red in linear light over white.
  CHECK(matches(pixel(*image, 15, 5), {encoded8(to_linear(alpha) * alpha + 1.0 - alpha), rest, rest, 255}));
  // Premultiplied: 128 at alpha 128 is full red.
  CHECK(matches(pixel(*image, 25, 5), {255, rest, rest, 255}));
  view->Release();
  check_quiet(program);
}

TEST_CASE("d3d11: a part of a texture, turned over, rounded, faded and clipped")
{
  program_device_t program;
  if (!program)
  {
    MESSAGE("no Direct3D 11 device here, skipped");
    return;
  }
  auto *view = program.texture(2, 2, DXGI_FORMAT_R8G8B8A8_UNORM, four_texels);
  REQUIRE(view);
  const auto texture = vui::d3d11_texture(view);
  {
    // The right half: green over brown, and no red or blue even at its left edge.
    auto prim = texture_prim(5, 5, 40, 40);
    prim.radii[0] = 0.5f;
    prim.radii[2] = 0.5f;
    auto image = draw_on(program, showing(texture, prim));
    REQUIRE(image);
    CHECK(matches(pixel(*image, 10, 20), green_texel));
    CHECK(matches(pixel(*image, 80, 20), green_texel));
    CHECK(matches(pixel(*image, 10, 80), brown_texel));
    CHECK(matches(pixel(*image, 80, 80), brown_texel));
  }
  {
    // A sliver narrower than a texel, about the middle of the left ones: read at its middle, so
    // red over blue all the way across and nothing of the texels beside it.
    auto prim = texture_prim(5, 5, 40, 40);
    prim.radii[0] = 0.24f;
    prim.radii[2] = 0.02f;
    auto image = draw_on(program, showing(texture, prim));
    REQUIRE(image);
    CHECK(matches(pixel(*image, 12, 20), red_texel));
    CHECK(matches(pixel(*image, 87, 20), red_texel));
    CHECK(matches(pixel(*image, 50, 80), blue_texel));
  }
  {
    // Turned over: the bottom row on top.
    auto prim = texture_prim(5, 5, 40, 40);
    prim.radii[1] = 1;
    prim.radii[3] = -1;
    auto image = draw_on(program, showing(texture, prim));
    REQUIRE(image);
    CHECK(matches(pixel(*image, 20, 20), blue_texel));
    CHECK(matches(pixel(*image, 80, 20), brown_texel));
    CHECK(matches(pixel(*image, 20, 80), red_texel));
    CHECK(matches(pixel(*image, 80, 80), green_texel));
  }
  {
    // Rounded: the corner is background. Faded: half the light of red over white.
    auto prim = texture_prim(5, 5, 40, 40);
    prim.border_width = 10;
    prim.fill.a = 0.5f;
    auto image = draw_on(program, showing(texture, prim));
    REQUIRE(image);
    CHECK(matches(pixel(*image, 11, 11), white_pixel));
    CHECK(matches(pixel(*image, 22, 22), {255, encoded8(0.5), encoded8(0.5), 255}));
  }
  {
    // A clipping box's cut, and a run drawn at twice its size.
    auto scene = showing(texture, texture_prim(5, 5, 20, 20));
    scene.runs[0].scale = 2;
    scene.runs[0].x = -5;
    scene.runs[0].y = -5;
    scene.runs[0].clip[0] = 5;
    scene.runs[0].clip[1] = 5;
    scene.runs[0].clip[2] = 25;
    scene.runs[0].clip[3] = 45;
    auto image = draw_on(program, scene);
    REQUIRE(image);
    // Drawn from pixel 10 to 90, as above, and cut at 50 across.
    CHECK(matches(pixel(*image, 20, 20), red_texel));
    CHECK(matches(pixel(*image, 20, 80), blue_texel));
    CHECK(!matches(pixel(*image, 49, 20), white_pixel, 40));
    CHECK(matches(pixel(*image, 50, 20), white_pixel));
    CHECK(matches(pixel(*image, 80, 80), white_pixel));
  }
  view->Release();
  check_quiet(program);
}

TEST_CASE("d3d11: a texture is drawn in its place among the rest, and the atlas is back after it")
{
  program_device_t program;
  if (!program)
  {
    MESSAGE("no Direct3D 11 device here, skipped");
    return;
  }
  auto *view = program.texture(2, 2, DXGI_FORMAT_R8G8B8A8_UNORM, four_texels);
  auto *other = program.texture(1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {255, 255, 0, 255});
  REQUIRE(view);
  REQUIRE(other);
  // The image scene's atlas, so an image after the textures proves the atlas is bound again.
  scene_t s = image();
  s.prims.clear();
  s.runs.clear();
  s.prims.push_back(vui::prim_t{.x = 0, .y = 0, .width = 50, .height = 50, .fill = black});
  s.prims.push_back(texture_prim(5, 5, 40, 40));
  s.prims.push_back(vui::prim_t{.x = 20, .y = 20, .width = 10, .height = 10, .fill = white});
  s.prims.push_back(texture_prim(50, 5, 10, 10));
  vui::prim_t picture;
  picture.kind = vui::prim_kind_t::image;
  picture.x = 50;
  picture.y = 20;
  picture.width = 20;
  picture.height = 20;
  picture.radii[0] = 1;
  picture.radii[1] = 1;
  picture.radii[2] = 4;
  picture.radii[3] = 4;
  picture.fill = white;
  s.prims.push_back(picture);
  s.textures = {vui::d3d11_texture(view), vui::d3d11_texture(other)};
  vui::run_t first{1, 1, 0, 0};
  first.texture = 1;
  vui::run_t second{3, 1, 0, 0};
  second.texture = 2;
  s.runs = {{0, 1, 0, 0}, first, {2, 1, 0, 0}, second, {4, 1, 0, 0}};
  auto drawn = draw_on(program, s);
  REQUIRE(drawn);
  // Under the texture black, the texture over it, and the white box over the texture's middle.
  CHECK(matches(pixel(*drawn, 4, 50), black_pixel));
  CHECK(matches(pixel(*drawn, 20, 20), red_texel));
  CHECK(matches(pixel(*drawn, 50, 50), white_pixel));
  CHECK(matches(pixel(*drawn, 80, 80), brown_texel));
  // A second texture in the same frame, and after both the image atlas's own picture.
  CHECK(matches(pixel(*drawn, 110, 20), {255, 255, 0, 255}));
  CHECK(matches(pixel(*drawn, 110, 50), red_texel));
  CHECK(matches(pixel(*drawn, 130, 70), {255, 255, 0, 255}));
  // The program's views are bound nowhere once the frame is drawn: it can draw into them again.
  ID3D11ShaderResourceView *bound[2] = {};
  program.context->PSGetShaderResources(0, 2, bound);
  CHECK(bound[1] != view);
  CHECK(bound[1] != other);
  for (auto *each : bound)
  {
    if (each)
      each->Release();
  }
  s = {};
  program.context->ClearState();
  program.context->Flush();
  CHECK(references(view) == 1);
  CHECK(references(other) == 1);
  view->Release();
  other->Release();
  check_quiet(program);
}

TEST_CASE("d3d11: a texture that is not this device's to read draws nothing")
{
  program_device_t program;
  program_device_t stranger;
  if (!program || !stranger)
  {
    MESSAGE("no Direct3D 11 device here, skipped");
    return;
  }
  auto *view = program.texture(2, 2, DXGI_FORMAT_R8G8B8A8_UNORM, four_texels);
  auto *elsewhere = stranger.texture(2, 2, DXGI_FORMAT_R8G8B8A8_UNORM, four_texels);
  REQUIRE(view);
  REQUIRE(elsewhere);
  const auto blank = [&](const scene_t &scene)
  {
    auto image = draw_on(program, scene);
    REQUIRE(image);
    return matches(pixel(*image, 20, 20), white_pixel) && matches(pixel(*image, 80, 80), white_pixel);
  };
  // Made for another renderer.
  auto for_metal = vui::d3d11_texture(view);
  for_metal.api = vui::render_api_t::metal;
  CHECK(blank(showing(for_metal, texture_prim(5, 5, 40, 40))));
  // Made on another device.
  CHECK(blank(showing(vui::d3d11_texture(elsewhere), texture_prim(5, 5, 40, 40))));
  // Nothing at all, and a run that names a texture the list does not have.
  CHECK(blank(showing(vui::native_texture_t{}, texture_prim(5, 5, 40, 40))));
  auto dangling = showing(vui::d3d11_texture(view), texture_prim(5, 5, 40, 40));
  dangling.runs[0].texture = 7;
  CHECK(blank(dangling));
  // And on a device of the renderer's own, where no texture of a program's can be.
  std::string why;
  auto own = vui::internal::render_offscreen_d3d11(showing(vui::d3d11_texture(view), texture_prim(5, 5, 40, 40)).list(), why);
  if (own)
    CHECK(matches(pixel(*own, 20, 20), white_pixel));
  view->Release();
  elsewhere->Release();
  check_quiet(program);
  check_quiet(stranger);
}

TEST_CASE("d3d11: d3d11_texture reads the view's format and holds the view")
{
  program_device_t program;
  if (!program)
  {
    MESSAGE("no Direct3D 11 device here, skipped");
    return;
  }
  CHECK(!vui::d3d11_texture(nullptr));
  auto *view = program.texture(2, 2, DXGI_FORMAT_B8G8R8A8_UNORM, four_texels);
  REQUIRE(view);
  CHECK(references(view) == 1);
  {
    const auto texture = vui::d3d11_texture(view);
    CHECK(texture);
    CHECK(texture.handle == view);
    CHECK(texture.encoded);
    CHECK(texture.alpha == vui::texture_alpha_t::opaque);
    CHECK(references(view) == 2);
    // A copy shares the one reference.
    const auto copy = texture;
    CHECK(copy == texture);
    CHECK(references(view) == 2);
  }
  CHECK(references(view) == 1);
  view->Release();
  // A float format is taken to hold linear light.
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = desc.Height = 2;
  desc.MipLevels = desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  desc.SampleDesc.Count = 1;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  ID3D11Texture2D *floats = nullptr;
  REQUIRE(SUCCEEDED(program.device->CreateTexture2D(&desc, nullptr, &floats)));
  ID3D11ShaderResourceView *float_view = nullptr;
  REQUIRE(SUCCEEDED(program.device->CreateShaderResourceView(floats, nullptr, &float_view)));
  CHECK(!vui::d3d11_texture(float_view).encoded);
  float_view->Release();
  floats->Release();
  // A view of anything but a plain 2D texture is no texture to show.
  desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  desc.ArraySize = 2;
  ID3D11Texture2D *layers = nullptr;
  REQUIRE(SUCCEEDED(program.device->CreateTexture2D(&desc, nullptr, &layers)));
  ID3D11ShaderResourceView *layers_view = nullptr;
  REQUIRE(SUCCEEDED(program.device->CreateShaderResourceView(layers, nullptr, &layers_view)));
  CHECK(!vui::d3d11_texture(layers_view));
  CHECK(references(layers_view) == 1);
  layers_view->Release();
  layers->Release();
  // Nor is one of integers, which the shader's float sampler cannot read.
  desc.Format = DXGI_FORMAT_R8G8B8A8_UINT;
  desc.ArraySize = 1;
  ID3D11Texture2D *integers = nullptr;
  REQUIRE(SUCCEEDED(program.device->CreateTexture2D(&desc, nullptr, &integers)));
  ID3D11ShaderResourceView *integers_view = nullptr;
  REQUIRE(SUCCEEDED(program.device->CreateShaderResourceView(integers, nullptr, &integers_view)));
  CHECK(!vui::d3d11_texture(integers_view));
  integers_view->Release();
  integers->Release();
}

namespace
{
// A view that shows the program's texture between two boxes, and after a few ticks another one.
struct shows_texture_t
{
  vui::native_texture_t texture;
  vui::native_texture_t next;
  vui::node_t view() const
  {
    return vui::column_t{.children = {
                           vui::box_t{.size = {40, 10}, .color = black},
                           vui::texture_t{.size = {40, 40}, .texture = texture},
                           vui::box_t{.size = {40, 10}, .color = black},
                         }};
  }
  vui::behaviour_t behave(vui::scope_t &scope)
  {
    auto ticks = vui::every(scope, 20ms);
    while (auto tick = co_await ticks)
    {
      // Moved, not copied: from here on nothing of the program's names the first texture.
      if (tick->count == 3)
        texture = std::move(next);
    }
  }
};
} // namespace

// The whole way: a node in a view, the device lent, the window drawn, and the same display list
// read back through the offscreen pipeline on the same device.
TEST_CASE("d3d11: a view shows a texture the program made on the device it lent")
{
  program_device_t program;
  if (!program)
  {
    MESSAGE("no Direct3D 11 device here, skipped");
    return;
  }
  auto *first = program.texture(2, 2, DXGI_FORMAT_R8G8B8A8_UNORM, four_texels);
  auto *second = program.texture(1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {255, 255, 0, 255});
  REQUIRE(first);
  REQUIRE(second);
  struct seen_t
  {
    std::vector<std::string> reports;
    // The texture each frame named, and the frames drawn.
    std::vector<void *> named;
    int frames = 0;
    bool shape_checked = false;
    std::optional<vui::internal::offscreen_image_t> with_first;
    std::optional<vui::internal::offscreen_image_t> with_second;
    float pixels_per_unit = 1;
    ULONG first_references_later = 0;
  } seen;
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, seen_t &seen, const program_device_t &program, ID3D11ShaderResourceView *first, ID3D11ShaderResourceView *second) -> vio::task_t<void>
               {
                 auto display = vui::display_t::open(loop);
                 REQUIRE(display.has_value());
                 {
                   auto window = vui::window_t::create(*display, {.title = "d3d11, a texture", .size = {240, 160}});
                   REQUIRE(window.has_value());
                   shows_texture_t root;
                   root.texture = vui::d3d11_texture(first);
                   root.next = vui::d3d11_texture(second);
                   vui::run_config_t config;
                   config.d3d11_device = program.lent();
                   config.on_renderer = [&seen](std::string_view what) { seen.reports.emplace_back(what); };
                   config.on_display_list = [&seen, &program, first, second](const vui::display_list_t &list)
                   {
                     if (list.textures.size() != 1)
                       return;
                     seen.named.push_back(list.textures[0].handle);
                     if (!seen.shape_checked)
                     {
                       // The box, the texture alone in a run that names it, the box.
                       seen.shape_checked = true;
                       REQUIRE(list.runs.size() == 3);
                       CHECK(list.runs[0].texture == 0);
                       CHECK(list.runs[1].texture == 1);
                       CHECK(list.runs[1].count == 1);
                       CHECK(list.runs[2].texture == 0);
                       REQUIRE(vui::run_prims(list, list.runs[1]).size() == 1);
                       CHECK(vui::run_prims(list, list.runs[1])[0].kind == vui::prim_kind_t::texture);
                       seen.pixels_per_unit = float(list.framebuffer.width) / float(list.logical.width);
                     }
                     auto &image = list.textures[0].handle == first ? seen.with_first : seen.with_second;
                     if (!image)
                     {
                       std::string why;
                       const auto lent = program.lent();
                       image = vui::internal::render_offscreen_d3d11(list, why, &lent);
                     }
                     (void)second;
                   };
                   config.on_stats = [&seen, first](const vui::frame_stats_t &stats)
                   {
                     if (stats.prims == 0)
                       return;
                     ++seen.frames;
                     // Two frames after the view stopped showing it, nothing of vui's holds it.
                     if (seen.named.size() >= 2 && seen.named.back() != first && seen.named[seen.named.size() - 2] != first)
                       seen.first_references_later = references(first);
                   };
                   auto running = vui::run(*window, root, std::move(config));
                   co_await wait_for(loop, [&] { return seen.first_references_later != 0; });
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, seen, program, first, second));
  REQUIRE(!seen.reports.empty());
  MESSAGE(seen.reports.front() << ", " << seen.frames << " frames");
  CHECK(seen.reports.front().starts_with("d3d11: "));
  CHECK(seen.reports.size() == 1);
  CHECK(seen.shape_checked);
  // First the one texture, then the other, every frame naming one.
  REQUIRE(!seen.named.empty());
  CHECK(seen.named.front() == first);
  CHECK(seen.named.back() == second);
  CHECK(seen.first_references_later == 1);
  const auto at = [&seen](float x, float y) { return std::pair{int(x * seen.pixels_per_unit), int(y * seen.pixels_per_unit)}; };
  REQUIRE(seen.with_first);
  {
    // The texture is 40 by 40 under a box 10 tall: each texel where it alone reaches.
    const auto [x0, y0] = at(5, 15);
    const auto [x1, y1] = at(35, 45);
    CHECK(matches(pixel(*seen.with_first, x0, y0), red_texel));
    CHECK(matches(pixel(*seen.with_first, x1, y0), green_texel));
    CHECK(matches(pixel(*seen.with_first, x0, y1), blue_texel));
    CHECK(matches(pixel(*seen.with_first, x1, y1), brown_texel));
    const auto [bx, by] = at(20, 5);
    CHECK(matches(pixel(*seen.with_first, bx, by), black_pixel));
  }
  REQUIRE(seen.with_second);
  {
    const auto [x, y] = at(20, 30);
    CHECK(matches(pixel(*seen.with_second, x, y), {255, 255, 0, 255}));
  }
  seen.with_first.reset();
  seen.with_second.reset();
  // The window is gone: the views are the program's alone again.
  program.context->ClearState();
  program.context->Flush();
  CHECK(references(first) == 1);
  CHECK(references(second) == 1);
  first->Release();
  second->Release();
  check_quiet(program);
}

// A video program draws on a thread of its own. Direct3D 11 has one immediate context, so the two
// take turns inside the device's multithread lock: the renderer holds it for a frame, the program
// for a draw. Here the program's thread does nothing but bind its target, clear it and unbind,
// as fast as it can; one of those landing inside a frame would leave the frame's own target
// unbound and its boxes undrawn.
TEST_CASE("d3d11: a program that draws from another thread takes turns with the frames")
{
  program_device_t program;
  if (!program)
  {
    MESSAGE("no Direct3D 11 device here, skipped");
    return;
  }
  ID3D11Multithread *lock = nullptr;
  program.context->QueryInterface(__uuidof(ID3D11Multithread), reinterpret_cast<void **>(&lock));
  if (!lock)
  {
    MESSAGE("no ID3D11Multithread on this system, skipped");
    return;
  }
  lock->SetMultithreadProtected(TRUE);
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = desc.Height = 64;
  desc.MipLevels = desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  ID3D11Texture2D *texture = nullptr;
  ID3D11RenderTargetView *target = nullptr;
  ID3D11ShaderResourceView *view = nullptr;
  REQUIRE(SUCCEEDED(program.device->CreateTexture2D(&desc, nullptr, &texture)));
  REQUIRE(SUCCEEDED(program.device->CreateRenderTargetView(texture, nullptr, &target)));
  REQUIRE(SUCCEEDED(program.device->CreateShaderResourceView(texture, nullptr, &view)));
  const float first[4] = {1, 0, 0, 1};
  program.context->ClearRenderTargetView(target, first);

  std::atomic<bool> stop{false};
  std::atomic<int> draws{0};
  std::thread painter([&]
                      {
                        const float colours[2][4] = {{1, 0, 0, 1}, {0, 1, 0, 1}};
                        while (!stop.load())
                        {
                          lock->Enter();
                          program.context->OMSetRenderTargets(1, &target, nullptr);
                          program.context->ClearRenderTargetView(target, colours[draws.load() % 2]);
                          program.context->OMSetRenderTargets(0, nullptr, nullptr);
                          lock->Leave();
                          ++draws;
                          std::this_thread::yield();
                        }
                      });

  struct seen_t
  {
    std::vector<std::string> reports;
    int frames = 0;
    int checked = 0;
    int broken = 0;
  } seen;
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, seen_t &seen, const program_device_t &program, ID3D11ShaderResourceView *view) -> vio::task_t<void>
               {
                 auto display = vui::display_t::open(loop);
                 REQUIRE(display.has_value());
                 {
                   auto window = vui::window_t::create(*display, {.title = "d3d11, two threads", .size = {240, 160}});
                   REQUIRE(window.has_value());
                   shows_texture_t root;
                   root.texture = vui::d3d11_texture(view);
                   root.next = root.texture;
                   vui::run_config_t config;
                   config.d3d11_device = program.lent();
                   config.on_renderer = [&seen](std::string_view what) { seen.reports.emplace_back(what); };
                   config.on_display_list = [&seen, &program](const vui::display_list_t &list)
                   {
                     if (list.textures.size() != 1)
                       return;
                     // The same list through the same pipeline, read back: a frame the other
                     // thread broke into is missing its boxes or its texture.
                     std::string why;
                     const auto lent = program.lent();
                     const auto image = vui::internal::render_offscreen_d3d11(list, why, &lent);
                     if (!image)
                       return;
                     const float pixels = float(list.framebuffer.width) / float(list.logical.width);
                     const auto at = [&](float x, float y) { return pixel(*image, int(x * pixels), int(y * pixels)); };
                     const auto shown = at(20, 30);
                     const bool whole = matches(at(20, 5), black_pixel) && matches(at(20, 55), black_pixel) && (matches(shown, red_texel) || matches(shown, green_texel));
                     ++seen.checked;
                     seen.broken += whole ? 0 : 1;
                   };
                   config.on_stats = [&seen](const vui::frame_stats_t &stats) { seen.frames += stats.prims > 0 ? 1 : 0; };
                   auto running = vui::run(*window, root, std::move(config));
                   co_await wait_for(loop, [&] { return seen.checked >= 25; });
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, seen, program, view));
  stop = true;
  painter.join();
  REQUIRE(!seen.reports.empty());
  MESSAGE(seen.reports.front() << ": " << seen.frames << " frames, " << seen.checked << " read back, while the other thread drew " << draws.load() << " times");
  CHECK(seen.reports.size() == 1);
  CHECK(seen.checked >= 25);
  CHECK(seen.broken == 0);
  // The other thread was not kept out either.
  CHECK(draws.load() > seen.checked);
  program.context->ClearState();
  program.context->Flush();
  CHECK(references(view) == 1);
  view->Release();
  target->Release();
  texture->Release();
  lock->Release();
  check_quiet(program);
}
