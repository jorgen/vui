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

// Text and icons: shaping, the atlas, labels at two scales, and the pixels they become
// (PLAN.md, "Rendering"; G27, G39, G40). The fonts are HarfBuzz's test fonts, so these run only
// where HarfBuzz was fetched rather than found on the system.

#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

#include <vio/event_loop.h>
#include <vui/vui.h>
#include <vui/ui/ui.h>
#include <vio/operation/sleep.h>
#include <vio/task.h>

#include "gui_test_helpers.h"
#include "ui_renderer.h"
#include "ui_text.h"

#if defined(VUI_TEST_FONTS)

using namespace std::chrono_literals;

namespace
{
vui::font_t load(const char *relative)
{
  auto font = vui::font_t::from_file(std::string(VUI_TEST_FONTS) + "/" + relative);
  // The message is asked for even when the check holds (doctest -s), and there is no error then.
  REQUIRE_MESSAGE(font.has_value(), (font ? std::string() : font.error()));
  return *font;
}

vui::font_t roboto()
{
  return load("perf/fonts/Roboto-Regular.ttf");
}

// A right triangle filling the lower left half of its square.
std::shared_ptr<const vui::path_t> triangle()
{
  auto path = std::make_shared<vui::path_t>();
  path->move_to(0, 0).line_to(1, 1).line_to(0, 1).close();
  return path;
}

// What one frame's display list held, atlas included, since the spans die with the frame.
struct snapshot_t
{
  std::vector<vui::prim_t> prims;
  std::vector<vui::run_t> runs;
  std::vector<std::uint8_t> atlas;
  vui::atlas_view_t view;
  vui::extent_t logical;
  vui::extent_t framebuffer;
  float scale = 1;

  void take(const vui::display_list_t &list)
  {
    prims.assign(list.prims.begin(), list.prims.end());
    runs.assign(list.runs.begin(), list.runs.end());
    atlas.assign(list.atlas.pixels.begin(), list.atlas.pixels.end());
    view = list.atlas;
    logical = list.logical;
    framebuffer = list.framebuffer;
    scale = list.scale;
  }

  [[nodiscard]] vui::display_list_t list(vui::color_t background) const
  {
    vui::display_list_t out;
    out.prims = prims;
    out.runs = runs;
    out.background = background;
    out.logical = logical;
    out.framebuffer = framebuffer;
    out.scale = scale;
    out.atlas = view;
    out.atlas.pixels = atlas;
    return out;
  }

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

  // Summed coverage under a prim's atlas rectangle.
  [[nodiscard]] long coverage(const vui::prim_t &prim) const
  {
    long sum = 0;
    for (int y = 0; y < int(prim.height); ++y)
    {
      for (int x = 0; x < int(prim.width); ++x)
        sum += atlas[std::size_t(int(prim.radii[1]) + y) * view.extent.width + int(prim.radii[0]) + x];
    }
    return sum;
  }
};

struct label_t
{
  vui::font_t font;
  std::shared_ptr<const vui::path_t> icon = triangle();

  vui::node_t view() const
  {
    return vui::column_t{.children = {
                           vui::text_t{.text = "Hello", .size = 20, .color = {0, 0, 0, 1}, .font = font},
                           vui::row_t{.children = {vui::icon_t{.path = icon, .size = 16, .color = {0, 0, 0, 1}}, vui::box_t{.size = {10, 10}, .color = {1, 0, 0, 1}}}},
                         }};
  }
};

// Run `label` in a 200x100 window, at scale 1 and then 2, and keep a display list from each.
void run_label(snapshot_t &one, snapshot_t &two)
{
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, snapshot_t &one, snapshot_t &two) -> vio::task_t<void>
               {
                 vui::display_config_t display_config;
                 display_config.backend = "null";
                 display_config.frame_interval_ns = std::chrono::nanoseconds(2ms).count();
                 auto display = vui::display_t::open(loop, display_config);
                 REQUIRE(display.has_value());
                 {
                   auto window = vui::window_t::create(*display, {.size = {200, 100}});
                   label_t label{roboto()};
                   snapshot_t latest;
                   vui::run_config_t config;
                   config.on_display_list = [&latest](const vui::display_list_t &list) { latest.take(list); };
                   auto running = vui::run(*window, label, std::move(config));
                   (void)co_await vio::sleep(loop, 40ms);
                   one = latest;
                   window->impl()->on_resize({200, 100}, {400, 200}, 2.0f);
                   (void)co_await vio::sleep(loop, 40ms);
                   two = latest;
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, one, two));
}
} // namespace

