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

#include <doctest/doctest.h>

#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

#include <vio/event_loop.h>
#include <vui/vui.h>
#include <vui/ui/ui.h>
#include <vio/operation/sleep.h>
#include <vio/task.h>

#include "gui_test_helpers.h"
#include "ui_renderer.h"

using namespace std::chrono_literals;

namespace
{
constexpr vui::color_t red{1, 0, 0, 1};
constexpr vui::color_t green{0, 1, 0, 1};
constexpr vui::color_t blue{0, 0, 1, 1};

// What the last frame laid out: the hit-test rects and the prims in window coordinates.
struct capture_t
{
  std::vector<vui::rect_t> rects;
  std::vector<vui::prim_t> prims;

  [[nodiscard]] std::vector<vui::prim_t> of(vui::prim_kind_t kind) const
  {
    std::vector<vui::prim_t> out;
    for (const auto &prim : prims)
    {
      if (prim.kind == kind)
        out.push_back(prim);
    }
    return out;
  }
};

// Show `root` in a null window for a few frames, pressing at `press` if given, and keep the last
// frame's layout.
template <typename C>
void capture(C &root, capture_t &out, std::optional<vui::point_t> press = std::nullopt)
{
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, C &root, capture_t &out, std::optional<vui::point_t> press) -> vio::task_t<void>
               {
                 vui::display_config_t display_config;
                 display_config.backend = "null";
                 display_config.frame_interval_ns = std::chrono::nanoseconds(2ms).count();
                 auto display = vui::display_t::open(loop, display_config);
                 REQUIRE(display.has_value());
                 {
                   auto window = vui::window_t::create(*display, {.size = {300, 200}});
                   vui::run_config_t config;
                   config.on_layout = [&out](std::span<const vui::draw_item_t> items)
                   {
                     out.rects.clear();
                     for (const auto &item : items)
                       out.rects.push_back(item.rect);
                   };
                   config.on_display_list = [&out](const vui::display_list_t &list)
                   {
                     out.prims.clear();
                     for (const auto &run : list.runs)
                     {
                       for (std::uint32_t i = run.first; i < run.first + run.count; ++i)
                         out.prims.push_back(list.prims[i]);
                     }
                   };
                   auto running = vui::run(*window, root, std::move(config));
                   (void)co_await vio::sleep(loop, 40ms);
                   if (press)
                   {
                     window->impl()->on_input(vui::pointer_move_event_t{*press});
                     window->impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, true, *press});
                     window->impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, false, *press});
                     (void)co_await vio::sleep(loop, 40ms);
                   }
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, root, out, press));
}

std::array<int, 4> pixel(const vui::internal::offscreen_image_t &image, int x, int y)
{
  const auto *p = &image.rgba[(std::size_t(y) * image.extent.width + x) * 4];
  return {p[0], p[1], p[2], p[3]};
}

bool close_to(std::array<int, 4> a, std::array<int, 4> b, int tolerance)
{
  for (int i = 0; i < 4; ++i)
  {
    if (std::abs(a[i] - b[i]) > tolerance)
      return false;
  }
  return true;
}
} // namespace

TEST_CASE("ui layout: a box holds its children inside its padding, aligned, and grows to fit them")
{
  struct boxes_t
  {
    vui::node_t view() const
    {
      return vui::column_t{.children = {
                             // Smaller than its child and its padding: it grows, and the child sits
                             // at the padding.
                             vui::box_t{.size = {10, 10}, .color = red, .padding = {8, 4}, .children = {vui::box_t{.size = {30, 12}, .color = green}}},
                             // Larger: the child is centred, which is the default.
                             vui::box_t{.size = {100, 40}, .color = red, .children = {vui::box_t{.size = {30, 12}, .color = green}}},
                             // Start across, end down, inside the padding.
                             vui::box_t{.size = {100, 40}, .color = red, .padding = {2, 3, 4, 5}, .align_x = vui::align_t::start, .align_y = vui::align_t::end, .children = {vui::box_t{.size = {30, 12}, .color = green}}},
                           }};
    }
  } root;
  capture_t seen;
  capture(root, seen);
  REQUIRE(seen.rects.size() == 6);
  // The box first, its child after it: painter's order, and the child is what a press finds.
  CHECK(seen.rects[0] == vui::rect_t{0, 0, 46, 20});
  CHECK(seen.rects[1] == vui::rect_t{8, 4, 30, 12});
  CHECK(seen.rects[2] == vui::rect_t{0, 20, 100, 40});
  CHECK(seen.rects[3] == vui::rect_t{35, 20 + 14, 30, 12});
  CHECK(seen.rects[4] == vui::rect_t{0, 60, 100, 40});
  CHECK(seen.rects[5] == vui::rect_t{2, 60 + 40 - 5 - 12, 30, 12});
  // The prim is drawn at the size the box grew to.
  REQUIRE(seen.prims.size() == 6);
  CHECK(seen.prims[0].width == 46);
  CHECK(seen.prims[0].height == 20);
}

