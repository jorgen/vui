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

// A texture of the program's own in a view (G107): what the toolkit makes of the node, on the null
// backend, where nothing draws. Each renderer's own tests cover the pixels.

#include <doctest/doctest.h>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <vio/event_loop.h>
#include <vio/operation/sleep.h>
#include <vio/task.h>
#include <vui/ui/ui.h>
#include <vui/vui.h>

#include "gui_test_helpers.h"

using namespace std::chrono_literals;

namespace
{
constexpr vui::color_t red{1, 0, 0, 1};
constexpr vui::color_t blue{0, 0, 1, 1};

// A texture no renderer will read: only its address matters here.
vui::native_texture_t fake_texture(int &object)
{
  vui::native_texture_t texture;
  texture.api = vui::render_api_t::vulkan;
  texture.handle = &object;
  return texture;
}

// One frame's display list, as much of it as these tests look at.
struct frame_copy_t
{
  std::vector<vui::prim_t> prims;
  std::vector<vui::run_t> runs;
  // The handle of each texture the list names. Not the textures: a copy would hold what they keep.
  std::vector<void *> handles;
  // Whatever the test noted when the frame was laid out.
  bool noted = false;

  // The runs that draw a texture.
  [[nodiscard]] std::vector<vui::run_t> texture_runs() const
  {
    std::vector<vui::run_t> out;
    for (const auto &run : runs)
    {
      if (run.texture != 0)
        out.push_back(run);
    }
    return out;
  }
};

using frames_t = std::vector<frame_copy_t>;

// Show `root` in a 200x100 null window until `done` says so, or for two frames, and keep every
// frame; `note` is asked about each as it is laid out, and `poke` is given the window once, after
// the second frame.
template <typename C>
frames_t frames_of(C &root, std::function<bool(const frames_t &)> done = {}, std::function<bool()> note = {}, std::function<void(vui::window_t &)> poke = {})
{
  frames_t frames;
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, C &root, frames_t &frames, std::function<bool(const frames_t &)> done, std::function<bool()> note, std::function<void(vui::window_t &)> poke) -> vio::task_t<void>
               {
                 vui::display_config_t display_config;
                 display_config.backend = "null";
                 display_config.frame_interval_ns = std::chrono::nanoseconds(2ms).count();
                 auto display = vui::display_t::open(loop, display_config);
                 REQUIRE(display.has_value());
                 {
                   auto window = vui::window_t::create(*display, {.size = {200, 100}});
                   vui::run_config_t config;
                   config.on_display_list = [&frames, &note](const vui::display_list_t &list)
                   {
                     auto &frame = frames.emplace_back();
                     frame.prims.assign(list.prims.begin(), list.prims.end());
                     frame.runs.assign(list.runs.begin(), list.runs.end());
                     for (const auto &texture : list.textures)
                       frame.handles.push_back(texture.handle);
                     frame.noted = note && note();
                   };
                   auto running = vui::run(*window, root, std::move(config));
                   // Two frames by default: the first lays out, the second has the bounds it gave.
                   for (int i = 0; i < 200 && !(done ? done(frames) : frames.size() >= 2); ++i)
                   {
                     if (poke && frames.size() >= 2)
                       std::exchange(poke, {})(*window);
                     (void)co_await vio::sleep(loop, 10ms);
                   }
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, root, frames, std::move(done), std::move(note), std::move(poke)));
  return frames;
}
} // namespace

