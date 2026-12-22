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

// A stress test of how many components are mounted, where the chips (ui_chips.cpp) are one of how
// much is drawn: rows of cells, every cell a component of its own that draws one box, and one small
// thing changing each frame. What a frame costs should follow what changed, not what is mounted.
//
//   vui_ui_tree            400 rows of 250 cells, one cell changing colour, until the window closes
//   vui_ui_tree --bench    each case below for three seconds, then a table
//   vui_ui_tree 500        the first case for 500 ms
//
// The cases differ in what the tree is and in what changes:
//   - one cell changes: its row is told which, as props, so three views run (root, row, cell);
//   - a box beside the tree changes: nothing in the tree does;
//   - the whole tree is moved, every cell with an input source: no view but the root's has anything new, and
//     every input source's box is somewhere else. By a unit a step, and back after 61 of them, so
//     that no two frames find it in the same place however many steps apart they are;
//   - rows too small to hold a chunk of their own (G29), one cell changing: the rows' prims are all
//     in the root's chunk;
//   - 100,000 rows mounted lazy (G112), a few hundred of them in view, a box beside them changing;
//   - a box inside one row changes, by itself: no view runs but its own, and the row and the root
//     it is in keep their layouts (G117). With 400 rows, and with 100,000 lazy ones.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

#include <vio/event_loop.h>
#include <vio/operation/sleep.h>
#include <vio/run.h>
#include <vui/ui/ui.h>
#include <vui/vui.h>

using namespace std::chrono_literals;

namespace
{
enum class change_t
{
  cell,
  beside,
  moved,
  in_row,
};

struct case_t
{
  const char *name;
  int rows;
  int cells;
  change_t change;
  bool with_input = false;
  bool lazy = false;
  int cell_height = 1;
};

constexpr case_t cases[] = {
  {"one cell changes", 400, 250, change_t::cell},
  {"a box beside the tree changes", 400, 250, change_t::beside},
  {"moved a unit, every cell with an input source", 400, 250, change_t::moved, true},
  {"rows of 50 in one chunk, one cell changes", 2000, 50, change_t::cell},
  {"100,000 lazy rows, a box beside changes", 100000, 4, change_t::beside, false, true, 2},
  {"a box in one row changes", 400, 250, change_t::in_row},
  {"100,000 lazy rows, a box in one row changes", 100000, 4, change_t::in_row, false, true, 2},
};

constexpr int cell_width = 3;

// What the case being shown is; the views read it.
const case_t *shown = &cases[0];

struct sample_t
{
  double views = 0;
  double layout = 0;
  double list = 0;
  double render = 0;
  std::size_t views_run = 0;
  std::size_t components = 0;
  std::size_t prims = 0;
  std::size_t runs = 0;
  std::size_t items = 0;
  // Prims the renderer was sent, of those drawn (G114).
  std::size_t sent = 0;
  // Entries of layouts the frame went through after its views (G117).
  std::size_t entries = 0;
};
std::vector<sample_t> *recording = nullptr;

struct cell_t
{
  struct props_t
  {
    int value = 0;
    friend bool operator==(const props_t &, const props_t &) = default;
  };
  props_t props;
  vui::input_source_t press;
  vui::node_t view() const
  {
    const float warm = float(props.value % 7) / 7.0f;
    vui::box_t box{.size = {cell_width, shown->cell_height}, .color = props.value ? vui::color_t{1, warm, 0.2f, 1} : vui::color_t{0.2f, 0.5f, 0.6f, 1}};
    if (shown->with_input)
      box.events = press;
    return box;
  }
};

// A box that changes by itself, so that no view but its own has reason to run: beside the tree,
// or in one of its rows. Another grey each step, so that every frame has another to draw however
// many steps it is behind.
struct beside_t
{
  change_t when = change_t::beside;
  int value = 0;
  vui::node_t view() const
  {
    const float grey = 0.3f + 0.7f * float(value % 251) / 250.0f;
    return vui::box_t{.size = {8, when == change_t::beside ? 8 : shown->cell_height}, .color = {grey, grey, grey, 1}};
  }
  vui::behaviour_t behave(vui::scope_t &scope)
  {
    while (shown->change == when && co_await vio::sleep(scope.loop(), 3ms, scope.token()))
      ++value;
    co_return;
  }
};

struct row_t;
// The row with a box of its own in it, when the case is that one.
const row_t *with_box = nullptr;

struct row_t
{
  struct props_t
  {
    // The cell that is not as the others are, and what it shows.
    int hot = -1;
    int value = 0;
    friend bool operator==(const props_t &, const props_t &) = default;
  };
  props_t props;
  std::vector<cell_t> cells;
  beside_t own{change_t::in_row};
  vui::node_t view() const
  {
    std::vector<vui::node_t> nodes;
    nodes.reserve(cells.size() + 1);
    for (std::size_t i = 0; i < cells.size(); ++i)
      nodes.push_back(vui::mount(cells[i], cell_t::props_t{int(i) == props.hot ? props.value : 0}));
    if (this == with_box)
      nodes.push_back(vui::mount(own));
    return vui::row_t{.children = std::move(nodes)};
  }
};

struct tree_t
{
  std::vector<row_t> rows;
  beside_t beside;
  // Whether to measure for three seconds and close, or to run until the window is closed.
  bool bench = false;
  int hot_row = 0;
  int hot_cell = 0;
  int value = 1;
  int moved = 0;