TEST_CASE("ui layout: rows and columns place their children across, inside their padding")
{
  struct lines_t
  {
    vui::align_t align;

    vui::node_t view() const
    {
      return vui::column_t{
        .gap = 10,
        .children = {
          vui::row_t{.gap = 2, .align = align, .padding = {1, 2, 3, 4}, .children = {vui::box_t{.size = {10, 10}, .color = red}, vui::box_t{.size = {10, 30}, .color = green}, vui::box_t{.size = {10, 20}, .color = blue}}},
          vui::column_t{.align = align, .children = {vui::box_t{.size = {10, 5}, .color = red}, vui::box_t{.size = {30, 5}, .color = green}}},
        }};
    }
  };

  // The row is 1 + 10 + 2 + 10 + 2 + 10 + 3 wide and 2 + 30 + 4 tall; the column starts 10 below.
  lines_t centred{vui::align_t::center};
  capture_t seen;
  capture(centred, seen);
  REQUIRE(seen.rects.size() == 5);
  CHECK(seen.rects[0] == vui::rect_t{1, 2 + 10, 10, 10});
  CHECK(seen.rects[1] == vui::rect_t{13, 2, 10, 30});
  CHECK(seen.rects[2] == vui::rect_t{25, 2 + 5, 10, 20});
  CHECK(seen.rects[3] == vui::rect_t{10, 46, 10, 5});
  CHECK(seen.rects[4] == vui::rect_t{0, 51, 30, 5});

  lines_t ended{vui::align_t::end};
  capture(ended, seen);
  REQUIRE(seen.rects.size() == 5);
  CHECK(seen.rects[0].y == 2 + 20);
  CHECK(seen.rects[1].y == 2);
  CHECK(seen.rects[2].y == 2 + 10);
  CHECK(seen.rects[3].x == 20);
  CHECK(seen.rects[4].x == 0);
}

TEST_CASE("ui layout: a grid splits its width into equal cells, and a short last row keeps them")
{
  struct grid_view_t
  {
    vui::align_t align;

    vui::node_t view() const
    {
      return vui::grid_t{.columns = 3,
                         .gap_x = 2,
                         .gap_y = 4,
                         .align = align,
                         .children = {vui::box_t{.size = {10, 10}, .color = red}, vui::box_t{.size = {10, 10}, .color = green}, vui::box_t{.size = {10, 10}, .color = blue}, vui::box_t{.size = {10, 20}, .color = red}}};
    }
  };

  // The root is given the 300 wide window: (300 - 2 * 2) / 3 = 98 wide cells. The second row is as
  // tall as its one child.
  grid_view_t stretched{vui::align_t::stretch};
  capture_t seen;
  capture(stretched, seen);
  REQUIRE(seen.rects.size() == 4);
  CHECK(seen.rects[0] == vui::rect_t{0, 0, 98, 10});
  CHECK(seen.rects[1] == vui::rect_t{100, 0, 98, 10});
  CHECK(seen.rects[2] == vui::rect_t{200, 0, 98, 10});
  CHECK(seen.rects[3] == vui::rect_t{0, 14, 98, 20});

  grid_view_t centred{vui::align_t::center};
  capture(centred, seen);
  REQUIRE(seen.rects.size() == 4);
  CHECK(seen.rects[1] == vui::rect_t{100 + 44, 0, 10, 10});
  CHECK(seen.rects[3] == vui::rect_t{44, 14, 10, 20});
}