TEST_CASE("ui texture: a texture node is a run of its own, which names the texture")
{
  static int object = 0;
  struct root_t
  {
    vui::node_t view() const
    {
      auto texture = fake_texture(object);
      texture.alpha = vui::texture_alpha_t::premultiplied;
      texture.encoded = true;
      return vui::column_t{.children = {
                             vui::box_t{.size = {40, 10}, .color = red},
                             vui::texture_t{.size = {60, 40}, .texture = texture, .source = {0.25f, 1, 0.5f, -1}, .radius = 6, .opacity = 0.5f},
                             vui::box_t{.size = {40, 10}, .color = blue},
                           }};
    }
  } root;
  const auto frames = frames_of(root);
  REQUIRE(!frames.empty());
  const auto &frame = frames.back();
  // The box before it, the texture alone, the box after: painter's order is kept.
  REQUIRE(frame.runs.size() == 3);
  CHECK(frame.runs[0].texture == 0);
  CHECK(frame.runs[1].texture == 1);
  CHECK(frame.runs[1].count == 1);
  CHECK(frame.runs[2].texture == 0);
  REQUIRE(frame.handles.size() == 1);
  CHECK(frame.handles[0] == &object);
  const auto &prim = frame.prims[frame.runs[1].first];
  CHECK(prim.kind == vui::prim_kind_t::texture);
  CHECK(prim.x + frame.runs[1].x == 0);
  CHECK(prim.y + frame.runs[1].y == 10);
  CHECK(prim.width == 60);
  CHECK(prim.height == 40);
  // The part shown, the corner radius, the opacity, and how the texture is read.
  CHECK(prim.radii[0] == 0.25f);
  CHECK(prim.radii[1] == 1);
  CHECK(prim.radii[2] == 0.5f);
  CHECK(prim.radii[3] == -1);
  CHECK(prim.border_width == 6);
  CHECK(prim.fill.a == 0.5f);
  CHECK(prim.border_color.r == float(vui::texture_alpha_t::premultiplied));
  CHECK(prim.border_color.g == 1);
  // It takes its size in layout: the box after it starts below it.
  const auto &after = frame.prims[frame.runs[2].first];
  CHECK(after.y + frame.runs[2].y == 50);
}

TEST_CASE("ui texture: a node without a texture or a size takes its room and draws nothing")
{
  static int object = 0;
  struct root_t
  {
    vui::node_t view() const
    {
      return vui::column_t{.children = {
                             vui::texture_t{.size = {60, 40}},
                             vui::texture_t{.size = {0, 20}, .texture = fake_texture(object)},
                             vui::box_t{.size = {40, 10}, .color = blue},
                           }};
    }
  } root;
  const auto frames = frames_of(root);
  REQUIRE(!frames.empty());
  const auto &frame = frames.back();
  CHECK(frame.handles.empty());
  CHECK(frame.texture_runs().empty());
  REQUIRE(frame.runs.size() == 1);
  CHECK(frame.prims[frame.runs[0].first].y + frame.runs[0].y == 60);
}

namespace
{
int shared_object = 0;
int other_object = 0;

// A child small enough to be drawn in its parent's chunk.
struct thumbnail_t
{
  vui::node_t view() const
  {
    return vui::texture_t{.size = {20, 20}, .texture = fake_texture(other_object)};
  }
};
} // namespace

TEST_CASE("ui texture: a clip, a scale and a child's place all reach the texture's run")
{
  struct root_t
  {
    thumbnail_t inlined;
    thumbnail_t scaled;
    vui::node_t view() const
    {
      return vui::column_t{.children = {
                             // Cut to 30 by 20 by the box around it.
                             vui::box_t{.size = {30, 20}, .clip = true, .children = {vui::texture_t{.size = {60, 40}, .texture = fake_texture(shared_object)}}},
                             // The same texture again, whole.
                             vui::texture_t{.size = {10, 10}, .texture = fake_texture(shared_object)},
                             vui::mount(inlined),
                             vui::mount(scaled).scaled(2),
                           }};
    }
  } root;
  const auto frames = frames_of(root);
  REQUIRE(!frames.empty());
  const auto &frame = frames.back();
  const auto runs = frame.texture_runs();
  REQUIRE(runs.size() == 4);
  REQUIRE(frame.handles.size() == 4);
  // Each run names its own entry, in the order drawn; one texture shown twice is named twice.
  for (std::size_t i = 0; i < runs.size(); ++i)
  {
    CHECK(runs[i].texture == i + 1);
    CHECK(runs[i].count == 1);
  }
  CHECK(frame.handles[0] == &shared_object);
  CHECK(frame.handles[1] == &shared_object);
  CHECK(frame.handles[2] == &other_object);
  CHECK(frame.handles[3] == &other_object);
  // The clipping box's cut is the first run's, and only its.
  CHECK(runs[0].clip[0] == 0);
  CHECK(runs[0].clip[1] == 0);
  CHECK(runs[0].clip[2] == 30);
  CHECK(runs[0].clip[3] == 20);
  CHECK(runs[1].clip[2] == vui::run_t::clip_none);
  // The inlined child's texture is placed where the child is: below the box and the small one.
  const auto &inlined = frame.prims[runs[2].first];
  CHECK(inlined.y + runs[2].y == 30);
  CHECK(runs[2].scale == 1);
  // The scaled child's run carries the scale, as any run of a scaled mount does.
  CHECK(runs[3].scale == 2);
  CHECK(runs[3].y == 50);
}

