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

// The display list, its chunks, and the Vulkan pipeline that draws it (PLAN.md, "Rendering").

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <vio/event_loop.h>
#include <vui/context.h>
#include <vui/vui.h>
#include <vui/ui/ui.h>
#include <vio/operation/sleep.h>
#include <vio/task.h>

#include "gui_test_helpers.h"
#include "ui_renderer.h"
#include "ui_text.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

using namespace std::chrono_literals;

namespace
{
constexpr vui::color_t red{1, 0, 0, 1};
constexpr vui::color_t green{0, 1, 0, 1};
constexpr vui::color_t blue{0, 0, 1, 1};
constexpr vui::color_t grey{0.5f, 0.5f, 0.5f, 1};

vui::display_t open_null(vio::event_loop_t &loop)
{
  vui::display_config_t config;
  config.backend = "null";
  config.frame_interval_ns = std::chrono::nanoseconds(2ms).count();
  auto display = vui::display_t::open(loop, config);
  REQUIRE(display.has_value());
  return std::move(*display);
}

void click(vui::window_t &window, vui::point_t at)
{
  window.impl()->on_input(vui::pointer_move_event_t{at});
  window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, true, at});
  window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, false, at});
  // Off every box again, so hovering is not a change of its own.
  window.impl()->on_input(vui::pointer_move_event_t{{900, 900}});
}

vio::task_t<void> settle(vio::event_loop_t &loop)
{
  (void)co_await vio::sleep(loop, 40ms);
}

// A copy of what one frame's display list held, since the spans die with the frame.
struct snapshot_t
{
  std::vector<vui::prim_t> prims;
  std::vector<vui::run_t> runs;
  int frames = 0;

  void take(const vui::display_list_t &list)
  {
    prims.assign(list.prims.begin(), list.prims.end());
    runs.assign(list.runs.begin(), list.runs.end());
    ++frames;
  }

  // The prims of one run, in window coordinates.
  [[nodiscard]] std::vector<vui::prim_t> placed(std::size_t run) const
  {
    std::vector<vui::prim_t> out;
    const auto &r = runs[run];
    for (std::uint32_t i = r.first; i < r.first + r.count; ++i)
    {
      auto prim = prims[i];
      prim.x += r.x;
      prim.y += r.y;
      out.push_back(prim);
    }
    return out;
  }
};

// Three boxes, the last one as wide as the count, and one that grows the count.
struct grower_t
{
  int count = 0;
  vui::input_source_t inc;
  mutable int views = 0;

  vui::node_t view() const
  {
    ++views;
    return vui::row_t{.gap = 4,
                      .children = {
                        vui::box_t{.size = {20, 20}, .color = green, .events = inc},
                        vui::box_t{.size = {10 + 10 * count, 20}, .color = grey},
                      }};
  }

  vui::behaviour_t behave(vui::scope_t &)
  {
    auto presses = vui::subscribe<vui::press_event_t>(inc);
    while (co_await presses)
      ++count;
  }
};

// Six boxes: past a threshold of four, so it holds a chunk of its own.
struct grid_t
{
  mutable int views = 0;

  vui::node_t view() const
  {
    ++views;
    std::vector<vui::node_t> boxes;
    for (int i = 0; i < 6; ++i)
      boxes.push_back(vui::box_t{.size = {8, 8}, .color = blue});
    return vui::row_t{.gap = 2, .children = std::move(boxes)};
  }
};

struct page_t
{
  grower_t grower;
  grid_t grid;

  vui::node_t view() const
  {
    return vui::row_t{.gap = 10, .children = {vui::mount(grower), vui::mount(grid)}};
  }
};
} // namespace

TEST_CASE("ui render: boxes become prims in painter's order, with a box's shadow first")
{
  struct shadowed_t
  {
    vui::node_t view() const
    {
      return vui::column_t{.gap = 5,
                           .children = {
                             vui::box_t{.size = {30, 20}, .color = red, .radius = 4, .border_width = 2, .border_color = grey},
                             vui::box_t{.size = {40, 10}, .color = green, .shadow = {.x = 1, .y = 2, .blur = 3, .color = {0, 0, 0, 0.5f}}},
                           }};
    }
  };
  vio::event_loop_t loop;
  snapshot_t seen;
  std::string renderer;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, snapshot_t &seen, std::string &renderer) -> vio::task_t<void>
               {
                 auto display = open_null(loop);
                 {
                   auto window = vui::window_t::create(display, {.size = {200, 100}});
                   shadowed_t root;
                   vui::run_config_t config;
                   config.on_display_list = [&seen](const vui::display_list_t &list) { seen.take(list); };
                   config.on_renderer = [&renderer](std::string_view what) { renderer = what; };
                   auto running = vui::run(*window, root, std::move(config));
                   co_await settle(loop);
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, seen, renderer));
  // The null backend has no surface, so nothing tries to load a driver for it.
  CHECK(renderer == "none: the window has no native surface");
  REQUIRE(seen.runs.size() == 1);
  auto prims = seen.placed(0);
  REQUIRE(prims.size() == 3);
  CHECK(prims[0].width == 30);
  CHECK(prims[0].radii[2] == 4);
  CHECK(prims[0].border_width == 2);
  CHECK(prims[0].fill == red);
  // The shadow: the second box's shape, moved and blurred, drawn before it.
  CHECK(prims[1].blur == 3);
  CHECK(prims[1].x == 1);
  CHECK(prims[1].y == 25 + 2);
  CHECK(prims[2].fill == green);
  CHECK(prims[2].y == 25);
}

// ---- a renderer that fails, as one does when its device is lost (G88).

// What the fake renderers saw: each one made, and each frame each one was asked to draw.
struct renderers_seen_t
{
  std::vector<std::string> reports;
  std::vector<int> drawn; // frames drawn, per renderer made
  int made = 0;
};

class failing_renderer_t final : public vui::internal::renderer_t
{
public:
  // Draws `draws` frames, then fails; never fails when it is negative.
  failing_renderer_t(renderers_seen_t &seen, int index, int draws)
    : _seen(seen)
    , _index(index)
    , _draws(draws)
  {
  }
  bool render(const vui::display_list_t &) override
  {
    if (_draws >= 0 && _seen.drawn[std::size_t(_index)] >= _draws)
      return false;
    ++_seen.drawn[std::size_t(_index)];
    return true;
  }
  [[nodiscard]] std::string describe() const override
  {
    return "fake " + std::to_string(_index);
  }

private:
  renderers_seen_t &_seen;
  int _index;
  int _draws;
};

// Hands out fake renderers, the nth drawing `draws(n)` frames before it fails, and puts the default
// back after.
struct fake_renderers_t
{
  fake_renderers_t(renderers_seen_t &seen, std::function<int(int)> draws)
  {
    vui::internal::set_renderer_source(
      [&seen, draws = std::move(draws)](vui::window_t &) -> std::unique_ptr<vui::internal::renderer_t>
      {
        const int index = seen.made++;
        seen.drawn.push_back(0);
        return std::make_unique<failing_renderer_t>(seen, index, draws(index));
      });
  }
  fake_renderers_t(const fake_renderers_t &) = delete;
  fake_renderers_t &operator=(const fake_renderers_t &) = delete;
  ~fake_renderers_t()
  {
    vui::internal::set_renderer_source({});
  }
};

struct one_box_t
{
  vui::node_t view() const
  {
    return vui::box_t{.size = {30, 20}, .color = red};
  }
};

// Waits, up to a second, until `done` holds; a frame here can take a while in a debug build.
vio::task_t<void> wait_until(vio::event_loop_t &loop, const std::function<bool()> &done)
{
  for (int i = 0; i < 200 && !done(); ++i)
    (void)co_await vio::sleep(loop, 5ms);
}

// Runs a window until `done(seen, 0)`, then damages it `damages` times, so that it draws again
// although nothing in its view changes, each time until `done(seen, n)`.
using fakes_done_t = std::function<bool(const renderers_seen_t &, int)>;
void run_with_fakes(renderers_seen_t &seen, const fakes_done_t &done, int damages = 0)
{
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, renderers_seen_t &seen, const fakes_done_t &done, int damages) -> vio::task_t<void>
               {
                 auto display = open_null(loop);
                 {
                   auto window = vui::window_t::create(display, {.size = {200, 100}});
                   one_box_t root;
                   vui::run_config_t config;
                   config.on_renderer = [&seen](std::string_view what) { seen.reports.emplace_back(what); };
                   auto running = vui::run(*window, root, std::move(config));
                   co_await wait_until(loop, [&] { return done(seen, 0); });
                   for (int i = 1; i <= damages; ++i)
                   {
                     window->impl()->on_damage();
                     co_await wait_until(loop, [&] { return done(seen, i); });
                   }
                   // Long enough for anything still to come to show up as a failure.
                   co_await settle(loop);
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, seen, done, damages));
}

TEST_CASE("ui render: a renderer that fails is replaced, and the new one draws without a change")
{
  renderers_seen_t seen;
  {
    fake_renderers_t fakes(seen, [](int index) { return index == 0 ? 0 : -1; });
    run_with_fakes(seen, [](const renderers_seen_t &seen, int) { return seen.made == 2 && seen.drawn[1] >= 1; });
  }
  REQUIRE(seen.made == 2);
  CHECK(seen.reports == std::vector<std::string>{"fake 0", "lost: fake 0", "fake 1"});
  CHECK(seen.drawn[0] == 0);
  // Nothing in the view changed after the loss; the replacement draws the list as it stood.
  CHECK(seen.drawn[1] >= 1);
}

TEST_CASE("ui render: a renderer that keeps failing is replaced three times, then drawing stops")
{
  renderers_seen_t seen;
  {
    fake_renderers_t fakes(seen, [](int) { return 0; });
    run_with_fakes(seen, [](const renderers_seen_t &seen, int) { return seen.reports.size() >= 9; });
  }
  CHECK(seen.made == 4);
  CHECK(seen.reports == std::vector<std::string>{"fake 0", "lost: fake 0", "fake 1", "lost: fake 1", "fake 2", "lost: fake 2", "fake 3", "lost: fake 3",
                                                 "none: the renderer failed 4 times in a row"});
}

TEST_CASE("ui render: failures with frames drawn between them are each replaced")
{
  renderers_seen_t seen;
  {
    // Each of the first five draws one frame and fails on the next, which a damage brings.
    fake_renderers_t fakes(seen, [](int index) { return index < 5 ? 1 : -1; });
    run_with_fakes(
      seen, [](const renderers_seen_t &seen, int step) { return seen.made == step + 1 && seen.drawn.back() == 1; }, 5);
  }
  CHECK(seen.made == 6);
  for (int i = 0; i < 6; ++i)
    CHECK(seen.drawn[std::size_t(i)] == 1);
  CHECK(seen.reports.back() == "fake 5");
}

