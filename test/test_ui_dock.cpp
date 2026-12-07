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

// G111: panels that leave their window. On the null backend, which places windows but has no window
// system: the display carries the drag itself, from the pointer of the window the button is held on.

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <vio/event_loop.h>
#include <vio/operation/sleep.h>
#include <vio/task.h>
#include <vui/ui/ui.h>
#include <vui/ui/widgets.h>
#include <vui/vui.h>

#include "gui_test_helpers.h"
#include "ui_dock.h"

using namespace std::chrono_literals;
namespace ui = vui::ui;

namespace
{
// How often the first window has been laid out, which is what a pause watches to know that the
// windows have come to rest.
int layouts = 0;

vio::task_t<void> settle(vio::event_loop_t &loop);

struct seen_t
{
  ui::rect_t rect;
  const ui::pressable_t *source = nullptr;
};

using act_t = std::function<vio::task_t<void>(vio::event_loop_t &, vui::window_t &)>;

template <typename C>
void drive(C &root, std::vector<seen_t> &seen, act_t act)
{
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, C &root, std::vector<seen_t> &seen, act_t act) -> vio::task_t<void>
               {
                 vui::display_config_t display_config;
                 display_config.backend = "null";
                 display_config.frame_interval_ns = std::chrono::nanoseconds(2ms).count();
                 auto display = vui::display_t::open(loop, display_config);
                 REQUIRE(display.has_value());
                 {
                   auto window = vui::window_t::create(*display, {.size = {400, 300}});
                   ui::run_config_t config;
                   layouts = 0;
                   config.on_layout = [&seen](std::span<const ui::draw_item_t> items)
                   {
                     ++layouts;
                     seen.clear();
                     for (const auto &item : items)
                       seen.push_back({item.rect, item.box->events.source});
                   };
                   auto running = ui::run(*window, root, std::move(config));
                   co_await settle(loop);
                   co_await act(loop, *window);
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, root, seen, std::move(act)));
}

// The pause between a test's steps: time for the windows to take what was sent, lay out and draw.
// A machine slow enough to hold the loop for longer than the pause (macOS CI, the first time a
// window shapes its text) lets the pause's timer fire ahead of what was queued behind, and a test
// then aims by a layout that is a step old. So it goes on in short turns until one has passed in
// which the first window was not laid out again and no turn ran late.
vio::task_t<void> settle(vio::event_loop_t &loop)
{
  using clock = std::chrono::steady_clock;
  (void)co_await vio::sleep(loop, 40ms);
  for (int round = 0; round < 200; ++round)
  {
    const int before = layouts;
    bool late = false;
    for (int turn = 0; turn < 3; ++turn)
    {
      const auto started = clock::now();
      (void)co_await vio::sleep(loop, 2ms);
      late = late || clock::now() - started > 25ms;
    }
    if (layouts == before && !late)
      break;
  }
}

ui::rect_t rect_of(const std::vector<seen_t> &seen, const ui::pressable_t *source)
{
  for (const auto &s : seen)
  {
    if (s.source == source)
      return s.rect;
  }
  return {};
}

void move(vui::window_t &window, vui::point_t at)
{
  window.impl()->on_input(vui::pointer_move_event_t{at});
}

void button(vui::window_t &window, vui::point_t at, bool pressed)
{
  window.impl()->on_input(vui::pointer_button_event_t{vui::button_t::left, pressed, at});
}

// A press on `at` and a move far enough from it to be a drag. The button stays down.
vio::task_t<void> drag_from(vio::event_loop_t &loop, vui::window_t &window, vui::point_t at)
{
  move(window, at);
  co_await settle(loop);
  button(window, at, true);
  co_await settle(loop);
  move(window, {at.x + 12, at.y + 12});
  co_await settle(loop);
}

// A tab dragged out of the window and let go over nothing: its panel floats.
vio::task_t<void> tear_out(vio::event_loop_t &loop, vui::window_t &window, vui::point_t tab)
{
  co_await drag_from(loop, window, tab);
  move(window, {600, 150});
  co_await settle(loop);
  button(window, {600, 150}, false);
  co_await settle(loop);
}