TEST_CASE("ui text: HarfBuzz shapes Devanagari and Arabic, not just Latin")
{
  vui::internal::text_engine_t engine;
  // KA followed by the vowel sign I, which is written before the consonant it follows: shaped, the
  // sign comes first and KA second, the reverse of the code points.
  const auto devanagari = load("test/subset/data/fonts/NotoSansDevanagari-Regular.ttf");
  const auto ka = vui::internal::text_engine_t::nominal_glyph(devanagari, U'क');
  REQUIRE(ka != 0);
  const auto glyphs = engine.shape(devanagari, 32, "\xE0\xA4\x95\xE0\xA4\xBF");
  REQUIRE(glyphs.size() == 2);
  CHECK(glyphs[0].glyph != ka);
  CHECK(glyphs[1].glyph == ka);
  CHECK(glyphs[0].x < glyphs[1].x);

  // Two BEHs join: the first takes its initial form and the second its final form, neither the
  // isolated glyph the cmap names, and in visual order the final one comes first.
  const auto amiri = load("perf/fonts/Amiri-Regular.ttf");
  const auto beh = vui::internal::text_engine_t::nominal_glyph(amiri, U'ب');
  REQUIRE(beh != 0);
  const auto joined = engine.shape(amiri, 32, "\xD8\xA8\xD8\xA8");
  REQUIRE(joined.size() == 2);
  CHECK(joined[0].glyph != beh);
  CHECK(joined[1].glyph != beh);
  CHECK(joined[0].glyph != joined[1].glyph);
}

TEST_CASE("ui text: a label lays out the same at 1x and 2x and is rasterized at each")
{
  snapshot_t one;
  snapshot_t two;
  run_label(one, two);
  REQUIRE(one.scale == 1);
  REQUIRE(two.scale == 2);

  const auto glyphs_one = one.of(vui::prim_kind_t::coverage);
  const auto glyphs_two = two.of(vui::prim_kind_t::coverage);
  // H, e, l, l, o and the icon.
  REQUIRE(glyphs_one.size() == 6);
  REQUIRE(glyphs_two.size() == 6);

  // Layout is in logical units, so the box after the icon sits where it did; the text above it is
  // within a unit of the same height at both scales.
  const auto boxes_one = one.of(vui::prim_kind_t::shape);
  const auto boxes_two = two.of(vui::prim_kind_t::shape);
  REQUIRE(boxes_one.size() == 1);
  REQUIRE(boxes_two.size() == 1);
  CHECK(boxes_one[0].x == 16);
  CHECK(boxes_two[0].x == 16);
  CHECK(std::abs(boxes_one[0].y - boxes_two[0].y) <= 1);
  CHECK(boxes_one[0].y >= 20);

  // Rasterized at the size in pixels: the H is about twice as tall at 2x, the icon exactly so.
  CHECK(glyphs_two[0].height >= 2 * glyphs_one[0].height - 2);
  CHECK(glyphs_two[0].height <= 2 * glyphs_one[0].height + 2);
  CHECK(glyphs_one[5].width == 16);
  CHECK(glyphs_two[5].width == 32);
  // Every glyph shares its text's anchor; its own place is the pixel offset.
  for (int i = 1; i < 5; ++i)
  {
    CHECK(glyphs_one[i].x == glyphs_one[0].x);
    CHECK(glyphs_one[i].radii[2] > glyphs_one[i - 1].radii[2]);
  }

  // The atlas holds what they name, and a new scale is a new atlas.
  for (const auto &glyph : glyphs_one)
    CHECK(one.coverage(glyph) > 0);
  for (const auto &glyph : glyphs_two)
    CHECK(two.coverage(glyph) > 0);
  CHECK(one.view.generation != two.view.generation);
}