TEST_CASE("ui render: a large subtree holds its own chunk, and moving it changes only its origin")
{
  struct seen_t
  {
    snapshot_t before;
    snapshot_t after;
    int grid_views = 0;
    int grower_views = 0;
  } seen;
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, seen_t &seen) -> vio::task_t<void>
               {
                 auto display = open_null(loop);
                 {
                   auto window = vui::window_t::create(display, {.size = {400, 100}});
                   page_t page;
                   snapshot_t latest;
                   vui::run_config_t config;
                   config.chunk_threshold = 4;
                   config.on_display_list = [&latest](const vui::display_list_t &list) { latest.take(list); };
                   auto running = vui::run(*window, page, std::move(config));
                   co_await settle(loop);
                   seen.before = latest;
                   const int grid = page.grid.views;
                   const int grower = page.grower.views;
                   click(*window, {10, 10});
                   co_await settle(loop);
                   seen.after = latest;
                   seen.grid_views = page.grid.views - grid;
                   seen.grower_views = page.grower.views - grower;
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, seen));
  // The grower's two boxes are inlined into the root's chunk; the grid's six are a run of their own.
  REQUIRE(seen.before.runs.size() == 2);
  CHECK(seen.before.runs[0].count == 2);
  CHECK(seen.before.runs[1].count == 6);
  CHECK(seen.before.runs[1].x == 20 + 4 + 10 + 10);
  REQUIRE(seen.after.runs.size() == 2);
  CHECK(seen.grower_views >= 1);
  CHECK(seen.grid_views == 0);
  // The grower's second box grew by 10, so the grid moved by 10 -- and only its origin says so.
  CHECK(seen.after.runs[1].x == seen.before.runs[1].x + 10);
  for (std::uint32_t i = 0; i < 6; ++i)
  {
    const auto &a = seen.before.prims[seen.before.runs[1].first + i];
    const auto &b = seen.after.prims[seen.after.runs[1].first + i];
    CHECK(a.x == b.x);
    CHECK(a.y == b.y);
  }
}

namespace
{
// A strip of `n` boxes after two buttons, behind a background box of its parent's.
struct strip_t
{
  int n = 4;
  vui::input_source_t less;
  vui::input_source_t more;

  vui::node_t view() const
  {
    std::vector<vui::node_t> boxes{vui::box_t{.size = {10, 10}, .color = red, .events = less}, vui::box_t{.size = {10, 10}, .color = green, .events = more}};
    for (int i = 0; i < n; ++i)
      boxes.push_back(vui::box_t{.size = {4, 10}, .color = grey});
    return vui::row_t{.gap = 2, .children = std::move(boxes)};
  }

  vui::behaviour_t behave(vui::scope_t &)
  {
    auto presses = vui::subscribe<vui::press_event_t>(less, more);
    while (auto press = co_await presses)
      n += press->source == &more ? 1 : -1;
  }
};

struct backed_t
{
  strip_t strip;

  vui::node_t view() const
  {
    return vui::column_t{.children = {vui::box_t{.size = {100, 4}, .color = blue}, vui::mount(strip)}};
  }
};
} // namespace

TEST_CASE("ui render: a chunk is given up only below half the threshold")
{
  // Threshold 6: the strip holds a chunk from 6 prims and keeps it down to 3.
  std::vector<std::size_t> runs;
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, std::vector<std::size_t> &runs) -> vio::task_t<void>
               {
                 auto display = open_null(loop);
                 {
                   auto window = vui::window_t::create(display, {.size = {400, 100}});
                   backed_t root;
                   std::size_t latest = 0;
                   vui::run_config_t config;
                   config.chunk_threshold = 6;
                   config.on_display_list = [&latest](const vui::display_list_t &list) { latest = list.runs.size(); };
                   auto running = vui::run(*window, root, std::move(config));
                   co_await settle(loop);
                   runs.push_back(latest); // n = 4: 6 prims, its own chunk
                   const vui::point_t less{5, 9};
                   const vui::point_t more{17, 9};
                   click(*window, less);
                   click(*window, less);
                   co_await settle(loop);
                   runs.push_back(latest); // n = 2: 4 prims, kept
                   click(*window, less);
                   click(*window, less);
                   co_await settle(loop);
                   runs.push_back(latest); // n = 0: 2 prims, given up
                   click(*window, more);
                   click(*window, more);
                   click(*window, more);
                   co_await settle(loop);
                   runs.push_back(latest); // n = 3: 5 prims, not yet taken back
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, runs));
  CHECK(runs == std::vector<std::size_t>{2, 2, 1, 1});
}

TEST_CASE("ui render: an expose repaints without running a view")
{
  struct seen_t
  {
    int frames = 0;
    int views = 0;
  } seen;
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, seen_t &seen) -> vio::task_t<void>
               {
                 auto display = open_null(loop);
                 {
                   auto window = vui::window_t::create(display, {.size = {400, 100}});
                   grid_t grid;
                   int frames = 0;
                   auto running = vui::run(*window, grid, {.on_display_list = [&frames](const vui::display_list_t &) { ++frames; }});
                   co_await settle(loop);
                   const int frames_before = frames;
                   const int views_before = grid.views;
                   window->minimize();
                   window->restore();
                   co_await settle(loop);
                   seen.frames = frames - frames_before;
                   seen.views = grid.views - views_before;
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, seen));
  CHECK(seen.frames >= 1);
  CHECK(seen.views == 0);
}

// ---- the pipeline itself, offscreen. Skipped, with the reason printed, where no Vulkan device is.

namespace
{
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
} // namespace

// Named vulkan: so the Linux script runs it in the pass without leak detection (G18).
TEST_CASE("vulkan: the UI pipeline draws rounded corners, borders and shadows")
{
  // A 100x100 target at scale 2: 50x50 logical units.
  std::vector<vui::prim_t> prims(3);
  // A red box with a 10-unit radius at (5, 5), 30x30.
  prims[0].x = 5;
  prims[0].y = 5;
  prims[0].width = 30;
  prims[0].height = 30;
  for (auto &r : prims[0].radii)
    r = 10;
  prims[0].fill = red;
  // A shadow, then the green box it belongs to, in the second run at origin (38, 0).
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
  const std::vector<vui::run_t> runs{{0, 1, 0, 0}, {1, 2, 38, 0}};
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
  // The red box's centre, and a point inside its square bounds but outside the rounded corner.
  CHECK(matches(pixel(*image, 40, 40), {255, 0, 0, 255}));
  CHECK(matches(pixel(*image, 11, 11), white));
  // Just inside the straight top edge, away from the corners.
  CHECK(matches(pixel(*image, 40, 11), {255, 0, 0, 255}));
  // The green box: its border (blue) at the edge, green in the middle.
  CHECK(matches(pixel(*image, 77, 11), {0, 0, 255, 255}));
  CHECK(matches(pixel(*image, 86, 20), {0, 255, 0, 255}));
  // The shadow is grey: darker than the background, lighter than black, and soft at its edge.
  const auto shadow = pixel(*image, 86, 50);
  CHECK(shadow[0] < 200);
  CHECK(shadow[0] > 0);
  const auto edge = pixel(*image, 86, 62);
  CHECK(edge[0] > shadow[0]);
  CHECK(edge[0] < 255);
  // Far from everything: background.
  CHECK(matches(pixel(*image, 50, 95), white));
}

// The GL renderer (G106): the same list as above, through the same shader made GLSL 4.10, in a
// context on a window that is never shown. Where Vulkan is here too, the two images agree but for
// rounding. Skipped where the window system or the driver has no GL 4.1 core context.
namespace
{
// The GL image of `list`, through a context on a window that is never shown, or nothing, with the
// reason, where no GL 4.1 context can be made.
std::optional<vui::internal::offscreen_image_t> draw_with_gl(const vui::display_list_t &list, std::string &why)
{
  vio::event_loop_t loop;
  std::optional<vui::internal::offscreen_image_t> image;
  run_gui_test(loop, [](vio::event_loop_t &loop, const vui::display_list_t &list, std::optional<vui::internal::offscreen_image_t> &image, std::string &why) -> vio::task_t<void> {
    auto display = vui::display_t::open(loop);
    if (display)
    {
      auto window = vui::window_t::create(*display, {.title = "gl offscreen", .size = {64, 64}, .visible = false});
      if (window)
        image = vui::internal::render_offscreen_gl(*window, std::span<const vui::display_list_t>(&list, 1), why);
      else
        why = window.error().msg;
    }
    else
      why = display.error().msg;
    loop.stop();
    co_return;
  }(loop, list, image, why));
  return image;
}

// GL's image of `list` against Vulkan's, where there is a Vulkan to draw it.
void compare_gl_with_vulkan(const vui::display_list_t &list, const vui::internal::offscreen_image_t &image)
{
  std::string why;
  auto vulkan = vui::internal::render_offscreen_vulkan(list, why);
  if (!vulkan)
  {
    MESSAGE("no Vulkan to compare with: " << why);
    return;
  }
  REQUIRE(vulkan->rgba.size() == image.rgba.size());
  std::size_t different = 0;
  for (std::size_t i = 0; i < image.rgba.size(); ++i)
  {
    if (std::abs(int(image.rgba[i]) - int(vulkan->rgba[i])) > 2)
      ++different;
  }
  MESSAGE("gl against vulkan (" << vulkan->device << "): " << different << " channels off by more than 2");
  CHECK(different <= image.rgba.size() / 200);
}
} // namespace

TEST_CASE("gl: the UI pipeline draws rounded corners, borders and shadows, as Vulkan does")
{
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
  const std::vector<vui::run_t> runs{{0, 1, 0, 0}, {1, 2, 38, 0}};
  vui::display_list_t list;
  list.prims = prims;
  list.runs = runs;
  list.background = {1, 1, 1, 1};
  list.logical = {50, 50};
  list.framebuffer = {100, 100};
  list.scale = 2;

  std::string why;
  const auto image = draw_with_gl(list, why);
  if (!image)
  {
    MESSAGE("no GL 4.1 here, skipped: " << why);
    return;
  }
  MESSAGE("rendered on " << image->device);
  const std::array<int, 4> white{255, 255, 255, 255};
  CHECK(matches(pixel(*image, 40, 40), {255, 0, 0, 255}));
  CHECK(matches(pixel(*image, 11, 11), white));
  CHECK(matches(pixel(*image, 40, 11), {255, 0, 0, 255}));
  CHECK(matches(pixel(*image, 77, 11), {0, 0, 255, 255}));
  CHECK(matches(pixel(*image, 86, 20), {0, 255, 0, 255}));
  const auto shadow = pixel(*image, 86, 50);
  CHECK(shadow[0] < 200);
  CHECK(shadow[0] > 0);
  const auto edge = pixel(*image, 86, 62);
  CHECK(edge[0] > shadow[0]);
  CHECK(edge[0] < 255);
  CHECK(matches(pixel(*image, 50, 95), white));
  compare_gl_with_vulkan(list, *image);
}

