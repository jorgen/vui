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

// What a frame costs (G113 on): which views run again, and what a frame has to send to be drawn.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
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
#include "ui_dock.h"
#include "ui_prim_store.h"
#include "ui_renderer.h"

using namespace std::chrono_literals;

namespace
{
constexpr vui::color_t red{1, 0, 0, 1};
constexpr vui::color_t green{0, 1, 0, 1};
constexpr vui::color_t blue{0, 0, 1, 1};
constexpr vui::color_t clear{0, 0, 0, 0};

// One frame: what it counted, and what it gave to be drawn.
struct frame_seen_t
{
  vui::frame_stats_t stats;
  // The list's own prims, and its runs.
  std::vector<vui::prim_t> prims;
  std::vector<vui::run_t> runs;
  // The chunks it named, each by its id and how many prims it has (G114).
  std::vector<std::pair<std::uint64_t, std::size_t>> chunks;
  // The prims its runs draw, run after run, wherever the list had them.
  std::vector<vui::prim_t> drawn;
  // The same, each where its run puts it in the window.
  std::vector<vui::prim_t> placed;
  // Whether the glyph atlas, and the image atlas, has something in it that no frame has said yet.
  bool new_glyphs = false;
  bool new_images = false;
};
using frames_t = std::vector<frame_seen_t>;

using act_t = std::function<vio::task_t<void>(vio::event_loop_t &, vui::window_t &)>;
using configure_t = std::function<void(vui::run_config_t &)>;

// Run `root` in a null window, 300x200 unless told otherwise, keeping every frame: settle, then
// `act`, then close.
template <typename C>
void drive(C &root, frames_t &frames, act_t act, configure_t configure = {}, vui::extent_t size = {300, 200})
{
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, C &root, frames_t &frames, act_t act, configure_t configure, vui::extent_t size) -> vio::task_t<void>
               {
                 vui::display_config_t display_config;
                 display_config.backend = "null";
                 display_config.frame_interval_ns = std::chrono::nanoseconds(2ms).count();
                 auto display = vui::display_t::open(loop, display_config);
                 REQUIRE(display.has_value());
                 {
                   auto window = vui::window_t::create(*display, {.size = size});
                   vui::run_config_t config;
                   // The display list is reported first, then the frame's counts.
                   config.on_display_list = [&frames](const vui::display_list_t &list)
                   {
                     auto &frame = frames.emplace_back();
                     frame.prims.assign(list.prims.begin(), list.prims.end());
                     frame.runs.assign(list.runs.begin(), list.runs.end());
                     for (const auto &chunk : list.chunks)
                       frame.chunks.emplace_back(chunk.id, chunk.prims.size());
                     frame.new_glyphs = list.atlas.dirty.width > 0 && list.atlas.dirty.height > 0;
                     frame.new_images = list.images.dirty.width > 0 && list.images.dirty.height > 0;
                     for (const auto &run : list.runs)
                     {
                       const auto prims = vui::run_prims(list, run);
                       frame.drawn.insert(frame.drawn.end(), prims.begin(), prims.end());
                       for (auto prim : prims)
                       {
                         prim.x = run.x + prim.x * run.scale;
                         prim.y = run.y + prim.y * run.scale;
                         frame.placed.push_back(prim);
                       }
                     }
                   };
                   config.on_stats = [&frames](const vui::frame_stats_t &stats)
                   {
                     if (!frames.empty())
                       frames.back().stats = stats;
                   };
                   if (configure)
                     configure(config);
                   auto running = vui::run(*window, root, std::move(config));
                   (void)co_await vio::sleep(loop, 40ms);
                   co_await act(loop, *window);
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, root, frames, std::move(act), std::move(configure), size));
}

vio::task_t<void> settle(vio::event_loop_t &loop)
{
  (void)co_await vio::sleep(loop, 40ms);
}

void click(vui::window_t &window, vui::point_t at)
{
  window.impl()->on_input(vui::pointer_move_event_t{at});
  window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, true, at});
  window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, false, at});
  window.impl()->on_input(vui::pointer_move_event_t{{900, 900}});
}

// What a test's root is built on: a red button in the window's top left corner, 20 units square,
// and a step that each press of it moves on by one.
struct stepper_t
{
  vui::input_source_t next;
  int step = 0;

  [[nodiscard]] vui::node_t button() const
  {
    return vui::box_t{.size = {20, 20}, .color = red, .events = next};
  }
  // The window, with its children at its top left.
  [[nodiscard]] vui::node_t stage(std::vector<vui::node_t> children) const
  {
    children.insert(children.begin(), button());
    return vui::box_t{.size = {300, 200}, .color = clear, .align_x = vui::align_t::start, .align_y = vui::align_t::start, .children = std::move(children)};
  }
  // The value of this step, the last one from then on.
  template <typename T>
  [[nodiscard]] T at(const std::vector<T> &values) const
  {
    return values[std::min<std::size_t>(std::size_t(step), values.size() - 1)];
  }
  template <typename T>
  [[nodiscard]] T at(std::initializer_list<T> values) const
  {
    return at(std::vector<T>(values));
  }

  vui::behaviour_t behave(vui::scope_t &)
  {
    auto presses = vui::subscribe<vui::press_event_t>(next);
    while (co_await presses)
      ++step;
  }
};

vio::task_t<void> press_next(vio::event_loop_t &loop, vui::window_t &window)
{
  click(window, {10, 10});
  co_await settle(loop);
}

// ---- a moved box runs its view again only for what has asked where it is

// An input source box whose view never asks where it is.
struct plain_t
{
  vui::input_source_t press;
  mutable int views = 0;
  vui::node_t view() const
  {
    ++views;
    return vui::box_t{.size = {30, 20}, .color = green, .events = press};
  }
};

// One whose view does.
struct reader_t
{
  vui::input_source_t press;
  mutable int views = 0;
  mutable vui::rect_t seen;
  vui::node_t view() const
  {
    ++views;
    seen = press.bounds();
    return vui::box_t{.size = {30, 20}, .color = blue, .events = press};
  }
};

struct moved_pair_t : stepper_t
{
  reader_t reader;
  plain_t plain;
  vui::node_t view() const
  {
    return stage({vui::at_t{.x = at({40.0f, 80.0f, 120.0f}), .y = 40, .children = {vui::row_t{.children = {vui::mount(reader), vui::mount(plain)}}}}});
  }
};
} // namespace

TEST_CASE("ui frame: a box that moves runs its view again only once something has asked where it is")
{
  moved_pair_t root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          // The reader ran again for the place its first layout gave it; the other did not.
          CHECK(root.reader.views == 2);
          CHECK(root.reader.seen == vui::rect_t{40, 40, 30, 20});
          CHECK(root.plain.views == 1);
          co_await press_next(loop, window);
          CHECK(root.reader.views == 3);
          CHECK(root.reader.seen == vui::rect_t{80, 40, 30, 20});
          CHECK(root.plain.views == 1);
          // Where it is was kept all the same, for whoever asks: from here on a move runs its view.
          CHECK(root.plain.press.bounds() == vui::rect_t{110, 40, 30, 20});
          CHECK(root.plain.press.laid_out() == vui::rect_t{110, 40, 30, 20});
          co_await press_next(loop, window);
          CHECK(root.reader.views == 4);
          CHECK(root.plain.views == 2);
          CHECK(root.plain.press.bounds() == vui::rect_t{150, 40, 30, 20});
        });
}

// ---- chunks a renderer keeps between frames (G114)

namespace
{
// A renderer that draws nothing. One that keeps chunks counts, as a real one does, the prims it
// would have had to be sent: those of the chunks it does not hold.
struct fake_renderer_t final : vui::internal::renderer_t
{
  bool keeps = true;
  bool fails = false;
  // The call of render() that fails, counted from 1, and every one after it; 0 for none.
  int fails_at = 0;
  // The call of render() that has nothing to draw into, counted from 1, as a window with no
  // drawable has: it draws nothing, says so, and can still draw; 0 for none.
  int passes_at = 0;
  bool shown = true;
  // Counts the frames it drew.
  int *renders = nullptr;
  int asked = 0;
  vui::internal::prim_store_t store;
  std::size_t last_sent = 0;

  bool render(const vui::display_list_t &list) override
  {
    ++asked;
    if (fails || (fails_at != 0 && asked >= fails_at))
      return false;
    shown = asked != passes_at;
    if (!shown)
      return true;
    last_sent = keeps ? store.plan(list).sent : list.prims.size();
    if (renders)
      ++*renders;
    return true;
  }
  [[nodiscard]] bool presented() const noexcept override
  {
    return shown;
  }
  [[nodiscard]] std::string describe() const override
  {
    return keeps ? "fake: keeps chunks" : "fake: keeps nothing";
  }
  [[nodiscard]] bool keeps_chunks() const noexcept override
  {
    return keeps;
  }
  [[nodiscard]] std::size_t sent() const noexcept override
  {
    return last_sent;
  }
};

// For as long as it lives a window's renderer is a fake one: the nth made is what `make(n)` gives.
struct fakes_t
{
  explicit fakes_t(std::function<std::unique_ptr<fake_renderer_t>(int)> make = [](int) { return std::make_unique<fake_renderer_t>(); })
  {
    vui::internal::set_renderer_source([make = std::move(make), made = 0](vui::window_t &) mutable -> std::unique_ptr<vui::internal::renderer_t> { return make(made++); });
  }
  fakes_t(const fakes_t &) = delete;
  fakes_t &operator=(const fakes_t &) = delete;
  ~fakes_t()
  {
    vui::internal::set_renderer_source({});
  }
};

// Six boxes in a row: with the threshold at four, a chunk of their own.
struct six_t
{
  mutable int views = 0;
  vui::node_t view() const
  {
    ++views;
    std::vector<vui::node_t> cells;
    for (int i = 0; i < 6; ++i)
      cells.push_back(vui::box_t{.size = {10, 10}, .color = green});
    return vui::row_t{.gap = 2, .children = std::move(cells)};
  }
};

// A blue box that grows at the first step, and the six, which move along at the second.
struct kept_scene_t : stepper_t
{
  six_t six;
  vui::node_t view() const
  {
    return stage({vui::at_t{.x = 40, .y = 0, .children = {vui::box_t{.size = {at({10, 30, 30}), 10}, .color = blue}}},
                  vui::at_t{.x = at({60.0f, 60.0f, 100.0f}), .y = 40, .children = {vui::mount(six)}}});
  }
};

// The frames of that scene, and how many there were when it had settled, after each of two
// presses, and after the window was then damaged.
struct kept_run_t
{
  frames_t frames;
  std::size_t settled = 0;
  std::size_t grown = 0;
  std::size_t moved = 0;
  std::size_t damaged = 0;
  int six_views = 0;
};

void run_kept_scene(kept_run_t &run)
{
  kept_scene_t root;
  drive(
    root, run.frames,
    [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
    {
      run.settled = run.frames.size();
      co_await press_next(loop, window);
      run.grown = run.frames.size();
      co_await press_next(loop, window);
      run.moved = run.frames.size();
      window.impl()->on_damage();
      co_await settle(loop);
      run.damaged = run.frames.size();
    },
    [](vui::run_config_t &config) { config.chunk_threshold = 4; });
  run.six_views = root.six.views;
}

bool same_prims(const std::vector<vui::prim_t> &a, const std::vector<vui::prim_t> &b)
{
  return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(vui::prim_t)) == 0);
}

// The id of the frame's chunk that has `prims` prims, or of the one that has not; 0 for none.
std::uint64_t chunk_of(const frame_seen_t &frame, std::size_t prims, bool has = true)
{
  for (const auto &[id, count] : frame.chunks)
  {
    if ((count == prims) == has)
      return id;
  }
  return 0;
}
} // namespace

TEST_CASE("ui frame: a renderer that keeps chunks is given them by id, and sent only the ones that changed")
{
  kept_run_t run;
  {
    fakes_t fakes;
    run_kept_scene(run);
  }
  const auto &frames = run.frames;
  REQUIRE(run.settled >= 1);
  REQUIRE(run.grown > run.settled);
  REQUIRE(run.moved > run.grown);
  REQUIRE(run.damaged > run.moved);
  CHECK(run.six_views == 1);

  // The prims stay in their chunks: the list's own array is empty, and every run names a chunk.
  const auto &settled = frames[run.settled - 1];
  CHECK(settled.prims.empty());
  REQUIRE(settled.chunks.size() == 2);
  const std::uint64_t six = chunk_of(settled, 6);
  const std::uint64_t rest = chunk_of(settled, 6, false);
  REQUIRE(six != 0);
  REQUIRE(rest != 0);
  CHECK(six != rest);
  std::size_t rest_prims = 0;
  for (const auto &[id, count] : settled.chunks)
    rest_prims += id == rest ? count : 0;
  for (const auto &each : settled.runs)
    CHECK(each.chunk != 0);
  CHECK(settled.stats.prims == settled.drawn.size());
  CHECK(settled.drawn.size() == 6 + rest_prims);
  // The first frame sent everything it drew.
  CHECK(frames[0].stats.sent == frames[0].drawn.size());

  // The blue box grew: its chunk is another, the six's is the one it was, and that is not sent.
  const auto &grown = frames[run.grown - 1];
  CHECK(chunk_of(grown, 6) == six);
  CHECK(chunk_of(grown, 6, false) != rest);
  std::size_t most = 0;
  for (std::size_t i = run.settled; i < run.grown; ++i)
    most = std::max(most, frames[i].stats.sent);
  CHECK(most == rest_prims);

  // The six moved: their chunk is still the one it was, drawn from another origin, and not sent.
  // Nor is the chunk they are a place in, which has the prims it had (G116).
  const auto &moved = frames[run.moved - 1];
  CHECK(chunk_of(moved, 6) == six);
  CHECK(chunk_of(moved, 6, false) == chunk_of(grown, 6, false));
  const auto origin = [](const frame_seen_t &frame)
  {
    for (const auto &each : frame.runs)
    {
      if (each.count == 6)
        return each.x;
    }
    return -1.0f;
  };
  CHECK(origin(grown) == 60);
  CHECK(origin(moved) == 100);
  for (std::size_t i = run.grown; i < run.moved; ++i)
    CHECK(frames[i].stats.sent == 0);

  // Drawn again with nothing changed: the same chunks, and nothing sent.
  for (std::size_t i = run.moved; i < run.damaged; ++i)
  {
    CHECK(frames[i].chunks == moved.chunks);
    CHECK(frames[i].stats.sent == 0);
    CHECK(frames[i].stats.prims == moved.drawn.size());
  }
}

TEST_CASE("ui frame: a frame draws the same prims whether the renderer keeps chunks or is sent them all")
{
  kept_run_t kept;
  {
    fakes_t fakes;
    run_kept_scene(kept);
  }
  // No renderer at all, as on the null backend: every prim in the list's own array.
  kept_run_t whole;
  run_kept_scene(whole);
  const std::pair<std::size_t, std::size_t> stages[] = {{kept.settled, whole.settled}, {kept.grown, whole.grown}, {kept.moved, whole.moved}, {kept.damaged, whole.damaged}};
  for (const auto &[with, without] : stages)
  {
    REQUIRE(with >= 1);
    REQUIRE(without >= 1);
    const auto &a = kept.frames[with - 1];
    const auto &b = whole.frames[without - 1];
    CHECK(b.chunks.empty());
    CHECK(b.prims.size() == b.drawn.size());
    CHECK(b.stats.sent == 0);
    CHECK(same_prims(a.drawn, b.drawn));
    CHECK(a.stats.prims == b.stats.prims);
    REQUIRE(a.runs.size() == b.runs.size());
    for (std::size_t i = 0; i < a.runs.size(); ++i)
    {
      CHECK(a.runs[i].count == b.runs[i].count);
      CHECK(a.runs[i].x == b.runs[i].x);
      CHECK(a.runs[i].y == b.runs[i].y);
      CHECK(a.runs[i].scale == b.runs[i].scale);
      CHECK(b.runs[i].chunk == 0);
    }
  }
}

TEST_CASE("ui frame: a renderer that takes over from one that failed is given the list its own way")
{
  for (const bool first_keeps : {false, true})
  {
    CAPTURE(first_keeps);
    kept_run_t run;
    {
      // The first fails at its first frame; the one that replaces it is the other kind.
      fakes_t fakes([first_keeps](int index)
                    {
                      auto renderer = std::make_unique<fake_renderer_t>();
                      renderer->keeps = (index == 0) == first_keeps;
                      renderer->fails = index == 0;
                      return renderer;
                    });
      run_kept_scene(run);
    }
    REQUIRE(run.settled >= 2);
    // The frame the first was given, and the one the second was: the same prims, the other way.
    const auto &before = run.frames[0];
    const auto &after = run.frames[run.settled - 1];
    CHECK(before.chunks.empty() == !first_keeps);
    CHECK(before.prims.empty() == first_keeps);
    CHECK(after.chunks.empty() == first_keeps);
    CHECK(after.prims.empty() == !first_keeps);
    CHECK(same_prims(before.drawn, after.drawn));
    CHECK(after.drawn.size() >= 7);
  }
}

// ---- the walk follows what changed, not the size of the tree (G115)

namespace
{
// A component that counts its views and the times it was started, and shows what it was given.
struct leaf_t
{
  struct props_t
  {
    int value = 0;
    bool operator==(const props_t &) const = default;
  } props;
  vui::input_source_t press;
  mutable int views = 0;
  int started = 0;
  int stopped = 0;