  vui::node_t view() const
  {
    std::vector<vui::node_t> nodes;
    nodes.reserve(rows.size());
    for (std::size_t i = 0; i < rows.size(); ++i)
    {
      const bool hot = int(i) == hot_row && shown->change == change_t::cell;
      auto row = vui::mount(rows[i], row_t::props_t{hot ? hot_cell : -1, hot ? value : 0});
      if (shown->lazy)
        nodes.push_back(std::move(row).lazy({int(rows[i].cells.size()) * cell_width, shown->cell_height}));
      else
        nodes.push_back(std::move(row));
    }
    return vui::box_t{.color = {0.1f, 0.1f, 0.12f, 1},
                      .align_x = vui::align_t::start,
                      .align_y = vui::align_t::start,
                      .children = {vui::at_t{.x = float(moved % 61), .children = {vui::column_t{.children = {vui::mount(beside), vui::column_t{.children = std::move(nodes)}}}}}}};
  }

  // The steps the clock says are due: one for every 3 ms, however many frames that was.
  void step_to(int due, int &done, unsigned &random)
  {
    for (; done < due; ++done)
    {
      if (shown->change == change_t::moved)
      {
        ++moved;
        continue;
      }
      random = random * 1664525u + 1013904223u;
      hot_row = int((random >> 8) % unsigned(rows.size()));
      hot_cell = int((random >> 16) % unsigned(rows[0].cells.size()));
      ++value;
    }
  }