// A box that fills the window is a quad a pixel larger than the target on every side, so each of
// its two triangles has all three corners outside what is drawn. A driver has to clip them, or the
// renderer must not ask it to: the software GL that macOS CI draws with lost one of the two inside
// a run's clip, and the GL vertex stage now keeps every corner in the target (G106).
TEST_CASE("gl: a prim larger than the target is whole inside a run's clip, and in the window's corners")
{
  std::vector<vui::prim_t> prims(1);
  prims[0].width = 40;
  prims[0].height = 40;
  prims[0].fill = blue;
  // Once clipped to x 10..20, y 5..25 in logical units, at scale 2, and once not at all.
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
  const auto clipped = draw_with_gl(list, why);
  if (!clipped)
  {
    MESSAGE("no GL 4.1 here, skipped: " << why);
    return;
  }
  const std::array<int, 4> white{255, 255, 255, 255};
  const std::array<int, 4> filled{0, 0, 255, 255};
  // Both triangles of the quad reach into the clip: its corners on either side of the diagonal.
  CHECK(matches(pixel(*clipped, 20, 10), filled));
  CHECK(matches(pixel(*clipped, 39, 10), filled));
  CHECK(matches(pixel(*clipped, 20, 49), filled));
  CHECK(matches(pixel(*clipped, 39, 49), filled));
  CHECK(matches(pixel(*clipped, 30, 30), filled));
  CHECK(matches(pixel(*clipped, 19, 10), white));
  CHECK(matches(pixel(*clipped, 40, 10), white));
  CHECK(matches(pixel(*clipped, 20, 9), white));
  CHECK(matches(pixel(*clipped, 20, 50), white));
  std::size_t painted = 0;
  for (int y = 0; y < 80; ++y)
  {
    for (int x = 0; x < 80; ++x)
      painted += matches(pixel(*clipped, x, y), filled) ? 1 : 0;
  }
  CHECK(painted == 20 * 40);
  compare_gl_with_vulkan(list, *clipped);

  // Unclipped it covers every pixel, the four corners of the target included.
  std::vector<vui::run_t> open(1);
  open[0].count = 1;
  list.runs = open;
  const auto whole = draw_with_gl(list, why);
  REQUIRE(whole.has_value());
  for (const auto [x, y] : {std::pair{0, 0}, std::pair{79, 0}, std::pair{0, 79}, std::pair{79, 79}, std::pair{40, 40}})
    CHECK(matches(pixel(*whole, x, y), filled));
  compare_gl_with_vulkan(list, *whole);
}

TEST_CASE("ui image: pixels go into the image atlas with a border of their own edge, once per version")
{
  vui::internal::text_engine_t engine;
  auto data = std::make_shared<vui::image_data_t>();
  data->width = 2;
  data->height = 1;
  data->rgba = {255, 0, 0, 255, 0, 0, 255, 255};
  std::vector<vui::prim_t> prims;
  engine.add_image({.size = {20, 10}, .data = data, .radius = 3, .opacity = 0.5f}, 4, 6, prims);
  REQUIRE(prims.size() == 1);
  const auto &p = prims[0];
  CHECK(p.kind == vui::prim_kind_t::image);
  CHECK(p.x == 4);
  CHECK(p.width == 20);
  CHECK(p.radii[2] == 2);
  CHECK(p.radii[3] == 1);
  CHECK(p.border_width == 3);
  CHECK(p.fill.a == 0.5f);
  const auto atlas = engine.images();
  CHECK(atlas.bytes_per_texel == 4);
  const auto at = [&](int x, int y) { return &atlas.pixels[(std::size_t(y) * atlas.extent.width + std::size_t(x)) * 4]; };
  const int x0 = int(p.radii[0]);
  const int y0 = int(p.radii[1]);
  CHECK(at(x0, y0)[0] == 255);
  CHECK(at(x0 + 1, y0)[2] == 255);
  // The border repeats the edge: red to the left and above, blue to the right and below.
  CHECK(at(x0 - 1, y0 - 1)[0] == 255);
  CHECK(at(x0 + 2, y0 + 1)[2] == 255);
  // The same data is found where it is; a new version is written over it in place.
  prims.clear();
  engine.add_image({.size = {20, 10}, .data = data}, 0, 0, prims);
  CHECK(prims[0].radii[0] == p.radii[0]);
  data->rgba[0] = 0;
  data->rgba[1] = 255;
  ++data->version;
  prims.clear();
  engine.add_image({.size = {20, 10}, .data = data}, 0, 0, prims);
  CHECK(prims[0].radii[0] == p.radii[0]);
  CHECK(engine.images().pixels[(std::size_t(y0) * atlas.extent.width + std::size_t(x0)) * 4 + 1] == 255);
  CHECK_FALSE(engine.take_reset());
}

TEST_CASE("vulkan: an image is sampled from the image atlas, rounded and faded as asked")
{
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
  // At scale 2: a 40x40-unit image at (5, 5) is 80x80 pixels from (10, 10), with 8-unit corners;
  // and a faded copy of it at (50, 5), 20x20.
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
  auto image = vui::internal::render_offscreen_vulkan(list, why);
  if (!image)
  {
    MESSAGE("no Vulkan here, skipped: " << why);
    return;
  }
  // Each quadrant's middle is its own colour.
  CHECK(matches(pixel(*image, 30, 30), {255, 0, 0, 255}));
  CHECK(matches(pixel(*image, 70, 30), {0, 255, 0, 255}));
  CHECK(matches(pixel(*image, 30, 70), {0, 0, 255, 255}));
  CHECK(matches(pixel(*image, 70, 70), {255, 255, 0, 255}));
  // The rounded corner leaves the background; just inside the straight edge is the image.
  CHECK(matches(pixel(*image, 11, 11), {255, 255, 255, 255}));
  CHECK(matches(pixel(*image, 30, 11), {255, 0, 0, 255}, 40));
  // Half opacity over white: red becomes pink, lighter than red, never white.
  const auto faded = pixel(*image, 105, 15);
  CHECK(faded[0] > 240);
  CHECK(faded[1] > 100);
  CHECK(faded[1] < 230);
}

// ---- a texture of the program's own (G107), on a Vulkan device the test makes and lends.

namespace
{
// A Vulkan instance and device of the test's own, as a program would lend them (G31), and 2x2
// textures made on it, uploaded and left in SHADER_READ_ONLY_OPTIMAL. `why` says what failed.
struct lent_vulkan_t
{
  std::string why;
  PFN_vkGetInstanceProcAddr gipa = nullptr;
  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  VkDevice device = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  std::uint32_t family = 0;
  VkPhysicalDeviceMemoryProperties memory{};
  VkCommandPool pool = VK_NULL_HANDLE;

  PFN_vkDestroyInstance vkDestroyInstance = nullptr;
  PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr = nullptr;
  PFN_vkDestroyDevice vkDestroyDevice = nullptr;
  PFN_vkDeviceWaitIdle vkDeviceWaitIdle = nullptr;
  PFN_vkCreateImage vkCreateImage = nullptr;
  PFN_vkDestroyImage vkDestroyImage = nullptr;
  PFN_vkGetImageMemoryRequirements vkGetImageMemoryRequirements = nullptr;
  PFN_vkBindImageMemory vkBindImageMemory = nullptr;
  PFN_vkCreateImageView vkCreateImageView = nullptr;
  PFN_vkDestroyImageView vkDestroyImageView = nullptr;
  PFN_vkCreateBuffer vkCreateBuffer = nullptr;
  PFN_vkDestroyBuffer vkDestroyBuffer = nullptr;
  PFN_vkGetBufferMemoryRequirements vkGetBufferMemoryRequirements = nullptr;
  PFN_vkBindBufferMemory vkBindBufferMemory = nullptr;
  PFN_vkAllocateMemory vkAllocateMemory = nullptr;
  PFN_vkFreeMemory vkFreeMemory = nullptr;
  PFN_vkMapMemory vkMapMemory = nullptr;
  PFN_vkCreateCommandPool vkCreateCommandPool = nullptr;
  PFN_vkDestroyCommandPool vkDestroyCommandPool = nullptr;
  PFN_vkAllocateCommandBuffers vkAllocateCommandBuffers = nullptr;
  PFN_vkFreeCommandBuffers vkFreeCommandBuffers = nullptr;
  PFN_vkBeginCommandBuffer vkBeginCommandBuffer = nullptr;
  PFN_vkEndCommandBuffer vkEndCommandBuffer = nullptr;
  PFN_vkCmdPipelineBarrier vkCmdPipelineBarrier = nullptr;
  PFN_vkCmdCopyBufferToImage vkCmdCopyBufferToImage = nullptr;
  PFN_vkQueueSubmit vkQueueSubmit = nullptr;
  PFN_vkQueueWaitIdle vkQueueWaitIdle = nullptr;

  struct texture_t
  {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
  };
  std::vector<texture_t> textures;

  // With a window: the instance extensions its surfaces need, and a device with a swapchain on a
  // queue family that presents to it, as a program drawing into the window would make.
  explicit lent_vulkan_t(std::vector<const char *> instance_extensions = {}, vui::window_t *window = nullptr)
  {
#if defined(_WIN32)
    HMODULE library = LoadLibraryW(L"vulkan-1.dll");
    if (library)
      gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void *>(GetProcAddress(library, "vkGetInstanceProcAddr")));
#else
#if defined(__APPLE__)
    const char *names[] = {"libvulkan.1.dylib", "libvulkan.dylib", "libMoltenVK.dylib"};
#else
    const char *names[] = {"libvulkan.so.1", "libvulkan.so"};
#endif
    for (const char *name : names)
    {
      if (void *library = dlopen(name, RTLD_NOW | RTLD_LOCAL))
      {
        gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, "vkGetInstanceProcAddr"));
        break;
      }
    }