// The pointer, held on `source` which it carries, taken over `at` in `target`. The window moves
// under the pointer, so where the pointer is on it is asked again once it has. Gives where the
// pointer is on `source` in the end.
vio::task_t<vui::point_t> carry_to(vio::event_loop_t &loop, vui::window_t &source, vui::window_t &target, vui::point_t at)
{
  for (int i = 0; i < 2; ++i)
  {
    const auto to = target.position().value();
    const auto from = source.position().value();
    move(source, {to.x + at.x - from.x, to.y + at.y - from.y});
    co_await settle(loop);
  }
  const auto to = target.position().value();
  const auto from = source.position().value();
  co_return vui::point_t{to.x + at.x - from.x, to.y + at.y - from.y};
}

vui::point_t centre(const ui::rect_t &r)
{
  return {r.x + r.width / 2.0, r.y + r.height / 2.0};
}

// The tabs of the leaf that fills `place`, left to right: what its strip holds, the strip itself
// being as wide as the place.
std::vector<ui::rect_t> tabs_in(const std::vector<seen_t> &seen, const ui::rect_t &place)
{
  std::vector<ui::rect_t> tabs;
  for (const auto &s : seen)
  {
    const auto &r = s.rect;
    if (s.source && r.y == place.y && r.height > 0 && r.height < 40 && r.x >= place.x && r.width < place.width && r.x + r.width <= place.x + place.width)
      tabs.push_back(r);
  }
  std::sort(tabs.begin(), tabs.end(), [](const ui::rect_t &a, const ui::rect_t &b) { return a.x < b.x; });
  return tabs;
}

// Where a panel is, by its component.
ui::detail::dock_panel_info_t where(ui::scope_t &scope, const void *component)
{
  for (auto &info : ui::detail::dock_panels(scope))
  {
    if (info.component == component)
      return info;
  }
  return {};
}

// The middle of the square a drag is aimed at to go to one side of a leaf, as the manager lays the
// squares out: `side` is 0 for the middle, then left, right, top, bottom.
vui::point_t target(const ui::rect_t &leaf, int side)
{
  const int size = std::clamp((std::min(leaf.width, leaf.height) - 24) / 3, 12, 34);
  const double x = leaf.x + (leaf.width - size) / 2 + size / 2.0;
  const double y = leaf.y + (leaf.height - size) / 2 + size / 2.0;
  const double step = size + 6;
  switch (side)
  {
  case 1:
    return {x - step, y};
  case 2:
    return {x + step, y};
  case 3:
    return {x, y - step};
  case 4:
    return {x, y + step};
  default:
    return {x, y};
  }
}

// A panel: it counts how often its behaviour started and what it heard, and shows what it is given.
struct panel_t
{
  struct props_t
  {
    int value = 0;
    friend bool operator==(const props_t &, const props_t &) = default;
  };
  props_t props;
  ui::pressable_t body;
  int started = 0;
  int ended = 0;
  int presses = 0;
  mutable int seen_value = -1;
  vui::window_t *window = nullptr;

  ui::node_t view() const
  {
    seen_value = props.value;
    return ui::box_t{.size = {120, 80}, .events = body};
  }
  ui::behaviour_t behave(ui::scope_t &scope)
  {
    struct ended_t
    {
      int &count;
      ~ended_t()
      {
        ++count;
      }
    } at_end{ended};
    ++started;
    auto pressed = ui::subscribe<ui::press_event_t>(body);
    while (co_await pressed)
    {
      ++presses;
      window = &scope.window();
    }
  }
};

// Two panels side by side, each in a box the test can find.
struct root_t
{
  panel_t left, right;
  ui::pressable_t slot_left, slot_right;
  bool show_left = true;
  bool show_right = true;
  int value = 0;
  ui::scope_t *scope = nullptr;
  ui::pressable_t poke;
  // Where the left panel is said to be when the program ends.
  std::optional<ui::docked_t> left_at_end;