  vui::node_t view() const
  {
    ++views;
    return vui::box_t{.size = {4 + props.value, 4}, .color = green, .events = press};
  }

  vui::behaviour_t behave(vui::scope_t &scope)
  {
    ++started;
    struct stopped_t
    {
      int &count;
      ~stopped_t()
      {
        ++count;
      }
    } note{stopped};
    // A press runs its view again: a change of its own, from below whatever mounts it.
    auto presses = vui::subscribe<vui::press_event_t>(press);
    while (co_await presses)
      scope.invalidate();
  }
};

// Forty rows of fifty leaves, each row a component: 2,041 components with the stepper's root.
struct many_row_t
{
  std::vector<std::unique_ptr<leaf_t>> leaves;
  mutable int views = 0;
  many_row_t()
  {
    for (int i = 0; i < 50; ++i)
      leaves.push_back(std::make_unique<leaf_t>());
  }
  vui::node_t view() const
  {
    ++views;
    std::vector<vui::node_t> cells;
    for (const auto &leaf : leaves)
      cells.push_back(vui::mount(*leaf));
    return vui::row_t{.gap = 1, .children = std::move(cells)};
  }
};

struct many_t : stepper_t
{
  std::vector<std::unique_ptr<many_row_t>> rows;
  many_t()
  {
    for (int i = 0; i < 40; ++i)
      rows.push_back(std::make_unique<many_row_t>());
  }
  vui::node_t view() const
  {
    std::vector<vui::node_t> all;
    for (const auto &row : rows)
      all.push_back(vui::mount(*row));
    return stage({vui::at_t{.x = 30, .y = 0, .children = {vui::column_t{.gap = 1, .children = std::move(all)}}}});
  }
};
} // namespace

TEST_CASE("ui frame: a frame looks at the components that changed and what they mount, not at every one")
{
  many_t root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          // The first frame made them all.
          REQUIRE(!frames.empty());
          CHECK(frames[0].stats.components == 2041);
          CHECK(frames[0].stats.views_run == 2041);
          CHECK(frames[0].stats.visited == 2041);
          const std::size_t before = frames.size();
          // One leaf's view runs again: the fourth of the second row, pressed.
          click(window, {30 + 3 * 5 + 1, 5 + 1});
          co_await settle(loop);
          CHECK(root.rows[1]->leaves[3]->views == 2);
          CHECK(root.rows[1]->views == 1);
          std::size_t views = 0;
          std::size_t visited = 0;
          for (std::size_t i = before; i < frames.size(); ++i)
          {
            views += frames[i].stats.views_run;
            visited = std::max(visited, frames[i].stats.visited);
            CHECK(frames[i].stats.components == 2041);
          }
          CHECK(views == 1);
          CHECK(visited == 1);
          // The root's view runs again: it and the forty rows it mounts are looked at, no leaf.
          const std::size_t then = frames.size();
          co_await press_next(loop, window);
          views = 0;
          visited = 0;
          for (std::size_t i = then; i < frames.size(); ++i)
          {
            views += frames[i].stats.views_run;
            visited = std::max(visited, frames[i].stats.visited);
          }
          CHECK(views == 1);
          CHECK(visited == 41);
          CHECK(root.rows[0]->views == 1);
        });
}

namespace
{
// A box that mounts the leaf it is given to hold, if any.
struct holder_t
{
  struct props_t
  {
    const leaf_t *holds = nullptr;
    bool operator==(const props_t &) const = default;
  } props;
  mutable int views = 0;
  vui::node_t view() const
  {
    ++views;
    std::vector<vui::node_t> children;
    if (props.holds)
      children.push_back(vui::mount(*props.holds));
    return vui::box_t{.size = {40, 20}, .color = blue, .align_x = vui::align_t::start, .align_y = vui::align_t::start, .children = std::move(children)};
  }
};

// Two holders side by side, the first at x = 30 and the second at x = 80, and one leaf that each
// step gives to either, both or neither.
struct handed_t : stepper_t
{
  leaf_t leaf;
  holder_t first;
  holder_t second;
  std::vector<std::pair<bool, bool>> steps;
  // Whether a press of the stepper's button also has the leaf's view run again.
  bool with_leaf = false;
  vui::scope_t *leaf_scope = nullptr;

  vui::node_t view() const
  {
    const auto [a, b] = at(steps);
    return stage({vui::at_t{.x = 30, .y = 0, .children = {vui::mount(first, {.holds = a ? &leaf : nullptr})}}, vui::at_t{.x = 80, .y = 0, .children = {vui::mount(second, {.holds = b ? &leaf : nullptr})}}});
  }

  vui::behaviour_t behave(vui::scope_t &scope)
  {
    auto presses = vui::subscribe<vui::press_event_t>(next);
    while (co_await presses)
    {
      ++step;
      if (with_leaf)
        vui::invalidate(scope, leaf);
    }
  }
};

// Where the leaf's box is drawn: the left edges of the green prims.
std::vector<int> leaf_at(const frame_seen_t &frame)
{
  std::vector<int> xs;
  for (const auto &prim : frame.placed)
  {
    if (prim.fill.r == 0 && prim.fill.g == 1 && prim.fill.b == 0)
      xs.push_back(int(prim.x));
  }
  return xs;
}
} // namespace

TEST_CASE("ui frame: a component that one view stops mounting as another starts goes on as it was")
{
  handed_t root;
  root.steps = {{true, false}, {false, true}, {true, false}, {false, false}, {false, true}};
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          REQUIRE(!frames.empty());
          CHECK(root.leaf.started == 1);
          CHECK(leaf_at(frames.back()) == std::vector<int>{30});
          // From the first holder to the second: the first's view runs first and lets go of it,
          // and nothing mounts it until the second's has run.
          co_await press_next(loop, window);
          CHECK(leaf_at(frames.back()) == std::vector<int>{80});
          CHECK(frames.back().stats.components == 4);
          // And back: the first takes it while the second still has it.
          co_await press_next(loop, window);
          CHECK(leaf_at(frames.back()) == std::vector<int>{30});
          CHECK(root.leaf.started == 1);
          CHECK(root.leaf.stopped == 0);
          // Its view did not run for either: nothing of its own changed.
          CHECK(root.leaf.views == 1);
          // It still hears what is pressed where it is now.
          click(window, {31, 1});
          co_await settle(loop);
          CHECK(root.leaf.views == 2);
          // Mounted by neither it is gone, and mounted again it starts again.
          co_await press_next(loop, window);
          CHECK(leaf_at(frames.back()).empty());
          CHECK(frames.back().stats.components == 3);
          CHECK(root.leaf.stopped == 1);
          co_await press_next(loop, window);
          CHECK(leaf_at(frames.back()) == std::vector<int>{80});
          CHECK(root.leaf.started == 2);
          CHECK(root.leaf.stopped == 1);
          CHECK(root.leaf.views == 3);
        });
}

TEST_CASE("ui frame: a component that two views mount is one, and is there while either mounts it")
{
  handed_t root;
  root.steps = {{true, true}, {false, true}, {true, true}, {true, false}, {false, false}, {true, true}};
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          REQUIRE(!frames.empty());
          CHECK(frames.back().stats.components == 4);
          CHECK(root.leaf.started == 1);
          CHECK(root.leaf.views == 1);
          // The one that mounted it first lets go, then has it again, then the other lets go.
          for (int i = 0; i < 3; ++i)
          {
            co_await press_next(loop, window);
            CHECK(frames.back().stats.components == 4);
            CHECK(root.leaf.started == 1);
            CHECK(root.leaf.stopped == 0);
            CHECK(root.leaf.views == 1);
          }
          co_await press_next(loop, window);
          CHECK(frames.back().stats.components == 3);
          CHECK(root.leaf.stopped == 1);
          co_await press_next(loop, window);
          CHECK(frames.back().stats.components == 4);
          CHECK(root.leaf.started == 2);
          CHECK(root.leaf.views == 2);
        });
}

TEST_CASE("ui frame: a view that was to run does not when its component is no longer mounted, and does at once when another view still mounts it")
{
  SUBCASE("no longer mounted")
  {
    handed_t root;
    root.steps = {{true, false}, {false, false}, {false, true}};
    root.with_leaf = true;
    frames_t frames;
    drive(root, frames,
          [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
          {
            CHECK(root.leaf.views == 1);
            // The leaf is to run its view again, and in the same turn its holder stops mounting it.
            co_await press_next(loop, window);
            CHECK(root.leaf.views == 1);
            CHECK(root.leaf.stopped == 1);
            CHECK(frames.back().stats.components == 3);
            // Frames go on without it, and mounted again it is new.
            co_await press_next(loop, window);
            CHECK(root.leaf.started == 2);
            CHECK(root.leaf.views == 2);
            CHECK(leaf_at(frames.back()) == std::vector<int>{80});
          });
  }
  SUBCASE("mounted by another view too")
  {
    // The holder that mounted the leaf first is itself gone in the frame the leaf is to run its
    // view again; the other holder has the leaf still.
    struct root_t : stepper_t
    {
      leaf_t leaf;
      holder_t first;
      holder_t second;
      vui::node_t view() const
      {
        std::vector<vui::node_t> children;
        if (step == 0)
          children.push_back(vui::at_t{.x = 30, .y = 0, .children = {vui::mount(first, {.holds = &leaf})}});
        children.push_back(vui::at_t{.x = 80, .y = 0, .children = {vui::mount(second, {.holds = &leaf})}});
        return stage(std::move(children));
      }
      vui::behaviour_t behave(vui::scope_t &scope)
      {
        auto presses = vui::subscribe<vui::press_event_t>(next);
        while (co_await presses)
        {
          ++step;
          vui::invalidate(scope, leaf);
        }
      }
    } root;
    frames_t frames;
    drive(root, frames,
          [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
          {
            CHECK(root.leaf.views == 1);
            CHECK(frames.back().stats.components == 4);
            const std::size_t before = frames.size();
            co_await press_next(loop, window);
            CHECK(root.leaf.started == 1);
            CHECK(root.leaf.stopped == 0);
            // In the frame the first holder left: the root's view and the leaf's.
            bool found = false;
            for (std::size_t i = before; i < frames.size(); ++i)
            {
              if (frames[i].stats.components != 3 || found)
                continue;
              found = true;
              CHECK(frames[i].stats.views_run == 2);
              CHECK(root.leaf.views == 2);
            }
            CHECK(found);
          });
  }
}

namespace
{
// A component whose view asks for itself to be run again, a few times over: something shown as
// time goes, with no behaviour to wake it.
struct ticking_t
{
  mutable int views = 0;
  mutable vui::scope_t *scope = nullptr;
  int until = 4;
  vui::node_t view() const
  {
    ++views;
    if (scope && views < until)
      scope->invalidate();
    return vui::box_t{.size = {10 + views, 10}, .color = green};
  }
  vui::behaviour_t behave(vui::scope_t &own)
  {
    scope = &own;
    own.invalidate();
    auto presses = vui::subscribe<vui::press_event_t>(never);
    while (co_await presses)
    {
    }
  }
  vui::input_source_t never;
};

// One whose behaviour asks for its view once more as it ends.
struct parting_t
{
  mutable int views = 0;
  int parted = 0;
  vui::input_source_t never;
  vui::node_t view() const
  {
    ++views;
    return vui::box_t{.size = {10, 10}, .color = green};
  }
  vui::behaviour_t behave(vui::scope_t &scope)
  {
    auto presses = vui::subscribe<vui::press_event_t>(never);
    while (co_await presses)
    {
    }
    scope.invalidate();
    ++parted;
  }
};
} // namespace

TEST_CASE("ui frame: a view that asks to be run again as it runs has its turn in the next frame")
{
  struct root_t : stepper_t
  {
    ticking_t ticking;
    vui::node_t view() const
    {
      return stage({vui::at_t{.x = 30, .y = 0, .children = {vui::mount(ticking)}}});
    }
  } root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &) -> vio::task_t<void>
        {
          co_await settle(loop);
          CHECK(root.ticking.views == 4);
          // The first frame ran the root's view and its own; each later one its own, once.
          std::size_t ran = 0;
          for (std::size_t i = 0; i < frames.size(); ++i)
          {
            CHECK(frames[i].stats.views_run <= (i == 0 ? 2u : 1u));
            ran += frames[i].stats.views_run;
          }
          CHECK(ran == 5);
        });
}

TEST_CASE("ui frame: a behaviour that asks for its view as it ends, its component no longer mounted, is not given one")
{
  struct root_t : stepper_t
  {
    parting_t parting;
    vui::node_t view() const
    {
      std::vector<vui::node_t> children;
      if (step != 1)
        children.push_back(vui::at_t{.x = 30, .y = 0, .children = {vui::mount(parting)}});
      return stage(std::move(children));
    }
  } root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          CHECK(root.parting.views == 1);
          co_await press_next(loop, window);
          CHECK(root.parting.parted == 1);
          CHECK(root.parting.views == 1);
          CHECK(frames.back().stats.components == 1);
          // More frames, with what it was freed: nothing is left that names it.
          co_await press_next(loop, window);
          CHECK(root.parting.views == 2);
          co_await press_next(loop, window);
          CHECK(root.parting.parted == 1);
          CHECK(frames.back().stats.components == 2);
        });
}

TEST_CASE("ui frame: a view that was to run, whose parent gives it other props in the same frame, runs once")
{
  struct root_t : stepper_t
  {
    leaf_t leaf;
    vui::node_t view() const
    {
      return stage({vui::at_t{.x = 30, .y = 0, .children = {vui::mount(leaf, {.value = step})}}});
    }
  } root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          CHECK(root.leaf.views == 1);
          // The leaf asks for its view first, pressed, and then the root's step changes what the
          // root gives it: the leaf's turn comes after the root's.
          click(window, {31, 1});
          click(window, {10, 10});
          co_await settle(loop);
          CHECK(root.step == 1);
          CHECK(root.leaf.props.value == 1);
          CHECK(root.leaf.views == 2);
          std::size_t ran = 0;
          for (std::size_t i = 1; i < frames.size(); ++i)
            ran += frames[i].stats.views_run;
          CHECK(ran == 2);
        });
}

namespace
{
// A box as wide as it is told to be, which is told by whoever changes `width` and asks for its view.
struct wide_t
{
  int width = 10;
  mutable int views = 0;
  vui::scope_t *scope = nullptr;
  vui::input_source_t never;
  vui::node_t view() const
  {
    ++views;
    return vui::box_t{.size = {width, 10}, .color = blue};
  }
  vui::behaviour_t behave(vui::scope_t &own)
  {
    scope = &own;
    auto presses = vui::subscribe<vui::press_event_t>(never);
    while (co_await presses)
    {
    }
  }
};

// A lazy child whose view, as it runs, asks for the view of a component that is not below it.
struct poking_t
{
  wide_t *other = nullptr;
  mutable int told = 10;
  mutable int views = 0;
  vui::node_t view() const
  {
    ++views;
    if (other->scope && other->width != told)
    {
      told = other->width;
      other->scope->invalidate();
    }
    return vui::box_t{.size = {10, 10}, .color = green};
  }
};

std::vector<int> blue_widths(const frame_seen_t &frame)
{
  std::vector<int> widths;
  for (const auto &prim : frame.placed)
  {
    if (prim.fill.r == 0 && prim.fill.g == 0 && prim.fill.b == 1)
      widths.push_back(int(prim.width));
  }
  return widths;
}
} // namespace

TEST_CASE("ui frame: a view asked for while a lazy child is made, of a component that is not below it, runs in the next frame")
{
  struct root_t : stepper_t
  {
    wide_t wide;
    poking_t poking;
    root_t()
    {
      poking.other = &wide;
    }
    vui::node_t view() const
    {
      // The lazy child first, so that what it asks for is drawn after it in the same frame.
      return stage({vui::at_t{.x = 30, .y = 0, .children = {vui::mount(poking).lazy({10, 10})}}, vui::at_t{.x = 60, .y = 0, .children = {vui::mount(wide)}}});
    }
    vui::behaviour_t behave(vui::scope_t &scope)
    {
      auto presses = vui::subscribe<vui::press_event_t>(next);
      while (co_await presses)
      {
        ++step;
        wide.width = 20;
        vui::invalidate(scope, poking);
      }
    }
  } root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          CHECK(blue_widths(frames.back()) == std::vector<int>{10});
          CHECK(root.wide.views == 1);
          const std::size_t before = frames.size();
          co_await press_next(loop, window);
          CHECK(root.poking.views == 2);
          CHECK(root.wide.views == 2);
          // The frame that made the lazy child again drew the other as it was laid out, and the
          // next one as it is now.
          REQUIRE(frames.size() >= before + 2);
          CHECK(blue_widths(frames[before]) == std::vector<int>{10});
          CHECK(frames[before].stats.views_run == 2);
          CHECK(blue_widths(frames[before + 1]) == std::vector<int>{20});
          CHECK(frames[before + 1].stats.views_run == 1);
          CHECK(blue_widths(frames.back()) == std::vector<int>{20});
        });
}