TEST_CASE("ui text: a row aligned on baselines puts every text's baseline on one pixel row")
{
  struct line_t
  {
    vui::font_t font;

    vui::node_t view() const
    {
      constexpr vui::color_t black{0, 0, 0, 1};
      return vui::row_t{.gap = 4,
                        .align = vui::align_t::baseline,
                        .children = {
                          vui::text_t{.text = "H", .size = 12, .color = black, .font = font},
                          vui::text_t{.text = "H", .size = 30, .color = black, .font = font},
                          vui::box_t{.size = {10, 10}, .color = {1, 0, 0, 1}},
                          // Inside a padded box, which passes its child's baseline on.
                          vui::box_t{.color = {0, 0, 1, 1}, .padding = {3, 5}, .children = {vui::text_t{.text = "H", .size = 17, .color = black, .font = font}}},
                        }};
    }
  };
  // At 1.5 every baseline is a fraction of a unit below its text's top, and the fractions differ.
  snapshot_t seen;
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, snapshot_t &seen) -> vio::task_t<void>
               {
                 vui::display_config_t display_config;
                 display_config.backend = "null";
                 display_config.frame_interval_ns = std::chrono::nanoseconds(2ms).count();
                 auto display = vui::display_t::open(loop, display_config);
                 REQUIRE(display.has_value());
                 {
                   auto window = vui::window_t::create(*display, {.size = {200, 100}});
                   line_t line{roboto()};
                   vui::run_config_t config;
                   config.on_display_list = [&seen](const vui::display_list_t &list) { seen.take(list); };
                   auto running = vui::run(*window, line, std::move(config));
                   window->impl()->on_resize({200, 100}, {300, 150}, 1.5f);
                   (void)co_await vio::sleep(loop, 40ms);
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, seen));
  REQUIRE(seen.scale == 1.5f);
  const auto glyphs = seen.of(vui::prim_kind_t::coverage);
  REQUIRE(glyphs.size() == 3);
  // An H stands on the baseline, so the bottom row of its bitmap is the baseline's pixel row: the
  // anchor rounded as the shader rounds it, plus the bitmap's offset and height.
  const auto bottom = [](const vui::prim_t &glyph) { return int(std::floor(glyph.y * 1.5f + 0.5f)) + int(glyph.radii[3]) + int(glyph.height); };
  CHECK(bottom(glyphs[0]) == bottom(glyphs[1]));
  CHECK(bottom(glyphs[2]) == bottom(glyphs[1]));
  // Different sizes: the anchors really did move by different fractions.
  CHECK(glyphs[0].y != glyphs[1].y);
  // The box has no baseline and stands on it, within the half pixel its own edge is antialiased on.
  const auto shapes = seen.of(vui::prim_kind_t::shape);
  REQUIRE(shapes.size() == 2);
  CHECK(std::abs((shapes[0].y + 10) * 1.5f - float(bottom(glyphs[1]))) <= 0.5f);
}