TEST_CASE("ui layout: pressing what is drawn on a button presses the button")
{
  struct button_t
  {
    int count = 0;
    vui::input_source_t press;

    vui::node_t view() const
    {
      // The label has no events of its own, so a press on it is the button's.
      return vui::box_t{.size = {80, 40}, .color = red, .events = press, .children = {vui::box_t{.size = {40, 10}, .color = green}}};
    }

    vui::behaviour_t behave(vui::scope_t &)
    {
      auto presses = vui::subscribe<vui::press_event_t>(press);
      while (co_await presses)
        ++count;
    }
  } root;
  capture_t seen;
  capture(root, seen, vui::point_t{40, 20});
  CHECK(root.count == 1);
}

TEST_CASE("ui layout: at_t keeps a fractional offset for drawing and rounds it for hit testing")
{
  struct placed_t
  {
    vui::node_t view() const
    {
      return vui::row_t{.children = {
                          vui::at_t{.x = 10.25f, .y = 5.5f, .children = {vui::box_t{.size = {10, 10}, .color = red}}},
                          vui::box_t{.size = {4, 4}, .color = green},
                        }};
    }
  } root;
  capture_t seen;
  capture(root, seen);
  REQUIRE(seen.prims.size() == 2);
  CHECK(seen.prims[0].x == 10.25f);
  CHECK(seen.prims[0].y == 5.5f);
  REQUIRE(seen.rects.size() == 2);
  CHECK(seen.rects[0] == vui::rect_t{10, 6, 10, 10});
  // Its size reaches to the far edge of the child: ceil(10.25 + 10).
  CHECK(seen.rects[1].x == 21);
}

TEST_CASE("ui plot: a polyline is its areas, then its segments, then its markers, where it was placed")
{
  struct plot_t
  {
    vui::node_t view() const
    {
      return vui::polyline_t{.size = {20, 10}, .points = {{0, 10}, {10, 0}, {5, 5}, {20, 8}}, .width = 2, .color = red, .fill = {0, 0, 1, 0.5f}, .marker = 3};
    }
  };
  struct page_t
  {
    plot_t plot;
    vui::node_t view() const
    {
      return vui::row_t{.gap = 5, .padding = {0, 7, 0, 0}, .children = {vui::box_t{.size = {20, 20}, .color = green}, vui::mount(plot)}};
    }
  } root;
  capture_t seen;
  capture(root, seen);
  const auto areas = seen.of(vui::prim_kind_t::area);
  const auto segments = seen.of(vui::prim_kind_t::segment);
  // Three segments; the one that runs back from x = 10 to x = 5 has no area.
  REQUIRE(areas.size() == 2);
  REQUIRE(segments.size() == 3);
  REQUIRE(seen.prims.size() == 1 + 2 + 3 + 4);
  // Painter's order: the box, the areas, the segments, the markers.
  CHECK(seen.prims[1].kind == vui::prim_kind_t::area);
  CHECK(seen.prims[3].kind == vui::prim_kind_t::segment);
  CHECK(seen.prims[6].kind == vui::prim_kind_t::shape);

  // Placed 25 across and 7 down, both ends moved: a mounted child's prims are moved into the chunk
  // that holds them.
  CHECK(areas[0].x == 25);
  CHECK(areas[0].y == 7 + 10);
  CHECK(areas[0].radii[0] == 35);
  CHECK(areas[0].radii[1] == 7);
  CHECK(areas[0].radii[2] == 7 + 10);
  CHECK(areas[1].x == 30);
  CHECK(areas[1].radii[0] == 45);
  CHECK(segments[1].x == 35);
  CHECK(segments[1].radii[0] == 30);
  CHECK(segments[1].border_width == 2);
  // A marker is a disc on its point.
  CHECK(seen.prims[6].x == 25 - 1.5f);
  CHECK(seen.prims[6].width == 3);
  CHECK(seen.prims[6].radii[0] == 1.5f);
}