  vui::behaviour_t behave(vui::scope_t &scope)
  {
    auto &loop = scope.loop();
    if (!co_await vio::sleep(loop, 700ms, scope.token()))
      co_return;
    std::vector<sample_t> samples;
    if (bench)
      recording = &samples;
    const auto start = std::chrono::steady_clock::now();
    if (shown->change == change_t::beside || shown->change == change_t::in_row)
    {
      // Waking would run this view, which is not what is being measured.
      if (!co_await vio::sleep(loop, bench ? 3000ms : 24h, scope.token()))
        co_return;
      // As did the waking that began the measuring: the first frame is that one's, and not the
      // case's.
      if (!samples.empty())
        samples.erase(samples.begin());
    }
    else
    {
      int done = 0;
      unsigned random = 12345;
      for (std::chrono::steady_clock::duration elapsed{}; !bench || elapsed < 3s; elapsed = std::chrono::steady_clock::now() - start)
      {
        step_to(1 + int(elapsed / 3ms), done, random);
        if (!co_await vio::sleep(loop, 1ms, scope.token()))
          co_return;
      }
    }
    recording = nullptr;
    sample_t sum;
    for (const auto &sample : samples)
    {
      sum.views += sample.views;
      sum.layout += sample.layout;
      sum.list += sample.list;
      sum.render += sample.render;
      sum.views_run += sample.views_run;
      sum.sent += sample.sent;
      sum.entries += sample.entries;
    }
    const double n = double(std::max<std::size_t>(samples.size(), 1));
    const sample_t last = samples.empty() ? sample_t{} : samples.back();
    std::printf("%-44s %10zu %6zu %10.1f %8.2f %8.2f %8.2f %8.2f %8zu %8.0f %6zu %7zu %8.0f\n", shown->name, last.components, samples.size(), double(sum.views_run) / n, sum.views / n, sum.layout / n, sum.list / n, sum.render / n,
                last.prims, double(sum.sent) / n, last.runs, last.items, double(sum.entries) / n);
    std::fflush(stdout);
    scope.window().close();
  }
};

vio::task_t<int> show(vio::event_loop_t &loop, vui::display_t &display, const case_t &which, bool bench, std::chrono::milliseconds limit)
{
  shown = &which;
  auto window = vui::window_t::create(display, {.title = "vui: a tree of components", .size = {1400, 900}});
  if (!window)
    co_return 1;
  auto closing = [](vio::event_loop_t &loop, vui::window_t &window, std::chrono::milliseconds limit) -> vio::task_t<void>
  {
    auto requests = window.subscribe<vui::close_request_t>();
    if (limit.count() > 0)
      (void)co_await vio::sleep(loop, limit);
    else
      co_await requests;
    window.close();
  }(loop, *window, limit);
  auto tree = std::make_unique<tree_t>();
  tree->bench = bench;
  tree->rows = std::vector<row_t>(std::size_t(which.rows));
  for (auto &row : tree->rows)
    row.cells = std::vector<cell_t>(std::size_t(which.cells));
  with_box = which.change == change_t::in_row ? &tree->rows[std::min<std::size_t>(40, tree->rows.size() - 1)] : nullptr;
  vui::run_config_t config;
  config.on_stats = [](const vui::frame_stats_t &s)
  {
    if (!recording)
      return;
    const auto ms = [](std::chrono::nanoseconds d) { return double(d.count()) / 1e6; };
    recording->push_back({ms(s.views), ms(s.layout), ms(s.display_list), ms(s.render - s.present), s.views_run, s.components, s.prims, s.runs, s.items, s.sent, s.entries});
  };
  co_await vui::run(*window, *tree, std::move(config));
  if (!bench)
    co_await std::move(closing);
  co_return 0;
}
} // namespace

int main(int argc, char **argv)
{
  const bool bench = argc > 1 && std::strcmp(argv[1], "--bench") == 0;
  const auto limit = std::chrono::milliseconds(!bench && argc > 1 ? std::atoi(argv[1]) : 0);
  return vio::run(
    [bench, limit](vio::event_loop_t &loop) -> vio::task_t<int>
    {
      auto display = vui::display_t::open(loop);
      if (!display)
      {
        std::fprintf(stderr, "no display: %s\n", display.error().msg.c_str());
        co_return 1;
      }
      if (!bench)
        co_return co_await show(loop, *display, cases[0], false, limit);
      std::printf("%-44s %10s %6s %10s %8s %8s %8s %8s %8s %8s %6s %7s %8s\n", "case", "components", "frames", "views run", "views", "layout", "list", "render", "prims", "sent", "runs", "items", "entries");
      for (const auto &which : cases)
      {
        if (const int failed = co_await show(loop, *display, which, true, 0ms))
          co_return failed;
      }
      std::printf("(three seconds each; ms are CPU time per frame on the loop thread, averaged, render without its wait for the display; views run, sent, the prims the renderer was sent, and entries, the entries of layouts gone through after the views, are per frame)\n");
      co_return 0;
    });
}
