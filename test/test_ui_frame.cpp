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
#include <chrono>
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
namespace ui = vui::ui;

namespace
{
constexpr ui::color_t red{1, 0, 0, 1};
constexpr ui::color_t green{0, 1, 0, 1};
constexpr ui::color_t blue{0, 0, 1, 1};
constexpr ui::color_t clear{0, 0, 0, 0};

// One frame: what it counted, and what it gave to be drawn.
struct frame_seen_t
{
  ui::frame_stats_t stats;
  // The list's own prims, and its runs.
  std::vector<ui::prim_t> prims;
  std::vector<ui::run_t> runs;
  // The chunks it named, each by its id and how many prims it has (G114).
  std::vector<std::pair<std::uint64_t, std::size_t>> chunks;
  // The prims its runs draw, run after run, wherever the list had them.
  std::vector<ui::prim_t> drawn;
  // The same, each where its run puts it in the window.
  std::vector<ui::prim_t> placed;
};
using frames_t = std::vector<frame_seen_t>;

using act_t = std::function<vio::task_t<void>(vio::event_loop_t &, vui::window_t &)>;
using configure_t = std::function<void(ui::run_config_t &)>;

// Run `root` in a 300x200 null window, keeping every frame: settle, then `act`, then close.
template <typename C>
void drive(C &root, frames_t &frames, act_t act, configure_t configure = {})
{
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, C &root, frames_t &frames, act_t act, configure_t configure) -> vio::task_t<void>
               {
                 vui::display_config_t display_config;
                 display_config.backend = "null";
                 display_config.frame_interval_ns = std::chrono::nanoseconds(2ms).count();
                 auto display = vui::display_t::open(loop, display_config);
                 REQUIRE(display.has_value());
                 {
                   auto window = vui::window_t::create(*display, {.size = {300, 200}});
                   ui::run_config_t config;
                   // The display list is reported first, then the frame's counts.
                   config.on_display_list = [&frames](const ui::display_list_t &list)
                   {
                     auto &frame = frames.emplace_back();
                     frame.prims.assign(list.prims.begin(), list.prims.end());
                     frame.runs.assign(list.runs.begin(), list.runs.end());
                     for (const auto &chunk : list.chunks)
                       frame.chunks.emplace_back(chunk.id, chunk.prims.size());
                     for (const auto &run : list.runs)
                     {
                       const auto prims = ui::run_prims(list, run);
                       frame.drawn.insert(frame.drawn.end(), prims.begin(), prims.end());
                       for (auto prim : prims)
                       {
                         prim.x = run.x + prim.x * run.scale;
                         prim.y = run.y + prim.y * run.scale;
                         frame.placed.push_back(prim);
                       }
                     }
                   };
                   config.on_stats = [&frames](const ui::frame_stats_t &stats)
                   {
                     if (!frames.empty())
                       frames.back().stats = stats;
                   };
                   if (configure)
                     configure(config);
                   auto running = ui::run(*window, root, std::move(config));
                   (void)co_await vio::sleep(loop, 40ms);
                   co_await act(loop, *window);
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, root, frames, std::move(act), std::move(configure)));
}

vio::task_t<void> settle(vio::event_loop_t &loop)
{
  (void)co_await vio::sleep(loop, 40ms);
}

void click(vui::window_t &window, vui::point_t at)
{
  window.impl()->on_input(vui::pointer_move_event_t{at});
  window.impl()->on_input(vui::pointer_button_event_t{vui::button_t::left, true, at});
  window.impl()->on_input(vui::pointer_button_event_t{vui::button_t::left, false, at});
  window.impl()->on_input(vui::pointer_move_event_t{{900, 900}});
}

// What a test's root is built on: a red button in the window's top left corner, 20 units square,
// and a step that each press of it moves on by one.
struct stepper_t
{
  ui::pressable_t next;
  int step = 0;