// Named vulkan: so the Linux script runs it in the pass without leak detection (G18).
TEST_CASE("vulkan: a polyline's line and fill reach the screen, and neighbouring areas meet without a seam")
{
  // A 100x100 target at scale 2: a V from (5, 10) down to (25.25, 40) and up to (45, 10), filled
  // to y = 45 in translucent blue, with a red line 2 units wide.
  std::vector<vui::prim_t> prims;
  const std::array<vui::vec2_t, 3> points{{{5, 10}, {25.25f, 40}, {45, 10}}};
  for (std::size_t i = 1; i < points.size(); ++i)
  {
    vui::prim_t area;
    area.kind = vui::prim_kind_t::area;
    area.x = points[i - 1].x;
    area.y = points[i - 1].y;
    area.radii[0] = points[i].x;
    area.radii[1] = points[i].y;
    area.radii[2] = 45;
    area.fill = {0, 0, 1, 0.5f};
    prims.push_back(area);
  }
  for (std::size_t i = 1; i < points.size(); ++i)
  {
    vui::prim_t segment;
    segment.kind = vui::prim_kind_t::segment;
    segment.x = points[i - 1].x;
    segment.y = points[i - 1].y;
    segment.radii[0] = points[i].x;
    segment.radii[1] = points[i].y;
    segment.border_width = 2;
    segment.fill = red;
    prims.push_back(segment);
  }
  const std::vector<vui::run_t> runs{{0, std::uint32_t(prims.size()), 0, 0}};
  vui::display_list_t list;
  list.prims = prims;
  list.runs = runs;
  list.background = {1, 1, 1, 1};
  list.logical = {50, 50};
  list.framebuffer = {100, 100};
  list.scale = 2;

  std::string why;
  auto image = vui::internal::render_offscreen_vulkan(list, why);
  if (!image)
  {
    MESSAGE("no Vulkan here, skipped: " << why);
    return;
  }
  MESSAGE("rendered on " << image->device);
  const std::array<int, 4> white{255, 255, 255, 255};
  // Half blue over white, blended in linear space and encoded back to sRGB.
  const auto fill = pixel(*image, 50, 88);
  CHECK(fill[2] == 255);
  CHECK(fill[0] > 100);
  CHECK(fill[0] < 230);
  CHECK(fill[0] == fill[1]);

  // On the line: x = 15 is half way down the first segment, at y = 25. In pixels (30, 50).
  CHECK(close_to(pixel(*image, 30, 50), {255, 0, 0, 255}, 2));
  // Above the V: background. Below the line, above the bottom: the fill.
  CHECK(close_to(pixel(*image, 50, 20), white, 0));
  CHECK(close_to(pixel(*image, 20, 70), fill, 2));
  // Below the bottom: background.
  CHECK(close_to(pixel(*image, 50, 95), white, 0));

  // The two areas meet at x = 25.25, which is 50.5 in pixels: the centres of column 50 lie exactly
  // on the shared edge. Drawn twice, it would be darker than its neighbours; drawn by neither, white.
  for (int y = 84; y < 90; ++y)
  {
    CHECK(close_to(pixel(*image, 49, y), fill, 1));
    CHECK(close_to(pixel(*image, 50, y), fill, 1));
    CHECK(close_to(pixel(*image, 51, y), fill, 1));
  }
}

TEST_CASE("vulkan: many thin areas at a fractional scale and origin cover every pixel once")
{
  // What a scrolling plot produces: a few hundred areas a little over a pixel wide each, in a run
  // whose origin is not on a pixel, at 1.5x.
  std::vector<vui::prim_t> prims;
  float x = 0.37f;
  for (int i = 0; i < 300; ++i)
  {
    const float next = x + 0.761f + 0.013f * float(i % 7);
    vui::prim_t area;
    area.kind = vui::prim_kind_t::area;
    area.x = x;
    area.y = 10 + float(i % 5);
    area.radii[0] = next;
    area.radii[1] = 10 + float((i + 1) % 5);
    area.radii[2] = 60;
    area.fill = {0, 0, 1, 0.5f};
    prims.push_back(area);
    x = next;
  }
  const std::vector<vui::run_t> runs{{0, std::uint32_t(prims.size()), 13.3f, 7.7f}};
  vui::display_list_t list;
  list.prims = prims;
  list.runs = runs;
  list.background = {1, 1, 1, 1};
  list.logical = {400, 100};
  list.framebuffer = {600, 150};
  list.scale = 1.5f;
  std::string why;
  auto image = vui::internal::render_offscreen_vulkan(list, why);
  if (!image)
  {
    MESSAGE("no Vulkan here, skipped: " << why);
    return;
  }
  // A row well below the line and above the bottom, across the whole run.
  const int y = int((7.7f + 40) * 1.5f);
  const auto first = pixel(*image, 30, y);
  int odd = 0;
  for (int px = 30; px < int((13.3f + x) * 1.5f) - 2; ++px)
  {
    if (!close_to(pixel(*image, px, y), first, 1))
      ++odd;
  }
  CHECK(odd == 0);
}