namespace
{
// Shows a texture whose owner it is told of, and after a few ticks shows nothing.
struct fading_t
{
  vui::native_texture_t texture;
  vui::node_t view() const
  {
    return vui::texture_t{.size = {40, 40}, .texture = texture};
  }
  vui::behaviour_t behave(vui::scope_t &scope)
  {
    auto ticks = vui::every(scope, 10ms);
    while (auto tick = co_await ticks)
    {
      if (tick->count == 3)
        texture = {};
    }
  }
};
} // namespace

// native_texture_t::keep is what lets a program let go of a texture without asking what a view
// still shows: the toolkit holds it for as long as a frame names the texture, and no longer.
TEST_CASE("ui texture: what a texture keeps is held while a view shows it, and let go after")
{
  static int object = 0;
  auto owner = std::make_shared<int>(7);
  const std::weak_ptr<int> watch = owner;
  fading_t root;
  root.texture = fake_texture(object);
  root.texture.keep = std::move(owner);
  // Until the texture has been shown and then not shown for two frames; each frame notes whether
  // the owner still lived when it was laid out.
  const auto done = [](const frames_t &seen)
  {
    const auto n = seen.size();
    return n >= 3 && seen[n - 1].handles.empty() && seen[n - 2].handles.empty();
  };
  const auto frames = frames_of(root, done, [&watch] { return !watch.expired(); });
  REQUIRE(frames.size() >= 3);
  REQUIRE(frames.front().handles.size() == 1);
  CHECK(frames.back().handles.empty());
  // Held by every frame that showed it, with the program's own copy gone from the third tick on.
  std::size_t shown = 0;
  for (const auto &frame : frames)
  {
    if (!frame.handles.empty())
    {
      ++shown;
      CHECK(frame.noted);
    }
  }
  CHECK(shown >= 1);
  // A frame that shows nothing holds nothing: the view, its chunk and the list all let go.
  for (const auto &frame : frames)
  {
    if (frame.handles.empty())
      CHECK(!frame.noted);
  }
  CHECK(watch.expired());
}

TEST_CASE("ui texture: two textures are the same when they read the same object the same way")
{
  static int object = 0;
  auto a = fake_texture(object);
  auto b = fake_texture(object);
  b.keep = std::make_shared<int>(1);
  CHECK(a == b);
  b.encoded = true;
  CHECK(!(a == b));
  CHECK(!vui::native_texture_t{});
  CHECK(bool(a));
}

// What lets a behaviour draw a texture at the size it is shown without running all the time: it
// hears when the box it fills is placed, and when that changes.
TEST_CASE("ui texture: a behaviour hears when the box it fills changes")
{
  struct root_t
  {
    vui::input_source_t area;
    int width = 40;
    std::vector<vui::rect_t> heard;
    vui::node_t view() const
    {
      return vui::column_t{.children = {vui::box_t{.size = {20, 10}, .color = blue}, vui::box_t{.size = {width, 30}, .color = red, .events = area}}};
    }
    vui::behaviour_t widen(vui::scope_t &scope)
    {
      auto ticks = vui::every(scope, 10ms);
      while (auto tick = co_await ticks)
      {
        if (tick->count == 2)
          width = 70;
      }
    }
    vui::behaviour_t behave(vui::scope_t &scope)
    {
      scope.spawn(widen(scope));
      auto changes = vui::subscribe<vui::bounds_event_t>(area);
      while (auto change = co_await changes)
      {
        CHECK(change->source == &area);
        CHECK(change->bounds == area.bounds());
        CHECK(change->laid_out == area.laid_out());
        heard.push_back(change->bounds);
      }
    }
  } root;
  // Some frames more once both were heard: nothing changes again, so nothing more is said.
  int after = 0;
  frames_of(root, [&](const frames_t &) { return root.heard.size() >= 2 && ++after > 5; });
  REQUIRE(root.heard.size() == 2);
  CHECK(root.heard[0] == vui::rect_t{0, 10, 40, 30});
  CHECK(root.heard[1] == vui::rect_t{0, 10, 70, 30});
}