namespace
{
// A window's root that mounts a leaf while it is told to.
struct keeper_t
{
  const leaf_t *leaf = nullptr;
  bool holds = false;
  mutable int views = 0;
  vui::scope_t *scope = nullptr;
  vui::input_source_t never;
  vui::node_t view() const
  {
    ++views;
    std::vector<vui::node_t> children;
    if (holds)
      children.push_back(vui::mount(*leaf));
    return vui::box_t{.size = {300, 200}, .color = clear, .align_x = vui::align_t::start, .align_y = vui::align_t::start, .children = std::move(children)};
  }
  vui::behaviour_t behave(vui::scope_t &own)
  {
    scope = &own;
    auto presses = vui::subscribe<vui::press_event_t>(never);
    while (co_await presses)
    {
    }
  }
};
} // namespace

TEST_CASE("ui frame: a component taken into a window that does not mount it ends there, and is made anew where it is mounted still")
{
  leaf_t leaf;
  keeper_t first{.leaf = &leaf, .holds = true};
  keeper_t second{.leaf = &leaf};
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, leaf_t &leaf, keeper_t &first, keeper_t &second) -> vio::task_t<void>
               {
                 vui::display_config_t display_config;
                 display_config.backend = "null";
                 display_config.frame_interval_ns = std::chrono::nanoseconds(2ms).count();
                 auto display = vui::display_t::open(loop, display_config);
                 REQUIRE(display.has_value());
                 {
                   auto one = vui::window_t::create(*display, {.size = {300, 200}});
                   auto two = vui::window_t::create(*display, {.size = {300, 200}});
                   // How many green prims each window's last frame drew: the leaf's box.
                   int in_one = -1;
                   int in_two = -1;
                   const auto counting = [](int &count)
                   {
                     vui::run_config_t config;
                     config.on_display_list = [&count](const vui::display_list_t &list)
                     {
                       count = 0;
                       for (const auto &run : list.runs)
                       {
                         for (const auto &prim : vui::run_prims(list, run))
                           count += prim.fill.g == 1 && prim.fill.r == 0 ? 1 : 0;
                       }
                     };
                     return config;
                   };
                   auto running_one = vui::run(*one, first, counting(in_one));
                   auto running_two = vui::run(*two, second, counting(in_two));
                   co_await settle(loop);
                   REQUIRE(first.scope != nullptr);
                   REQUIRE(second.scope != nullptr);
                   auto &from = vui::detail::scope_runtime(*first.scope);
                   auto &to = vui::detail::scope_runtime(*second.scope);
                   CHECK(leaf.started == 1);
                   CHECK(in_one == 1);
                   CHECK(in_two == 0);

                   // Taken, with no view in the second window to mount it: it ends there. The
                   // first window's view did not run and mounts it still, so it starts again there.
                   REQUIRE(vui::internal::runtime_adopt(to, from, vui::mount(leaf), {}));
                   co_await settle(loop);
                   CHECK(leaf.stopped == 1);
                   CHECK(leaf.started == 2);
                   CHECK(first.views == 1);
                   CHECK(second.views == 1);
                   CHECK(in_one == 1);
                   CHECK(in_two == 0);

                   // Taken as the views change hands: it goes on as it was, in the second window.
                   REQUIRE(vui::internal::runtime_adopt(to, from, vui::mount(leaf), {}));
                   first.holds = false;
                   second.holds = true;
                   first.scope->invalidate();
                   second.scope->invalidate();
                   co_await settle(loop);
                   CHECK(leaf.stopped == 1);
                   CHECK(leaf.started == 2);
                   CHECK(in_one == 0);
                   CHECK(in_two == 1);
                   // And it hears the second window.
                   const int views = leaf.views;
                   click(*two, {1, 1});
                   co_await settle(loop);
                   CHECK(leaf.views == views + 1);

                   one->close();
                   two->close();
                   co_await std::move(running_one);
                   co_await std::move(running_two);
                 }
                 loop.stop();
               }(loop, leaf, first, second));
  CHECK(leaf.stopped == 2);
}

TEST_CASE("ui frame: a view that mounts 20,000 components runs again for less than it took to make them")
{
  struct root_t : stepper_t
  {
    std::vector<std::unique_ptr<leaf_t>> leaves;
    root_t()
    {
      for (int i = 0; i < 20000; ++i)
        leaves.push_back(std::make_unique<leaf_t>());
    }
    vui::node_t view() const
    {
      std::vector<vui::node_t> all;
      all.reserve(leaves.size());
      for (const auto &leaf : leaves)
        all.push_back(vui::mount(*leaf));
      return stage({vui::at_t{.x = 30, .y = 0, .children = {vui::column_t{.children = std::move(all)}}}});
    }
  } root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          REQUIRE(!frames.empty());
          CHECK(frames[0].stats.components == 20001);
          CHECK(frames[0].stats.views_run == 20001);
          const auto made = frames[0].stats.views;
          const std::size_t before = frames.size();
          co_await press_next(loop, window);
          co_await settle(loop);
          // Its view ran, and every mount of it was looked at: once each, not once for each other.
          std::size_t ran = 0;
          std::chrono::nanoseconds again{0};
          for (std::size_t i = before; i < frames.size(); ++i)
          {
            ran += frames[i].stats.views_run;
            again = std::max(again, frames[i].stats.views);
            CHECK(frames[i].stats.visited <= 20001);
          }
          CHECK(ran == 1);
          CHECK(again < made);
          MESSAGE("made in " << std::chrono::duration<double, std::milli>(made).count() << " ms, run again in " << std::chrono::duration<double, std::milli>(again).count() << " ms");
          CHECK(root.leaves[0]->started == 1);
          CHECK(root.leaves[19999]->views == 1);
        });
}

// ---- a chunk is kept in pages, and what is drawn is what draws on the view (G116)

namespace
{
// A row of eight boxes, 3 units square, in the colour it is given.
struct strip_t
{
  struct props_t
  {
    int colour = 0;
    int boxes = 8;
    // Nothing of what it shows: another value runs its view again, to make what it made.
    int again = 0;
    bool operator==(const props_t &) const = default;
  } props;
  mutable int views = 0;
  vui::node_t view() const
  {
    ++views;
    std::vector<vui::node_t> cells;
    for (int i = 0; i < props.boxes; ++i)
      cells.push_back(vui::box_t{.size = {3, 3}, .color = {0.5f, float(props.colour) / 8, float(i) / 16, 1}});
    return vui::row_t{.gap = 1, .children = std::move(cells)};
  }
};

// A strip at half its size, in a box of a row's height: a chunk of its own for its scale, inside
// a component that holds none.
struct wrapped_t
{
  struct props_t
  {
    int colour = 0;
    bool operator==(const props_t &) const = default;
  } props;
  strip_t inner;
  vui::node_t view() const
  {
    return vui::box_t{.size = {40, 3}, .color = clear, .align_x = vui::align_t::start, .align_y = vui::align_t::start, .children = {vui::mount(inner, {.colour = props.colour}).scaled(0.5f)}};
  }
};

// Sixty such rows in a column at x = 30, all in one chunk: a row is too few prims for one of its
// own. Each step gives one row a colour of its own, which it keeps, and may move the column up.
struct strips_t : stepper_t
{
  std::vector<std::unique_ptr<strip_t>> rows;
  std::vector<std::unique_ptr<wrapped_t>> wrapped;
  // The row whose colour is the step's, and how far up the column is, for each step.
  std::vector<int> hot{-1};
  std::vector<float> up{0};
  // How many boxes a row has, and how many rows there are besides the ones it began with.
  std::vector<int> boxes{8};
  std::vector<int> more{0};
  // The step from which the fifth row is given another `again`.
  int again_from = 1000;
  // Each row a wrapped_t.
  bool wrap = false;
  int count = 0;
  explicit strips_t(int count_ = 60) : count(count_)
  {
    for (int i = 0; i < count + 4; ++i)
    {
      rows.push_back(std::make_unique<strip_t>());
      wrapped.push_back(std::make_unique<wrapped_t>());
    }
  }
  vui::node_t view() const
  {
    std::vector<vui::node_t> all;
    const std::size_t shown = std::size_t(count + at(more));
    for (std::size_t i = 0; i < shown; ++i)
    {
      int colour = 0;
      for (int s = 1; s <= step && s < int(hot.size()); ++s)
        colour = hot[std::size_t(s)] == int(i) ? 1 + int(i) % 7 : colour;
      if (wrap)
        all.push_back(vui::mount(*wrapped[i], {.colour = colour}));
      else
        all.push_back(vui::mount(*rows[i], {.colour = colour, .boxes = at(boxes), .again = i == 5 && step >= again_from ? 1 : 0}));
    }
    return stage({vui::at_t{.x = 30, .y = -at(up), .children = {vui::column_t{.children = std::move(all)}}}});
  }
};

// The ids of a frame's chunks, each with how many prims it has.
std::vector<std::pair<std::uint64_t, std::size_t>> pages_of(const frame_seen_t &frame)
{
  auto pages = frame.chunks;
  std::sort(pages.begin(), pages.end());
  return pages;
}

std::size_t not_in(const std::vector<std::pair<std::uint64_t, std::size_t>> &pages, const std::vector<std::pair<std::uint64_t, std::size_t>> &of)
{
  std::size_t count = 0;
  for (const auto &page : pages)
    count += std::find(of.begin(), of.end(), page) == of.end() ? 1 : 0;
  return count;
}
} // namespace

TEST_CASE("ui frame: a chunk is kept in pages, and a change sends the page it is in")
{
  strips_t root;
  root.hot = {-1, 17, 17, 42, 42};
  root.again_from = 4;
  root.more = {0, 0, 0, 0, 0, 1};
  frames_t frames;
  {
    fakes_t fakes;
    drive(
      root, frames,
      [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
      {
        REQUIRE(!frames.empty());
        // 480 prims of the rows and the stage's own: one chunk, as no row holds one, in pages.
        const auto first = pages_of(frames.back());
        CHECK(frames.back().stats.prims >= 481);
        CHECK(first.size() >= 10);
        for (const auto &[id, prims] : first)
          CHECK(prims <= 48);
        CHECK(frames[0].stats.sent == frames[0].drawn.size());

        // One row is another colour: one page is another, and that page is what is sent.
        std::size_t before = frames.size();
        co_await press_next(loop, window);
        const auto second = pages_of(frames.back());
        CHECK(second.size() == first.size());
        CHECK(not_in(second, first) == 1);
        std::size_t sent = 0;
        for (std::size_t i = before; i < frames.size(); ++i)
          sent += frames[i].stats.sent;
        CHECK(sent >= 8);
        CHECK(sent <= 48);
        CHECK(root.rows[17]->views == 2);
        CHECK(root.rows[16]->views == 1);

        // The root's view runs again and makes what it made: no page is another, nothing is sent.
        before = frames.size();
        co_await press_next(loop, window);
        CHECK(pages_of(frames.back()) == second);
        for (std::size_t i = before; i < frames.size(); ++i)
          CHECK(frames[i].stats.sent == 0);

        // Another row, in another page.
        before = frames.size();
        co_await press_next(loop, window);
        const auto fourth = pages_of(frames.back());
        CHECK(not_in(fourth, second) == 1);
        sent = 0;
        for (std::size_t i = before; i < frames.size(); ++i)
          sent += frames[i].stats.sent;
        CHECK(sent <= 48);

        // A row's view runs again and makes what it made: its page is flattened again to what it
        // was, and is the page it was.
        before = frames.size();
        co_await press_next(loop, window);
        CHECK(root.rows[5]->views == 2);
        CHECK(pages_of(frames.back()) == fourth);
        for (std::size_t i = before; i < frames.size(); ++i)
          CHECK(frames[i].stats.sent == 0);

        // A row more at the end: the pages before it are the pages they were.
        before = frames.size();
        co_await press_next(loop, window);
        CHECK(root.rows[60]->views == 1);
        const auto sixth = pages_of(frames.back());
        CHECK(not_in(sixth, fourth) == 1);
        CHECK(not_in(fourth, sixth) <= 1);
        sent = 0;
        for (std::size_t i = before; i < frames.size(); ++i)
          sent += frames[i].stats.sent;
        CHECK(sent >= 8);
        CHECK(sent <= 48);
      },
      [](vui::run_config_t &config) { config.chunk_page = 32; });
  }
}

TEST_CASE("ui frame: what changes out of view is not flattened or sent until it is in view")
{
  // The rows in the root's chunk; each with a chunk of its own; and each a component that holds
  // none, with a chunk below it.
  for (const int kind : {0, 1, 2})
  {
    CAPTURE(kind);
    // 200 rows, 600 units of them in a window of 200. Drawn once 400 units along, with row 150
    // in view, then from the top, where that row is far below the window; there it changes.
    strips_t root(200);
    root.wrap = kind == 2;
    root.hot = {-1, -1, 150, 150};
    root.up = {400, 0, 0, 400};
    const auto &changed = kind == 2 ? root.wrapped[150]->inner : *root.rows[150];
    frames_t frames;
    {
      fakes_t fakes;
      drive(
        root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          REQUIRE(!frames.empty());
          // Pages out of the window are not drawn, and so not sent.
          const std::size_t all = 200 * 8;
          CHECK(frames.back().stats.prims < all / 2);
          CHECK(frames.back().stats.prims >= 66 * 8);
          const auto first = pages_of(frames.back());
          co_await press_next(loop, window);
          CHECK(frames.back().stats.prims < all / 2);
          std::size_t before = frames.size();
          co_await press_next(loop, window);
          CHECK(changed.views == 2);
          for (std::size_t i = before; i < frames.size(); ++i)
            CHECK(frames[i].stats.sent == 0);
          // Up by 400 again, row 150 is at 50 in the window, in the colour it was given, which is
          // 1 + 150 % 7. What is drawn is flattened again, as it was moved and moved back, and to
          // what it was: the page that changed is another, and so is the page with the stage's
          // own box, which is as tall as what is in it and was drawn in between. (All of it is
          // sent: a renderer keeps what it draws.)
          before = frames.size();
          co_await press_next(loop, window);
          std::size_t found = 0;
          std::size_t old = 0;
          for (const auto &prim : frames.back().placed)
          {
            if (prim.y != 50 || prim.x < 30 || prim.fill.r != 0.5f)
              continue;
            found += prim.fill.g == 4.0f / 8 ? 1 : 0;
            old += prim.fill.g == 0 ? 1 : 0;
          }
          CHECK(found == 8);
          CHECK(old == 0);
          std::size_t sent = 0;
          for (std::size_t i = before; i < frames.size(); ++i)
            sent += frames[i].stats.sent;
          CHECK(sent >= 8);
          CHECK(sent < all);
          CHECK(not_in(pages_of(frames.back()), first) == 2);
        },
        [kind](vui::run_config_t &config)
        {
          config.chunk_page = 32;
          if (kind == 1)
            config.chunk_threshold = 4;
        });
    }
  }
}

namespace
{
// A box with a wide shadow, and a holder of its own when chunks are small enough.
struct shadowed_t
{
  vui::node_t view() const
  {
    return vui::box_t{.size = {20, 20}, .color = green, .shadow = {.blur = 50, .color = {0, 0, 0, 1}}};
  }
};
} // namespace