namespace
{
// Every display list a run produced, copied with the atlas, so it can be rendered afterwards.
struct frame_copy_t
{
  std::vector<vui::prim_t> prims;
  std::vector<vui::run_t> runs;
  std::vector<std::uint8_t> atlas;
  vui::atlas_view_t view;
  vui::extent_t logical;
  vui::extent_t framebuffer;
  float scale = 1;

  explicit frame_copy_t(const vui::display_list_t &list)
    : prims(list.prims.begin(), list.prims.end())
    , runs(list.runs.begin(), list.runs.end())
    , atlas(list.atlas.pixels.begin(), list.atlas.pixels.end())
    , view(list.atlas)
    , logical(list.logical)
    , framebuffer(list.framebuffer)
    , scale(list.scale)
  {
  }
  [[nodiscard]] vui::display_list_t list() const
  {
    vui::display_list_t out;
    out.prims = prims;
    out.runs = runs;
    out.background = {1, 1, 1, 1};
    out.logical = logical;
    out.framebuffer = framebuffer;
    out.scale = scale;
    out.atlas = view;
    out.atlas.pixels = atlas;
    return out;
  }
};

// Run `root` in a 200x100 null window and keep every display list; `poke` is pressed once after
// the first settle if given.
template <typename C>
std::vector<frame_copy_t> frames_of(C &root, std::optional<vui::point_t> poke = std::nullopt)
{
  std::vector<frame_copy_t> frames;
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, C &root, std::vector<frame_copy_t> &frames, std::optional<vui::point_t> poke) -> vio::task_t<void>
               {
                 vui::display_config_t display_config;
                 display_config.backend = "null";
                 display_config.frame_interval_ns = std::chrono::nanoseconds(2ms).count();
                 auto display = vui::display_t::open(loop, display_config);
                 REQUIRE(display.has_value());
                 {
                   auto window = vui::window_t::create(*display, {.size = {200, 100}});
                   vui::run_config_t config;
                   config.on_display_list = [&frames](const vui::display_list_t &list) { frames.emplace_back(list); };
                   auto running = vui::run(*window, root, std::move(config));
                   (void)co_await vio::sleep(loop, 40ms);
                   if (poke)
                   {
                     window->impl()->on_input(vui::pointer_move_event_t{*poke});
                     window->impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, true, *poke});
                     window->impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, false, *poke});
                     (void)co_await vio::sleep(loop, 40ms);
                   }
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, root, frames, poke));
  return frames;
}
} // namespace

TEST_CASE("vulkan: a translucent polyline is drawn once at every joint, mitred")
{
  // A zigzag with a sharp turn, a gentle one and a doubling-back (which falls back to round).
  struct zigzag_t
  {
    vui::node_t view() const
    {
      return vui::polyline_t{.size = {200, 100}, .points = {{20, 80}, {60, 20}, {100, 80}, {140, 70}, {180, 75}, {150, 75}}, .width = 12, .color = {1, 0, 0, 0.5f}};
    }
  } root;
  auto frames = frames_of(root);
  REQUIRE(!frames.empty());
  const auto list = frames.back().list();
  std::vector<vui::prim_t> segments;
  for (const auto &prim : list.prims)
  {
    if (prim.kind == vui::prim_kind_t::segment)
      segments.push_back(prim);
  }
  // The sharp turn is mitred, and both segments carry the same plane; the doubling-back is round.
  REQUIRE(segments.size() == 5);
  CHECK((segments[0].border_color.r != 0 || segments[0].border_color.g != 0));
  CHECK(segments[1].radii[2] == segments[0].border_color.r);
  CHECK(segments[1].radii[3] == segments[0].border_color.g);
  CHECK(segments[4].radii[2] == 0);
  CHECK(segments[4].radii[3] == 0);

  std::string why;
  auto image = vui::internal::render_offscreen_vulkan(list, why);
  if (!image)
  {
    MESSAGE("no Vulkan here, skipped: " << why);
    return;
  }
  MESSAGE("rendered on " << image->device);
  // Half red over white is one value of green; drawn twice it would be darker. Away from the
  // round joint at the right, green is never below the single blend.
  const int single = pixel(*image, 40, 50)[1];
  CHECK(single > 100);
  CHECK(single < 230);
  int doubled = 0;
  for (int y = 0; y < 100; ++y)
  {
    for (int x = 0; x < 135; ++x)
    {
      if (pixel(*image, x, y)[1] < single - 2)
        ++doubled;
    }
  }
  CHECK(doubled == 0);
  // The mitre reaches past where a round joint would stop: the round cap's top is y = 14, and the
  // mitre's point is higher.
  CHECK(pixel(*image, 60, 11)[1] < 250);
}