  ui::node_t view() const
  {
    ui::row_t row{.align = ui::align_t::stretch};
    ui::box_t first{.events = slot_left, .grow = 1, .align_x = ui::align_t::stretch, .align_y = ui::align_t::stretch};
    if (show_left)
      first.children.push_back(ui::mount(left, {.value = value}).dockable({.title = "Left"}));
    row.children.push_back(std::move(first));
    ui::box_t second{.events = slot_right, .grow = 1, .align_x = ui::align_t::stretch, .align_y = ui::align_t::stretch};
    if (show_right)
      second.children.push_back(ui::mount(right).dockable({.title = "Right"}));
    row.children.push_back(std::move(second));
    return row;
  }
  ui::behaviour_t behave(ui::scope_t &s)
  {
    struct at_end_t
    {
      root_t &root;
      ui::scope_t &scope;
      ~at_end_t()
      {
        root.left_at_end = ui::docked(scope, root.left);
      }
    } at_end{*this, s};
    scope = &s;
    // Woken by the test after it changed what the view shows.
    auto pokes = ui::subscribe<ui::press_event_t>(poke);
    while (co_await pokes)
    {
    }
  }
};

// Where the tab of the only panel in a place is: its top left corner.
vui::point_t tab_of(const ui::rect_t &place)
{
  return {place.x + 12.0, place.y + 8.0};
}
} // namespace

TEST_CASE("ui dock: a dragged tab takes its panel into a window of its own, behaviours running")
{
  root_t root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          const auto home = rect_of(seen, &root.slot_left);
          REQUIRE(home.width > 100);
          auto at = where(*root.scope, &root.left);
          CHECK(at.home);
          CHECK(!at.floating);
          CHECK(at.window == &window);
          CHECK(root.left.started == 1);

          co_await drag_from(loop, window, tab_of(home));
          at = where(*root.scope, &root.left);
          CHECK(at.floating);
          CHECK(!at.home);
          REQUIRE(at.window != nullptr);
          CHECK(at.window != &window);
          auto *floating = at.window;
          // The window goes with the pointer: its content is where the pointer is, less where the
          // tab was held.
          const auto before = floating->position();
          REQUIRE(before.has_value());
          move(window, {600, 150});
          co_await settle(loop);
          const auto after = floating->position();
          REQUIRE(after.has_value());
          CHECK(after->x - before->x == doctest::Approx(600 - (home.x + 12.0 + 12)));
          // Let go over nothing: it stays out, and is not seen through.
          button(window, {600, 150}, false);
          co_await settle(loop);
          at = where(*root.scope, &root.left);
          CHECK(at.floating);
          CHECK(at.window == floating);
          CHECK(floating->impl()->opacity == 1.0f);
          // The same behaviour all along, now hearing its new window.
          CHECK(root.left.started == 1);
          CHECK(root.left.ended == 0);
          move(*floating, {60, 80});
          co_await settle(loop);
          button(*floating, {60, 80}, true);
          button(*floating, {60, 80}, false);
          co_await settle(loop);
          CHECK(root.left.presses == 1);
          CHECK(root.left.window == floating);
          // What the parent gives its child reaches it out there.
          root.value = 7;
          root.scope->invalidate();
          co_await settle(loop);
          co_await settle(loop);
          CHECK(root.left.seen_value == 7);
          CHECK(root.right.started == 1);
        });
  CHECK(root.left.started == 1);
  CHECK(root.left.ended == 1);
}