TEST_CASE("ui frame: a shadow that reaches into the window is drawn, however far out its box is")
{
  struct root_t : stepper_t
  {
    shadowed_t shadowed;
    vui::node_t view() const
    {
      // 100 units past the right edge: its shadow's tail, three times its blur, is 50 units in.
      // Then 200 past, where nothing of it is.
      return stage({vui::at_t{.x = at({400.0f, 500.0f}), .y = 80, .children = {vui::mount(shadowed)}}});
    }
  } root;
  frames_t frames;
  drive(
    root, frames,
    [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
    {
      REQUIRE(!frames.empty());
      const auto shadows = [](const frame_seen_t &frame)
      {
        std::size_t count = 0;
        for (const auto &prim : frame.placed)
          count += prim.blur > 0 ? 1 : 0;
        return count;
      };
      CHECK(shadows(frames.back()) == 1);
      co_await press_next(loop, window);
      CHECK(shadows(frames.back()) == 0);
    },
    [](vui::run_config_t &config) { config.chunk_threshold = 2; });
}

TEST_CASE("ui frame: text that begins out of the window is drawn where it is in it")
{
  struct label_t
  {
    vui::node_t view() const
    {
      return vui::text_t{.text = "a line of text some way longer than its beginning", .size = 12};
    }
  };
  struct root_t : stepper_t
  {
    label_t left;
    label_t above;
    label_t gone;
    vui::node_t view() const
    {
      // Each a chunk of its own, of glyphs only: one that begins 60 units left of the window,
      // one a few units above it, and one that ends left of it.
      return stage({vui::at_t{.x = -60, .y = 100, .children = {vui::mount(left)}}, vui::at_t{.x = 100, .y = -6, .children = {vui::mount(above)}}, vui::at_t{.x = -900, .y = 150, .children = {vui::mount(gone)}}});
    }
  } root;
  frames_t frames;
  drive(
    root, frames,
    [&](vio::event_loop_t &loop, vui::window_t &) -> vio::task_t<void>
    {
      co_await settle(loop);
      REQUIRE(!frames.empty());
      std::size_t left = 0;
      std::size_t above = 0;
      std::size_t gone = 0;
      for (const auto &prim : frames.back().placed)
      {
        if (prim.kind != vui::prim_kind_t::coverage)
          continue;
        left += prim.y == 100 ? 1 : 0;
        above += prim.y == -6 ? 1 : 0;
        gone += prim.y == 150 ? 1 : 0;
      }
      CHECK(left > 20);
      CHECK(above > 20);
      CHECK(gone == 0);
    },
    [](vui::run_config_t &config) { config.chunk_threshold = 2; });
}

TEST_CASE("ui frame: a line and a filled area that begin out of the window are drawn where they reach into it")
{
  struct thick_t
  {
    vui::node_t view() const
    {
      // Along its own top edge and 12 units wide, so 6 to either side of it.
      return vui::polyline_t{.size = {200, 10}, .points = {{0, 0}, {60, 0}, {130, 0}, {200, 0}}, .width = 12, .color = green};
    }
  };
  struct filled_t
  {
    vui::node_t view() const
    {
      // No line, and what is below it filled: a stretch of 40 units and then one of 80.
      return vui::polyline_t{.size = {120, 40}, .points = {{0, 10}, {40, 10}, {120, 10}}, .width = 0, .fill = green};
    }
  };
  struct root_t : stepper_t
  {
    thick_t thick;
    filled_t filled;
    vui::node_t view() const
    {
      // Each a chunk of its own. The line runs 4 units above the window, so 2 units of its width
      // are in it; then 60 above, and nothing of it is. Both stretches of the area begin left of
      // the window and the second ends 30 units in; then all of it is 500 to the left.
      return stage({vui::at_t{.x = 50, .y = at({-4.0f, -60.0f}), .children = {vui::mount(thick)}}, vui::at_t{.x = at({-90.0f, -500.0f}), .y = 100, .children = {vui::mount(filled)}}});
    }
  } root;
  frames_t frames;
  drive(
    root, frames,
    [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
    {
      REQUIRE(!frames.empty());
      const auto count = [](const frame_seen_t &frame, vui::prim_kind_t kind)
      {
        std::size_t found = 0;
        for (const auto &prim : frame.placed)
          found += prim.kind == kind ? 1 : 0;
        return found;
      };
      CHECK(count(frames.back(), vui::prim_kind_t::segment) >= 3);
      CHECK(count(frames.back(), vui::prim_kind_t::area) == 2);
      co_await press_next(loop, window);
      CHECK(count(frames.back(), vui::prim_kind_t::segment) == 0);
      CHECK(count(frames.back(), vui::prim_kind_t::area) == 0);
    },
    [](vui::run_config_t &config) { config.chunk_threshold = 2; });
}

TEST_CASE("ui frame: what a page draws before a clipping box opens is drawn, though the clipping box is out of the window")
{
  struct root_t : stepper_t
  {
    vui::node_t view() const
    {
      // A green box in the window, and after it a clipping box below the window with rows enough
      // in it that the page the green box is in ends inside the clip. That clip cuts the rows and
      // not what came before them.
      std::vector<vui::node_t> rows;
      for (int i = 0; i < 40; ++i)
        rows.push_back(vui::box_t{.size = {50, 4}, .color = blue});
      return stage({vui::at_t{.x = 100, .y = 50, .children = {vui::box_t{.size = {20, 20}, .color = green}}},
                    vui::at_t{.x = 100, .y = 400, .children = {vui::box_t{.size = {60, 30}, .color = clear, .clip = true, .children = {vui::column_t{.children = std::move(rows)}}}}}});
    }
  } root;
  frames_t frames;
  drive(
    root, frames,
    [&](vio::event_loop_t &loop, vui::window_t &) -> vio::task_t<void>
    {
      co_await settle(loop);
      REQUIRE(!frames.empty());
      std::size_t boxes = 0;
      std::size_t buttons = 0;
      for (const auto &prim : frames.back().placed)
      {
        boxes += prim.x == 100 && prim.y == 50 && prim.width == 20 ? 1 : 0;
        buttons += prim.x == 0 && prim.y == 0 && prim.width == 20 ? 1 : 0;
      }
      CHECK(boxes == 1);
      CHECK(buttons == 1);
    },
    [](vui::run_config_t &config) { config.chunk_page = 8; });
}

TEST_CASE("ui frame: a chunk cut away by a clipping box is not drawn, though it is inside the window")
{
  struct root_t : stepper_t
  {
    strip_t above;
    strip_t below;
    vui::node_t view() const
    {
      // A clipping box 40 high at y = 50, with one strip at its top and one 60 below that, out of
      // it and well inside the window. The second step brings the lower one up into it.
      return stage({vui::at_t{.x = 30, .y = 50, .children = {vui::box_t{.size = {60, 40}, .color = clear, .align_x = vui::align_t::start, .align_y = vui::align_t::start, .clip = true,
                                                                         .children = {vui::at_t{.y = at({0.0f, -40.0f}), .children = {vui::mount(above)}}, vui::at_t{.y = at({60.0f, 20.0f}), .children = {vui::mount(below, {.colour = 4})}}}}}}});
    }
  } root;
  frames_t frames;
  drive(
    root, frames,
    [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
    {
      REQUIRE(!frames.empty());
      const auto strips = [](const frame_seen_t &frame, float green_of)
      {
        std::size_t count = 0;
        for (const auto &prim : frame.placed)
          count += prim.fill.r == 0.5f && prim.fill.g == green_of ? 1 : 0;
        return count;
      };
      CHECK(strips(frames.back(), 0) == 8);
      CHECK(strips(frames.back(), 0.5f) == 0);
      co_await press_next(loop, window);
      CHECK(strips(frames.back(), 0) == 0);
      CHECK(strips(frames.back(), 0.5f) == 8);
    },
    [](vui::run_config_t &config) { config.chunk_threshold = 4; });
}

namespace
{
// ---- what is drawn in a window is what would be drawn there if nothing were left out

// A row of the scene: some boxes, and now and then a label.
struct line_t
{
  struct props_t
  {
    int colour = 0;
    int boxes = 6;
    bool label = false;
    bool operator==(const props_t &) const = default;
  } props;
  vui::node_t view() const
  {
    std::vector<vui::node_t> cells;
    for (int i = 0; i < props.boxes; ++i)
      cells.push_back(vui::box_t{.size = {5, 3}, .color = {0.25f, float(props.colour % 16) / 16, float(i) / 16, 1}});
    if (props.label)
      cells.push_back(vui::text_t{.text = "row", .size = 8});
    return vui::row_t{.gap = 1, .children = std::move(cells)};
  }
};

// A component large enough for a chunk of its own: a grid of boxes.
struct block_t
{
  struct props_t
  {
    int hot = -1;
    bool operator==(const props_t &) const = default;
  } props;
  vui::node_t view() const
  {
    std::vector<vui::node_t> rows;
    for (int y = 0; y < 30; ++y)
    {
      std::vector<vui::node_t> cells;
      for (int x = 0; x < 30; ++x)
        cells.push_back(vui::box_t{.size = {4, 4}, .color = {0.75f, y * 30 + x == props.hot ? 1.0f : 0.0f, float(x) / 32, 1}});
      rows.push_back(vui::row_t{.gap = 1, .children = std::move(cells)});
    }
    return vui::column_t{.gap = 1, .children = std::move(rows)};
  }
};

// What a lazy row shows, with a shadow that spreads past its stated size.
struct late_t
{
  int number = 0;
  vui::node_t view() const
  {
    return vui::box_t{.size = {40, 16}, .color = {0.1f, 0.9f, float(number % 16) / 16, 1}, .shadow = {.blur = 4, .color = {0, 0, 0, 1}}};
  }
};

struct scene_step_t
{
  float scroll = 0;
  float clip_scroll = 0;
  float lazy_scroll = 0;
  float dx = 0;
  float dy = 0;
  int hot_block = -1;
};

// Everything at once, most of it out of a window of 300 by 200: a long column of rows that are
// too small for chunks of their own, rows inside a clipping box, a block with its own chunk half
// out of the window, a scaled child, lazy rows, a wide shadow, and text. Drawn `offset` in.
struct scene_t
{
  vui::input_source_t next;
  int step = 0;
  float offset = 0;
  vui::extent_t window{300, 200};
  std::vector<std::unique_ptr<line_t>> lines;
  // What each line is given: changed by the steps, as is how many there are.
  std::vector<line_t::props_t> given;
  std::vector<std::unique_ptr<line_t>> clipped;
  block_t block;
  line_t scaled;
  std::vector<std::unique_ptr<late_t>> late;
  std::vector<scene_step_t> steps;

  scene_t()
  {
    for (int i = 0; i < 140; ++i)
    {
      lines.push_back(std::make_unique<line_t>());
      given.push_back({.colour = i, .boxes = 4 + i % 4, .label = i % 9 == 0});
    }
    for (int i = 0; i < 40; ++i)
      clipped.push_back(std::make_unique<line_t>());
    for (int i = 0; i < 30; ++i)
    {
      late.push_back(std::make_unique<late_t>());
      late.back()->number = i;
    }
    steps.resize(15);
    steps[1].scroll = 150;
    steps[2] = steps[1];
    steps[3] = steps[2];
    steps[4] = {};
    steps[5].scroll = 330;
    steps[6] = steps[5];
    steps[7] = steps[6];
    steps[8] = steps[7];
    steps[8].clip_scroll = 50;
    steps[9] = steps[8];
    steps[9].hot_block = 31;
    steps[10] = steps[9];
    steps[11] = steps[10];
    steps[11].lazy_scroll = 200;
    steps[12] = steps[11];
    steps[12].dx = -40;
    steps[12].dy = 10;
    // The block changes while it is out of view, above the window, and is then brought back.
    steps[13].scroll = 600;
    steps[13].hot_block = 62;
    steps[14].hot_block = 62;
  }

  // What a step changes besides where things are.
  void apply(int now)
  {
    if (now == 2)
      given[40].colour = 99;
    if (now == 3)
      given[120].colour = 77;
    if (now == 6)
    {
      lines.insert(lines.begin() + 3, std::make_unique<line_t>());
      given.insert(given.begin() + 3, {.colour = 5, .boxes = 7, .label = true});
    }
    if (now == 7)
    {
      lines.erase(lines.begin() + 60, lines.begin() + 70);
      given.erase(given.begin() + 60, given.begin() + 70);
    }
    if (now == 10)
    {
      given[100].boxes = 12;
      given[101].label = !given[101].label;
    }
  }

  vui::node_t view() const
  {
    const auto &now = steps[std::min<std::size_t>(std::size_t(step), steps.size() - 1)];
    std::vector<vui::node_t> column;
    for (std::size_t i = 0; i < lines.size(); ++i)
      column.push_back(vui::mount(*lines[i], given[i]));
    std::vector<vui::node_t> inside;
    for (std::size_t i = 0; i < clipped.size(); ++i)
      inside.push_back(vui::mount(*clipped[i], {.colour = int(i) + 3, .boxes = 5}));
    std::vector<vui::node_t> lazy;
    for (const auto &each : late)
      lazy.push_back(vui::mount(*each).lazy({40, 20}));
    std::vector<vui::node_t> all;
    all.push_back(vui::box_t{.size = {20, 20}, .color = red, .events = next});
    all.push_back(vui::at_t{.x = 30, .y = -now.scroll, .children = {vui::column_t{.gap = 1, .children = std::move(column)}}});
    all.push_back(vui::at_t{.x = 100, .y = 30, .children = {vui::box_t{.size = {50, 80}, .color = {0.2f, 0.2f, 0.2f, 1}, .align_x = vui::align_t::start, .align_y = vui::align_t::start, .clip = true,
                                                                     .children = {vui::at_t{.y = -now.clip_scroll, .children = {vui::column_t{.gap = 1, .children = std::move(inside)}}}}}}});
    all.push_back(vui::at_t{.x = 160, .y = 120 - now.scroll / 2, .children = {vui::mount(block, {.hot = now.hot_block})}});
    all.push_back(vui::at_t{.x = 100, .y = 150, .children = {vui::mount(scaled, {.colour = 9, .boxes = 9, .label = true}).scaled(2.5f)}});
    all.push_back(vui::at_t{.x = 250, .y = -now.lazy_scroll, .children = {vui::column_t{.children = std::move(lazy)}}});
    all.push_back(vui::at_t{.x = 330, .y = 60, .children = {vui::box_t{.size = {10, 10}, .color = blue, .shadow = {.blur = 20, .color = {0, 0, 0, 1}}}}});
    all.push_back(vui::at_t{.x = -30, .y = 190, .children = {vui::text_t{.text = "a label that begins out of view", .size = 10}}});
    return vui::box_t{.size = window,
                      .color = clear,
                      .align_x = vui::align_t::start,
                      .align_y = vui::align_t::start,
                      .children = {vui::at_t{.x = offset + now.dx, .y = offset + now.dy, .children = std::move(all)}}};
  }

  vui::behaviour_t behave(vui::scope_t &)
  {
    auto presses = vui::subscribe<vui::press_event_t>(next);
    while (co_await presses)
    {
      ++step;
      apply(step);
    }
  }
};

// One prim as a frame draws it: where its run puts it, how large its run makes it, and what its
// run cuts it to; all from `offset` in.
struct shown_t
{
  vui::prim_t prim;
  float scale = 1;
  std::array<float, 4> clip{};
};

// The part of a prim that is certainly drawn: a box's own rectangle without its edge or its
// shadow's tail, a glyph's pixels. Empty for the kinds the scene has none of.
std::array<float, 4> core_of(const shown_t &shown)
{
  const auto &prim = shown.prim;
  if (prim.kind == vui::prim_kind_t::shape)
    return {prim.x, prim.y, prim.x + prim.width * shown.scale, prim.y + prim.height * shown.scale};
  if (prim.kind == vui::prim_kind_t::coverage)
    return {prim.x + prim.radii[2], prim.y + prim.radii[3], prim.x + prim.radii[2] + prim.width, prim.y + prim.radii[3] + prim.height};
  return {0, 0, 0, 0};
}

// The prims of a frame whose certain part is inside its clip and a window of 300 by 200 at
// `offset`, by more than a unit: what has to be there however much else is left out.
std::vector<shown_t> in_window(const vui::display_list_t &list, float offset)
{
  std::vector<shown_t> out;
  for (const auto &run : list.runs)
  {
    for (auto prim : vui::run_prims(list, run))
    {
      // The box that fills the window is as large as the window, and draws nothing.
      if (prim.fill.a == 0)
        continue;
      shown_t shown{prim, run.scale, {run.clip[0] - offset, run.clip[1] - offset, run.clip[2] - offset, run.clip[3] - offset}};
      shown.prim.x = run.x + prim.x * run.scale - offset;
      shown.prim.y = run.y + prim.y * run.scale - offset;
      const auto core = core_of(shown);
      const float left = std::max({core[0] + 1, shown.clip[0] + 1, 1.0f});
      const float top = std::max({core[1] + 1, shown.clip[1] + 1, 1.0f});
      const float right = std::min({core[2] - 1, shown.clip[2] - 1, 299.0f});
      const float bottom = std::min({core[3] - 1, shown.clip[3] - 1, 199.0f});
      if (right > left && bottom > top)
        out.push_back(shown);
    }
  }
  return out;
}

// The scene's frame after each step, in a window of `size` with everything `offset` in.
std::vector<std::vector<shown_t>> scene_frames(vui::extent_t size, float offset, std::size_t page, bool kept)
{
  scene_t root;
  root.offset = offset;
  root.window = size;
  std::vector<std::vector<shown_t>> out;
  std::vector<shown_t> last;
  frames_t frames;
  std::optional<fakes_t> fakes;
  if (kept)
    fakes.emplace();
  drive(
    root, frames,
    [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
    {
      out.push_back(last);
      for (std::size_t i = 1; i < root.steps.size(); ++i)
      {
        click(window, {double(offset) + 10, double(offset) + 10});
        co_await settle(loop);
        // Text and lazy rows may take a frame more.
        co_await settle(loop);
        out.push_back(last);
      }
    },
    [&](vui::run_config_t &config)
    {
      config.chunk_page = page;
      auto keep = config.on_display_list;
      config.on_display_list = [&last, keep, offset](const vui::display_list_t &list)
      {
        keep(list);
        last = in_window(list, offset);
      };
    },
    size);
  return out;
}

bool same_shown(const shown_t &a, const shown_t &b)
{
  const auto close_to = [](float x, float y) { return std::abs(x - y) < 0.01f; };
  if (a.prim.kind != b.prim.kind || !close_to(a.prim.x, b.prim.x) || !close_to(a.prim.y, b.prim.y) || a.prim.width != b.prim.width || a.prim.height != b.prim.height || a.scale != b.scale)
    return false;
  if (!(a.prim.fill == b.prim.fill) || a.prim.blur != b.prim.blur)
    return false;
  // Where a glyph is in the atlas depends on what else was drawn first; its offset does not.
  if (a.prim.kind == vui::prim_kind_t::coverage && (a.prim.radii[2] != b.prim.radii[2] || a.prim.radii[3] != b.prim.radii[3]))
    return false;
  // What cuts it, where that is inside the window.
  for (std::size_t i = 0; i < 4; ++i)
  {
    const float low = i < 2 ? 0.0f : (i == 2 ? 300.0f : 200.0f);
    const float ca = i < 2 ? std::max(a.clip[i], low) : std::min(a.clip[i], low);
    const float cb = i < 2 ? std::max(b.clip[i], low) : std::min(b.clip[i], low);
    if (!close_to(ca, cb))
      return false;
  }
  return true;
}
} // namespace

TEST_CASE("ui frame: what is drawn in the window is what would be drawn there with nothing left out")
{
  // The scene in a window that all of it is inside, 800 units in from its corner: nothing is out
  // of view, so nothing is left out, and a page is larger than any chunk.
  const auto whole = scene_frames({2400, 2400}, 800, 1u << 20, false);
  // And in a window of 300 by 200, where most of it is out of view, in small pages: with a
  // renderer that keeps them, and with none.
  for (const bool kept : {true, false})
  {
    CAPTURE(kept);
    const auto part = scene_frames({300, 200}, 0, 24, kept);
    REQUIRE(whole.size() == 15);
    REQUIRE(part.size() == whole.size());
    for (std::size_t step = 0; step < whole.size(); ++step)
    {
      CAPTURE(step);
      CHECK(whole[step].size() > 100);
      REQUIRE(part[step].size() == whole[step].size());
      std::size_t differ = 0;
      for (std::size_t i = 0; i < whole[step].size(); ++i)
        differ += same_shown(part[step][i], whole[step][i]) ? 0 : 1;
      CHECK(differ == 0);
    }
  }
}

TEST_CASE("ui frame: a popup is drawn though the page it is mounted in is not")
{
  struct note_t
  {
    vui::node_t view() const
    {
      return vui::box_t{.size = {30, 12}, .color = {1, 1, 0, 1}};
    }
  };
  struct root_t : stepper_t
  {
    std::vector<std::unique_ptr<strip_t>> rows;
    note_t note;
    root_t()
    {
      for (int i = 0; i < 200; ++i)
        rows.push_back(std::make_unique<strip_t>());
    }
    vui::node_t view() const
    {
      // 600 units of rows, with a popup mounted after the 150th: 450 down, in a page that is not
      // drawn. The popup is, moved up into the window.
      std::vector<vui::node_t> all;
      for (std::size_t i = 0; i < rows.size(); ++i)
      {
        all.push_back(vui::mount(*rows[i]));
        if (i == 150)
          all.push_back(vui::mount(note).on_top());
      }
      return stage({vui::at_t{.x = 30, .y = 0, .children = {vui::column_t{.children = std::move(all)}}}});
    }
  } root;
  frames_t frames;
  drive(
    root, frames,
    [&](vio::event_loop_t &loop, vui::window_t &) -> vio::task_t<void>
    {
      co_await settle(loop);
      REQUIRE(!frames.empty());
      CHECK(frames.back().stats.prims < 200 * 8 / 2);
      std::vector<vui::prim_t> yellow;
      std::size_t below = 0;
      for (const auto &prim : frames.back().placed)
      {
        if (prim.fill.r == 1 && prim.fill.g == 1 && prim.fill.b == 0)
          yellow.push_back(prim);
        // The rows of the popup's page are some 450 down.
        below += prim.fill.r == 0.5f && prim.y >= 300 ? 1 : 0;
      }
      CHECK(below == 0);
      REQUIRE(yellow.size() == 1);
      CHECK(yellow[0].x == 30);
      CHECK(yellow[0].y == 200 - 12);
    },
    [](vui::run_config_t &config) { config.chunk_page = 32; });
}

TEST_CASE("ui frame: what a clipping box cuts away is passed over a page at a time, though it is inside the window")
{
  // Sixty rows of eight boxes in a clipping box 40 units high, at y = 10: thirteen rows and a
  // bit of them show, and all sixty are inside the window. Components the root mounts, and then
  // boxes of the root's own.
  for (const bool mounted : {true, false})
  {
    CAPTURE(mounted);
    struct root_t : stepper_t
    {
      bool mounted = true;
      std::vector<std::unique_ptr<strip_t>> rows;
      root_t()
      {
        for (int i = 0; i < 60; ++i)
          rows.push_back(std::make_unique<strip_t>());
      }
      vui::node_t view() const
      {
        std::vector<vui::node_t> all;
        for (const auto &row : rows)
        {
          if (mounted)
            all.push_back(vui::mount(*row));
          else
            all.push_back(strip_t{}.view());
        }
        return stage({vui::at_t{.x = 30, .y = 10, .children = {vui::box_t{.size = {60, 40}, .color = clear, .align_x = vui::align_t::start, .align_y = vui::align_t::start, .clip = true, .children = {vui::column_t{.children = std::move(all)}}}}}});
      }
    } root;
    root.mounted = mounted;
    frames_t frames;
    drive(
      root, frames,
      [&](vio::event_loop_t &, vui::window_t &) -> vio::task_t<void>
      {
        REQUIRE(!frames.empty());
        std::size_t strips = 0;
        for (const auto &prim : frames.back().placed)
          strips += prim.fill.r == 0.5f ? 1 : 0;
        // The rows that show, and what is in a page with them: four rows to a page.
        CHECK(strips >= 13 * 8);
        CHECK(strips <= 20 * 8);
        co_return;
      },
      [](vui::run_config_t &config) { config.chunk_page = 32; });
  }
}

TEST_CASE("ui frame: a chunk whose clipping box is out of the window is not drawn, though what the box cuts away would be in it")
{
  // Ten rows 300 units to the left of the clipping box they are in: a list scrolled far along.
  struct scrolled_t
  {
    std::vector<std::unique_ptr<strip_t>> rows;
    scrolled_t()
    {
      for (int i = 0; i < 10; ++i)
        rows.push_back(std::make_unique<strip_t>());
    }
    vui::node_t view() const
    {
      std::vector<vui::node_t> all;
      for (const auto &row : rows)
        all.push_back(vui::mount(*row));
      return vui::box_t{.size = {60, 40}, .color = clear, .align_x = vui::align_t::start, .align_y = vui::align_t::start, .clip = true, .children = {vui::at_t{.x = -300, .children = {vui::column_t{.children = std::move(all)}}}}};
    }
  };
  struct root_t : stepper_t
  {
    scrolled_t scrolled;
    vui::node_t view() const
    {
      // The box is 100 units to the right of the window, so its rows would be in the window.
      return stage({vui::at_t{.x = 400, .y = 50, .children = {vui::mount(scrolled)}}});
    }
  } root;
  frames_t frames;
  drive(
    root, frames,
    [&](vio::event_loop_t &, vui::window_t &) -> vio::task_t<void>
    {
      REQUIRE(!frames.empty());
      // The stage and its button.
      CHECK(frames.back().stats.prims == 2);
      co_return;
    },
    [](vui::run_config_t &config) { config.chunk_threshold = 16; });
}

TEST_CASE("ui frame: a chunk's pages are cut again when what is in them grows or shrinks")
{
  strips_t root;
  root.boxes = {8, 60, 60, 1};
  frames_t frames;
  {
    fakes_t fakes;
    drive(
      root, frames,
      [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
      {
        REQUIRE(!frames.empty());
        // Rows of eight boxes, four to a page.
        for (const auto &[id, prims] : pages_of(frames.back()))
          CHECK(prims <= 48);
        // Rows of sixty: a page of four of them would be 240 prims to flatten for a change in one.
        co_await press_next(loop, window);
        CHECK(frames.back().stats.prims >= 3600);
        const auto grown = pages_of(frames.back());
        for (const auto &[id, prims] : grown)
          CHECK(prims <= 100);
        // The root's view again, with nothing changed: every page is the page it was.
        const std::size_t before = frames.size();
        co_await press_next(loop, window);
        CHECK(pages_of(frames.back()) == grown);
        for (std::size_t i = before; i < frames.size(); ++i)
          CHECK(frames[i].stats.sent == 0);
        // Rows of one: sixty pages of a prim each would be sixty runs, where two pages hold them.
        co_await press_next(loop, window);
        CHECK(frames.back().stats.prims >= 60);
        CHECK(frames.back().stats.prims <= 70);
        CHECK(pages_of(frames.back()).size() <= 4);
      },
      [](vui::run_config_t &config) { config.chunk_page = 32; });
  }
}

namespace
{
// What a lazy mount shows; its view runs again if it was let go of.
struct late_leaf_t
{
  mutable int views = 0;
  vui::node_t view() const
  {
    ++views;
    return vui::box_t{.size = {20, 10}, .color = green};
  }
};

// A lazy leaf and nothing else: it draws on nothing until the leaf is made.
struct late_host_t
{
  late_leaf_t leaf;
  vui::node_t view() const
  {
    return vui::mount(leaf).lazy({20, 10});
  }
};
} // namespace

TEST_CASE("ui frame: a lazy child just out of view is kept, in a page that is not drawn and below a chunk that is not")
{
  struct root_t : stepper_t
  {
    std::vector<std::unique_ptr<late_leaf_t>> rows;
    late_host_t host;
    root_t()
    {
      for (int i = 0; i < 30; ++i)
        rows.push_back(std::make_unique<late_leaf_t>());
    }
    vui::node_t view() const
    {
      // Thirty lazy rows of 20 units, each a page of its own, and a lazy leaf in a component drawn
      // at twice its size, which is a chunk for that. All in view, then 300 units up, then back.
      std::vector<vui::node_t> all;
      for (const auto &row : rows)
        all.push_back(vui::mount(*row).lazy({40, 20}));
      const float up = at({0.0f, 300.0f, 0.0f});
      return stage({vui::at_t{.x = 30, .y = -up, .children = {vui::column_t{.children = std::move(all)}}}, vui::at_t{.x = 150, .y = 150 - up, .children = {vui::mount(host).scaled(2.0f)}}});
    }
  } root;
  frames_t frames;
  drive(
    root, frames,
    [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
    {
      co_await settle(loop);
      CHECK(root.rows[2]->views == 1);
      CHECK(root.rows[7]->views == 1);
      CHECK(root.host.leaf.views == 1);
      // Up by 300. Row 2 ends 240 above the window: farther than half a window and the margin,
      // and let go of. Row 7 ends 140 above it, and the leaf 130: kept, though nothing of them
      // is drawn, nor of anything in a page with them.
      co_await press_next(loop, window);
      // A lazy child's box fills the size its mount states, so the row that ends at the window's
      // top edge is drawn for the pixel its edge is smoothed over; none farther up is.
      std::size_t leaves = 0;
      for (const auto &prim : frames.back().placed)
        leaves += prim.fill == green && prim.y < -30 ? 1 : 0;
      CHECK(leaves == 0);
      // Back: what was kept is not made again, what was let go of is.
      co_await press_next(loop, window);
      CHECK(root.rows[2]->views == 2);
      CHECK(root.rows[7]->views == 1);
      CHECK(root.host.leaf.views == 1);
    },
    [](vui::run_config_t &config) { config.chunk_page = 1; });
}

TEST_CASE("ui frame: a popup in a chunk that draws nothing is shown while the chunk's box is at the window")
{
  struct note_t
  {
    vui::node_t view() const
    {
      return vui::box_t{.size = {30, 12}, .color = {1, 1, 0, 1}};
    }
  };
  // A popup and nothing else, drawn at twice its size: a chunk for its scale, with no ink.
  struct host_t
  {
    note_t note;
    vui::node_t view() const
    {
      return vui::mount(note).on_top();
    }
  };
  struct root_t : stepper_t
  {
    host_t host;
    vui::node_t view() const
    {
      // In the window, then 700 units to the right of it.
      return stage({vui::at_t{.x = at({100.0f, 1000.0f}), .y = 50, .children = {vui::mount(host).scaled(2.0f)}}});
    }
  } root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          co_await settle(loop);
          REQUIRE(!frames.empty());
          const auto yellow = [](const frame_seen_t &frame)
          {
            std::size_t count = 0;
            for (const auto &prim : frame.placed)
              count += prim.fill.r == 1 && prim.fill.g == 1 && prim.fill.b == 0 ? 1 : 0;
            return count;
          };
          CHECK(yellow(frames.back()) == 1);
          co_await press_next(loop, window);
          CHECK(yellow(frames.back()) == 0);
        });
}

namespace
{
// A texture of the program's while it is told to show it, a box when not.
struct pictured_t
{
  struct props_t
  {
    bool show = true;
    bool operator==(const props_t &) const = default;
  } props;
  const vui::native_texture_t *texture = nullptr;
  vui::node_t view() const
  {
    if (props.show && texture && *texture)
      return vui::texture_t{.size = {8, 3}, .texture = *texture};
    return vui::box_t{.size = {8, 3}, .color = blue};
  }
};
} // namespace

TEST_CASE("ui frame: a texture that a page out of view no longer shows is let go of at once")
{
  // In the root's chunk, and then in a chunk of its own.
  for (const bool own_chunk : {false, true})
  {
    CAPTURE(own_chunk);
    struct root_t : stepper_t
    {
      std::vector<std::unique_ptr<strip_t>> rows;
      pictured_t pictured;
      vui::native_texture_t texture;
      root_t()
      {
        for (int i = 0; i < 200; ++i)
          rows.push_back(std::make_unique<strip_t>());
        pictured.texture = &texture;
      }
      vui::node_t view() const
      {
        // 600 units of rows with the texture after the 150th, 453 down. Drawn once with that in
        // view, then from the top, where it is far below the window; then it is not shown.
        std::vector<vui::node_t> all;
        for (std::size_t i = 0; i < rows.size(); ++i)
        {
          all.push_back(vui::mount(*rows[i]));
          if (i == 150)
            all.push_back(vui::mount(pictured, {.show = step < 2}));
        }
        return stage({vui::at_t{.x = 30, .y = -at({400.0f, 0.0f}), .children = {vui::column_t{.children = std::move(all)}}}});
      }
    } root;
    auto owner = std::make_shared<int>(1);
    const std::weak_ptr<int> watched = owner;
    // No renderer draws it: the list names it all the same.
    root.texture.handle = &root;
    root.texture.keep = std::move(owner);
    std::size_t named = 0;
    frames_t frames;
    drive(
      root, frames,
      [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
      {
        co_await settle(loop);
        CHECK(named == 1);
        // Out of view: the page still shows it, and keeps it.
        co_await press_next(loop, window);
        CHECK(named == 0);
        root.texture = {};
        co_await settle(loop);
        CHECK(!watched.expired());
        // Its view no longer shows it, and the page is not drawn.
        co_await press_next(loop, window);
        CHECK(named == 0);
        CHECK(watched.expired());
      },
      [&, own_chunk](vui::run_config_t &config)
      {
        config.chunk_page = 32;
        if (own_chunk)
          config.chunk_threshold = 1;
        auto keep = config.on_display_list;
        config.on_display_list = [&named, keep](const vui::display_list_t &list)
        {
          keep(list);
          named = list.textures.size();
        };
      });
  }
}

namespace
{
// Five children, each alone in a page of this component's chunk, which at `stage` 1 are drawn
// otherwise: a strip at twenty times its size where it was at half; a lazy leaf 500 units wide
// where it was 40; a strip that is a popup where it was not; a leaf that is lazy where it was not;
// and a strip of 120 boxes where it had eight. Only the last changes in itself.
struct remounting_t
{
  struct props_t
  {
    int stage = 0;
    bool operator==(const props_t &) const = default;
  } props;
  strip_t scaled;
  late_leaf_t widened;
  strip_t raised;
  late_leaf_t made_lazy;
  strip_t grown;
  vui::node_t view() const
  {
    const bool then = props.stage >= 1;
    return vui::box_t{.size = {60, 150},
                      .color = clear,
                      .align_x = vui::align_t::start,
                      .align_y = vui::align_t::start,
                      .children = {vui::at_t{.x = 0, .y = 0, .children = {vui::mount(scaled).scaled(then ? 20.0f : 0.5f)}},
                                   vui::at_t{.x = 0, .y = 70, .children = {vui::mount(widened).lazy({then ? 500 : 40, 20})}},
                                   vui::at_t{.x = 0, .y = 100, .children = {then ? vui::mount(raised, {.colour = 4}).scaled(2.0f).on_top() : vui::mount(raised, {.colour = 4}).scaled(2.0f)}},
                                   vui::at_t{.x = 0, .y = 120, .children = {then ? vui::mount(made_lazy).scaled(2.0f).lazy({250, 5}) : vui::mount(made_lazy).scaled(2.0f)}},
                                   vui::at_t{.x = 0, .y = 140, .children = {vui::mount(grown, {.colour = 2, .boxes = then ? 120 : 8}).scaled(2.0f)}}}};
  }
};
} // namespace

TEST_CASE("ui frame: what a mount changes of how a component is drawn is seen to, in a page that was not being drawn")
{
  struct root_t : stepper_t
  {
    remounting_t host;
    vui::node_t view() const
    {
      // In view, then 400 units to the left of the window, where it is then drawn otherwise.
      return stage({vui::at_t{.x = at({50.0f, -400.0f, -400.0f}), .y = 10, .children = {vui::mount(host, {.stage = step >= 2 ? 1 : 0})}}});
    }
  } root;
  frames_t frames;
  drive(
    root, frames,
    [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
    {
      co_await settle(loop);
      REQUIRE(!frames.empty());
      // How many prims of a strip of that colour, and how many green ones.
      const auto strips = [](const frame_seen_t &frame, int colour)
      {
        std::size_t count = 0;
        for (const auto &prim : frame.placed)
          count += prim.fill.r == 0.5f && prim.fill.g == float(colour) / 8 ? 1 : 0;
        return count;
      };
      const auto leaves = [](const frame_seen_t &frame)
      {
        std::size_t count = 0;
        for (const auto &prim : frame.placed)
          count += prim.fill == green ? 1 : 0;
        return count;
      };
      CHECK(strips(frames.back(), 0) == 8);
      CHECK(strips(frames.back(), 4) == 8);
      CHECK(strips(frames.back(), 2) == 8);
      CHECK(leaves(frames.back()) == 2);
      CHECK(root.host.widened.views == 1);
      CHECK(root.host.made_lazy.views == 1);

      // Out of view: nothing of it is drawn, and its pages are what they were.
      co_await press_next(loop, window);
      CHECK(strips(frames.back(), 0) == 0);
      CHECK(strips(frames.back(), 4) == 0);
      CHECK(strips(frames.back(), 2) == 0);
      CHECK(leaves(frames.back()) == 0);

      // Each reaches into the window now, or is drawn wherever it fits. A box is a page here, so
      // of the strips that reach in, the boxes that are in the window are drawn: three that are
      // 60 units wide and 80 apart from 400 to the left, and 38 that are 6 wide and 8 apart.
      co_await press_next(loop, window);
      co_await settle(loop);
      CHECK(strips(frames.back(), 0) == 3);
      CHECK(strips(frames.back(), 4) == 8);
      CHECK(strips(frames.back(), 2) == 38);
      CHECK(leaves(frames.back()) == 2);
      CHECK(root.host.widened.views == 2);
      CHECK(root.host.made_lazy.views == 2);
    },
    [](vui::run_config_t &config)
    {
      config.chunk_page = 1;
      config.chunk_threshold = 16;
    });
}

// ---- a frame's work follows what changed, and a press what can hold it (G117)

namespace
{
// A box that takes presses. Each one runs its view again, for a box of another shade: the size it
// had, or with `grows` a unit wider.
struct cell_t
{
  vui::input_source_t press;
  int presses = 0;
  bool grows = false;
  mutable int views = 0;

  cell_t() = default;
  explicit cell_t(vui::focusable_t)
    : press(vui::focusable)
  {
  }

  vui::node_t view() const
  {
    ++views;
    return vui::box_t{.size = {4 + (grows ? presses : 0), 4}, .color = {0, 1, float(presses % 8) / 8, 1}, .events = press};
  }

  vui::behaviour_t behave(vui::scope_t &scope)
  {
    auto heard = vui::subscribe<vui::press_event_t>(press);
    while (co_await heard)
    {
      ++presses;
      scope.invalidate();
    }
  }
};

// What a popup shows: a box 30 units square with a cell in its top left corner.
struct pad_t
{
  cell_t cell;
  vui::node_t view() const
  {
    return vui::box_t{.size = {30, 30}, .color = red, .align_x = vui::align_t::start, .align_y = vui::align_t::start, .children = {vui::mount(cell)}};
  }
};

// 1,800 cells, each a component that the root mounts at a place of its own: 36 rows of 50, 5
// units apart, from 30 units in. Under them a row of two, the first of which grows. When asked
// to, the cells are in a clipping box `cut` units wide, and a popup lies over some of them.
struct field_t : stepper_t
{
  static constexpr int columns = 50;
  static constexpr int rows = 36;
  std::vector<std::unique_ptr<cell_t>> cells;
  cell_t first;
  cell_t second;
  pad_t pad;
  vui::input_source_t close;
  int cut = 0;
  bool open = false;
  bool backdrop = false;
  int closed = 0;

  field_t()
  {
    for (int i = 0; i < columns * rows; ++i)
      cells.push_back(std::make_unique<cell_t>());
    first.grows = true;
  }
  [[nodiscard]] cell_t &cell(int column, int row)
  {
    return *cells[std::size_t(row * columns + column)];
  }
  // A point on that cell.
  [[nodiscard]] static vui::point_t on(int column, int row)
  {
    return {30.0 + column * 5 + 1, row * 5 + 1.0};
  }
  // The presses the cells have had between them.
  [[nodiscard]] int presses() const
  {
    int sum = 0;
    for (const auto &each : cells)
      sum += each->presses;
    return sum;
  }

  vui::node_t view() const
  {
    std::vector<vui::node_t> placed;
    for (int i = 0; i < columns * rows; ++i)
      placed.push_back(vui::at_t{.x = float(i % columns * 5), .y = float(i / columns * 5), .children = {vui::mount(*cells[std::size_t(i)])}});
    std::vector<vui::node_t> all;
    all.push_back(vui::at_t{
      .x = 30,
      .y = 0,
      .children = {vui::box_t{.size = {cut ? cut : columns * 5, rows * 5}, .color = clear, .align_x = vui::align_t::start, .align_y = vui::align_t::start, .clip = cut != 0, .children = std::move(placed)}}});
    all.push_back(vui::at_t{.x = 30, .y = 190, .children = {vui::row_t{.gap = 1, .children = {vui::mount(first), vui::mount(second)}}}});
    if (open)
      all.push_back(vui::at_t{.x = 100, .y = 50, .children = {backdrop ? vui::mount(pad).on_top(close) : vui::mount(pad).on_top()}});
    return stage(std::move(all));
  }

  // The stepper's, and a press of the popup's backdrop closes the popup.
  vui::behaviour_t behave(vui::scope_t &scope)
  {
    auto steps = vui::subscribe<vui::press_event_t>(next);
    auto closes = vui::subscribe<vui::press_event_t>(close);
    auto events = vui::merge(scope, steps, closes);
    while (auto event = co_await events)
    {
      if (event->index() == 0)
        ++step;
      else
      {
        ++closed;
        open = false;
      }
      scope.invalidate();
    }
  }
};

// Whether two frames drew their prims in the same places, whatever their colours.
bool same_places(const std::vector<vui::prim_t> &a, const std::vector<vui::prim_t> &b)
{
  if (a.size() != b.size())
    return false;
  for (std::size_t i = 0; i < a.size(); ++i)
  {
    if (a[i].x != b[i].x || a[i].y != b[i].y || a[i].width != b[i].width || a[i].height != b[i].height)
      return false;
  }
  return true;
}

// How many of a frame's prims are at that place with that size.
std::size_t prims_at(const frame_seen_t &frame, float x, float y, float width, float height)
{
  std::size_t count = 0;
  for (const auto &prim : frame.placed)
    count += prim.x == x && prim.y == y && prim.width == width && prim.height == height ? 1 : 0;
  return count;
}

// What the frames from `from` on went through, the views they ran and the boxes they placed.
struct work_t
{
  std::size_t entries = 0;
  std::size_t views = 0;
  std::size_t boxes = 0;
};
work_t work_since(const frames_t &frames, std::size_t from)
{
  work_t work;
  for (std::size_t i = from; i < frames.size(); ++i)
  {
    work.entries += frames[i].stats.entries;
    work.views += frames[i].stats.views_run;
    work.boxes += frames[i].stats.items;
  }
  return work;
}

void pages_of_64(vui::run_config_t &config)
{
  config.chunk_page = 64;
}
} // namespace

TEST_CASE("ui frame: a frame goes through what changed and what the pointer is over, not through all that is mounted")
{
  field_t root;
  frames_t frames;
  drive(
    root, frames,
    [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
    {
      REQUIRE(!frames.empty());
      CHECK(frames[0].stats.components == 1803);
      // Laid out, cut into pages, drawn and placed: each of the 1,800 more than once.
      CHECK(frames[0].stats.entries > 3 * 1800);

      // One cell's view runs again, for a box of the size it had: the root's layout is kept, the
      // one page the cell is in is brought up to it, its box alone is placed again, and what the
      // pointer is over is found from the pages that can hold it.
      std::size_t before = frames.size();
      const auto drawn = frames.back().placed;
      click(window, field_t::on(7, 3));
      co_await settle(loop);
      CHECK(root.cell(7, 3).presses == 1);
      REQUIRE(frames.size() > before);
      auto work = work_since(frames, before);
      CHECK(work.views == 1);
      CHECK(work.boxes == 1);
      // About 500: the 64 entries of a page twice, the pages, and what four places of the
      // pointer could be over. Any one of the root's layout, its pages, its boxes and what is
      // under the pointer costs its 1,800 entries or more if it is gone through whole.
      CHECK(work.entries < 1000);
      CHECK(same_places(frames.back().placed, drawn));

      // The last of them, in the last page.
      before = frames.size();
      click(window, field_t::on(49, 35));
      co_await settle(loop);
      CHECK(root.cell(49, 35).presses == 1);
      work = work_since(frames, before);
      CHECK(work.views == 1);
      CHECK(work.boxes == 1);
      CHECK(work.entries < 1000);
      CHECK(same_places(frames.back().placed, drawn));

      // A cell that comes out a unit wider: the one after it in its row is moved along.
      CHECK(prims_at(frames.back(), 30, 190, 4, 4) == 1);
      CHECK(prims_at(frames.back(), 35, 190, 4, 4) == 1);
      before = frames.size();
      click(window, {31, 191});
      co_await settle(loop);
      CHECK(root.first.presses == 1);
      work = work_since(frames, before);
      CHECK(work.views == 1);
      CHECK(prims_at(frames.back(), 30, 190, 5, 4) == 1);
      CHECK(prims_at(frames.back(), 35, 190, 4, 4) == 0);
      CHECK(prims_at(frames.back(), 36, 190, 4, 4) == 1);
      CHECK(root.first.press.bounds() == vui::rect_t{30, 190, 5, 4});
      CHECK(root.second.press.bounds() == vui::rect_t{36, 190, 4, 4});
      // And is pressed where it is now.
      click(window, {39, 191});
      co_await settle(loop);
      CHECK(root.second.presses == 1);
    },
    pages_of_64);
}

TEST_CASE("ui frame: a press finds the box under it among many, and nothing where there is none")
{
  field_t root;
  frames_t frames;
  drive(
    root, frames,
    [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
    {
      // The corners, which are the ends of the first and the last page, and two in between.
      const std::pair<int, int> pressed[] = {{0, 0}, {49, 0}, {0, 35}, {49, 35}, {25, 17}, {12, 13}};
      int count = 0;
      for (const auto &[column, row] : pressed)
      {
        click(window, field_t::on(column, row));
        co_await settle(loop);
        ++count;
        CHECK(root.cell(column, row).presses == 1);
        CHECK(root.presses() == count);
      }
      // Between two cells, and under the last row of them.
      click(window, {30.0 + 7 * 5 + 4.5, 3 * 5 + 1.0});
      co_await settle(loop);
      click(window, {100, 185});
      co_await settle(loop);
      CHECK(root.presses() == count);

      // The pointer is over one cell at a time, and over none between two.
      window.impl()->on_input(vui::pointer_move_event_t{field_t::on(20, 30)});
      co_await settle(loop);
      CHECK(root.cell(20, 30).press.hovered());
      window.impl()->on_input(vui::pointer_move_event_t{field_t::on(21, 30)});
      co_await settle(loop);
      CHECK(!root.cell(20, 30).press.hovered());
      CHECK(root.cell(21, 30).press.hovered());
      window.impl()->on_input(vui::pointer_move_event_t{{30.0 + 21 * 5 + 4.5, 30 * 5 + 1.0}});
      co_await settle(loop);
      CHECK(!root.cell(21, 30).press.hovered());
      CHECK(!root.cell(22, 30).press.hovered());
    },
    pages_of_64);
}

TEST_CASE("ui frame: what a clipping box cuts away takes no press, and a box it cuts in two has the part that is left")
{
  field_t root;
  // Column 40 begins 200 units into the box: two units of each of its cells are left, and
  // nothing of the columns after it.
  root.cut = 202;
  frames_t frames;
  drive(
    root, frames,
    [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
    {
      click(window, field_t::on(45, 20));
      co_await settle(loop);
      CHECK(root.presses() == 0);
      click(window, field_t::on(39, 20));
      co_await settle(loop);
      CHECK(root.cell(39, 20).presses == 1);
      // The half of a cell that is cut away.
      click(window, {30.0 + 200 + 3, 101});
      co_await settle(loop);
      CHECK(root.presses() == 1);
      CHECK(root.cell(40, 20).press.bounds() == vui::rect_t{230, 100, 2, 4});
      CHECK(root.cell(40, 20).press.laid_out() == vui::rect_t{230, 100, 4, 4});

      // The half that is left. Its view runs again and its box alone is placed again, which is
      // cut as it was: by a clipping box that opened pages before the one it is in.
      const std::size_t before = frames.size();
      click(window, field_t::on(40, 20));
      co_await settle(loop);
      CHECK(root.cell(40, 20).presses == 1);
      CHECK(root.presses() == 2);
      const auto work = work_since(frames, before);
      CHECK(work.views == 1);
      CHECK(work.boxes == 1);
      CHECK(root.cell(40, 20).press.bounds() == vui::rect_t{230, 100, 2, 4});
      CHECK(root.cell(40, 20).press.laid_out() == vui::rect_t{230, 100, 4, 4});

      // The same of a cell in the page the clipping box opens in.
      CHECK(root.cell(40, 0).press.bounds() == vui::rect_t{230, 0, 2, 4});
      click(window, field_t::on(40, 0));
      co_await settle(loop);
      CHECK(root.cell(40, 0).presses == 1);
      CHECK(root.cell(40, 0).press.bounds() == vui::rect_t{230, 0, 2, 4});
      CHECK(root.cell(40, 0).press.laid_out() == vui::rect_t{230, 0, 4, 4});
    },
    pages_of_64);
}

TEST_CASE("ui frame: a popup takes the presses over what it covers, and with a backdrop those beside it")
{
  field_t root;
  frames_t frames;
  drive(
    root, frames,
    [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
    {
      // The popup is at 100, 50, over the cells of columns 14 to 19 and rows 10 to 15.
      root.open = true;
      co_await press_next(loop, window);
      click(window, {101, 51});
      co_await settle(loop);
      CHECK(root.pad.cell.presses == 1);
      CHECK(root.presses() == 0);
      // Its plain part: nothing under it is pressed through it.
      click(window, {121, 71});
      co_await settle(loop);
      CHECK(root.pad.cell.presses == 1);
      CHECK(root.presses() == 0);
      // Beside it, what is there is pressed as ever.
      click(window, field_t::on(3, 3));
      co_await settle(loop);
      CHECK(root.cell(3, 3).presses == 1);
      CHECK(root.closed == 0);

      // With a backdrop a press beside the popup is the backdrop's, wherever it is.
      root.backdrop = true;
      co_await press_next(loop, window);
      CHECK(root.step == 2);
      click(window, field_t::on(5, 5));
      co_await settle(loop);
      CHECK(root.cell(5, 5).presses == 0);
      CHECK(root.closed == 1);
      CHECK(!root.open);
      // And with the popup gone the cells it covered are pressed again.
      click(window, field_t::on(5, 5));
      co_await settle(loop);
      CHECK(root.cell(5, 5).presses == 1);
      click(window, field_t::on(15, 11));
      co_await settle(loop);
      CHECK(root.cell(15, 11).presses == 1);
      CHECK(root.presses() == 3);
    },
    pages_of_64);
}

namespace
{
// Two boxes side by side. A press of the first is what lets the second take presses, and the
// next one stops it again; neither is drawn any differently for it.
struct toggles_t
{
  vui::input_source_t flip;
  vui::input_source_t target{vui::focusable};
  bool on = false;
  int hits = 0;
  mutable int views = 0;

  vui::node_t view() const
  {
    ++views;
    vui::box_t second{.size = {10, 10}, .color = blue};
    if (on)
      second.events = target;
    return vui::row_t{.children = {vui::box_t{.size = {10, 10}, .color = red, .events = flip}, std::move(second)}};
  }
  vui::behaviour_t behave(vui::scope_t &scope)
  {
    auto flips = vui::subscribe<vui::press_event_t>(flip);
    auto presses = vui::subscribe<vui::press_event_t>(target);
    auto events = vui::merge(scope, flips, presses);
    while (auto event = co_await events)
    {
      if (event->index() == 0)
        on = !on;
      else
        ++hits;
      scope.invalidate();
    }
  }
};

// A component that mounts it, and nothing else.
struct holds_toggles_t
{
  toggles_t toggles;
  vui::node_t view() const
  {
    return vui::mount(toggles);
  }
};

// 600 boxes of the root's own, 30 to a row and 8 units apart. At the first step, and at no other,
// one of them takes presses; it is drawn the same throughout. Among them in the order they are
// drawn, and to the right of and below them all in the window, the two boxes above.
struct plain_field_t : stepper_t
{
  mutable int hits = 0;
  holds_toggles_t held;
  vui::node_t view() const
  {
    std::vector<vui::node_t> all;
    for (int i = 0; i < 600; ++i)
    {
      vui::box_t box{.size = {6, 6}, .color = {0, 0.5f, float(i % 30) / 30, 1}};
      if (i == 310 && step == 1)
        box.on_press = [count = &hits] { ++*count; };
      all.push_back(vui::at_t{.x = float(30 + i % 30 * 8), .y = float(i / 30 * 8), .children = {std::move(box)}});
      if (i == 300)
        all.push_back(vui::at_t{.x = 270, .y = 170, .children = {vui::mount(held)}});
    }
    return stage(std::move(all));
  }
};
} // namespace

TEST_CASE("ui frame: a box that comes to take presses, drawn as it was, is found by a press")
{
  plain_field_t root;
  frames_t frames;
  drive(
    root, frames,
    [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
    {
      // The eleventh box of the eleventh row.
      const vui::point_t on{30 + 10 * 8 + 3, 10 * 8 + 3};
      click(window, on);
      co_await settle(loop);
      CHECK(root.hits == 0);
      const auto drawn = frames.back().placed;

      co_await press_next(loop, window);
      CHECK(same_prims(frames.back().placed, drawn));
      click(window, on);
      co_await settle(loop);
      CHECK(root.hits == 1);
      // Its neighbours take none.
      click(window, {on.x + 8, on.y});
      co_await settle(loop);
      click(window, {on.x, on.y - 8});
      co_await settle(loop);
      CHECK(root.hits == 1);

      co_await press_next(loop, window);
      CHECK(root.step == 2);
      CHECK(same_prims(frames.back().placed, drawn));
      click(window, on);
      co_await settle(loop);
      CHECK(root.hits == 1);
    },
    pages_of_64);
}

TEST_CASE("ui frame: a component that comes to take presses, drawn as it was, is found through all that mounts it")
{
  plain_field_t root;
  frames_t frames;
  drive(
    root, frames,
    [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
    {
      // Nothing that takes presses is as far right as the second box: what can be pressed in the
      // component, in the one that mounts it, in the page of the root's that it is in and in the
      // root, all end where the first box does.
      const vui::point_t flip{275, 175};
      const vui::point_t target{285, 175};
      auto &toggles = root.held.toggles;
      click(window, target);
      co_await settle(loop);
      CHECK(toggles.hits == 0);
      const auto drawn = frames.back().placed;

      click(window, flip);
      co_await settle(loop);
      CHECK(toggles.on);
      CHECK(toggles.views == 2);
      CHECK(same_prims(frames.back().placed, drawn));
      click(window, target);
      co_await settle(loop);
      CHECK(toggles.hits == 1);
      CHECK(toggles.target.bounds() == vui::rect_t{280, 170, 10, 10});
      CHECK(toggles.target.focused());

      // The component is where it was and shows the input source no more: nothing does, and a key
      // finds the keyboard with no one.
      click(window, flip);
      co_await settle(loop);
      CHECK(!toggles.on);
      CHECK(toggles.target.focused());
      window.impl()->on_input(vui::key_event_t{vui::key_t::a, 0, vui::modifier_t::none, true});
      window.impl()->on_input(vui::key_event_t{vui::key_t::a, 0, vui::modifier_t::none, false});
      co_await settle(loop);
      CHECK(!toggles.target.focused());
      click(window, target);
      co_await settle(loop);
      CHECK(toggles.hits == 1);
    },
    pages_of_64);
}

TEST_CASE("ui frame: what is under the pointer is looked for in the children that can hold it")
{
  // Forty rows of fifty leaves: a row is a child of the root's and has no chunk of its own.
  many_t root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          REQUIRE(!frames.empty());
          const std::size_t before = frames.size();
          click(window, {30 + 3 * 5 + 1, 19 * 5 + 1});
          co_await settle(loop);
          CHECK(root.rows[19]->leaves[3]->views == 2);
          const auto work = work_since(frames, before);
          CHECK(work.views == 1);
          CHECK(work.boxes == 1);
          // About 120. Each place of the pointer that goes into every row of a page, and not
          // only into the one it is over, is some 500 more.
          CHECK(work.entries < 400);
        });
}

namespace
{
// Thirty cells in a row, 5 units apart.
struct shelf_t
{
  std::vector<std::unique_ptr<cell_t>> cells;
  shelf_t()
  {
    for (int i = 0; i < 30; ++i)
      cells.push_back(std::make_unique<cell_t>(vui::focusable));
  }
  // Whether every cell's box is where a shelf at that place has it.
  [[nodiscard]] bool is_at(int x, int y) const
  {
    for (std::size_t i = 0; i < cells.size(); ++i)
    {
      if (cells[i]->press.bounds() != vui::rect_t{x + int(i) * 5, y, 4, 4})
        return false;
    }
    return true;
  }
  vui::node_t view() const
  {
    std::vector<vui::node_t> all;
    for (const auto &each : cells)
      all.push_back(vui::mount(*each));
    return vui::row_t{.gap = 1, .children = std::move(all)};
  }
};

// Two of them: one that the steps move, out of the window at the second step and back in it,
// somewhere else, at the third, and one that stays where it is.
struct shelves_t : stepper_t
{
  shelf_t moved;
  shelf_t still;
  vui::node_t view() const
  {
    return stage({vui::at_t{.x = at({40.0f, 80.0f, -400.0f, 120.0f}), .y = 40, .children = {vui::mount(moved)}}, vui::at_t{.x = 40, .y = 80, .children = {vui::mount(still)}}});
  }
};
} // namespace

TEST_CASE("ui frame: the boxes placed again are those of what moved or changed, and a box out of the window is shown by nothing")
{
  shelves_t root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          REQUIRE(!frames.empty());
          // The button and sixty cells.
          CHECK(frames[0].stats.items == 61);

          // One shelf moves: its thirty boxes, and the button of the root whose view ran.
          std::size_t before = frames.size();
          co_await press_next(loop, window);
          CHECK(work_since(frames, before).boxes == 31);
          CHECK(root.moved.is_at(80, 40));
          CHECK(root.still.is_at(40, 80));

          // One cell changes: its box.
          before = frames.size();
          click(window, {40.0 + 5 * 12 + 1, 81});
          co_await settle(loop);
          CHECK(root.still.cells[12]->presses == 1);
          CHECK(root.still.cells[12]->press.focused());
          CHECK(work_since(frames, before).boxes == 1);
          // A key leaves the focus where it is: the cell is shown.
          window.impl()->on_input(vui::key_event_t{vui::key_t::a, 0, vui::modifier_t::none, true});
          window.impl()->on_input(vui::key_event_t{vui::key_t::a, 0, vui::modifier_t::none, false});
          co_await settle(loop);
          CHECK(root.still.cells[12]->press.focused());

          // A cell of the shelf that moved is pressed where it is now, and has the focus.
          click(window, {80.0 + 5 * 5 + 1, 41});
          co_await settle(loop);
          CHECK(root.moved.cells[5]->presses == 1);
          CHECK(root.moved.cells[5]->press.focused());
          CHECK(!root.still.cells[12]->press.focused());

          // Out of the window nothing of the shelf is placed, and nothing shows the cell that has
          // the focus, which a key then finds gone.
          before = frames.size();
          co_await press_next(loop, window);
          CHECK(work_since(frames, before).boxes == 1);
          CHECK(root.moved.cells[5]->press.focused());
          window.impl()->on_input(vui::key_event_t{vui::key_t::a, 0, vui::modifier_t::none, true});
          window.impl()->on_input(vui::key_event_t{vui::key_t::a, 0, vui::modifier_t::none, false});
          co_await settle(loop);
          CHECK(!root.moved.cells[5]->press.focused());
          // Where it was there is nothing to press.
          click(window, {80.0 + 5 * 5 + 1, 41});
          co_await settle(loop);
          CHECK(root.moved.cells[5]->presses == 1);

          // Back in the window: placed again, where it is now, and pressed there. Each of its
          // cells has been asked where it is, so each one's view runs again for having moved
          // (G113), and its box is placed once more in the frame after.
          before = frames.size();
          co_await press_next(loop, window);
          REQUIRE(frames.size() > before);
          CHECK(frames[before].stats.items == 31);
          CHECK(work_since(frames, before).boxes == 61);
          CHECK(root.moved.is_at(120, 40));
          CHECK(root.still.is_at(40, 80));
          click(window, {120.0 + 5 * 7 + 1, 41});
          co_await settle(loop);
          CHECK(root.moved.cells[7]->presses == 1);
        });
}

namespace
{
// A cell that takes a format from a drag another program brings.
struct taker_t
{
  vui::input_source_t zone;
  vui::node_t view() const
  {
    return vui::box_t{.size = {4, 4}, .color = green, .events = zone};
  }
  vui::behaviour_t behave(vui::scope_t &)
  {
    zone.take_formats({"application/x-taken"});
    auto drops = vui::subscribe<vui::drop_event_t>(zone);
    while (co_await drops)
    {
    }
  }
};

// A shelf, and under it a taker until the first step.
struct taken_t : stepper_t
{
  shelf_t shelf;
  std::unique_ptr<taker_t> taker = std::make_unique<taker_t>();
  vui::node_t view() const
  {
    std::vector<vui::node_t> all;
    all.push_back(vui::at_t{.x = 40, .y = 80, .children = {vui::mount(shelf)}});
    if (step == 0)
      all.push_back(vui::at_t{.x = 40, .y = 120, .children = {vui::mount(*taker)}});
    return stage(std::move(all));
  }
};
} // namespace

// The frames of the tests above place the boxes that changed and no others. They would list
// every box had a test before them left the toolkit looking for formats, as one did on macOS,
// where a test that names some comes first.
TEST_CASE("ui frame: every box is listed for the formats that views take from a drag only while an input source names some (G119)")
{
  taken_t root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          REQUIRE(!frames.empty());
          const std::vector<std::string> named{"application/x-taken"};
          const auto press_cell = [&](int cell) -> vio::task_t<std::size_t>
          {
            const std::size_t before = frames.size();
            click(window, {40.0 + 5 * cell + 1, 81});
            co_await settle(loop);
            REQUIRE(root.shelf.cells[std::size_t(cell)]->presses == 1);
            REQUIRE(frames.size() > before);
            co_return before;
          };
          CHECK(window.impl()->drop_formats == named);

          // One cell changes, and every box is listed: the button, the thirty cells and the taker.
          std::size_t before = co_await press_cell(1);
          CHECK(frames[before].stats.items == 32);
          CHECK(frames.back().stats.items == 32);

          // It takes its names back: the next frame lists every box once more, to tell the window,
          // and the ones after it place what changed, the cell pressed and the one that had the
          // focus.
          root.taker->zone.take_formats({});
          before = co_await press_cell(2);
          CHECK(frames[before].stats.items == 32);
          CHECK(window.impl()->drop_formats.empty());
          before = co_await press_cell(3);
          CHECK(work_since(frames, before).boxes == 2);

          // Named again, twice over, which counts once, and shown no more: nothing is read for it,
          // and it is looked for still, among the thirty-one boxes that are left.
          root.taker->zone.take_formats(named);
          root.taker->zone.take_formats(named);
          before = co_await press_cell(4);
          CHECK(window.impl()->drop_formats == named);
          co_await press_next(loop, window);
          CHECK(window.impl()->drop_formats.empty());
          before = co_await press_cell(5);
          CHECK(frames.back().stats.items == 31);

          // Gone: no input source names any, and no frame lists every box.
          root.taker.reset();
          before = co_await press_cell(6);
          CHECK(work_since(frames, before).boxes == 2);
        });
}

namespace
{
// A box that shows the input source it is given, and beside it one of its own that a press widens
// by nothing: its view runs again and gives what it gave.
struct shows_t
{
  struct props_t
  {
    const vui::input_source_t *shared = nullptr;
    bool operator==(const props_t &) const = default;
  } props;
  vui::input_source_t poke;
  int pokes = 0;
  mutable int views = 0;

  vui::node_t view() const
  {
    ++views;
    return vui::row_t{.children = {vui::box_t{.size = {10, 10}, .color = red, .events = *props.shared}, vui::box_t{.size = {10, 10}, .color = blue, .events = poke}}};
  }
  vui::behaviour_t behave(vui::scope_t &scope)
  {
    auto heard = vui::subscribe<vui::press_event_t>(poke);
    while (co_await heard)
    {
      ++pokes;
      scope.invalidate();
    }
  }
};

// A component that mounts one of those, and nothing else: out of the window, what it mounts is
// not looked at, and is what it was when it is back.
struct wraps_t
{
  struct props_t
  {
    const vui::input_source_t *shared = nullptr;
    // What it mounts is a popup, on a box of this one's own.
    bool popup = false;
    bool operator==(const props_t &) const = default;
  } props;
  shows_t shows;
  vui::node_t view() const
  {
    if (props.popup)
      return vui::box_t{.size = {20, 10}, .color = green, .align_x = vui::align_t::start, .align_y = vui::align_t::start, .children = {vui::mount(shows, {.shared = props.shared}).on_top()}};
    return vui::mount(shows, {.shared = props.shared});
  }
};

// Two showing one input source. The one drawn first is not mounted at the second step, and is out
// of the window at the fourth.
struct twice_t : stepper_t
{
  vui::input_source_t shared;
  wraps_t one;
  shows_t other;
  // Both are popups.
  bool popups = false;
  vui::node_t view() const
  {
    std::vector<vui::node_t> all;
    if (step != 2)
      all.push_back(vui::at_t{.x = step == 4 ? -400.0f : 40.0f, .y = 40, .children = {vui::mount(one, {.shared = &shared, .popup = popups})}});
    all.push_back(vui::at_t{.x = 100, .y = 40, .children = {popups ? vui::mount(other, {.shared = &shared}).on_top() : vui::mount(other, {.shared = &shared})}});
    return stage(std::move(all));
  }
};
} // namespace

TEST_CASE("ui frame: an input source that two components show has the box of the first of them, whichever of them changes")
{
  twice_t root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          CHECK(root.shared.bounds() == vui::rect_t{40, 40, 10, 10});
          // The second of them alone is placed again: the box is the first one's still.
          click(window, {115, 45});
          co_await settle(loop);
          CHECK(root.other.pokes == 1);
          CHECK(root.other.views == 2);
          CHECK(root.shared.bounds() == vui::rect_t{40, 40, 10, 10});
          // And the first alone.
          click(window, {55, 45});
          co_await settle(loop);
          CHECK(root.one.shows.pokes == 1);
          CHECK(root.shared.bounds() == vui::rect_t{40, 40, 10, 10});
          // The same with a frame in which the root's view ran and neither of theirs.
          co_await press_next(loop, window);
          CHECK(root.shared.bounds() == vui::rect_t{40, 40, 10, 10});

          // The first is gone: the second one's box.
          co_await press_next(loop, window);
          CHECK(root.step == 2);
          CHECK(root.shared.bounds() == vui::rect_t{100, 40, 10, 10});
          click(window, {115, 45});
          co_await settle(loop);
          CHECK(root.other.pokes == 2);
          CHECK(root.shared.bounds() == vui::rect_t{100, 40, 10, 10});

          // And back: the first one's again.
          co_await press_next(loop, window);
          CHECK(root.shared.bounds() == vui::rect_t{40, 40, 10, 10});
          click(window, {115, 45});
          co_await settle(loop);
          CHECK(root.other.pokes == 3);
          CHECK(root.shared.bounds() == vui::rect_t{40, 40, 10, 10});

          // Out of the window the first shows nothing: the second one's box.
          co_await press_next(loop, window);
          CHECK(root.step == 4);
          CHECK(root.shared.bounds() == vui::rect_t{100, 40, 10, 10});
          // And back where it was, with nothing of it changed, it is the first again.
          co_await press_next(loop, window);
          CHECK(root.step == 5);
          CHECK(root.shared.bounds() == vui::rect_t{40, 40, 10, 10});
        });
}

TEST_CASE("ui frame: of two popups that show one input source the first has its box, when it is back as it left")
{
  twice_t root;
  root.popups = true;
  root.step = 3;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          CHECK(root.shared.bounds() == vui::rect_t{40, 40, 10, 10});
          // What mounts the first has a chunk of its own, which is out of the window: the popup
          // is not shown, where a popup of a chunk that is in the window would be moved into it.
          co_await press_next(loop, window);
          CHECK(root.step == 4);
          CHECK(root.shared.bounds() == vui::rect_t{100, 40, 10, 10});
          co_await press_next(loop, window);
          CHECK(root.step == 5);
          CHECK(root.shared.bounds() == vui::rect_t{40, 40, 10, 10});
        },
        [](vui::run_config_t &config) { config.chunk_threshold = 1; });
}

namespace
{
// A lazy child with a cell in it, which the steps take well out of view and back.
struct lazily_t : stepper_t
{
  struct held_t
  {
    cell_t cell;
    mutable int views = 0;
    vui::node_t view() const
    {
      ++views;
      return vui::box_t{.size = {20, 10}, .color = blue, .align_x = vui::align_t::start, .align_y = vui::align_t::start, .children = {vui::mount(cell)}};
    }
  } held;
  vui::node_t view() const
  {
    return stage({vui::at_t{.x = at({50.0f, 5000.0f, 90.0f}), .y = 60, .children = {vui::mount(held).lazy({20, 10})}}});
  }
};
} // namespace

TEST_CASE("ui frame: an input source in a lazy child has its box from the frame that makes the child, and none once the child is let go of")
{
  lazily_t root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          CHECK(root.held.views == 1);
          CHECK(root.held.cell.press.bounds() == vui::rect_t{50, 60, 4, 4});
          click(window, {51, 61});
          co_await settle(loop);
          CHECK(root.held.cell.presses == 1);
          window.impl()->on_input(vui::pointer_move_event_t{{51, 61}});
          co_await settle(loop);
          CHECK(root.held.cell.press.hovered());

          // Well out of view, what its view made is let go of: nothing is under the pointer.
          co_await press_next(loop, window);
          window.impl()->on_input(vui::pointer_move_event_t{{51, 61}});
          co_await settle(loop);
          CHECK(!root.held.cell.press.hovered());
          click(window, {51, 61});
          co_await settle(loop);
          CHECK(root.held.cell.presses == 1);

          // Made again somewhere else: its box is there, and so is a press.
          co_await press_next(loop, window);
          co_await settle(loop);
          CHECK(root.held.views == 2);
          CHECK(root.held.cell.press.bounds() == vui::rect_t{90, 60, 4, 4});
          click(window, {51, 61});
          co_await settle(loop);
          CHECK(root.held.cell.presses == 1);
          click(window, {91, 61});
          co_await settle(loop);
          CHECK(root.held.cell.presses == 2);
        });
}