TEST_CASE("ui plot: a million points are decimated to four a pixel column, keeping the extremes")
{
  struct dense_t
  {
    std::vector<vui::vec2_t> points;
    vui::node_t view() const
    {
      return vui::polyline_t{.size = {200, 100}, .points = points, .width = 1, .color = {0, 0, 0, 1}};
    }
  } root;
  root.points.reserve(1'000'000);
  for (int i = 0; i < 1'000'000; ++i)
  {
    const float x = 200.0f * float(i) / 1'000'000.0f;
    root.points.push_back({x, 50 + 40 * std::sin(float(i) * 0.37f)});
  }
  // One spike that must survive.
  root.points[543'210].y = 99.5f;
  auto frames = frames_of(root);
  REQUIRE(!frames.empty());
  std::size_t segments = 0;
  float lowest = 1e9f;
  float highest = -1e9f;
  for (const auto &prim : frames.back().prims)
  {
    if (prim.kind != vui::prim_kind_t::segment)
      continue;
    ++segments;
    lowest = std::min({lowest, prim.y, prim.radii[1]});
    highest = std::max({highest, prim.y, prim.radii[1]});
  }
  CHECK(segments <= 4 * 200);
  CHECK(segments >= 2 * 200);
  CHECK(highest == 99.5f);
  CHECK(lowest < 10.5f);
}

namespace
{
struct heat_t
{
  std::shared_ptr<vui::heatmap_data_t> data = std::make_shared<vui::heatmap_data_t>(vui::heatmap_data_t{4, 2, {0, 0.25f, 0.5f, 1, 1, 0.5f, 0.25f, 0}, 0});
  vui::input_source_t poke;

  vui::node_t view() const
  {
    return vui::row_t{.children = {vui::heatmap_t{.size = {80, 40}, .data = data}, vui::box_t{.size = {10, 10}, .color = {0, 0, 0, 1}, .events = poke}}};
  }

  vui::behaviour_t behave(vui::scope_t &)
  {
    auto presses = vui::subscribe<vui::press_event_t>(poke);
    while (co_await presses)
    {
      data->values[0] = 1;
      ++data->version;
    }
  }
};
} // namespace

TEST_CASE("vulkan: a heatmap's cells are coloured through viridis, and a changed value reaches the screen")
{
  heat_t root;
  auto frames = frames_of(root, vui::point_t{85, 5});
  REQUIRE(frames.size() >= 2);
  // The update went through the atlas's dirty rectangle, not a new atlas.
  CHECK(frames.front().view.generation == frames.back().view.generation);
  std::vector<vui::display_list_t> lists{frames.front().list(), frames.back().list()};
  std::string why;
  auto before = vui::internal::render_offscreen_vulkan(std::span(lists).first(1), why);
  if (!before)
  {
    MESSAGE("no Vulkan here, skipped: " << why);
    return;
  }
  auto after = vui::internal::render_offscreen_vulkan(lists, why);
  REQUIRE(after.has_value());
  // Cells are 20x20: the first is 0 (viridis' dark purple, about 68, 1, 84), the fourth 1 (yellow,
  // about 253, 231, 37).
  CHECK(close_to(pixel(*before, 10, 10), {68, 1, 84, 255}, 6));
  CHECK(close_to(pixel(*before, 70, 10), {253, 231, 37, 255}, 6));
  // A cell is a sharp rectangle: the second cell starts at x = 20.
  CHECK(!close_to(pixel(*before, 19, 10), pixel(*before, 21, 10), 6));
  // After the press the first cell is 1 too, and the second is unchanged.
  CHECK(close_to(pixel(*after, 10, 10), {253, 231, 37, 255}, 6));
  CHECK(close_to(pixel(*after, 30, 10), pixel(*before, 30, 10), 1));
}