TEST_CASE("ui dock: a floating panel is dropped beside another, and closing its window sends it home")
{
  root_t root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          const auto home = rect_of(seen, &root.slot_left);
          co_await tear_out(loop, window, tab_of(home));
          auto at = where(*root.scope, &root.left);
          REQUIRE(at.floating);
          auto *floating = at.window;

          // By its tab, in its own window: the window is carried, and the pointer is over the
          // other panel's right-hand square in the first window.
          const vui::point_t grab{12, 8};
          co_await drag_from(loop, *floating, grab);
          // Where the other panel is now that the first has left its home and a drag is on.
          const auto other = rect_of(seen, &root.slot_right);
          REQUIRE(other.width > 100);
          const auto aim = target(other, 2);
          const auto window_at = window.position().value();
          auto floating_at = floating->position().value();
          move(*floating, {window_at.x + aim.x - floating_at.x, window_at.y + aim.y - floating_at.y});
          co_await settle(loop);
          // The window moved under the pointer; the pointer is where it was on the screen.
          floating_at = floating->position().value();
          const vui::point_t held{window_at.x + aim.x - floating_at.x, window_at.y + aim.y - floating_at.y};
          move(*floating, held);
          co_await settle(loop);
          // Over a place the window it carries is seen through, or it would hide the squares.
          CHECK(floating->impl()->opacity < 1.0f);
          button(*floating, held, false);
          co_await settle(loop);
          co_await settle(loop);

          at = where(*root.scope, &root.left);
          CHECK(!at.floating);
          CHECK(!at.home);
          CHECK(at.window == &window);
          CHECK(root.left.started == 1);
          // Beside the other panel, in its place: both bodies in the right half, the newcomer right.
          const auto left_body = rect_of(seen, &root.left.body);
          const auto right_body = rect_of(seen, &root.right.body);
          const auto shared = rect_of(seen, &root.slot_right);
          CHECK(left_body.x > right_body.x);
          CHECK(right_body.x >= shared.x);
          CHECK(left_body.x + left_body.width <= shared.x + shared.width);
          CHECK(left_body.width > 0);

          // Out again, and the window closed by the user: home.
          co_await tear_out(loop, window, {left_body.x + 12.0, shared.y + 8.0});
          at = where(*root.scope, &root.left);
          REQUIRE(at.floating);
          at.window->impl()->on_close_request();
          co_await settle(loop);
          co_await settle(loop);
          at = where(*root.scope, &root.left);
          CHECK(at.home);
          CHECK(at.window == &window);
          CHECK(root.left.started == 1);
          CHECK(root.left.ended == 0);
        });
}

TEST_CASE("ui dock: a panel dropped on another's tabs shares its place, and both keep running")
{
  root_t root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          const auto home = rect_of(seen, &root.slot_left);
          co_await drag_from(loop, window, tab_of(home));
          // Still held: over the middle square of the other panel, and let go there.
          auto other = rect_of(seen, &root.slot_right);
          REQUIRE(other.width > 100);
          const auto aim = target(other, 0);
          move(window, aim);
          co_await settle(loop);
          move(window, aim);
          co_await settle(loop);
          button(window, aim, false);
          co_await settle(loop);
          co_await settle(loop);
          auto at = where(*root.scope, &root.left);
          CHECK(!at.floating);
          CHECK(!at.home);
          CHECK(at.window == &window);
          // The newcomer is the tab shown; the other is out of sight and still mounted.
          CHECK(rect_of(seen, &root.left.body).width > 0);
          CHECK(rect_of(seen, &root.right.body).width == 0);
          CHECK(root.left.started == 1);
          CHECK(root.right.started == 1);
          CHECK(root.right.ended == 0);
          // A press on the first tab shows the other again.
          other = rect_of(seen, &root.slot_right);
          const vui::point_t first_tab = tab_of(other);
          move(window, first_tab);
          co_await settle(loop);
          button(window, first_tab, true);
          button(window, first_tab, false);
          co_await settle(loop);
          CHECK(rect_of(seen, &root.right.body).width > 0);
          CHECK(rect_of(seen, &root.left.body).width == 0);
          CHECK(root.left.ended == 0);
        });
}

TEST_CASE("ui dock: a panel its parent stops mounting is gone from wherever it was")
{
  root_t root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          const auto home = rect_of(seen, &root.slot_left);
          co_await tear_out(loop, window, tab_of(home));
          REQUIRE(where(*root.scope, &root.left).floating);
          root.show_left = false;
          root.scope->invalidate();
          co_await settle(loop);
          co_await settle(loop);
          CHECK(root.left.ended == 1);
          CHECK(where(*root.scope, &root.left).component == nullptr);
          // Mounted again, it starts afresh at home.
          root.show_left = true;
          root.scope->invalidate();
          co_await settle(loop);
          co_await settle(loop);
          const auto at = where(*root.scope, &root.left);
          CHECK(at.home);
          CHECK(root.left.started == 2);
        });
}