TEST_CASE("ui text: a tight label is centred on its box by its ink, not by its line")
{
  struct buttons_t
  {
    vui::font_t font;

    vui::node_t view() const
    {
      constexpr vui::color_t black{0, 0, 0, 1};
      const auto button = [&](bool tight) { return vui::box_t{.size = {60, 60}, .color = {1, 0, 0, 1}, .children = {vui::text_t{.text = ".", .size = 28, .color = black, .font = font, .tight = tight}}}; };
      return vui::row_t{.children = {button(false), button(true)}};
    }
  };
  snapshot_t seen;
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, snapshot_t &seen) -> vio::task_t<void>
               {
                 vui::display_config_t display_config;
                 display_config.backend = "null";
                 display_config.frame_interval_ns = std::chrono::nanoseconds(2ms).count();
                 auto display = vui::display_t::open(loop, display_config);
                 REQUIRE(display.has_value());
                 {
                   auto window = vui::window_t::create(*display, {.size = {200, 100}});
                   buttons_t buttons{roboto()};
                   vui::run_config_t config;
                   config.on_display_list = [&seen](const vui::display_list_t &list) { seen.take(list); };
                   auto running = vui::run(*window, buttons, std::move(config));
                   window->impl()->on_resize({200, 100}, {300, 150}, 1.5f);
                   (void)co_await vio::sleep(loop, 40ms);
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, seen));
  REQUIRE(seen.scale == 1.5f);
  const auto glyphs = seen.of(vui::prim_kind_t::coverage);
  REQUIRE(glyphs.size() == 2);
  // The ink's centre in pixels, as the shader places it, against the box's centre: 30 units down.
  const auto ink_middle = [](const vui::prim_t &glyph) { return std::floor(glyph.y * 1.5f + 0.5f) + glyph.radii[3] + glyph.height / 2; };
  const auto ink_centre = [](const vui::prim_t &glyph, float box_x) { return std::floor(glyph.x * 1.5f + 0.5f) + glyph.radii[2] + glyph.width / 2 - box_x * 1.5f; };
  const float box_middle = 30 * 1.5f;
  // By its line, a full stop sits far below the middle: it is on the baseline. (A "+" is low by
  // how far the font's maths axis is below the middle of its line, which depends on the font: a
  // few pixels in Segoe UI, none in Roboto.)
  CHECK(ink_middle(glyphs[0]) - box_middle > 5.0f);
  // By its ink, it is centred to within the half unit alignment rounds to, both ways.
  CHECK(std::abs(ink_middle(glyphs[1]) - box_middle) <= 1.0f);
  CHECK(std::abs(ink_centre(glyphs[1], 60) - box_middle) <= 1.0f);
}

TEST_CASE("ui text: a full atlas is emptied and says so once")
{
  vui::internal::text_engine_t engine;
  const auto font = roboto();
  std::vector<vui::prim_t> prims;
  bool reset = false;
  std::uint64_t generation = 0;
  for (int size = 200; size < 2000 && !reset; size += 40)
  {
    prims.clear();
    generation = engine.atlas().generation;
    engine.add_text({.text = "ABCDEFGHIJKLMNOPQRSTUVWXYZ", .size = float(size), .font = font}, {}, 0, 0, prims);
    reset = engine.take_reset();
  }
  REQUIRE(reset);
  CHECK_FALSE(engine.take_reset());
  CHECK(engine.atlas().extent.width == 4096);
  CHECK(engine.atlas().generation != generation);
}

TEST_CASE("ui text: on a grid every code point is one advance, whatever the font says")
{
  vui::internal::text_engine_t engine;
  const auto font = roboto();
  const auto metrics = font.metrics(20);
  CHECK(metrics.advance > 5);
  CHECK(metrics.ascent > 10);
  CHECK(metrics.descent > 2);

  std::vector<vui::prim_t> prims;
  // "i" is narrow in Roboto; on a grid of 10 it still steps by 10, and "\u00e9" is one cell.
  const auto laid = engine.add_text({.text = "ii\u00e9i", .size = 20, .font = font, .advance = 10}, {}, 0, 0, prims);
  CHECK(laid.size.width == 40);
  REQUIRE(prims.size() == 4);
  CHECK(prims[1].radii[2] - prims[0].radii[2] == doctest::Approx(10));
  CHECK(prims[3].radii[2] - prims[1].radii[2] == doctest::Approx(20));

  // Without a grid the same text is narrower: the font's own advances.
  prims.clear();
  const auto natural = engine.add_text({.text = "ii\u00e9i", .size = 20, .font = font}, {}, 0, 0, prims);
  CHECK(natural.size.width < 40);
}

TEST_CASE("vulkan: text and an icon reach the screen")
{
  snapshot_t one;
  snapshot_t two;
  run_label(one, two);
  std::string why;
  auto image = vui::internal::render_offscreen_vulkan(two.list({1, 1, 1, 1}), why);
  if (!image)
  {
    MESSAGE("no Vulkan here, skipped: " << why);
    return;
  }
  MESSAGE("rendered on " << image->device);
  auto red_at = [&](int x, int y) { return int(image->rgba[(std::size_t(y) * image->extent.width + x) * 4]); };

  // The text: dark pixels inside its line, none to the right of it.
  const auto glyphs = two.of(vui::prim_kind_t::coverage);
  REQUIRE(glyphs.size() == 6);
  const int top = int(glyphs[5].y * 2);
  int dark = 0;
  int stray = 0;
  for (int y = 0; y < top; ++y)
  {
    for (int x = 0; x < 400; ++x)
    {
      if (red_at(x, y) < 128)
        (x < 140 ? dark : stray) += 1;
    }
  }
  CHECK(dark > 100);
  CHECK(stray == 0);

  // The icon at 2x is 32 pixels square, below the text: dark in its lower left half, white in its
  // upper right.
  CHECK(red_at(6, top + 26) < 64);
  CHECK(red_at(26, top + 6) > 240);
}

