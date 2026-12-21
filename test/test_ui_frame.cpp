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
#include <functional>
#include <optional>
#include <vector>

#include <vio/event_loop.h>
#include <vio/operation/sleep.h>
#include <vio/task.h>
#include <vui/ui/ui.h>
#include <vui/vui.h>

#include "gui_test_helpers.h"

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
  std::vector<ui::prim_t> prims;
  std::vector<ui::run_t> runs;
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