TEST_CASE("ui dock: a panel in another's home goes to its own, still running, when that home is no longer mounted")
{
  root_t root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          // The left panel among the right one's tabs.
          const auto home = rect_of(seen, &root.slot_left);
          co_await drag_from(loop, window, tab_of(home));
          const auto other = rect_of(seen, &root.slot_right);
          REQUIRE(other.width > 100);
          const auto aim = target(other, 0);
          move(window, aim);
          co_await settle(loop);
          move(window, aim);
          co_await settle(loop);
          button(window, aim, false);
          co_await settle(loop);
          co_await settle(loop);
          auto at = where(*root.scope, &root.left);
          REQUIRE(!at.home);
          REQUIRE(!at.floating);

          // The parent stops mounting the right panel: that one ends, and its guest goes home.
          root.show_right = false;
          root.scope->invalidate();
          co_await settle(loop);
          co_await settle(loop);
          CHECK(root.right.ended == 1);
          CHECK(where(*root.scope, &root.right).component == nullptr);
          at = where(*root.scope, &root.left);
          CHECK(at.home);
          CHECK(at.window == &window);
          CHECK(root.left.started == 1);
          CHECK(root.left.ended == 0);
          const auto body = rect_of(seen, &root.left.body);
          const auto left_half = rect_of(seen, &root.slot_left);
          CHECK(body.width > 0);
          CHECK(body.x >= left_half.x);
          CHECK(body.x + body.width <= left_half.x + left_half.width);
          // And it hears the pointer there.
          move(window, centre(body));
          co_await settle(loop);
          button(window, centre(body), true);
          button(window, centre(body), false);
          co_await settle(loop);
          CHECK(root.left.presses == 1);
        });
}

TEST_CASE("ui dock: a drag is over when the window it carries, or the one it began in, is closed")
{
  root_t root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          // Pulled out of the first window, and the window that carries it closed while held.
          const auto home = rect_of(seen, &root.slot_left);
          co_await drag_from(loop, window, tab_of(home));
          auto at = where(*root.scope, &root.left);
          REQUIRE(at.floating);
          at.window->impl()->on_close_request();
          co_await settle(loop);
          co_await settle(loop);
          CHECK(where(*root.scope, &root.left).home);
          // Let go over nothing: it stays at home, and does not float a second time.
          move(window, {600, 150});
          co_await settle(loop);
          button(window, {600, 150}, false);
          co_await settle(loop);
          co_await settle(loop);
          at = where(*root.scope, &root.left);
          CHECK(at.home);
          CHECK(root.left.started == 1);
          CHECK(root.left.ended == 0);

          // Out, then held by its tab in its own window, which is closed under the pointer: the
          // drag began there, and nobody is told how it ended. Each press on the tab is a little
          // further along it, or presses this close in time would count as a double click.
          const auto tab = tab_of(rect_of(seen, &root.slot_left));
          co_await tear_out(loop, window, {tab.x + 8, tab.y});
          at = where(*root.scope, &root.left);
          REQUIRE(at.floating);
          auto *floating = at.window;
          co_await drag_from(loop, *floating, {12, 8});
          floating->impl()->on_close_request();
          co_await settle(loop);
          co_await settle(loop);
          CHECK(where(*root.scope, &root.left).home);
          // No drag is left on: the next one begins.
          co_await tear_out(loop, window, {tab.x + 16, tab.y});
          CHECK(where(*root.scope, &root.left).floating);
          CHECK(root.left.started == 1);
          CHECK(root.left.ended == 0);
        });
  // Floating when the program ended, and so nowhere by the time its behaviours were told to stop.
  CHECK(root.left_at_end == ui::docked_t::none);
}