namespace
{
// "Hi", and a box that adds a W to it.
struct growing_t
{
  vui::font_t font;
  std::string text = "Hi";
  vui::input_source_t more;

  vui::node_t view() const
  {
    return vui::column_t{.children = {
                           vui::text_t{.text = text, .size = 20, .color = {0, 0, 0, 1}, .font = font},
                           vui::box_t{.size = {20, 20}, .color = {1, 0, 0, 1}, .events = more},
                         }};
  }

  vui::behaviour_t behave(vui::scope_t &)
  {
    auto presses = vui::subscribe<vui::press_event_t>(more);
    while (co_await presses)
      text += "W";
  }
};
} // namespace

TEST_CASE("vulkan: a glyph added later reaches the screen through the atlas's dirty rectangle")
{
  std::vector<snapshot_t> frames;
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, std::vector<snapshot_t> &frames) -> vio::task_t<void>
               {
                 vui::display_config_t display_config;
                 display_config.backend = "null";
                 display_config.frame_interval_ns = std::chrono::nanoseconds(2ms).count();
                 auto display = vui::display_t::open(loop, display_config);
                 REQUIRE(display.has_value());
                 {
                   auto window = vui::window_t::create(*display, {.size = {200, 100}});
                   growing_t growing{roboto()};
                   vui::run_config_t config;
                   config.on_display_list = [&frames](const vui::display_list_t &list) { frames.emplace_back().take(list); };
                   auto running = vui::run(*window, growing, std::move(config));
                   (void)co_await vio::sleep(loop, 40ms);
                   const vui::point_t box{10, 35};
                   window->impl()->on_input(vui::pointer_move_event_t{box});
                   window->impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, true, box});
                   window->impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, false, box});
                   (void)co_await vio::sleep(loop, 40ms);
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, frames));
  REQUIRE(frames.size() >= 2);
  const auto &last = frames.back();
  const auto glyphs = last.of(vui::prim_kind_t::coverage);
  REQUIRE(glyphs.size() == 3);
  // The W was added to the atlas it shares with the frames before, not to a new one: only the
  // dirty rectangle carries it to the GPU.
  CHECK(last.view.generation == frames.front().view.generation);
  // And its rectangle is not on 4-texel boundaries, the case the renderer widens (G39): copied as
  // it is, it did not arrive on an RX 5700 XT.
  bool unaligned = false;
  for (const auto &frame : frames)
  {
    const auto &dirty = frame.view.dirty;
    if (dirty.width > 0 && ((dirty.x | dirty.width) & 3) != 0)
      unaligned = true;
  }
  CHECK(unaligned);

  std::vector<vui::display_list_t> lists;
  for (const auto &frame : frames)
    lists.push_back(frame.list({1, 1, 1, 1}));
  std::string why;
  auto image = vui::internal::render_offscreen_vulkan(lists, why);
  if (!image)
  {
    MESSAGE("no Vulkan here, skipped: " << why);
    return;
  }
  // Dark pixels where the W is drawn.
  const auto &w = glyphs[2];
  const int left = int(w.x) + int(w.radii[2]);
  const int top = int(w.y) + int(w.radii[3]);
  int dark = 0;
  for (int y = top; y < top + int(w.height); ++y)
  {
    for (int x = left; x < left + int(w.width); ++x)
    {
      if (image->rgba[(std::size_t(y) * image->extent.width + x) * 4] < 128)
        ++dark;
    }
  }
  CHECK(dark > 20);
}

#endif