  [[nodiscard]] ui::node_t button() const
  {
    return ui::box_t{.size = {20, 20}, .color = red, .events = next};
  }
  // The window, with its children at its top left.
  [[nodiscard]] ui::node_t stage(std::vector<ui::node_t> children) const
  {
    children.insert(children.begin(), button());
    return ui::box_t{.size = {300, 200}, .color = clear, .align_x = ui::align_t::start, .align_y = ui::align_t::start, .children = std::move(children)};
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

  ui::behaviour_t behave(ui::scope_t &)
  {
    auto presses = ui::subscribe<ui::press_event_t>(next);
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

// A pressable box whose view never asks where it is.
struct plain_t
{
  ui::pressable_t press;
  mutable int views = 0;
  ui::node_t view() const
  {
    ++views;
    return ui::box_t{.size = {30, 20}, .color = green, .events = press};
  }
};

// One whose view does.
struct reader_t
{
  ui::pressable_t press;
  mutable int views = 0;
  mutable ui::rect_t seen;
  ui::node_t view() const
  {
    ++views;
    seen = press.bounds();
    return ui::box_t{.size = {30, 20}, .color = blue, .events = press};
  }
};

struct moved_pair_t : stepper_t
{
  reader_t reader;
  plain_t plain;
  ui::node_t view() const
  {
    return stage({ui::at_t{.x = at({40.0f, 80.0f, 120.0f}), .y = 40, .children = {ui::row_t{.children = {ui::mount(reader), ui::mount(plain)}}}}});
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
          CHECK(root.reader.seen == ui::rect_t{40, 40, 30, 20});
          CHECK(root.plain.views == 1);
          co_await press_next(loop, window);
          CHECK(root.reader.views == 3);
          CHECK(root.reader.seen == ui::rect_t{80, 40, 30, 20});
          CHECK(root.plain.views == 1);
          // Where it is was kept all the same, for whoever asks: from here on a move runs its view.
          CHECK(root.plain.press.bounds() == ui::rect_t{110, 40, 30, 20});
          CHECK(root.plain.press.laid_out() == ui::rect_t{110, 40, 30, 20});
          co_await press_next(loop, window);
          CHECK(root.reader.views == 4);
          CHECK(root.plain.views == 2);
          CHECK(root.plain.press.bounds() == ui::rect_t{150, 40, 30, 20});
        });
}

// ---- chunks a renderer keeps between frames (G114)

namespace
{
// A renderer that draws nothing. One that keeps chunks counts, as a real one does, the prims it
// would have had to be sent: those of the chunks it does not hold.
struct fake_renderer_t final : ui::detail::renderer_t
{
  bool keeps = true;
  bool fails = false;
  ui::detail::prim_store_t store;
  std::size_t last_sent = 0;

  bool render(const ui::display_list_t &list) override
  {
    if (fails)
      return false;
    last_sent = keeps ? store.plan(list).sent : list.prims.size();
    return true;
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
    ui::detail::set_renderer_source([make = std::move(make), made = 0](vui::window_t &) mutable -> std::unique_ptr<ui::detail::renderer_t> { return make(made++); });
  }
  fakes_t(const fakes_t &) = delete;
  fakes_t &operator=(const fakes_t &) = delete;
  ~fakes_t()
  {
    ui::detail::set_renderer_source({});
  }
};

// Six boxes in a row: with the threshold at four, a chunk of their own.
struct six_t
{
  mutable int views = 0;
  ui::node_t view() const
  {
    ++views;
    std::vector<ui::node_t> cells;
    for (int i = 0; i < 6; ++i)
      cells.push_back(ui::box_t{.size = {10, 10}, .color = green});
    return ui::row_t{.gap = 2, .children = std::move(cells)};
  }
};

// A blue box that grows at the first step, and the six, which move along at the second.
struct kept_scene_t : stepper_t
{
  six_t six;
  ui::node_t view() const
  {
    return stage({ui::at_t{.x = 40, .y = 0, .children = {ui::box_t{.size = {at({10, 30, 30}), 10}, .color = blue}}},
                  ui::at_t{.x = at({60.0f, 60.0f, 100.0f}), .y = 40, .children = {ui::mount(six)}}});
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
    [](ui::run_config_t &config) { config.chunk_threshold = 4; });
  run.six_views = root.six.views;
}

bool same_prims(const std::vector<ui::prim_t> &a, const std::vector<ui::prim_t> &b)
{
  return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(ui::prim_t)) == 0);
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
  const auto &moved = frames[run.moved - 1];
  CHECK(chunk_of(moved, 6) == six);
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
    CHECK(frames[i].stats.sent <= rest_prims);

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
  ui::pressable_t press;
  mutable int views = 0;
  int started = 0;
  int stopped = 0;

  ui::node_t view() const
  {
    ++views;
    return ui::box_t{.size = {4 + props.value, 4}, .color = green, .events = press};
  }

  ui::behaviour_t behave(ui::scope_t &scope)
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
    auto presses = ui::subscribe<ui::press_event_t>(press);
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
  ui::node_t view() const
  {
    ++views;
    std::vector<ui::node_t> cells;
    for (const auto &leaf : leaves)
      cells.push_back(ui::mount(*leaf));
    return ui::row_t{.gap = 1, .children = std::move(cells)};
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
  ui::node_t view() const
  {
    std::vector<ui::node_t> all;
    for (const auto &row : rows)
      all.push_back(ui::mount(*row));
    return stage({ui::at_t{.x = 30, .y = 0, .children = {ui::column_t{.gap = 1, .children = std::move(all)}}}});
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
  ui::node_t view() const
  {
    ++views;
    std::vector<ui::node_t> children;
    if (props.holds)
      children.push_back(ui::mount(*props.holds));
    return ui::box_t{.size = {40, 20}, .color = blue, .align_x = ui::align_t::start, .align_y = ui::align_t::start, .children = std::move(children)};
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
  ui::scope_t *leaf_scope = nullptr;

  ui::node_t view() const
  {
    const auto [a, b] = at(steps);
    return stage({ui::at_t{.x = 30, .y = 0, .children = {ui::mount(first, {.holds = a ? &leaf : nullptr})}}, ui::at_t{.x = 80, .y = 0, .children = {ui::mount(second, {.holds = b ? &leaf : nullptr})}}});
  }

  ui::behaviour_t behave(ui::scope_t &scope)
  {
    auto presses = ui::subscribe<ui::press_event_t>(next);
    while (co_await presses)
    {
      ++step;
      if (with_leaf)
        ui::invalidate(scope, leaf);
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
      ui::node_t view() const
      {
        std::vector<ui::node_t> children;
        if (step == 0)
          children.push_back(ui::at_t{.x = 30, .y = 0, .children = {ui::mount(first, {.holds = &leaf})}});
        children.push_back(ui::at_t{.x = 80, .y = 0, .children = {ui::mount(second, {.holds = &leaf})}});
        return stage(std::move(children));
      }
      ui::behaviour_t behave(ui::scope_t &scope)
      {
        auto presses = ui::subscribe<ui::press_event_t>(next);
        while (co_await presses)
        {
          ++step;
          ui::invalidate(scope, leaf);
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
  mutable ui::scope_t *scope = nullptr;
  int until = 4;
  ui::node_t view() const
  {
    ++views;
    if (scope && views < until)
      scope->invalidate();
    return ui::box_t{.size = {10 + views, 10}, .color = green};
  }
  ui::behaviour_t behave(ui::scope_t &own)
  {
    scope = &own;
    own.invalidate();
    auto presses = ui::subscribe<ui::press_event_t>(never);
    while (co_await presses)
    {
    }
  }
  ui::pressable_t never;
};

// One whose behaviour asks for its view once more as it ends.
struct parting_t
{
  mutable int views = 0;
  int parted = 0;
  ui::pressable_t never;
  ui::node_t view() const
  {
    ++views;
    return ui::box_t{.size = {10, 10}, .color = green};
  }
  ui::behaviour_t behave(ui::scope_t &scope)
  {
    auto presses = ui::subscribe<ui::press_event_t>(never);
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
    ui::node_t view() const
    {
      return stage({ui::at_t{.x = 30, .y = 0, .children = {ui::mount(ticking)}}});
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
    ui::node_t view() const
    {
      std::vector<ui::node_t> children;
      if (step != 1)
        children.push_back(ui::at_t{.x = 30, .y = 0, .children = {ui::mount(parting)}});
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
    ui::node_t view() const
    {
      return stage({ui::at_t{.x = 30, .y = 0, .children = {ui::mount(leaf, {.value = step})}}});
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
  ui::scope_t *scope = nullptr;
  ui::pressable_t never;
  ui::node_t view() const
  {
    ++views;
    return ui::box_t{.size = {width, 10}, .color = blue};
  }
  ui::behaviour_t behave(ui::scope_t &own)
  {
    scope = &own;
    auto presses = ui::subscribe<ui::press_event_t>(never);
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
  ui::node_t view() const
  {
    ++views;
    if (other->scope && other->width != told)
    {
      told = other->width;
      other->scope->invalidate();
    }
    return ui::box_t{.size = {10, 10}, .color = green};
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
    ui::node_t view() const
    {
      // The lazy child first, so that what it asks for is drawn after it in the same frame.
      return stage({ui::at_t{.x = 30, .y = 0, .children = {ui::mount(poking).lazy({10, 10})}}, ui::at_t{.x = 60, .y = 0, .children = {ui::mount(wide)}}});
    }
    ui::behaviour_t behave(ui::scope_t &scope)
    {
      auto presses = ui::subscribe<ui::press_event_t>(next);
      while (co_await presses)
      {
        ++step;
        wide.width = 20;
        ui::invalidate(scope, poking);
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
  ui::scope_t *scope = nullptr;
  ui::pressable_t never;
  ui::node_t view() const
  {
    ++views;
    std::vector<ui::node_t> children;
    if (holds)
      children.push_back(ui::mount(*leaf));
    return ui::box_t{.size = {300, 200}, .color = clear, .align_x = ui::align_t::start, .align_y = ui::align_t::start, .children = std::move(children)};
  }
  ui::behaviour_t behave(ui::scope_t &own)
  {
    scope = &own;
    auto presses = ui::subscribe<ui::press_event_t>(never);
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
                     ui::run_config_t config;
                     config.on_display_list = [&count](const ui::display_list_t &list)
                     {
                       count = 0;
                       for (const auto &run : list.runs)
                       {
                         for (const auto &prim : ui::run_prims(list, run))
                           count += prim.fill.g == 1 && prim.fill.r == 0 ? 1 : 0;
                       }
                     };
                     return config;
                   };
                   auto running_one = ui::run(*one, first, counting(in_one));
                   auto running_two = ui::run(*two, second, counting(in_two));
                   co_await settle(loop);
                   REQUIRE(first.scope != nullptr);
                   REQUIRE(second.scope != nullptr);
                   auto &from = ui::detail::scope_runtime(*first.scope);
                   auto &to = ui::detail::scope_runtime(*second.scope);
                   CHECK(leaf.started == 1);
                   CHECK(in_one == 1);
                   CHECK(in_two == 0);

                   // Taken, with no view in the second window to mount it: it ends there. The
                   // first window's view did not run and mounts it still, so it starts again there.
                   REQUIRE(ui::detail::runtime_adopt(to, from, ui::mount(leaf), {}));
                   co_await settle(loop);
                   CHECK(leaf.stopped == 1);
                   CHECK(leaf.started == 2);
                   CHECK(first.views == 1);
                   CHECK(second.views == 1);
                   CHECK(in_one == 1);
                   CHECK(in_two == 0);

                   // Taken as the views change hands: it goes on as it was, in the second window.
                   REQUIRE(ui::detail::runtime_adopt(to, from, ui::mount(leaf), {}));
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
    ui::node_t view() const
    {
      std::vector<ui::node_t> all;
      all.reserve(leaves.size());
      for (const auto &leaf : leaves)
        all.push_back(ui::mount(*leaf));
      return stage({ui::at_t{.x = 30, .y = 0, .children = {ui::column_t{.children = std::move(all)}}}});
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