TEST_CASE("ui dock: a drop is taken when the window the drag began in hears of its end first")
{
  root_t root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          const auto home = rect_of(seen, &root.slot_left);
          co_await tear_out(loop, window, tab_of(home));
          auto at = where(*root.scope, &root.left);
          REQUIRE(at.floating);
          auto *floating = at.window;
          co_await drag_from(loop, *floating, {12, 8});
          const auto other = rect_of(seen, &root.slot_right);
          REQUIRE(other.width > 100);
          const auto held = co_await carry_to(loop, *floating, window, target(other, 2));
          // Something for the floating window in the same turn as the release, ahead of it: its
          // runtime then hears that the drag ended before the first window's hears of the drop.
          floating->impl()->on_input(vui::key_event_t{.key = vui::key_t::f5, .pressed = true});
          button(*floating, held, false);
          co_await settle(loop);
          co_await settle(loop);
          at = where(*root.scope, &root.left);
          CHECK(!at.floating);
          CHECK(!at.home);
          CHECK(at.window == &window);
          CHECK(root.left.started == 1);
          CHECK(root.left.ended == 0);
          // The first window answers the next drag afresh.
          CHECK(window.impl()->drop_answer == vui::drop_action_t::none);
        });
}

TEST_CASE("ui dock: tabs change places along their strip, and the strip beside them takes them all")
{
  root_t root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          // The left panel becomes the second tab of the right one's place.
          co_await drag_from(loop, window, tab_of(rect_of(seen, &root.slot_left)));
          auto other = rect_of(seen, &root.slot_right);
          const auto aim = target(other, 0);
          move(window, aim);
          co_await settle(loop);
          move(window, aim);
          co_await settle(loop);
          button(window, aim, false);
          co_await settle(loop);
          co_await settle(loop);
          other = rect_of(seen, &root.slot_right);
          auto tabs = tabs_in(seen, other);
          REQUIRE(tabs.size() == 2);
          CHECK(rect_of(seen, &root.left.body).width > 0);

          // Pulled left along the strip, over the first tab: the two change places and nothing
          // leaves the window.
          const auto from = centre(tabs[1]);
          move(window, from);
          co_await settle(loop);
          button(window, from, true);
          co_await settle(loop);
          for (double x = from.x - 8; x > tabs[0].x + 2; x -= 8)
          {
            move(window, {x, from.y});
            co_await settle(loop);
          }
          button(window, {tabs[0].x + 2.0, from.y}, false);
          co_await settle(loop);
          CHECK(!where(*root.scope, &root.left).floating);
          CHECK(rect_of(seen, &root.left.body).width > 0);
          // The tab after it is the other panel's now: a press there shows that one.
          tabs = tabs_in(seen, other);
          REQUIRE(tabs.size() == 2);
          const auto second = centre(tabs[1]);
          move(window, second);
          co_await settle(loop);
          button(window, second, true);
          button(window, second, false);
          co_await settle(loop);
          CHECK(rect_of(seen, &root.right.body).width > 0);
          CHECK(rect_of(seen, &root.left.body).width == 0);

          // By the strip beside the tabs both leave, in one window.
          tabs = tabs_in(seen, other);
          const vui::point_t beside{tabs[1].x + tabs[1].width + 20.0, other.y + 8.0};
          co_await drag_from(loop, window, beside);
          move(window, {600, 150});
          co_await settle(loop);
          button(window, {600, 150}, false);
          co_await settle(loop);
          auto left_at = where(*root.scope, &root.left);
          auto right_at = where(*root.scope, &root.right);
          CHECK(left_at.floating);
          CHECK(right_at.floating);
          REQUIRE(left_at.window != nullptr);
          CHECK(left_at.window != &window);
          CHECK(left_at.window == right_at.window);

          // And by its strip that window is taken back whole, to the left panel's home.
          auto *floating = left_at.window;
          co_await drag_from(loop, *floating, {other.width - 20.0, 8.0});
          const auto back = rect_of(seen, &root.slot_left);
          REQUIRE(back.width > 0);
          const auto held = co_await carry_to(loop, *floating, window, {back.x + 10.0, back.y + 10.0});
          button(*floating, held, false);
          co_await settle(loop);
          co_await settle(loop);
          left_at = where(*root.scope, &root.left);
          right_at = where(*root.scope, &root.right);
          CHECK(left_at.home);
          CHECK(left_at.window == &window);
          CHECK(!right_at.floating);
          CHECK(!right_at.home);
          CHECK(right_at.window == &window);
          // The one that was shown is the one shown.
          CHECK(rect_of(seen, &root.right.body).width > 0);
          CHECK(root.left.started == 1);
          CHECK(root.right.started == 1);
          CHECK(root.left.ended == 0);
          CHECK(root.right.ended == 0);
        });
}