// ---- a frame that shows what the last one drawn shows is not drawn again (G118)

namespace
{
// A blue box and the six, through steps of which some change nothing that is drawn: 0 and 1 the
// same, 2 the blue box wider, 3 the same again, 4 the six moved along, and the same from there on.
struct still_scene_t : stepper_t
{
  six_t six;
  vui::node_t view() const
  {
    return stage({vui::at_t{.x = 40, .y = 0, .children = {vui::box_t{.size = {at({10, 10, 30}), 10}, .color = blue}}},
                  vui::at_t{.x = at({60.0f, 60.0f, 60.0f, 60.0f, 100.0f}), .y = 40, .children = {vui::mount(six)}}});
  }
};

// Fakes that count, in `renders`, the frames they drew.
struct counting_t
{
  int renders = 0;
  // The call of render() that the renderer passes over (fake_renderer_t::passes_at).
  int passes_at = 0;
  fakes_t fakes;
  explicit counting_t(bool keeps = true)
    : fakes([this, keeps](int)
            {
              auto renderer = std::make_unique<fake_renderer_t>();
              renderer->keeps = keeps;
              renderer->renders = &renders;
              renderer->passes_at = passes_at;
              return renderer;
            })
  {
  }
};

// How many of the frames from `from` on were drawn.
std::size_t presented(const frames_t &frames, std::size_t from)
{
  std::size_t drawn = 0;
  for (std::size_t i = from; i < frames.size(); ++i)
    drawn += frames[i].stats.presented ? 1 : 0;
  return drawn;
}

// Whether two frames draw the same prims at the same places.
bool same_drawn(const frame_seen_t &a, const frame_seen_t &b)
{
  return same_prims(a.placed, b.placed);
}
} // namespace