#endif
    if (!gipa)
    {
      why = "no Vulkan loader";
      return;
    }
    if (!make_device(std::move(instance_extensions), window))
    {
      if (why.empty())
        why = "the device could not be made";
    }
  }
  lent_vulkan_t(const lent_vulkan_t &) = delete;
  lent_vulkan_t &operator=(const lent_vulkan_t &) = delete;
  ~lent_vulkan_t()
  {
    if (device)
    {
      vkDeviceWaitIdle(device);
      for (auto &t : textures)
      {
        vkDestroyImageView(device, t.view, nullptr);
        vkDestroyImage(device, t.image, nullptr);
        vkFreeMemory(device, t.memory, nullptr);
      }
      if (pool)
        vkDestroyCommandPool(device, pool, nullptr);
      vkDestroyDevice(device, nullptr);
    }
    if (instance && vkDestroyInstance)
      vkDestroyInstance(instance, nullptr);
  }

  [[nodiscard]] explicit operator bool() const noexcept
  {
    return pool != VK_NULL_HANDLE;
  }

  [[nodiscard]] vui::vulkan_device_t lent() const
  {
    vui::vulkan_device_t out;
    out.instance = instance;
    out.physical_device = physical;
    out.device = device;
    out.queue = queue;
    out.queue_family = family;
    out.get_instance_proc_addr = reinterpret_cast<void (*(*)(void *, const char *))()>(gipa);
    return out;
  }

  // A 2x2 texture of `format` holding `rgba`, rows top to bottom, as vulkan_texture names it.
  vui::native_texture_t texture(VkFormat format, const std::array<std::uint8_t, 16> &rgba)
  {
    texture_t t;
    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = format;
    image_info.extent = {2, 2, 1};
    image_info.mipLevels = 1;
    image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    REQUIRE(vkCreateImage(device, &image_info, nullptr, &t.image) == VK_SUCCESS);
    VkMemoryRequirements requirements;
    vkGetImageMemoryRequirements(device, t.image, &requirements);
    t.memory = allocate(requirements, 0);
    REQUIRE(t.memory);
    vkBindImageMemory(device, t.image, t.memory, 0);
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = t.image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = format;
    view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    REQUIRE(vkCreateImageView(device, &view_info, nullptr, &t.view) == VK_SUCCESS);
    textures.push_back(t);

    VkBufferCreateInfo buffer_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer_info.size = rgba.size();
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VkBuffer staging = VK_NULL_HANDLE;
    REQUIRE(vkCreateBuffer(device, &buffer_info, nullptr, &staging) == VK_SUCCESS);
    vkGetBufferMemoryRequirements(device, staging, &requirements);
    VkDeviceMemory staging_memory = allocate(requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    REQUIRE(staging_memory);
    vkBindBufferMemory(device, staging, staging_memory, 0);
    void *mapped = nullptr;
    REQUIRE(vkMapMemory(device, staging_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    std::memcpy(mapped, rgba.data(), rgba.size());

    VkCommandBufferAllocateInfo allocate_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate_info.commandPool = pool;
    allocate_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate_info.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    REQUIRE(vkAllocateCommandBuffers(device, &allocate_info, &cmd) == VK_SUCCESS);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &begin);
    VkImageMemoryBarrier to_copy{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    to_copy.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    to_copy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_copy.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_copy.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_copy.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_copy.image = t.image;
    to_copy.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_copy);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {2, 2, 1};
    vkCmdCopyBufferToImage(cmd, staging, t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    VkImageMemoryBarrier to_read = to_copy;
    to_read.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_read.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    to_read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_read.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_read);
    vkEndCommandBuffer(cmd);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    REQUIRE(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS);
    vkQueueWaitIdle(queue);
    vkFreeCommandBuffers(device, pool, 1, &cmd);
    vkDestroyBuffer(device, staging, nullptr);
    vkFreeMemory(device, staging_memory, nullptr);

    std::uint64_t view = 0;
    static_assert(sizeof(view) == sizeof(t.view));
    std::memcpy(&view, &t.view, sizeof(view));
    return vui::vulkan_texture(view, std::uint32_t(format));
  }

private:
  template <typename F>
  bool load(F &f, const char *name)
  {
    f = reinterpret_cast<F>(device ? reinterpret_cast<PFN_vkVoidFunction>(vkGetDeviceProcAddr(device, name)) : gipa(instance, name));
    if (!f)
      why = std::string("missing ") + name;
    return f != nullptr;
  }

  VkDeviceMemory allocate(const VkMemoryRequirements &requirements, VkMemoryPropertyFlags wanted)
  {
    for (std::uint32_t i = 0; i < memory.memoryTypeCount; ++i)
    {
      if ((requirements.memoryTypeBits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & wanted) == wanted)
      {
        VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        info.allocationSize = requirements.size;
        info.memoryTypeIndex = i;
        VkDeviceMemory out = VK_NULL_HANDLE;
        return vkAllocateMemory(device, &info, nullptr, &out) == VK_SUCCESS ? out : VK_NULL_HANDLE;
      }
    }
    return VK_NULL_HANDLE;
  }

  bool make_device(std::vector<const char *> enabled, vui::window_t *window)
  {
    auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    auto instance_extensions = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(gipa(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
    if (!create_instance || !instance_extensions)
      return false;
    std::uint32_t count = 0;
    instance_extensions(nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> available(count);
    instance_extensions(nullptr, &count, available.data());
    const auto has = [](const std::vector<VkExtensionProperties> &list, const char *name)
    { return std::any_of(list.begin(), list.end(), [name](const VkExtensionProperties &p) { return std::strcmp(p.extensionName, name) == 0; }); };
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &application;
    for (const char *name : enabled)
    {
      if (!has(available, name))
      {
        why = std::string("instance extension missing: ") + name;
        return false;
      }
    }
    // MoltenVK is a portability implementation and is enumerated only when asked for.
    if (has(available, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME))
    {
      enabled.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
      info.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    }
    info.enabledExtensionCount = std::uint32_t(enabled.size());
    info.ppEnabledExtensionNames = enabled.data();
    if (create_instance(&info, nullptr, &instance) != VK_SUCCESS)
    {
      why = "vkCreateInstance failed";
      return false;
    }
    PFN_vkEnumeratePhysicalDevices enumerate = nullptr;
    PFN_vkGetPhysicalDeviceProperties properties = nullptr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties family_properties = nullptr;
    PFN_vkGetPhysicalDeviceMemoryProperties memory_properties = nullptr;
    PFN_vkEnumerateDeviceExtensionProperties device_extensions = nullptr;
    PFN_vkCreateDevice create_device = nullptr;
    PFN_vkGetDeviceQueue get_queue = nullptr;
    if (!load(vkDestroyInstance, "vkDestroyInstance") || !load(enumerate, "vkEnumeratePhysicalDevices") || !load(properties, "vkGetPhysicalDeviceProperties") ||
        !load(family_properties, "vkGetPhysicalDeviceQueueFamilyProperties") || !load(memory_properties, "vkGetPhysicalDeviceMemoryProperties") ||
        !load(device_extensions, "vkEnumerateDeviceExtensionProperties") || !load(create_device, "vkCreateDevice") || !load(vkGetDeviceProcAddr, "vkGetDeviceProcAddr"))
      return false;
    // The window's surface only for choosing the queue family; the renderer makes its own.
    struct surface_t
    {
      VkInstance instance = VK_NULL_HANDLE;
      VkSurfaceKHR surface = VK_NULL_HANDLE;
      PFN_vkDestroySurfaceKHR destroy = nullptr;
      ~surface_t()
      {
        if (surface)
          destroy(instance, surface, nullptr);
      }
    } surface;
    PFN_vkGetPhysicalDeviceSurfaceSupportKHR presents = nullptr;
    if (window)
    {
      surface.instance = instance;
      if (!load(surface.destroy, "vkDestroySurfaceKHR") || !load(presents, "vkGetPhysicalDeviceSurfaceSupportKHR"))
        return false;
      auto made = vui::vulkan_create_surface(*window, instance, reinterpret_cast<vui::vulkan_get_instance_proc_addr_t>(gipa));
      if (!made)
      {
        why = "no surface for the window: " + made.error().msg;
        return false;
      }
      std::uint64_t bits = *made;
      std::memcpy(&surface.surface, &bits, sizeof(bits));
    }
    enumerate(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    enumerate(instance, &count, devices.data());
    // A GPU before a software rasterizer, as the renderer itself picks.
    const auto rank = [&](VkPhysicalDevice candidate)
    {
      VkPhysicalDeviceProperties p;
      properties(candidate, &p);
      return p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 0 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 1 : 2;
    };
    std::stable_sort(devices.begin(), devices.end(), [&](VkPhysicalDevice a, VkPhysicalDevice b) { return rank(a) < rank(b); });
    for (auto candidate : devices)
    {
      std::uint32_t families = 0;
      family_properties(candidate, &families, nullptr);
      std::vector<VkQueueFamilyProperties> list(families);
      family_properties(candidate, &families, list.data());
      for (std::uint32_t i = 0; i < families && !physical; ++i)
      {
        VkBool32 can_present = VK_TRUE;
        if (surface.surface)
          presents(candidate, i, surface.surface, &can_present);
        if ((list[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && can_present)
        {
          physical = candidate;
          family = i;
        }
      }
      if (physical)
        break;
    }
    if (!physical)
    {
      why = window ? "no Vulkan device presents to the window" : "no Vulkan device draws";
      return false;
    }
    memory_properties(physical, &memory);
    device_extensions(physical, nullptr, &count, nullptr);
    available.resize(count);
    device_extensions(physical, nullptr, &count, available.data());
    std::vector<const char *> device_enabled;
    if (window)
    {
      if (!has(available, VK_KHR_SWAPCHAIN_EXTENSION_NAME))
      {
        why = "the device has no VK_KHR_swapchain";
        return false;
      }
      device_enabled.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    }
    if (has(available, "VK_KHR_portability_subset"))
      device_enabled.push_back("VK_KHR_portability_subset");
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueFamilyIndex = family;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    device_info.enabledExtensionCount = std::uint32_t(device_enabled.size());
    device_info.ppEnabledExtensionNames = device_enabled.data();
    if (create_device(physical, &device_info, nullptr, &device) != VK_SUCCESS)
    {
      why = "vkCreateDevice failed";
      return false;
    }
    if (!load(vkDestroyDevice, "vkDestroyDevice") || !load(vkDeviceWaitIdle, "vkDeviceWaitIdle") || !load(get_queue, "vkGetDeviceQueue") || !load(vkCreateImage, "vkCreateImage") ||
        !load(vkDestroyImage, "vkDestroyImage") || !load(vkGetImageMemoryRequirements, "vkGetImageMemoryRequirements") || !load(vkBindImageMemory, "vkBindImageMemory") ||
        !load(vkCreateImageView, "vkCreateImageView") || !load(vkDestroyImageView, "vkDestroyImageView") || !load(vkCreateBuffer, "vkCreateBuffer") ||
        !load(vkDestroyBuffer, "vkDestroyBuffer") || !load(vkGetBufferMemoryRequirements, "vkGetBufferMemoryRequirements") || !load(vkBindBufferMemory, "vkBindBufferMemory") ||
        !load(vkAllocateMemory, "vkAllocateMemory") || !load(vkFreeMemory, "vkFreeMemory") || !load(vkMapMemory, "vkMapMemory") || !load(vkCreateCommandPool, "vkCreateCommandPool") ||
        !load(vkDestroyCommandPool, "vkDestroyCommandPool") || !load(vkAllocateCommandBuffers, "vkAllocateCommandBuffers") || !load(vkFreeCommandBuffers, "vkFreeCommandBuffers") ||
        !load(vkBeginCommandBuffer, "vkBeginCommandBuffer") || !load(vkEndCommandBuffer, "vkEndCommandBuffer") || !load(vkCmdPipelineBarrier, "vkCmdPipelineBarrier") ||
        !load(vkCmdCopyBufferToImage, "vkCmdCopyBufferToImage") || !load(vkQueueSubmit, "vkQueueSubmit") || !load(vkQueueWaitIdle, "vkQueueWaitIdle"))
      return false;
    get_queue(device, family, 0, &queue);
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.queueFamilyIndex = family;
    return vkCreateCommandPool(device, &pool_info, nullptr, &pool) == VK_SUCCESS;
  }
};

// One display list of runs drawn by hand at scale 1 over a white background, with its storage.
struct texture_scene_t
{
  std::vector<vui::prim_t> prims;
  std::vector<vui::run_t> runs;
  std::vector<vui::native_texture_t> textures;
  vui::extent_t size{42, 42};

  [[nodiscard]] vui::display_list_t list() const
  {
    vui::display_list_t out;
    out.prims = prims;
    out.runs = runs;
    out.textures = textures;
    out.background = {1, 1, 1, 1};
    out.logical = size;
    out.framebuffer = size;
    out.scale = 1;
    return out;
  }

  void shape(float x, float y, float width, float height, vui::color_t fill)
  {
    vui::prim_t p;
    p.x = x;
    p.y = y;
    p.width = width;
    p.height = height;
    p.fill = fill;
    runs.push_back({std::uint32_t(prims.size()), 1, 0, 0});
    prims.push_back(p);
  }

  // textures[index] drawn at x, y, the prim the toolkit would make for it, alone in its run.
  void texture(std::size_t index, float x, float y, float width, float height, vui::texture_region_t source = {}, float radius = 0, float opacity = 1)
  {
    const auto &shown = textures[index];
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
    p.fill = {1, 1, 1, opacity};
    p.border_color = {float(shown.alpha), shown.encoded ? 1.0f : 0.0f, 0, 0};
    p.border_width = radius;
    vui::run_t run{std::uint32_t(prims.size()), 1, 0, 0};
    run.texture = std::uint32_t(index + 1);
    runs.push_back(run);
    prims.push_back(p);
  }
};

// Four distinct texels, red-ish, green-ish, blue-ish and grey, with no channel at 0 or 255 alone,
// so that a texel decoded once too often or too few times shows.
constexpr std::array<std::uint8_t, 16> quadrants{200, 40, 40, 255, 40, 200, 90, 255, 60, 80, 220, 255, 128, 128, 128, 255};
constexpr std::array<int, 4> top_left{200, 40, 40, 255};
constexpr std::array<int, 4> top_right{40, 200, 90, 255};
constexpr std::array<int, 4> bottom_left{60, 80, 220, 255};
constexpr std::array<int, 4> bottom_right{128, 128, 128, 255};
// In a 42-pixel square, pixels 10 and 31 have their centres a quarter in from each edge: the
// texels' own centres, where bilinear filtering gives the texel exactly.
constexpr int near_edge = 10;
constexpr int far_edge = 31;

float srgb_to_linear(float c)
{
  return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

int linear_to_srgb_byte(float c)
{
  c = std::clamp(c, 0.0f, 1.0f);
  const float encoded = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
  return int(std::lround(encoded * 255.0f));
}

// One linear channel at `alpha` over white, as the sRGB target holds the result.
int over_white(float linear, float alpha)
{
  return linear_to_srgb_byte(linear * alpha + (1.0f - alpha));
}

std::optional<vui::internal::offscreen_image_t> draw_lent(const texture_scene_t &scene, lent_vulkan_t &lent)
{
  std::string why;
  const auto device = lent.lent();
  auto image = vui::internal::render_offscreen_vulkan(scene.list(), why, &device);
  if (!image)
    FAIL_CHECK("not drawn on the lent device: " << why);
  return image;
}
} // namespace

TEST_CASE("vulkan: vulkan_texture names the view, and reads from its format how a sample is encoded")
{
  const auto plain = vui::vulkan_texture(0x1234, VK_FORMAT_R8G8B8A8_UNORM);
  CHECK(plain.api == vui::render_api_t::vulkan);
  CHECK(plain.handle == reinterpret_cast<void *>(std::uintptr_t(0x1234)));
  CHECK(plain.encoded);
  CHECK(plain.alpha == vui::texture_alpha_t::opaque);
  CHECK_FALSE(plain.keep);
  CHECK(vui::vulkan_texture(0x1234, VK_FORMAT_B8G8R8A8_UNORM).encoded);
  CHECK_FALSE(vui::vulkan_texture(0x1234, VK_FORMAT_R8G8B8A8_SRGB).encoded);
  CHECK_FALSE(vui::vulkan_texture(0x1234, VK_FORMAT_B8G8R8A8_SRGB).encoded);
  CHECK_FALSE(vui::vulkan_texture(0x1234, VK_FORMAT_R16G16B16A16_SFLOAT).encoded);
  CHECK_FALSE(vui::vulkan_texture(0x1234, VK_FORMAT_B10G11R11_UFLOAT_PACK32).encoded);
  CHECK_FALSE(vui::vulkan_texture(0, VK_FORMAT_R8G8B8A8_UNORM));
}

TEST_CASE("vulkan: a texture of the program's own shows each texel exactly, encoded or not")
{
  lent_vulkan_t lent;
  if (!lent)
  {
    MESSAGE("no Vulkan device here, skipped: " << lent.why);
    return;
  }
  // The same bytes as a UNORM texture, still sRGB-encoded, and as an sRGB one the sampler decodes.
  for (const VkFormat format : {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB})
  {
    CAPTURE(int(format));
    texture_scene_t scene;
    scene.textures.push_back(lent.texture(format, quadrants));
    CHECK(scene.textures[0].encoded == (format == VK_FORMAT_R8G8B8A8_UNORM));
    scene.texture(0, 0, 0, 42, 42);
    auto image = draw_lent(scene, lent);
    if (!image)
      return;
    CHECK(matches(pixel(*image, near_edge, near_edge), top_left));
    CHECK(matches(pixel(*image, far_edge, near_edge), top_right));
    CHECK(matches(pixel(*image, near_edge, far_edge), bottom_left));
    CHECK(matches(pixel(*image, far_edge, far_edge), bottom_right));
  }
}

TEST_CASE("vulkan: a texture's alpha is ignored, premultiplied or straight, as it says")
{
  lent_vulkan_t lent;
  if (!lent)
  {
    MESSAGE("no Vulkan device here, skipped: " << lent.why);
    return;
  }
  // Every texel the same, half transparent; one view shown three ways, side by side.
  const std::array<std::uint8_t, 4> texel{100, 60, 20, 128};
  std::array<std::uint8_t, 16> bytes{};
  for (std::size_t i = 0; i < bytes.size(); ++i)
    bytes[i] = texel[i % 4];
  texture_scene_t scene;
  scene.size = {126, 42};
  const auto made = lent.texture(VK_FORMAT_R8G8B8A8_UNORM, bytes);
  for (const auto mode : {vui::texture_alpha_t::opaque, vui::texture_alpha_t::straight, vui::texture_alpha_t::premultiplied})
  {
    auto shown = made;
    shown.alpha = mode;
    scene.textures.push_back(shown);
    scene.texture(scene.textures.size() - 1, float(42 * (scene.textures.size() - 1)), 0, 42, 42);
  }
  auto image = draw_lent(scene, lent);
  if (!image)
    return;
  const float alpha = 128.0f / 255.0f;
  std::array<int, 4> straight{0, 0, 0, 255};
  std::array<int, 4> premultiplied{0, 0, 0, 255};
  for (std::size_t c = 0; c < 3; ++c)
  {
    // Straight: the colour decoded as it is; premultiplied: alpha taken out of it first. Either
    // is then blended over white in linear light.
    straight[c] = over_white(srgb_to_linear(texel[c] / 255.0f), alpha);
    premultiplied[c] = over_white(srgb_to_linear(texel[c] / 255.0f / alpha), alpha);
  }
  CHECK(matches(pixel(*image, 21, 21), {100, 60, 20, 255}));
  CHECK(matches(pixel(*image, 63, 21), straight));
  CHECK(matches(pixel(*image, 105, 21), premultiplied));
}

TEST_CASE("vulkan: a texture shows the part asked for, turned over, rounded and faded")
{
  lent_vulkan_t lent;
  if (!lent)
  {
    MESSAGE("no Vulkan device here, skipped: " << lent.why);
    return;
  }
  const auto made = lent.texture(VK_FORMAT_R8G8B8A8_UNORM, quadrants);
  SUBCASE("the right half")
  {
    texture_scene_t scene;
    scene.textures.push_back(made);
    scene.texture(0, 0, 0, 42, 42, {0.5f, 0, 0.5f, 1});
    auto image = draw_lent(scene, lent);
    REQUIRE(image);
    CHECK(matches(pixel(*image, near_edge, near_edge), top_right));
    CHECK(matches(pixel(*image, far_edge, near_edge), top_right));
    CHECK(matches(pixel(*image, near_edge, far_edge), bottom_right));
    CHECK(matches(pixel(*image, far_edge, far_edge), bottom_right));
  }
  SUBCASE("the right half turned over")
  {
    texture_scene_t scene;
    scene.textures.push_back(made);
    scene.texture(0, 0, 0, 42, 42, {0.5f, 1, 0.5f, -1});
    auto image = draw_lent(scene, lent);
    REQUIRE(image);
    CHECK(matches(pixel(*image, near_edge, near_edge), bottom_right));
    CHECK(matches(pixel(*image, near_edge, far_edge), top_right));
  }
  SUBCASE("rounded corners and half opacity")
  {
    texture_scene_t scene;
    scene.textures.push_back(made);
    scene.texture(0, 0, 0, 42, 42, {}, 10, 0.5f);
    auto image = draw_lent(scene, lent);
    REQUIRE(image);
    CHECK(matches(pixel(*image, 0, 0), {255, 255, 255, 255}));
    CHECK(matches(pixel(*image, 41, 41), {255, 255, 255, 255}));
    std::array<int, 4> faded{0, 0, 0, 255};
    for (std::size_t c = 0; c < 3; ++c)
      faded[c] = over_white(srgb_to_linear(float(top_left[c]) / 255.0f), 0.5f);
    CHECK(matches(pixel(*image, near_edge, near_edge), faded));
  }
}

TEST_CASE("vulkan: a texture run is drawn in order between the runs around it")
{
  lent_vulkan_t lent;
  if (!lent)
  {
    MESSAGE("no Vulkan device here, skipped: " << lent.why);
    return;
  }
  // Black under everything, the texture on it, and a green box over the texture's top right.
  texture_scene_t scene;
  scene.size = {60, 42};
  scene.textures.push_back(lent.texture(VK_FORMAT_R8G8B8A8_UNORM, quadrants));
  scene.shape(0, 0, 60, 42, {0, 0, 0, 1});
  scene.texture(0, 0, 0, 42, 42);
  scene.shape(30, 0, 30, 20, green);
  auto image = draw_lent(scene, lent);
  if (!image)
    return;
  CHECK(matches(pixel(*image, near_edge, near_edge), top_left));
  CHECK(matches(pixel(*image, near_edge, far_edge), bottom_left));
  CHECK(matches(pixel(*image, far_edge, far_edge), bottom_right));
  CHECK(matches(pixel(*image, far_edge, near_edge), {0, 255, 0, 255}));
  CHECK(matches(pixel(*image, 50, far_edge), {0, 0, 0, 255}));
}

TEST_CASE("vulkan: a texture that is not the renderer's own draws nothing")
{
  lent_vulkan_t lent;
  if (!lent)
  {
    MESSAGE("no Vulkan device here, skipped: " << lent.why);
    return;
  }
  const std::array<int, 4> white{255, 255, 255, 255};
  texture_scene_t scene;
  scene.size = {84, 42};
  scene.textures.push_back(lent.texture(VK_FORMAT_R8G8B8A8_UNORM, quadrants));
  // The same view tagged for Direct3D 11, and one tagged for no renderer at all.
  auto other = scene.textures[0];
  other.api = vui::render_api_t::d3d11;
  scene.textures.push_back(other);
  scene.textures.push_back(vui::native_texture_t{});
  scene.texture(1, 0, 0, 42, 42);
  scene.texture(2, 42, 0, 42, 42);
  // A run naming a texture past the end of the list.
  scene.runs.push_back(scene.runs.back());
  scene.runs.back().texture = 9;
  auto image = draw_lent(scene, lent);
  if (!image)
    return;
  CHECK(matches(pixel(*image, near_edge, near_edge), white));
  CHECK(matches(pixel(*image, 42 + near_edge, near_edge), white));

  // Drawn on a device of the renderer's own, not even a Vulkan texture is: it cannot be of that
  // device. The run is passed over and the rest still drawn.
  texture_scene_t own;
  own.size = {84, 42};
  own.textures.push_back(scene.textures[0]);
  own.texture(0, 0, 0, 42, 42);
  own.shape(42, 0, 42, 42, green);
  std::string why;
  auto drawn = vui::internal::render_offscreen_vulkan(own.list(), why);
  REQUIRE_MESSAGE(drawn, why);
  CHECK(matches(pixel(*drawn, near_edge, near_edge), white));
  CHECK(matches(pixel(*drawn, 42 + near_edge, near_edge), {0, 255, 0, 255}));
}

TEST_CASE("vulkan: frames show different textures, the same one twice, and more than one pool holds")
{
  lent_vulkan_t lent;
  if (!lent)
  {
    MESSAGE("no Vulkan device here, skipped: " << lent.why);
    return;
  }
  const auto device = lent.lent();
  const auto first = lent.texture(VK_FORMAT_R8G8B8A8_UNORM, quadrants);
  std::array<std::uint8_t, 16> swapped{};
  // The quadrants the other way round: bottom right first.
  for (std::size_t i = 0; i < 4; ++i)
    std::copy_n(quadrants.begin() + std::ptrdiff_t(4 * (3 - i)), 4, swapped.begin() + std::ptrdiff_t(4 * i));
  const auto second = lent.texture(VK_FORMAT_R8G8B8A8_UNORM, swapped);

  SUBCASE("two frames in a row, each its own texture")
  {
    std::vector<texture_scene_t> scenes(3);
    for (std::size_t i = 0; i < scenes.size(); ++i)
    {
      scenes[i].textures.push_back(i % 2 == 0 ? first : second);
      scenes[i].texture(0, 0, 0, 42, 42);
    }
    std::vector<vui::display_list_t> lists;
    for (const auto &each : scenes)
      lists.push_back(each.list());
    std::string why;
    auto image = vui::internal::render_offscreen_vulkan(std::span(lists).first(2), why, &device);
    REQUIRE_MESSAGE(image, why);
    CHECK(matches(pixel(*image, near_edge, near_edge), bottom_right));
    CHECK(matches(pixel(*image, far_edge, far_edge), top_left));
    image = vui::internal::render_offscreen_vulkan(lists, why, &device);
    REQUIRE_MESSAGE(image, why);
    CHECK(matches(pixel(*image, near_edge, near_edge), top_left));
    CHECK(matches(pixel(*image, far_edge, far_edge), bottom_right));
  }
  SUBCASE("the same texture twice in one frame, and the other beside it")
  {
    texture_scene_t scene;
    scene.size = {126, 42};
    scene.textures = {first, second, first};
    scene.texture(0, 0, 0, 42, 42);
    scene.texture(1, 42, 0, 42, 42);
    scene.texture(2, 84, 0, 42, 42);
    // Drawn twice by one run's index too, in a run of its own.
    scene.texture(0, 84, 0, 21, 21);
    auto image = draw_lent(scene, lent);
    REQUIRE(image);
    CHECK(matches(pixel(*image, near_edge, near_edge), top_left));
    CHECK(matches(pixel(*image, 42 + near_edge, near_edge), bottom_right));
    CHECK(matches(pixel(*image, 84 + far_edge, far_edge), bottom_right));
    // The small copy's corner: nearer the edge than its first texel's centre, which is what it shows.
    CHECK(matches(pixel(*image, 84 + 2, 2), top_left));
  }
  SUBCASE("more textures in one frame than the first pool holds, each held until the frame is done")
  {
    texture_scene_t scene;
    scene.size = {42 * 6, 42};
    std::weak_ptr<int> watched;
    for (int i = 0; i < 6; ++i)
    {
      std::array<std::uint8_t, 16> solid{};
      for (std::size_t t = 0; t < 4; ++t)
      {
        solid[t * 4 + 0] = std::uint8_t(40 * i);
        solid[t * 4 + 1] = std::uint8_t(250 - 40 * i);
        solid[t * 4 + 2] = 100;
        solid[t * 4 + 3] = 255;
      }
      auto made = lent.texture(VK_FORMAT_R8G8B8A8_UNORM, solid);
      if (i == 5)
      {
        auto owner = std::make_shared<int>(5);
        watched = owner;
        made.keep = owner;
      }
      scene.textures.push_back(made);
      scene.texture(std::size_t(i), float(42 * i), 0, 42, 42);
    }
    auto image = draw_lent(scene, lent);
    REQUIRE(image);
    for (int i = 0; i < 6; ++i)
    {
      CAPTURE(i);
      CHECK(matches(pixel(*image, 42 * i + 21, 21), {40 * i, 250 - 40 * i, 100, 255}));
    }
    // The renderer let go of what it kept; the scene's own copy is the only one left.
    CHECK(watched.use_count() == 1);
  }
}

namespace
{
// A view that shows the program's texture between two boxes, and after a few ticks another one.
// Every tick wakes it, so frames keep coming while the test watches.
struct shows_lent_texture_t
{
  vui::native_texture_t texture;
  vui::native_texture_t next;
  vui::node_t view() const
  {
    return vui::column_t{.children = {
                           vui::box_t{.size = {40, 10}, .color = {0, 0, 0, 1}},
                           vui::texture_t{.size = {40, 40}, .texture = texture},
                           vui::box_t{.size = {40, 10}, .color = {0, 0, 0, 1}},
                         }};
  }
  vui::behaviour_t behave(vui::scope_t &scope)
  {
    auto ticks = vui::every(scope, 20ms);
    while (auto tick = co_await ticks)
    {
      // Moved, not copied: from here on nothing of the test's names the first texture.
      if (tick->count == 3)
        texture = std::move(next);
    }
  }
};

// Waits up to three seconds, for a window renderer made on a device of the test's own.
vio::task_t<void> wait_long(vio::event_loop_t &loop, std::function<bool()> done)
{
  for (int i = 0; i < 300 && !done(); ++i)
    (void)co_await vio::sleep(loop, 10ms);
}
} // namespace

// The whole way: a node in a view, the device lent, the window drawn through both frame slots with
// the texture swapped part way, and the same display list read back offscreen on the same device.
TEST_CASE("vulkan: a view shows a texture the program made on the device it lent")
{
  struct seen_t
  {
    std::string skipped;
    std::vector<std::string> reports;
    // The texture each frame named, the frames drawn, and when the first texture was let go.
    std::vector<void *> named;
    void *first = nullptr;
    int frames = 0;
    int swapped_at = -1;
    int released_at = -1;
    bool shape_checked = false;
    std::weak_ptr<int> watched;
    std::optional<vui::internal::offscreen_image_t> with_first;
    std::optional<vui::internal::offscreen_image_t> with_second;
    std::string why;
    float pixels_per_unit = 1;
  } seen;
  vio::event_loop_t loop;
  run_gui_test(
    loop,
    [](vio::event_loop_t &loop, seen_t &seen) -> vio::task_t<void>
    {
      auto display = vui::display_t::open(loop);
      REQUIRE(display.has_value());
      {
        // Declared before the window and filled after it: what is lent outlives the window and the run.
        std::optional<lent_vulkan_t> lent;
        {
          auto window = vui::window_t::create(*display, {.title = "vulkan, a texture", .size = {240, 160}});
          REQUIRE(window.has_value());
          lent.emplace(vui::vulkan_required_instance_extensions(*display), &*window);
          if (!*lent)
          {
            seen.skipped = lent->why;
            window->close();
          }
          else
          {
            shows_lent_texture_t root;
            {
              root.texture = lent->texture(VK_FORMAT_R8G8B8A8_UNORM, quadrants);
              std::array<std::uint8_t, 16> yellow{};
              for (std::size_t i = 0; i < yellow.size(); ++i)
                yellow[i] = i % 4 == 2 ? 0 : 255;
              root.next = lent->texture(VK_FORMAT_R8G8B8A8_SRGB, yellow);
              auto owner = std::make_shared<int>(1);
              seen.watched = owner;
              root.texture.keep = std::move(owner);
              seen.first = root.texture.handle;
            }
            vui::run_config_t config;
            config.vulkan_device = lent->lent();
            config.on_renderer = [&seen](std::string_view what) { seen.reports.emplace_back(what); };
            config.on_display_list = [&seen, &lent](const vui::display_list_t &list)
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
              auto &image = list.textures[0].handle == seen.first ? seen.with_first : seen.with_second;
              if (!image)
              {
                const auto device = lent->lent();
                image = vui::internal::render_offscreen_vulkan(list, seen.why, &device);
              }
            };
            config.on_stats = [&seen](const vui::frame_stats_t &stats)
            {
              if (stats.prims == 0)
                return;
              ++seen.frames;
              if (seen.swapped_at < 0 && !seen.named.empty() && seen.named.back() != seen.first)
                seen.swapped_at = seen.frames;
              if (seen.released_at < 0 && seen.watched.expired())
                seen.released_at = seen.frames;
            };
            auto running = vui::run(*window, root, std::move(config));
            co_await wait_long(loop, [&] { return seen.frames >= 8 && seen.swapped_at >= 0 && seen.released_at >= 0 && seen.frames >= seen.swapped_at + 3; });
            window->close();
            co_await std::move(running);
          }
        }
      }
      loop.stop();
    }(loop, seen));
  if (!seen.skipped.empty())
  {
    MESSAGE("no Vulkan device for a window here, skipped: " << seen.skipped);
    return;
  }
  REQUIRE(!seen.reports.empty());
  MESSAGE(seen.reports.front() << ", " << seen.frames << " frames, swapped at " << seen.swapped_at << ", released at " << seen.released_at);
  CHECK(seen.reports.front().starts_with("vulkan: "));
  CHECK(seen.reports.size() == 1);
  CHECK(seen.shape_checked);
  // Both frame slots recorded with a texture more than once, the first texture then the other.
  CHECK(seen.frames >= 6);
  REQUIRE(!seen.named.empty());
  CHECK(seen.named.front() == seen.first);
  CHECK(seen.named.back() != seen.first);
  CHECK(seen.swapped_at >= 2);
  // What the first texture kept is let go of within a few frames of the swap, and surely by now.
  CHECK(seen.watched.expired());
  CHECK(seen.released_at >= seen.swapped_at);
  CHECK(seen.released_at <= seen.swapped_at + 4);
  const auto at = [&seen](float x, float y) { return std::pair{int(x * seen.pixels_per_unit), int(y * seen.pixels_per_unit)}; };
  REQUIRE_MESSAGE(seen.with_first, seen.why);
  {
    // The texture is 40 by 40 under a box 10 tall: each texel where it alone reaches.
    const auto [x0, y0] = at(5, 15);
    const auto [x1, y1] = at(35, 45);
    CHECK(matches(pixel(*seen.with_first, x0, y0), top_left));
    CHECK(matches(pixel(*seen.with_first, x1, y0), top_right));
    CHECK(matches(pixel(*seen.with_first, x0, y1), bottom_left));
    CHECK(matches(pixel(*seen.with_first, x1, y1), bottom_right));
    const auto [bx, by] = at(20, 5);
    CHECK(matches(pixel(*seen.with_first, bx, by), {0, 0, 0, 255}));
  }
  REQUIRE_MESSAGE(seen.with_second, seen.why);
  {
    const auto [x, y] = at(20, 30);
    CHECK(matches(pixel(*seen.with_second, x, y), {255, 255, 0, 255}));
  }
}

// ---- GL: the program's own context, lent (G109), and a texture made in it (G107).
namespace
{
constexpr std::uint32_t gl_rgba8 = 0x8058;
constexpr std::uint32_t gl_srgb8_alpha8 = 0x8C43;
constexpr unsigned gl_texture_2d = 0x0DE1;
constexpr std::array<int, 4> white{255, 255, 255, 255};

// The program's side of a lent context: the entry points a test needs to make a texture and to
// leave state behind, taken from the context as a program takes its own.
struct program_gl_t
{
  void (*GenTextures)(int, unsigned *) = nullptr;
  void (*BindTexture)(unsigned, unsigned) = nullptr;
  void (*TexImage2D)(unsigned, int, int, int, int, int, unsigned, unsigned, const void *) = nullptr;
  unsigned char (*IsTexture)(unsigned) = nullptr;
  void (*Enable)(unsigned) = nullptr;
  void (*ColorMask)(unsigned char, unsigned char, unsigned char, unsigned char) = nullptr;
  void (*PolygonMode)(unsigned, unsigned) = nullptr;
  void (*Scissor)(int, int, int, int) = nullptr;
  void (*CullFace)(unsigned) = nullptr;
  void (*ActiveTexture)(unsigned) = nullptr;
  void (*PixelStorei)(unsigned, int) = nullptr;
  void (*GenBuffers)(int, unsigned *) = nullptr;
  void (*BindBuffer)(unsigned, unsigned) = nullptr;
  void (*BufferData)(unsigned, std::intptr_t, const void *, unsigned) = nullptr;
  void (*GenSamplers)(int, unsigned *) = nullptr;
  void (*SamplerParameteri)(unsigned, unsigned, int) = nullptr;
  void (*BindSampler)(unsigned, unsigned) = nullptr;

  explicit program_gl_t(const vui::gl_context_t &context)
  {
    const auto get = [&context](auto &fn, const char *name) {
      fn = context.proc<std::remove_reference_t<decltype(fn)>>(name);
      REQUIRE_MESSAGE(fn, name);
    };
    get(GenTextures, "glGenTextures");
    get(BindTexture, "glBindTexture");
    get(TexImage2D, "glTexImage2D");
    get(IsTexture, "glIsTexture");
    get(Enable, "glEnable");
    get(ColorMask, "glColorMask");
    get(PolygonMode, "glPolygonMode");
    get(Scissor, "glScissor");
    get(CullFace, "glCullFace");
    get(ActiveTexture, "glActiveTexture");
    get(PixelStorei, "glPixelStorei");
    get(GenBuffers, "glGenBuffers");
    get(BindBuffer, "glBindBuffer");
    get(BufferData, "glBufferData");
    get(GenSamplers, "glGenSamplers");
    get(SamplerParameteri, "glSamplerParameteri");
    get(BindSampler, "glBindSampler");
  }

  // A 2 by 2 texture of `texels`, its first row first, with the parameters GL gives a new
  // texture: it has no mipmaps, so it is complete only to a sampler that asks for none.
  [[nodiscard]] unsigned make_texture(std::uint32_t internal_format, std::span<const std::uint8_t> texels) const
  {
    unsigned name = 0;
    GenTextures(1, &name);
    BindTexture(gl_texture_2d, name);
    TexImage2D(gl_texture_2d, 0, int(internal_format), 2, 2, 0, 0x1908, 0x1401, texels.data());
    BindTexture(gl_texture_2d, 0);
    return name;
  }
  [[nodiscard]] vui::native_texture_t texture(std::uint32_t internal_format, std::span<const std::uint8_t> texels) const
  {
    return vui::gl_texture(make_texture(internal_format, texels), internal_format);
  }

  // Everything a program can leave behind that would lose a quad, the clear, an upload or a
  // sample: the renderer is to draw the same after this as before it.
  void leave_state_behind() const
  {
    ColorMask(0, 0, 0, 0);
    PolygonMode(0x0408, 0x1B01); // lines for triangles
    Enable(0x8C89);              // rasterizer discard
    Enable(0x0C11);              // scissor test, to one pixel
    Scissor(0, 0, 1, 1);
    Enable(0x0B71); // depth test
    Enable(0x0B90); // stencil test
    Enable(0x0B44); // cull, both faces
    CullFace(0x0408);
    // Uploads read from this buffer, and skip into what is not there.
    unsigned buffer = 0;
    GenBuffers(1, &buffer);
    BindBuffer(0x88EC, buffer);
    const std::array<std::uint8_t, 16> zeros{};
    BufferData(0x88EC, std::intptr_t(zeros.size()), zeros.data(), 0x88E4);
    PixelStorei(0x0CF2, 3);  // row length
    PixelStorei(0x0CF3, 50); // skip rows
    PixelStorei(0x0CF4, 50); // skip pixels
    PixelStorei(0x0CF5, 8);  // alignment
    // A sampler over both atlases' units that repeats and does not filter.
    unsigned sampler = 0;
    GenSamplers(1, &sampler);
    SamplerParameteri(sampler, 0x2801, 0x2600);
    SamplerParameteri(sampler, 0x2800, 0x2600);
    SamplerParameteri(sampler, 0x2802, 0x2901);
    SamplerParameteri(sampler, 0x2803, 0x2901);
    BindSampler(0, sampler);
    BindSampler(1, sampler);
    ActiveTexture(0x84C0 + 5);
    // And an error nobody read.
    Enable(0xFFFF);
  }
};

// Runs `body` with a window that is never shown and a GL 4.1 context the test made on it, current,
// as a program's own is. False, with the reason, where there is none to be had.
bool with_program_context(std::string &why, const std::function<void(vui::window_t &, vui::gl_context_t &)> &body)
{
  vio::event_loop_t loop;
  bool ran = false;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::string &why, bool &ran, const std::function<void(vui::window_t &, vui::gl_context_t &)> &body) -> vio::task_t<void> {
    auto display = vui::display_t::open(loop);
    if (display)
    {
      auto window = vui::window_t::create(*display, {.title = "gl, lent", .size = {64, 64}, .visible = false});
      if (window)
      {
        // What a program asks for, not what the renderer would: a depth and a stencil buffer too.
        auto context = vui::gl_context_t::create(*window, {.major = 4, .minor = 1});
        if (context && context->make_current())
        {
          body(*window, *context);
          ran = true;
        }
        else
          why = context ? "the context could not be made current" : context.error().msg;
      }
      else
        why = window.error().msg;
    }
    else
      why = display.error().msg;
    loop.stop();
    co_return;
  }(loop, why, ran, body));
  return ran;
}

std::optional<vui::internal::offscreen_image_t> draw_in(vui::window_t &window, const texture_scene_t &scene, vui::gl_context_t *lent)
{
  const auto list = scene.list();
  std::string why;
  auto image = vui::internal::render_offscreen_gl(window, std::span<const vui::display_list_t>(&list, 1), why, lent);
  if (!image)
    FAIL_CHECK("not drawn: " << why);
  return image;
}
} // namespace

TEST_CASE("gl: gl_texture names the texture, and reads from its format how a sample is encoded")
{
  const auto plain = vui::gl_texture(7, gl_rgba8);
  CHECK(plain.api == vui::render_api_t::gl);
  CHECK(plain.handle == reinterpret_cast<void *>(std::uintptr_t(7)));
  CHECK(plain.encoded);
  CHECK(plain.alpha == vui::texture_alpha_t::opaque);
  CHECK_FALSE(plain.keep);
  CHECK(vui::gl_texture(7, 0x1908).encoded);               // GL_RGBA, as an unsized format
  CHECK_FALSE(vui::gl_texture(7, gl_srgb8_alpha8).encoded);
  CHECK_FALSE(vui::gl_texture(7, 0x881A).encoded);         // GL_RGBA16F
  CHECK_FALSE(vui::gl_texture(7, 0x8C3A).encoded);         // GL_R11F_G11F_B10F
  // No name, and what a float sampler cannot read: integers, depth.
  CHECK_FALSE(vui::gl_texture(0, gl_rgba8));
  CHECK_FALSE(vui::gl_texture(7, 0x8D7C)); // GL_RGBA8UI
  CHECK_FALSE(vui::gl_texture(7, 0x8236)); // GL_R32UI
  CHECK_FALSE(vui::gl_texture(7, 0x906F)); // GL_RGB10_A2UI
  CHECK_FALSE(vui::gl_texture(7, 0x81A6)); // GL_DEPTH_COMPONENT24
  CHECK_FALSE(vui::gl_texture(7, 0x88F0)); // GL_DEPTH24_STENCIL8
}

TEST_CASE("gl: a texture of the program's own shows each texel exactly in the context it lent, and nowhere else")
{
  std::string why;
  const bool ran = with_program_context(why, [](vui::window_t &window, vui::gl_context_t &context) {
    const program_gl_t gl(context);
    // The same bytes as a UNORM texture, still sRGB-encoded, and as an sRGB one the sampler decodes.
    for (const std::uint32_t format : {gl_rgba8, gl_srgb8_alpha8})
    {
      CAPTURE(format);
      texture_scene_t scene;
      scene.textures.push_back(gl.texture(format, quadrants));
      CHECK(scene.textures[0].encoded == (format == gl_rgba8));
      scene.texture(0, 0, 0, 42, 42);
      const auto image = draw_in(window, scene, &context);
      if (!image)
        return;
      MESSAGE("rendered on " << image->device);
      CHECK(matches(pixel(*image, near_edge, near_edge), top_left));
      CHECK(matches(pixel(*image, far_edge, near_edge), top_right));
      CHECK(matches(pixel(*image, near_edge, far_edge), bottom_left));
      CHECK(matches(pixel(*image, far_edge, far_edge), bottom_right));

      // Turned over, as a texture drawn through a framebuffer object is shown: the rows change places.
      texture_scene_t turned;
      turned.textures = scene.textures;
      turned.texture(0, 0, 0, 42, 42, {0, 1, 1, -1});
      const auto over = draw_in(window, turned, &context);
      if (!over)
        return;
      CHECK(matches(pixel(*over, near_edge, near_edge), bottom_left));
      CHECK(matches(pixel(*over, far_edge, near_edge), bottom_right));
      CHECK(matches(pixel(*over, near_edge, far_edge), top_left));
      CHECK(matches(pixel(*over, far_edge, far_edge), top_right));

      // A context of the renderer's own cannot read a name of the program's: nothing is drawn.
      const auto elsewhere = draw_in(window, scene, nullptr);
      if (!elsewhere)
        return;
      CHECK(matches(pixel(*elsewhere, near_edge, near_edge), white));
      CHECK(matches(pixel(*elsewhere, far_edge, far_edge), white));
      // That context was current, and is gone: the program makes its own current again.
      REQUIRE(context.make_current().has_value());
    }
    // Neither does a lent one draw a name that is no texture, or a texture of another API.
    texture_scene_t wrong;
    wrong.textures.push_back(vui::gl_texture(0x7fff0000, gl_rgba8));
    wrong.textures.push_back(vui::vulkan_texture(gl.make_texture(gl_rgba8, quadrants), 37));
    wrong.texture(0, 0, 0, 21, 42);
    wrong.texture(1, 21, 0, 21, 42);
    const auto nothing = draw_in(window, wrong, &context);
    if (!nothing)
      return;
    CHECK(matches(pixel(*nothing, 10, 20), white));
    CHECK(matches(pixel(*nothing, 31, 20), white));
  });
  if (!ran)
    MESSAGE("no GL 4.1 here, skipped: " << why);
}

TEST_CASE("gl: a frame in a lent context is the same whatever state the program left in it")
{
  std::string why;
  const bool ran = with_program_context(why, [](vui::window_t &window, vui::gl_context_t &context) {
    const program_gl_t gl(context);
    texture_scene_t scene;
    scene.size = {84, 42};
    scene.textures.push_back(gl.texture(gl_rgba8, quadrants));
    scene.texture(0, 0, 0, 42, 42);
    scene.shape(47, 5, 32, 32, {0, 0, 1, 1});
    const auto before = draw_in(window, scene, &context);
    if (!before)
      return;
    CHECK(matches(pixel(*before, near_edge, near_edge), top_left));
    CHECK(matches(pixel(*before, 63, 21), {0, 0, 255, 255}));
    CHECK(matches(pixel(*before, 44, 21), white));

    gl.leave_state_behind();
    const auto after = draw_in(window, scene, &context);
    if (!after)
      return;
    CHECK(after->rgba == before->rgba);
  });
  if (!ran)
    MESSAGE("no GL 4.1 here, skipped: " << why);
}

// The whole way, as the Vulkan test above: a node in a view, the context lent and the API left
// open, the window drawn through it, and the same display list read back in the same context
// between two of the window's frames.
TEST_CASE("gl: a window draws with the context the program lends, and shows a texture made in it")
{
  struct seen_t
  {
    std::string skipped;
    std::vector<std::string> reports;
    int frames = 0;
    int named = 0;
    bool still_a_texture = false;
    std::optional<vui::internal::offscreen_image_t> image;
    std::string why;
    float pixels_per_unit = 1;
  } seen;
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop, seen_t &seen) -> vio::task_t<void> {
    auto display = vui::display_t::open(loop);
    REQUIRE(display.has_value());
    {
      auto window = vui::window_t::create(*display, {.title = "gl, lent", .size = {240, 160}});
      REQUIRE(window.has_value());
      auto context = vui::gl_context_t::create(*window, {.major = 4, .minor = 1});
      if (!context || !context->make_current())
      {
        seen.skipped = context ? "the context could not be made current" : context.error().msg;
        window->close();
      }
      else
      {
        const program_gl_t gl(*context);
        const unsigned name = gl.make_texture(gl_rgba8, quadrants);
        shows_lent_texture_t root;
        root.texture = vui::gl_texture(name, gl_rgba8);
        root.next = root.texture;
        vui::run_config_t config;
        config.gl_context = &*context;
        config.on_renderer = [&seen](std::string_view what) { seen.reports.emplace_back(what); };
        config.on_display_list = [&seen, &window, &context](const vui::display_list_t &list) {
          if (list.textures.size() != 1)
            return;
          ++seen.named;
          if (seen.named != 2)
            return;
          seen.pixels_per_unit = float(list.framebuffer.width) / float(list.logical.width);
          seen.image = vui::internal::render_offscreen_gl(*window, std::span<const vui::display_list_t>(&list, 1), seen.why, &*context);
        };
        config.on_stats = [&seen](const vui::frame_stats_t &stats) {
          if (stats.prims > 0)
            ++seen.frames;
        };
        auto running = vui::run(*window, root, std::move(config));
        co_await wait_long(loop, [&seen] { return seen.frames >= 5; });
        // The renderer left the context current, and the program's texture as it was.
        seen.still_a_texture = gl.IsTexture(name) != 0;
        window->close();
        co_await std::move(running);
      }
    }
    loop.stop();
  }(loop, seen));
  if (!seen.skipped.empty())
  {
    MESSAGE("no GL 4.1 for a window here, skipped: " << seen.skipped);
    return;
  }
  REQUIRE(!seen.reports.empty());
  MESSAGE(seen.reports.front() << ", " << seen.frames << " frames");
  // Lending selects GL, on Windows and macOS too, where automatic is something else.
  CHECK(seen.reports.front().starts_with("gl: "));
  CHECK(seen.reports.front().ends_with("(the program's context)"));
  CHECK(seen.reports.size() == 1);
  CHECK(seen.frames >= 5);
  CHECK(seen.named >= 5);
  CHECK(seen.still_a_texture);
  REQUIRE_MESSAGE(seen.image, seen.why);
  // The texture is 40 by 40 under a box 10 tall: each texel where it alone reaches.
  const auto at = [&seen](float x, float y) { return std::pair{int(x * seen.pixels_per_unit), int(y * seen.pixels_per_unit)}; };
  const auto [x0, y0] = at(5, 15);
  const auto [x1, y1] = at(35, 45);
  CHECK(matches(pixel(*seen.image, x0, y0), top_left));
  CHECK(matches(pixel(*seen.image, x1, y0), top_right));
  CHECK(matches(pixel(*seen.image, x0, y1), bottom_left));
  CHECK(matches(pixel(*seen.image, x1, y1), bottom_right));
  const auto [bx, by] = at(20, 5);
  CHECK(matches(pixel(*seen.image, bx, by), {0, 0, 0, 255}));
}