TEST_CASE("ui dock: the divider between two panels goes with the pointer")
{
  root_t root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          // In one pull: out of its home and onto the square to the right of the other panel.
          co_await drag_from(loop, window, tab_of(rect_of(seen, &root.slot_left)));
          const auto aim = target(rect_of(seen, &root.slot_right), 2);
          move(window, aim);
          co_await settle(loop);
          move(window, aim);
          co_await settle(loop);
          button(window, aim, false);
          co_await settle(loop);
          co_await settle(loop);
          const auto shared = rect_of(seen, &root.slot_right);
          const auto before = rect_of(seen, &root.left.body);
          REQUIRE(before.width > 0);
          CHECK(before.x > rect_of(seen, &root.right.body).x);
          // Each has half of the place, less the divider.
          CHECK(std::abs(before.x - (shared.x + shared.width / 2)) <= 4);
          ui::rect_t bar;
          for (const auto &s : seen)
          {
            if (s.source && s.rect.width == 4 && s.rect.height >= shared.height - 1 && s.rect.x > shared.x)
              bar = s.rect;
          }
          REQUIRE(bar.width == 4);
          const auto grip = centre(bar);
          move(window, grip);
          co_await settle(loop);
          button(window, grip, true);
          co_await settle(loop);
          move(window, {grip.x - 30, grip.y});
          co_await settle(loop);
          move(window, {grip.x - 60, grip.y});
          co_await settle(loop);
          button(window, {grip.x - 60, grip.y}, false);
          co_await settle(loop);
          const auto after = rect_of(seen, &root.left.body);
          CHECK(std::abs(after.x - (before.x - 60)) <= 2);
        });
}

namespace
{
// A panel that holds a panel of its own.
struct outer_t
{
  // Not its first member: where() tells panels apart by where they are.
  ui::pressable_t body;
  panel_t inner;
  int started = 0;

  ui::node_t view() const
  {
    return ui::box_t{.size = {220, 180}, .events = body, .children = {ui::mount(inner).dockable({.title = "Inner"})}};
  }
  ui::behaviour_t behave(ui::scope_t &)
  {
    ++started;
    auto pressed = ui::subscribe<ui::press_event_t>(body);
    while (co_await pressed)
    {
    }
  }
};

struct nest_root_t
{
  outer_t outer;
  ui::pressable_t idle;
  ui::scope_t *scope = nullptr;

  ui::node_t view() const
  {
    return ui::box_t{.align_x = ui::align_t::stretch, .align_y = ui::align_t::stretch, .children = {ui::mount(outer).dockable({.title = "Outer"})}};
  }
  ui::behaviour_t behave(ui::scope_t &s)
  {
    scope = &s;
    auto never = ui::subscribe<ui::press_event_t>(idle);
    while (co_await never)
    {
    }
  }
};

// Three boxes in a row that shares its length: the first and the last by 1 and 3, a bar of 4
// between them, and in the first something wider than its share.
struct shares_root_t
{
  ui::pressable_t first, bar, last;

  ui::node_t view() const
  {
    return ui::row_t{.align = ui::align_t::stretch,
                     .children = {ui::box_t{.events = first, .grow = 1, .clip = true, .children = {ui::box_t{.size = {250, 20}}}}, ui::box_t{.size = {4, 0}, .events = bar}, ui::box_t{.events = last, .grow = 3}},
                     .shares = true};
  }
  ui::behaviour_t behave(ui::scope_t &)
  {
    auto never = ui::subscribe<ui::press_event_t>(bar);
    while (co_await never)
    {
    }
  }
};
} // namespace