TEST_CASE("ui frame: a frame that shows what the last one drawn shows is not drawn again")
{
  for (const bool keeps : {true, false})
  {
    CAPTURE(keeps);
    counting_t counting(keeps);
    int &renders = counting.renders;
    still_scene_t root;
    frames_t frames;
    drive(
      root, frames,
      [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
      {
        REQUIRE(!frames.empty());
        CHECK(frames[0].stats.presented);
        CHECK(renders == 1);
        CHECK(presented(frames, 0) == 1);

        // A press that changes nothing that is drawn: the views ran, frames were worked out, and
        // none of them was drawn.
        std::size_t before = frames.size();
        co_await press_next(loop, window);
        CHECK(root.step == 1);
        REQUIRE(frames.size() > before);
        CHECK(renders == 1);
        for (std::size_t i = before; i < frames.size(); ++i)
        {
          CHECK(!frames[i].stats.presented);
          CHECK(frames[i].stats.render.count() == 0);
          CHECK(frames[i].stats.present.count() == 0);
          CHECK(frames[i].stats.sent == 0);
          CHECK(same_drawn(frames[i], frames[0]));
        }

        // The blue box is wider: one frame shows something else, and that one is drawn.
        before = frames.size();
        co_await press_next(loop, window);
        CHECK(renders == 2);
        CHECK(presented(frames, before) == 1);
        CHECK(!same_drawn(frames.back(), frames[0]));

        // As it was: nothing.
        before = frames.size();
        co_await press_next(loop, window);
        REQUIRE(frames.size() > before);
        CHECK(renders == 2);

        // The six moved: the prims they were, by the ids they had, drawn somewhere else.
        before = frames.size();
        const auto chunks = frames.back().chunks;
        co_await press_next(loop, window);
        CHECK(root.step == 4);
        CHECK(frames.back().chunks == chunks);
        CHECK(renders == 3);
        CHECK(presented(frames, before) == 1);

        // The window lost what it showed, which it says with an event: drawn again, as it is.
        before = frames.size();
        window.impl()->on_input(vui::expose_event_t{});
        co_await settle(loop);
        CHECK(renders == 4);
        CHECK(presented(frames, before) == 1);
        CHECK(same_drawn(frames.back(), frames[before - 1]));

        // And with the frame it gives, here for a press that changes nothing.
        before = frames.size();
        window.impl()->damaged = true;
        co_await press_next(loop, window);
        REQUIRE(frames.size() > before);
        CHECK(renders == 5);
        CHECK(frames[before].stats.presented);
        CHECK(presented(frames, before) == 1);
        CHECK(same_drawn(frames.back(), frames[before - 1]));

        // The whole window, asked for by the program.
        before = frames.size();
        window.request_frame();
        co_await settle(loop);
        CHECK(renders == 6);
        CHECK(presented(frames, before) == 1);
      },
      [](vui::run_config_t &config) { config.chunk_threshold = 4; });
  }
}

namespace
{
// The six in a box that they begin to the left of: from the second step the box cuts what is
// outside it away, and at the fourth the six are half as large again.
struct through_t : stepper_t
{
  six_t six;
  vui::node_t view() const
  {
    return stage({vui::at_t{.x = 50,
                            .y = 40,
                            .children = {vui::box_t{.size = {120, 30},
                                                    .align_x = vui::align_t::start,
                                                    .align_y = vui::align_t::start,
                                                    .clip = step >= 2,
                                                    .children = {vui::at_t{.x = -20, .y = 0, .children = {vui::mount(six).scaled(at({1.0f, 1.0f, 1.0f, 1.0f, 1.5f}))}}}}}}});
  }
};

// The run of the six: the one of six prims.
const vui::run_t *six_run(const frame_seen_t &frame)
{
  for (const auto &run : frame.runs)
  {
    if (run.count == 6)
      return &run;
  }
  return nullptr;
}
} // namespace

// Metal with no drawable in time, a swap chain that is out of date: the renderer is given the
// frame, has nothing to draw it into, and is no worse for it. The display shows what it showed.
TEST_CASE("ui frame: a frame the renderer had nothing to draw into is not taken for drawn (G120)")
{
  for (const bool keeps : {true, false})
  {
    CAPTURE(keeps);
    counting_t counting(keeps);
    counting.passes_at = 2;
    int &renders = counting.renders;
    still_scene_t root;
    frames_t frames;
    drive(
      root, frames,
      [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
      {
        REQUIRE(!frames.empty());
        CHECK(renders == 1);
        co_await press_next(loop, window);
        CHECK(renders == 1);

        // The blue box is wider, and the renderer passes the frame over: no frame was drawn.
        std::size_t before = frames.size();
        co_await press_next(loop, window);
        CHECK(root.step == 2);
        REQUIRE(frames.size() > before);
        CHECK(renders == 1);
        CHECK(presented(frames, before) == 0);
        const auto wider = frames.back();
        CHECK(!same_drawn(wider, frames[0]));

        // The next frame shows what that one did, which the display never got: it is drawn.
        before = frames.size();
        co_await press_next(loop, window);
        CHECK(root.step == 3);
        REQUIRE(frames.size() > before);
        CHECK(same_drawn(frames.back(), wider));
        CHECK(renders == 2);
        CHECK(presented(frames, before) == 1);
        CHECK(frames[before].stats.presented);

        // And once the display has it, a frame that shows the same is not drawn again.
        before = frames.size();
        window.impl()->on_input(vui::key_event_t{vui::key_t::a, 0, vui::modifier_t::none, true});
        window.impl()->on_input(vui::key_event_t{vui::key_t::a, 0, vui::modifier_t::none, false});
        co_await settle(loop);
        CHECK(renders == 2);
        CHECK(presented(frames, before) == 0);
      },
      [](vui::run_config_t &config) { config.chunk_threshold = 4; });
  }
}

TEST_CASE("ui frame: the same prims at the same place are another picture when they are cut, or at another size")
{
  counting_t counting;
  int &renders = counting.renders;
  through_t root;
  frames_t frames;
  drive(
    root, frames,
    [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
    {
      CHECK(renders == 1);
      co_await press_next(loop, window);
      CHECK(renders == 1);
      const auto first = frames.back();
      const auto *was = six_run(first);
      REQUIRE(was);

      // The box cuts them: every prim is the one it was, where it was, and less of them shows.
      std::size_t before = frames.size();
      co_await press_next(loop, window);
      const auto *cut = six_run(frames.back());
      REQUIRE(cut);
      CHECK(same_drawn(frames.back(), first));
      CHECK(cut->x == was->x);
      CHECK(was->x == 30);
      CHECK(was->clip[0] == -vui::run_t::clip_none);
      CHECK(cut->clip[0] == 50);
      CHECK(renders == 2);
      CHECK(presented(frames, before) == 1);

      co_await press_next(loop, window);
      CHECK(renders == 2);

      // Larger, from the corner they had.
      before = frames.size();
      const auto second = frames.back();
      co_await press_next(loop, window);
      const auto *larger = six_run(frames.back());
      REQUIRE(larger);
      CHECK(frames.back().chunks == second.chunks);
      CHECK(larger->x == cut->x);
      CHECK(larger->y == cut->y);
      CHECK(larger->scale == 1.5f);
      CHECK(std::equal(std::begin(larger->clip), std::end(larger->clip), std::begin(cut->clip)));
      CHECK(renders == 3);
      CHECK(presented(frames, before) == 1);
    },
    [](vui::run_config_t &config) { config.chunk_threshold = 4; });
}

TEST_CASE("ui frame: the boxes it had drawn in a window of another size are drawn again")
{
  // Nothing that is as large as the window: the button, and a box.
  struct root_t : stepper_t
  {
    vui::node_t view() const
    {
      return vui::at_t{.children = {button(), vui::at_t{.x = 40, .y = 40, .children = {vui::box_t{.size = {10, 10}, .color = blue}}}}};
    }
  } root;
  counting_t counting;
  int &renders = counting.renders;
  frames_t frames;
  drive(
    root, frames,
    [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
    {
      CHECK(renders == 1);
      // The size the next frame has, with no word of it from the window: what is drawn is where
      // it was, in a window that is wider.
      const std::size_t before = frames.size();
      window.impl()->size = {340, 200};
      window.impl()->framebuffer = {340, 200};
      co_await press_next(loop, window);
      REQUIRE(frames.size() > before);
      CHECK(root.step == 1);
      CHECK(frames.back().placed.size() == 2);
      CHECK(same_drawn(frames.back(), frames[before - 1]));
      CHECK(renders == 2);
      CHECK(presented(frames, before) == 1);
    });
}

TEST_CASE("ui frame: a frame that shows a texture of the program's is drawn whenever something wakes")
{
  struct root_t : stepper_t
  {
    pictured_t pictured;
    vui::native_texture_t texture;
    root_t()
    {
      pictured.texture = &texture;
    }
    vui::node_t view() const
    {
      // Shown for two steps, then a box in its place.
      return stage({vui::at_t{.x = 40, .y = 40, .children = {vui::mount(pictured, {.show = step < 2})}}});
    }
  } root;
  // No renderer reads it: the list names it all the same.
  root.texture.handle = &root;
  counting_t counting;
  int &renders = counting.renders;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          // What is in the texture is the program's to change, with nothing here to say that it
          // did: every frame that shows it is drawn, though each is the list the last one was.
          std::size_t before = frames.size();
          int drawn = renders;
          CHECK(presented(frames, 0) == frames.size());
          co_await press_next(loop, window);
          REQUIRE(frames.size() > before);
          CHECK(same_drawn(frames.back(), frames[before - 1]));
          CHECK(presented(frames, before) == frames.size() - before);
          CHECK(renders == drawn + int(frames.size() - before));

          // A box in its place: from the frame that shows that, nothing is drawn for nothing.
          co_await press_next(loop, window);
          CHECK(root.step == 2);
          before = frames.size();
          drawn = renders;
          co_await press_next(loop, window);
          REQUIRE(frames.size() > before);
          CHECK(renders == drawn);
        });
}

namespace
{
// An image whose pixels the test changes where they are, and a line of text far below the window.
struct uploads_t : stepper_t
{
  std::shared_ptr<vui::image_data_t> pixels = std::make_shared<vui::image_data_t>();
  struct words_t
  {
    struct props_t
    {
      int step = 0;
      bool operator==(const props_t &) const = default;
    } props;
    vui::node_t view() const
    {
      // Glyphs no frame before has had, at the third step.
      return vui::text_t{.text = props.step < 3 ? "abc" : "defg", .size = 12};
    }
  } words;
  uploads_t()
  {
    pixels->width = 4;
    pixels->height = 4;
    pixels->rgba.assign(4 * 4 * 4, 255);
  }
  vui::node_t view() const
  {
    return stage({vui::at_t{.x = 40, .y = 40, .children = {vui::image_t{.size = {8, 8}, .data = pixels}}}, vui::at_t{.x = 40, .y = 900, .children = {vui::mount(words, {.step = step})}}});
  }
};
} // namespace

TEST_CASE("ui frame: what is new in an atlas is given to the renderer by the frame that put it there, whatever that frame shows")
{
  uploads_t root;
  counting_t counting;
  int &renders = counting.renders;
  frames_t frames;
  drive(
    root, frames,
    [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
    {
      // A press that changes nothing: nothing is new, nothing is drawn.
      std::size_t before = frames.size();
      int drawn = renders;
      co_await press_next(loop, window);
      REQUIRE(frames.size() > before);
      CHECK(renders == drawn);
      for (std::size_t i = before; i < frames.size(); ++i)
        CHECK(!(frames[i].new_glyphs || frames[i].new_images));

      // Other pixels in the image, where it was: the prims that show it are the ones they were.
      before = frames.size();
      root.pixels->rgba.assign(4 * 4 * 4, 40);
      ++root.pixels->version;
      co_await press_next(loop, window);
      std::size_t told = 0;
      for (std::size_t i = before; i < frames.size(); ++i)
      {
        CHECK(same_drawn(frames[i], frames[before - 1]));
        CHECK(!frames[i].new_glyphs);
        if (frames[i].new_images)
        {
          ++told;
          CHECK(frames[i].stats.presented);
        }
      }
      CHECK(told == 1);
      CHECK(renders == drawn + 1);

      // Glyphs for a text that nothing in the window shows.
      before = frames.size();
      drawn = renders;
      co_await press_next(loop, window);
      told = 0;
      for (std::size_t i = before; i < frames.size(); ++i)
      {
        CHECK(same_drawn(frames[i], frames[before - 1]));
        CHECK(!frames[i].new_images);
        if (frames[i].new_glyphs)
        {
          ++told;
          CHECK(frames[i].stats.presented);
        }
      }
      CHECK(told == 1);
      CHECK(renders == drawn + 1);
    },
    [](vui::run_config_t &config) { config.chunk_threshold = 1; });
}

TEST_CASE("ui frame: a renderer that takes over is given the frame, though it shows what the one before it had drawn")
{
  // The first fails at its second frame; the second draws from then on.
  std::array<int, 2> renders{};
  fakes_t fakes([&renders](int index)
                {
                  auto renderer = std::make_unique<fake_renderer_t>();
                  renderer->fails_at = index == 0 ? 2 : 0;
                  renderer->renders = &renders[std::size_t(std::min(index, 1))];
                  return renderer;
                });
  still_scene_t root;
  frames_t frames;
  drive(
    root, frames,
    [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
    {
      CHECK(renders[0] == 1);
      CHECK(renders[1] == 0);
      // A frame that is to be drawn only because the window says so with the frame itself, which
      // the next one does not say again.
      const std::size_t before = frames.size();
      window.impl()->damaged = true;
      co_await press_next(loop, window);
      CHECK(renders[0] == 1);
      CHECK(renders[1] == 1);
      CHECK(!frames[before].stats.presented);
      CHECK(presented(frames, before) == 1);
      CHECK(same_drawn(frames.back(), frames[before - 1]));
    },
    [](vui::run_config_t &config) { config.chunk_threshold = 4; });
}

namespace
{
// A lazy child that shows what it is given, in a window it is in view of. Its view runs when the
// list is made, after the views: what the frame shows is known only then.
struct lazy_shows_t : stepper_t
{
  struct held_t
  {
    struct props_t
    {
      bool green = false;
      bool operator==(const props_t &) const = default;
    } props;
    mutable int views = 0;
    vui::node_t view() const
    {
      ++views;
      return vui::box_t{.size = {40, 10}, .color = props.green ? green : blue};
    }
  } held;
  vui::node_t view() const
  {
    // Blue for two steps, then green.
    return stage({vui::at_t{.x = 50, .y = 60, .children = {vui::mount(held, {.green = step >= 2}).lazy({40, 10})}}});
  }
};
} // namespace

TEST_CASE("ui frame: what a lazy child comes to show is drawn")
{
  counting_t counting;
  int &renders = counting.renders;
  lazy_shows_t root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          const int settled = renders;
          CHECK(root.held.views == 1);
          co_await press_next(loop, window);
          CHECK(renders == settled);
          const auto was = frames.back();
          const std::size_t before = frames.size();
          co_await press_next(loop, window);
          CHECK(root.held.views == 2);
          CHECK(!same_drawn(frames.back(), was));
          CHECK(renders == settled + 1);
          CHECK(presented(frames, before) == 1);
        });
}