// A box keeps its place and size in layout units when the window moves to a display of another
// scale, but not its size in pixels, which is what a texture is drawn to.
TEST_CASE("ui texture: a behaviour hears of a new scale as it does of a new box")
{
  struct root_t
  {
    vui::input_source_t area;
    std::vector<float> scales;
    vui::node_t view() const
    {
      return vui::column_t{.children = {vui::box_t{.size = {60, 30}, .color = red, .events = area}}};
    }
    vui::behaviour_t behave(vui::scope_t &scope)
    {
      auto changes = vui::subscribe<vui::bounds_event_t>(area);
      while (auto change = co_await changes)
      {
        CHECK(change->laid_out == vui::rect_t{0, 0, 60, 30});
        scales.push_back(scope.scale());
      }
    }
  } root;
  // The same window at twice the pixels: 200 by 100 units as before.
  frames_of(root, [&](const frames_t &) { return root.scales.size() >= 2; }, {}, [](vui::window_t &window) { window.impl()->on_resize({200, 100}, {400, 200}, 2.0f); });
  REQUIRE(root.scales.size() == 2);
  CHECK(root.scales[0] == 1.0f);
  CHECK(root.scales[1] == 2.0f);
}

namespace
{
// Shows a texture until its sixth tick, then nothing.
struct lets_go_t
{
  vui::native_texture_t texture;
  vui::node_t view() const
  {
    return vui::texture_t{.size = {20, 20}, .texture = texture};
  }
  vui::behaviour_t behave(vui::scope_t &scope)
  {
    auto ticks = vui::every(scope, 10ms);
    while (auto tick = co_await ticks)
    {
      if (tick->count == 6)
        texture = {};
    }
  }
};
} // namespace

// A subtree that holds a chunk of its own and is out of view is not flattened again when it
// changes. What its old chunk kept must go all the same: it may stay out of view for good.
TEST_CASE("ui texture: a subtree out of view lets go of a texture it stopped showing")
{
  static int object = 0;
  struct root_t
  {
    lets_go_t child;
    int above = 0;
    vui::node_t view() const
    {
      // A scaled mount always holds its own chunk. The box above it pushes it out of the window.
      return vui::column_t{.children = {vui::box_t{.size = {10, above}, .color = blue}, vui::mount(child).scaled(2)}};
    }
    vui::behaviour_t behave(vui::scope_t &scope)
    {
      auto ticks = vui::every(scope, 10ms);
      while (auto tick = co_await ticks)
      {
        if (tick->count == 2)
          above = 400;
      }
    }
  } root;
  auto owner = std::make_shared<int>(7);
  const std::weak_ptr<int> watch = owner;
  root.child.texture = fake_texture(object);
  root.child.texture.keep = std::move(owner);
  // Each frame notes whether the owner lived when it was laid out. Asked while the window is up:
  // once it is gone everything is let go of, whatever a chunk kept.
  const auto frames = frames_of(root, [&](const frames_t &seen) { return watch.expired() || seen.size() > 60; }, [&watch] { return !watch.expired(); });
  REQUIRE(!frames.empty());
  // Shown at first, then out of view with the texture still its own, then let go of.
  CHECK(frames.front().handles.size() == 1);
  CHECK(frames.front().noted);
  CHECK(frames.back().handles.empty());
  CHECK(!frames.back().noted);
  CHECK(frames.size() <= 60);
}