TEST_CASE("ui dock: a panel takes the panels inside it along, and they leave it on their own")
{
  nest_root_t root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          auto &scope = *root.scope;
          auto &inner = root.outer.inner;
          CHECK(ui::docked(scope, root.outer) == ui::docked_t::home);
          CHECK(ui::docked(scope, inner) == ui::docked_t::home);
          CHECK(ui::docked(scope, root) == ui::docked_t::none);

          REQUIRE(ui::undock(scope, root.outer));
          co_await settle(loop);
          co_await settle(loop);
          CHECK(ui::docked(scope, root.outer) == ui::docked_t::floating);
          // At home in the panel that holds it, wherever that is.
          CHECK(ui::docked(scope, inner) == ui::docked_t::home);
          auto out = where(scope, &root.outer);
          auto in = where(scope, &inner);
          REQUIRE(out.window != nullptr);
          CHECK(out.window != &window);
          CHECK(in.window == out.window);
          CHECK(!ui::undock(scope, root.outer));

          // The one inside leaves the floating window for a window of its own.
          REQUIRE(ui::undock(scope, inner));
          co_await settle(loop);
          co_await settle(loop);
          in = where(scope, &inner);
          CHECK(in.floating);
          REQUIRE(in.window != nullptr);
          CHECK(in.window != out.window);
          CHECK(in.window != &window);
          // It hears its own window there.
          move(*in.window, {60, 80});
          co_await settle(loop);
          button(*in.window, {60, 80}, true);
          button(*in.window, {60, 80}, false);
          co_await settle(loop);
          CHECK(inner.presses == 1);
          CHECK(inner.window == in.window);

          // The outer one goes home without it, and then it goes home too: into the first window.
          ui::redock(scope, root.outer);
          co_await settle(loop);
          co_await settle(loop);
          CHECK(ui::docked(scope, root.outer) == ui::docked_t::home);
          CHECK(ui::docked(scope, inner) == ui::docked_t::floating);
          ui::redock(scope, inner);
          co_await settle(loop);
          co_await settle(loop);
          in = where(scope, &inner);
          CHECK(in.home);
          CHECK(in.window == &window);
          CHECK(inner.started == 1);
          CHECK(inner.ended == 0);
          CHECK(root.outer.started == 1);

          // Both out again, each in a window of its own, and both sent home in one go, the one
          // inside first: it goes into a home that leaves for the first window before any view
          // has run, and goes along.
          REQUIRE(ui::undock(scope, root.outer));
          co_await settle(loop);
          co_await settle(loop);
          REQUIRE(ui::undock(scope, inner));
          co_await settle(loop);
          co_await settle(loop);
          REQUIRE(where(scope, &inner).floating);
          ui::redock(scope, inner);
          ui::redock(scope, root.outer);
          co_await settle(loop);
          co_await settle(loop);
          CHECK(ui::docked(scope, root.outer) == ui::docked_t::home);
          in = where(scope, &inner);
          CHECK(in.home);
          CHECK(in.window == &window);
          CHECK(inner.started == 1);
          CHECK(inner.ended == 0);
          CHECK(root.outer.started == 1);
          // Shown and heard in the first window.
          const auto body = rect_of(seen, &inner.body);
          REQUIRE(body.width > 0);
          const int before = inner.presses;
          move(window, centre(body));
          co_await settle(loop);
          button(window, centre(body), true);
          button(window, centre(body), false);
          co_await settle(loop);
          CHECK(inner.presses == before + 1);
          CHECK(inner.window == &window);
        });
  CHECK(root.outer.inner.ended == 1);
}

TEST_CASE("ui layout: a row that shares divides its whole length by grow, whatever its children hold")
{
  shares_root_t root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&](vio::event_loop_t &, vui::window_t &) -> vio::task_t<void>
        {
          const auto first = rect_of(seen, &root.first);
          const auto bar = rect_of(seen, &root.bar);
          const auto last = rect_of(seen, &root.last);
          // 400 across, less the bar, by 1 and 3.
          CHECK(first.x == 0);
          CHECK(first.width == 99);
          CHECK(bar.x == 99);
          CHECK(bar.width == 4);
          CHECK(last.x == 103);
          CHECK(last.width == 297);
          co_return;
        });
}
