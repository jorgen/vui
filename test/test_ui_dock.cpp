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
#include "ui_renderer.h"

using namespace std::chrono_literals;

namespace
{
// How often the first window has been laid out, which is what a pause watches to know that the
// windows have come to rest.
int layouts = 0;

vio::task_t<void> settle(vio::event_loop_t &loop);

struct seen_t
{
  vui::rect_t rect;
  const vui::input_source_t *source = nullptr;
  vui::color_t color;
};

using act_t = std::function<vio::task_t<void>(vio::event_loop_t &, vui::window_t &)>;

// With `every_box` false the program asks for no list of every box, as most do not: `seen` stays
// empty, and a test goes by what it knows of where things are.
template <typename C>
void drive(C &root, std::vector<seen_t> &seen, act_t act, vui::extent_t size = {400, 300}, bool every_box = true)
{
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, C &root, std::vector<seen_t> &seen, act_t act, vui::extent_t size, bool every_box) -> vio::task_t<void>
               {
                 vui::display_config_t display_config;
                 display_config.backend = "null";
                 display_config.frame_interval_ns = std::chrono::nanoseconds(2ms).count();
                 auto display = vui::display_t::open(loop, display_config);
                 REQUIRE(display.has_value());
                 {
                   auto window = vui::window_t::create(*display, {.size = size});
                   vui::run_config_t config;
                   layouts = 0;
                   if (every_box)
                   {
                     config.on_layout = [&seen](std::span<const vui::draw_item_t> items)
                     {
                       ++layouts;
                       seen.clear();
                       for (const auto &item : items)
                         seen.push_back({item.rect, item.box->events.source, item.color});
                     };
                   }
                   else
                     config.on_stats = [](const vui::frame_stats_t &) { ++layouts; };
                   auto running = vui::run(*window, root, std::move(config));
                   co_await settle(loop);
                   co_await act(loop, *window);
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, root, seen, std::move(act), size, every_box));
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

vui::rect_t rect_of(const std::vector<seen_t> &seen, const vui::input_source_t *source)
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
  window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, pressed, at});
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

// A tab dragged out of the window and let go over nothing, at `to`: its panel floats.
vio::task_t<void> tear_out(vio::event_loop_t &loop, vui::window_t &window, vui::point_t tab, vui::point_t to = {600, 150})
{
  co_await drag_from(loop, window, tab);
  move(window, to);
  co_await settle(loop);
  button(window, to, false);
  co_await settle(loop);
}

// Two presses on `at`, soon after each other.
vio::task_t<void> double_click(vio::event_loop_t &loop, vui::window_t &window, vui::point_t at)
{
  move(window, at);
  co_await settle(loop);
  for (int i = 0; i < 2; ++i)
  {
    button(window, at, true);
    button(window, at, false);
  }
  co_await settle(loop);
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

vui::point_t centre(const vui::rect_t &r)
{
  return {r.x + r.width / 2.0, r.y + r.height / 2.0};
}

// The tabs of the leaf that fills `place`, left to right: what its strip holds, the strip itself
// being as wide as the place.
std::vector<vui::rect_t> tabs_in(const std::vector<seen_t> &seen, const vui::rect_t &place)
{
  std::vector<vui::rect_t> tabs;
  for (const auto &s : seen)
  {
    const auto &r = s.rect;
    if (s.source && r.y == place.y && r.height > 0 && r.height < 60 && r.x >= place.x && r.width < place.width && r.x + r.width <= place.x + place.width)
      tabs.push_back(r);
  }
  std::sort(tabs.begin(), tabs.end(), [](const vui::rect_t &a, const vui::rect_t &b) { return a.x < b.x; });
  return tabs;
}

// The squares a drag shows, as large as the manager draws them in a place this large: the five
// over a leaf it is aimed at, and one for each home that holds nothing. Left to right.
std::vector<vui::rect_t> squares(const std::vector<seen_t> &seen)
{
  std::vector<vui::rect_t> all;
  for (const auto &s : seen)
  {
    if (!s.source && s.rect.width == 34 && s.rect.height == 34)
      all.push_back(s.rect);
  }
  std::sort(all.begin(), all.end(), [](const vui::rect_t &a, const vui::rect_t &b) { return a.x != b.x ? a.x < b.x : a.y < b.y; });
  return all;
}

// The strip of the leaf that fills `place`: as wide as the place, at its top.
seen_t strip_in(const std::vector<seen_t> &seen, const vui::rect_t &place)
{
  for (const auto &s : seen)
  {
    if (s.source && s.rect.x == place.x && s.rect.y == place.y && s.rect.width == place.width && s.rect.height > 0 && s.rect.height < 60)
      return s;
  }
  return {};
}

// What an input source's box at `rect` is filled with.
vui::color_t fill_at(const std::vector<seen_t> &seen, const vui::rect_t &rect)
{
  for (const auto &s : seen)
  {
    if (s.source && s.rect == rect)
      return s.color;
  }
  return {};
}

// Where a panel is, by its component.
vui::internal::dock_panel_info_t where(vui::scope_t &scope, const void *component)
{
  for (auto &info : vui::internal::dock_panels(scope))
  {
    if (info.component == component)
      return info;
  }
  return {};
}

// The middle of the square a drag is aimed at to go to one side of a leaf, as the manager lays the
// squares out: `side` is 0 for the middle, then left, right, top, bottom.
vui::point_t target(const vui::rect_t &leaf, int side)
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
  vui::input_source_t body;
  int started = 0;
  int ended = 0;
  int presses = 0;
  mutable int seen_value = -1;
  vui::window_t *window = nullptr;

  vui::node_t view() const
  {
    seen_value = props.value;
    return vui::box_t{.size = {120, 80}, .events = body};
  }
  vui::behaviour_t behave(vui::scope_t &scope)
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
    auto pressed = vui::subscribe<vui::press_event_t>(body);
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
  vui::input_source_t slot_left, slot_right;
  bool show_left = true;
  bool show_right = true;
  int value = 0;
  vui::scope_t *scope = nullptr;
  vui::input_source_t poke;
  // Where the left panel is said to be when the program ends.
  std::optional<vui::docked_t> left_at_end;

  vui::node_t view() const
  {
    vui::row_t row{.align = vui::align_t::stretch};
    vui::box_t first{.events = slot_left, .grow = 1, .align_x = vui::align_t::stretch, .align_y = vui::align_t::stretch};
    if (show_left)
      first.children.push_back(vui::mount(left, {.value = value}).dockable({.title = "Left"}));
    row.children.push_back(std::move(first));
    vui::box_t second{.events = slot_right, .grow = 1, .align_x = vui::align_t::stretch, .align_y = vui::align_t::stretch};
    if (show_right)
      second.children.push_back(vui::mount(right).dockable({.title = "Right"}));
    row.children.push_back(std::move(second));
    return row;
  }
  vui::behaviour_t behave(vui::scope_t &s)
  {
    struct at_end_t
    {
      root_t &root;
      vui::scope_t &scope;
      ~at_end_t()
      {
        root.left_at_end = vui::docked(scope, root.left);
      }
    } at_end{*this, s};
    scope = &s;
    // Woken by the test after it changed what the view shows.
    auto pokes = vui::subscribe<vui::press_event_t>(poke);
    while (co_await pokes)
    {
    }
  }
};

// Where the tab of the only panel in a place is: its top left corner.
vui::point_t tab_of(const vui::rect_t &place)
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
  CHECK(root.left_at_end == vui::docked_t::none);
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

          // And by its strip that window is taken back whole, to the left panel's home: both homes
          // hold nothing, and over the first window each has its square, in the middle of its half.
          auto *floating = left_at.window;
          co_await drag_from(loop, *floating, {other.width - 20.0, 8.0});
          const auto back = rect_of(seen, &root.slot_left);
          REQUIRE(back.width > 0);
          auto held = co_await carry_to(loop, *floating, window, {back.x + 10.0, back.y + 10.0});
          const auto homes = squares(seen);
          REQUIRE(homes.size() == 2);
          CHECK(centre(homes[0]).x == doctest::Approx(centre(back).x).epsilon(0.02));
          CHECK(centre(homes[0]).y == doctest::Approx(centre(back).y).epsilon(0.02));
          // Beside the squares nothing takes it.
          CHECK(window.impl()->drop_answer == vui::drop_action_t::none);
          held = co_await carry_to(loop, *floating, window, centre(homes[0]));
          CHECK(window.impl()->drop_answer == vui::drop_action_t::move);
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
          vui::rect_t bar;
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
  vui::input_source_t body;
  panel_t inner;
  int started = 0;

  vui::node_t view() const
  {
    return vui::box_t{.size = {220, 180}, .events = body, .children = {vui::mount(inner).dockable({.title = "Inner"})}};
  }
  vui::behaviour_t behave(vui::scope_t &)
  {
    ++started;
    auto pressed = vui::subscribe<vui::press_event_t>(body);
    while (co_await pressed)
    {
    }
  }
};

struct nest_root_t
{
  outer_t outer;
  vui::input_source_t idle;
  vui::scope_t *scope = nullptr;

  vui::node_t view() const
  {
    return vui::box_t{.align_x = vui::align_t::stretch, .align_y = vui::align_t::stretch, .children = {vui::mount(outer).dockable({.title = "Outer"})}};
  }
  vui::behaviour_t behave(vui::scope_t &s)
  {
    scope = &s;
    auto never = vui::subscribe<vui::press_event_t>(idle);
    while (co_await never)
    {
    }
  }
};

// Two panels straight in a row, with something of the program's between them: a home that holds
// nothing has no width there.
struct flat_root_t
{
  panel_t left, right;
  vui::input_source_t middle;
  vui::input_source_t idle;
  vui::scope_t *scope = nullptr;

  vui::node_t view() const
  {
    return vui::row_t{.align = vui::align_t::stretch,
                      .children = {vui::mount(left).dockable({.title = "Left"}), vui::box_t{.events = middle, .grow = 1}, vui::mount(right).dockable({.title = "Right"})}};
  }
  vui::behaviour_t behave(vui::scope_t &s)
  {
    scope = &s;
    auto never = vui::subscribe<vui::press_event_t>(idle);
    while (co_await never)
    {
    }
  }
};

// Two panels side by side with nothing between them: with both out, their homes are in one spot.
struct pair_root_t
{
  panel_t first, second;
  vui::input_source_t rest;
  vui::input_source_t idle;
  vui::scope_t *scope = nullptr;

  vui::node_t view() const
  {
    return vui::row_t{.align = vui::align_t::stretch,
                      .children = {vui::mount(first).dockable({.title = "First"}), vui::mount(second).dockable({.title = "Second"}), vui::box_t{.events = rest, .grow = 1}}};
  }
  vui::behaviour_t behave(vui::scope_t &s)
  {
    scope = &s;
    auto never = vui::subscribe<vui::press_event_t>(idle);
    while (co_await never)
    {
    }
  }
};

// A panel that holds a panel, beside one that holds none.
struct nest_pair_root_t
{
  outer_t outer;
  panel_t other;
  vui::input_source_t slot_outer, slot_other;
  vui::input_source_t idle;
  vui::scope_t *scope = nullptr;

  vui::node_t view() const
  {
    vui::row_t row{.align = vui::align_t::stretch};
    row.children.push_back(vui::box_t{.events = slot_outer, .grow = 1, .align_x = vui::align_t::stretch, .align_y = vui::align_t::stretch, .children = {vui::mount(outer).dockable({.title = "Outer"})}});
    row.children.push_back(vui::box_t{.events = slot_other, .grow = 1, .align_x = vui::align_t::stretch, .align_y = vui::align_t::stretch, .children = {vui::mount(other).dockable({.title = "Other"})}});
    return row;
  }
  vui::behaviour_t behave(vui::scope_t &s)
  {
    scope = &s;
    auto never = vui::subscribe<vui::press_event_t>(idle);
    while (co_await never)
    {
    }
  }
};

// What panels are docked around: it counts how often its behaviour started.
struct document_t
{
  vui::input_source_t body;
  int started = 0;

  vui::node_t view() const
  {
    return vui::box_t{.size = {60, 60}, .events = body};
  }
  vui::behaviour_t behave(vui::scope_t &)
  {
    ++started;
    auto pressed = vui::subscribe<vui::press_event_t>(body);
    while (co_await pressed)
    {
    }
  }
};

// A dock space between two panels, with the room that is left of the row.
struct space_root_t
{
  panel_t left, right;
  document_t document;
  vui::input_source_t slot;
  vui::input_source_t idle;
  vui::scope_t *scope = nullptr;

  vui::node_t view() const
  {
    vui::row_t row{.align = vui::align_t::stretch};
    row.children.push_back(vui::mount(left).dockable({.title = "Left"}));
    row.children.push_back(vui::box_t{.events = slot, .grow = 1, .align_x = vui::align_t::stretch, .align_y = vui::align_t::stretch, .children = {vui::mount(document).dock_space()}});
    row.children.push_back(vui::mount(right).dockable({.title = "Right"}));
    return row;
  }
  vui::behaviour_t behave(vui::scope_t &s)
  {
    scope = &s;
    auto never = vui::subscribe<vui::press_event_t>(idle);
    while (co_await never)
    {
    }
  }
};

// Two panels, the left one with a look of its own, which the test changes.
struct styled_root_t
{
  panel_t left, right;
  vui::input_source_t slot_left, slot_right;
  vui::dock_style_t style;
  vui::input_source_t idle;
  vui::scope_t *scope = nullptr;

  vui::node_t view() const
  {
    vui::row_t row{.align = vui::align_t::stretch};
    row.children.push_back(vui::box_t{.events = slot_left, .grow = 1, .align_x = vui::align_t::stretch, .align_y = vui::align_t::stretch, .children = {vui::mount(left).dockable({.title = "Left", .style = style})}});
    row.children.push_back(vui::box_t{.events = slot_right, .grow = 1, .align_x = vui::align_t::stretch, .align_y = vui::align_t::stretch, .children = {vui::mount(right).dockable({.title = "Right"})}});
    return row;
  }
  vui::behaviour_t behave(vui::scope_t &s)
  {
    scope = &s;
    auto never = vui::subscribe<vui::press_event_t>(idle);
    while (co_await never)
    {
    }
  }
};

// Three boxes in a row that shares its length: the first and the last by 1 and 3, a bar of 4
// between them, and in the first something wider than its share.
struct shares_root_t
{
  vui::input_source_t first, bar, last;

  vui::node_t view() const
  {
    return vui::row_t{.align = vui::align_t::stretch,
                      .children = {vui::box_t{.events = first, .grow = 1, .clip = true, .children = {vui::box_t{.size = {250, 20}}}}, vui::box_t{.size = {4, 0}, .events = bar}, vui::box_t{.events = last, .grow = 3}},
                      .shares = true};
  }
  vui::behaviour_t behave(vui::scope_t &)
  {
    auto never = vui::subscribe<vui::press_event_t>(bar);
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
          CHECK(vui::docked(scope, root.outer) == vui::docked_t::home);
          CHECK(vui::docked(scope, inner) == vui::docked_t::home);
          CHECK(vui::docked(scope, root) == vui::docked_t::none);

          REQUIRE(vui::undock(scope, root.outer));
          co_await settle(loop);
          co_await settle(loop);
          CHECK(vui::docked(scope, root.outer) == vui::docked_t::floating);
          // At home in the panel that holds it, wherever that is.
          CHECK(vui::docked(scope, inner) == vui::docked_t::home);
          auto out = where(scope, &root.outer);
          auto in = where(scope, &inner);
          REQUIRE(out.window != nullptr);
          CHECK(out.window != &window);
          CHECK(in.window == out.window);
          CHECK(!vui::undock(scope, root.outer));

          // The one inside leaves the floating window for a window of its own.
          REQUIRE(vui::undock(scope, inner));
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
          vui::redock(scope, root.outer);
          co_await settle(loop);
          co_await settle(loop);
          CHECK(vui::docked(scope, root.outer) == vui::docked_t::home);
          CHECK(vui::docked(scope, inner) == vui::docked_t::floating);
          vui::redock(scope, inner);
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
          REQUIRE(vui::undock(scope, root.outer));
          co_await settle(loop);
          co_await settle(loop);
          REQUIRE(vui::undock(scope, inner));
          co_await settle(loop);
          co_await settle(loop);
          REQUIRE(where(scope, &inner).floating);
          vui::redock(scope, inner);
          vui::redock(scope, root.outer);
          co_await settle(loop);
          co_await settle(loop);
          CHECK(vui::docked(scope, root.outer) == vui::docked_t::home);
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

TEST_CASE("ui dock: a home that holds nothing takes no room, and a square over the window stands for it")
{
  flat_root_t root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          const auto before = rect_of(seen, &root.middle);
          REQUIRE(before.x >= 120);
          co_await tear_out(loop, window, {12, 8});
          auto at = where(*root.scope, &root.left);
          REQUIRE(at.floating);
          auto *floating = at.window;
          // What was beside it has its room now, and nothing stands where it was.
          CHECK(rect_of(seen, &root.middle).x == 0);
          CHECK(squares(seen).empty());

          // Held by its tab and taken over the first window, beside every panel there: its home
          // shows as a square by the edge it is at, over what is there, which stays where it is.
          co_await drag_from(loop, *floating, {12, 8});
          CHECK(squares(seen).empty());
          auto held = co_await carry_to(loop, *floating, window, {200, 150});
          const auto homes = squares(seen);
          REQUIRE(homes.size() == 1);
          CHECK(homes[0].x == 6);
          CHECK(homes[0].y == (300 - 34) / 2);
          CHECK(rect_of(seen, &root.middle).x == 0);
          CHECK(window.impl()->drop_answer == vui::drop_action_t::none);
          // The window that goes with the pointer would hide the square: it is seen through.
          CHECK(floating->impl()->opacity < 1.0f);

          // Out of the window the square is gone, and back over it there again.
          held = co_await carry_to(loop, *floating, window, {600, 150});
          CHECK(squares(seen).empty());
          CHECK(floating->impl()->opacity == 1.0f);
          held = co_await carry_to(loop, *floating, window, centre(homes[0]));
          REQUIRE(squares(seen).size() == 1);
          // Aimed at, it shows the room the panel would take: where it was, as wide as it was.
          CHECK(window.impl()->drop_answer == vui::drop_action_t::move);
          const vui::rect_t room{0, 0, before.x, 300};
          CHECK(std::any_of(seen.begin(), seen.end(), [&](const seen_t &s) { return !s.source && s.rect == room; }));
          CHECK(rect_of(seen, &root.middle).x == 0);

          button(*floating, held, false);
          co_await settle(loop);
          co_await settle(loop);
          at = where(*root.scope, &root.left);
          CHECK(at.home);
          CHECK(at.window == &window);
          CHECK(rect_of(seen, &root.middle).x == before.x);
          CHECK(squares(seen).empty());
          CHECK(root.left.started == 1);
          CHECK(root.left.ended == 0);
        });
}

// Every other test here hears of every box each frame, and the list made for that is what says
// where a home with no size is. A program that does not ask has the list made when the manager
// asks where the homes are, and not before (G117). The home is the one by the right edge: a slot
// that nothing has placed would be taken to be at the window's corner, where the left one is.
TEST_CASE("ui dock: a home that holds nothing has its square in a program that is told of no boxes")
{
  // The checks that every test runs with (test_main.cpp) make that list themselves, to compare
  // with what was found without it: the second run is without them, as a program is.
  struct unchecked_t
  {
    explicit unchecked_t(bool off) : off(off)
    {
      if (off)
        vui::internal::set_walk_check({});
    }
    ~unchecked_t()
    {
      if (off)
        vui::internal::set_walk_check([](const std::string &what) { FAIL_CHECK("the toolkit's record of what is mounted: " << what); });
    }
    bool off;
  };
  // Where the panel's tab and its home's square are, from a run that is told of every box; then
  // the same run told of none.
  vui::point_t tab{};
  vui::point_t square{};
  for (const bool every_box : {true, false})
  {
    const unchecked_t unchecked{!every_box};
    flat_root_t root;
    std::vector<seen_t> seen;
    drive(
      root, seen,
      [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
      {
        if (every_box)
        {
          const auto middle = rect_of(seen, &root.middle);
          REQUIRE(middle.width > 0);
          tab = centre({middle.x + middle.width + 8, 4, 8, 8});
        }
        co_await tear_out(loop, window, tab);
        auto at = where(*root.scope, &root.right);
        REQUIRE(at.floating);
        auto *floating = at.window;

        // Over what is left in the first window nothing takes the panel; over the square of its
        // home the home does.
        co_await drag_from(loop, *floating, {12, 8});
        auto held = co_await carry_to(loop, *floating, window, {200, 150});
        CHECK(window.impl()->drop_answer == vui::drop_action_t::none);
        if (every_box)
        {
          const auto homes = squares(seen);
          REQUIRE(homes.size() == 1);
          REQUIRE(homes[0].x > 300);
          square = centre(homes[0]);
        }
        held = co_await carry_to(loop, *floating, window, square);
        CHECK(window.impl()->drop_answer == vui::drop_action_t::move);

        button(*floating, held, false);
        co_await settle(loop);
        co_await settle(loop);
        at = where(*root.scope, &root.right);
        CHECK(at.home);
        CHECK(at.window == &window);
        CHECK(root.right.started == 1);
        CHECK(root.right.ended == 0);
      },
      {400, 300}, every_box);
    CHECK(seen.empty() == !every_box);
  }
}

TEST_CASE("ui dock: two homes that hold nothing in one spot each have a square, and either takes any panel")
{
  pair_root_t root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          // Both out, the second let go clear of the first one's window. Its tab is where the
          // first one's was, once that has left.
          co_await tear_out(loop, window, {12, 8});
          co_await tear_out(loop, window, {20, 8}, {460, 290});
          auto first = where(*root.scope, &root.first);
          auto second = where(*root.scope, &root.second);
          REQUIRE(first.floating);
          REQUIRE(second.floating);
          REQUIRE(first.window != second.window);
          CHECK(rect_of(seen, &root.rest).x == 0);

          co_await drag_from(loop, *first.window, {12, 8});
          auto held = co_await carry_to(loop, *first.window, window, {300, 150});
          auto homes = squares(seen);
          REQUIRE(homes.size() == 2);
          CHECK(homes[0].x == 6);
          CHECK(homes[1].x == 6 + 34 + 6);
          CHECK(homes[0].y == homes[1].y);
          // Onto the second square: the first panel is in the second one's home.
          held = co_await carry_to(loop, *first.window, window, centre(homes[1]));
          button(*first.window, held, false);
          co_await settle(loop);
          co_await settle(loop);
          first = where(*root.scope, &root.first);
          CHECK(!first.floating);
          CHECK(!first.home);
          CHECK(first.window == &window);
          CHECK(rect_of(seen, &root.first.body).width > 0);

          // And the second panel onto the square that is left, which is the first one's home.
          co_await drag_from(loop, *second.window, {12, 8});
          held = co_await carry_to(loop, *second.window, window, {300, 150});
          homes = squares(seen);
          REQUIRE(homes.size() == 1);
          held = co_await carry_to(loop, *second.window, window, centre(homes[0]));
          button(*second.window, held, false);
          co_await settle(loop);
          co_await settle(loop);
          second = where(*root.scope, &root.second);
          CHECK(!second.floating);
          CHECK(!second.home);
          CHECK(second.window == &window);
          // Each where the other was declared: the second one first in the row.
          CHECK(rect_of(seen, &root.second.body).x < rect_of(seen, &root.first.body).x);
          CHECK(root.first.started == 1);
          CHECK(root.second.started == 1);
          CHECK(root.first.ended == 0);
          CHECK(root.second.ended == 0);
        });
}

TEST_CASE("ui dock: a home in a tab that is not shown has no square")
{
  nest_pair_root_t root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          auto &scope = *root.scope;
          auto &inner = root.outer.inner;
          // The one inside is out, and the panel it belongs in is a tab of the other one's place.
          REQUIRE(vui::undock(scope, inner));
          co_await settle(loop);
          co_await settle(loop);
          auto *floating = where(scope, &inner).window;
          REQUIRE(floating != nullptr);
          REQUIRE(floating != &window);
          co_await drag_from(loop, window, tab_of(rect_of(seen, &root.slot_outer)));
          const auto other = rect_of(seen, &root.slot_other);
          const auto aim = target(other, 0);
          move(window, aim);
          co_await settle(loop);
          move(window, aim);
          co_await settle(loop);
          button(window, aim, false);
          co_await settle(loop);
          co_await settle(loop);
          REQUIRE(where(scope, &root.outer).window == &window);
          REQUIRE(!where(scope, &root.outer).home);
          REQUIRE(rect_of(seen, &root.outer.body).width > 0);

          // Over what the outer panel left, beside its square: two homes hold nothing and are in
          // sight, the outer one's and, inside the outer panel where it is now, the inner one's.
          const auto vacated = rect_of(seen, &root.slot_outer);
          const auto shared = rect_of(seen, &root.slot_other);
          REQUIRE(vacated.width > 60);
          const vui::point_t beside{vacated.x + 10.0, vacated.y + 40.0};
          co_await drag_from(loop, *floating, {12, 8});
          auto held = co_await carry_to(loop, *floating, window, beside);
          CHECK(squares(seen).size() == 2);
          held = co_await carry_to(loop, *floating, window, {600, 150});
          button(*floating, held, false);
          co_await settle(loop);
          REQUIRE(where(scope, &inner).floating);

          // The other panel's tab is pressed: the outer one is a tab that is not shown, and the
          // home inside it is nowhere a panel could be seen to go.
          const auto tabs = tabs_in(seen, shared);
          REQUIRE(tabs.size() == 2);
          move(window, centre(tabs[0]));
          co_await settle(loop);
          button(window, centre(tabs[0]), true);
          button(window, centre(tabs[0]), false);
          co_await settle(loop);
          REQUIRE(rect_of(seen, &root.outer.body).width == 0);
          co_await drag_from(loop, *floating, {20, 8});
          held = co_await carry_to(loop, *floating, window, beside);
          CHECK(squares(seen).size() == 1);
          held = co_await carry_to(loop, *floating, window, {600, 150});
          button(*floating, held, false);
          co_await settle(loop);
          CHECK(inner.started == 1);
          CHECK(inner.ended == 0);
        });
}

TEST_CASE("ui dock: a tab and its strip are drawn as the panel's style says, and as the theme does where it says nothing")
{
  styled_root_t root;
  root.style.strip = {0.1f, 0.2f, 0.3f, 1};
  root.style.tab_shown = {0.9f, 0.1f, 0.1f, 1};
  root.style.padding = {16, 7, 16, 7};
  root.style.line = {0.1f, 0.9f, 0.1f, 1};
  root.style.line_width = 3;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&](vio::event_loop_t &loop, vui::window_t &) -> vio::task_t<void>
        {
          const auto &t = vui::theme();
          const auto left = rect_of(seen, &root.slot_left);
          const auto right = rect_of(seen, &root.slot_right);
          auto styled = tabs_in(seen, left);
          const auto plain = tabs_in(seen, right);
          REQUIRE(styled.size() == 1);
          REQUIRE(plain.size() == 1);
          // The theme's, where nothing was said.
          CHECK(fill_at(seen, plain[0]) == t.control);
          CHECK(strip_in(seen, right).color == t.field);
          // The style's.
          CHECK(fill_at(seen, styled[0]) == root.style.tab_shown);
          CHECK(strip_in(seen, left).color == root.style.strip);
          // More room around the title, and the line under it.
          CHECK(styled[0].height == plain[0].height + 2 * (7 - 5) + 3);
          const vui::rect_t line{styled[0].x, styled[0].y + styled[0].height - 3, styled[0].width, 3};
          CHECK(std::any_of(seen.begin(), seen.end(), [&](const seen_t &s) { return s.rect == line && s.color == root.style.line; }));
          // A box that is given no colour is black. None of the toolkit's own is: what only places
          // a panel draws nothing, so the panel is over whatever its parent draws.
          const auto mine = [&](const vui::input_source_t *source) { return source == &root.slot_left || source == &root.slot_right || source == &root.left.body || source == &root.right.body; };
          CHECK(std::none_of(seen.begin(), seen.end(), [&](const seen_t &s) { return !mine(s.source) && s.color == vui::color_t{0, 0, 0, 1}; }));
          // The strip is as tall as its tab, so what the panel shows starts under the taller one.
          CHECK(rect_of(seen, &root.left.body).y > rect_of(seen, &root.right.body).y);

          // A style the parent changes is a prop like any other: it reaches the tab.
          root.style.tab_shown = {0.2f, 0.2f, 0.9f, 1};
          root.style.text_size = 22;
          root.scope->invalidate();
          co_await settle(loop);
          co_await settle(loop);
          const auto restyled = tabs_in(seen, left);
          REQUIRE(restyled.size() == 1);
          CHECK(fill_at(seen, restyled[0]) == root.style.tab_shown);
          CHECK(restyled[0].height > styled[0].height);
          CHECK(root.left.started == 1);
        });
}

TEST_CASE("ui dock: a dock space shows a square for each of its sides, and a panel dropped there stands beside it at its own size")
{
  space_root_t root;
  std::vector<seen_t> seen;
  drive(
    root, seen,
    [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
    {
      auto &scope = *root.scope;
      // A dock space is no panel: no tab over it, and nothing takes it out.
      CHECK(rect_of(seen, &root.document.body).y == rect_of(seen, &root.slot).y);
      CHECK(vui::docked(scope, root.document) == vui::docked_t::home);
      CHECK(!vui::undock(scope, root.document));

      co_await tear_out(loop, window, {12, 8}, {1100, 150});
      auto at = where(scope, &root.left);
      REQUIRE(at.floating);
      auto *floating = at.window;
      const auto space = rect_of(seen, &root.slot);
      CHECK(space.x == 0);
      REQUIRE(space.width > 500);

      // Over the space, beside its squares: one for each side and none in the middle. The home
      // the panel left has none in a window that shows a dock space.
      co_await drag_from(loop, *floating, {12, 8});
      auto held = co_await carry_to(loop, *floating, window, {space.x + 100.0, space.y + 40.0});
      CHECK(squares(seen).size() == 4);
      CHECK(window.impl()->drop_answer == vui::drop_action_t::none);
      held = co_await carry_to(loop, *floating, window, target(space, 0));
      CHECK(window.impl()->drop_answer == vui::drop_action_t::none);
      // On its left square: the room shown is as wide as the panel is where it floats, not half
      // of the space.
      held = co_await carry_to(loop, *floating, window, target(space, 1));
      CHECK(window.impl()->drop_answer == vui::drop_action_t::move);
      const vui::rect_t room{space.x, space.y, 200, space.height};
      CHECK(std::any_of(seen.begin(), seen.end(), [&](const seen_t &s) { return !s.source && s.rect == room; }));
      button(*floating, held, false);
      co_await settle(loop);
      co_await settle(loop);

      at = where(scope, &root.left);
      CHECK(!at.floating);
      CHECK(!at.home);
      CHECK(at.window == &window);
      CHECK(vui::docked(scope, root.left) == vui::docked_t::elsewhere);
      auto panel = rect_of(seen, &root.left.body);
      auto document = rect_of(seen, &root.document.body);
      CHECK(panel.x == space.x);
      CHECK(panel.width == 200);
      CHECK(document.x == space.x + 200 + 4);
      CHECK(document.x + document.width == space.x + space.width);
      // The space is the component it was, and still has no tab.
      CHECK(document.y == space.y);
      CHECK(root.document.started == 1);
      CHECK(root.left.started == 1);

      // The divider gives the panel another width, and the space what is left.
      vui::rect_t bar;
      for (const auto &s : seen)
      {
        if (s.source && s.rect.width == 4 && s.rect.height >= space.height - 1)
          bar = s.rect;
      }
      REQUIRE(bar.width == 4);
      CHECK(bar.x == space.x + 200);
      const auto grip = centre(bar);
      move(window, grip);
      co_await settle(loop);
      button(window, grip, true);
      co_await settle(loop);
      move(window, {grip.x - 25, grip.y});
      co_await settle(loop);
      move(window, {grip.x - 50, grip.y});
      co_await settle(loop);
      button(window, {grip.x - 50, grip.y}, false);
      co_await settle(loop);
      panel = rect_of(seen, &root.left.body);
      document = rect_of(seen, &root.document.body);
      CHECK(panel.width == 150);
      CHECK(document.x == space.x + 150 + 4);

      // The other panel leaves the row: the space has its room too, and the panel beside it is as
      // wide as it was.
      const auto other = rect_of(seen, &root.right.body);
      co_await tear_out(loop, window, {other.x + 12.0, 8.0}, {1100, 400});
      REQUIRE(where(scope, &root.right).floating);
      const auto wider = rect_of(seen, &root.slot);
      CHECK(wider.width == space.width + other.width);
      CHECK(rect_of(seen, &root.left.body).width == 150);
      CHECK(rect_of(seen, &root.document.body).width == document.width + other.width);

      // A window that grows adds to the space, and the panel beside it is as wide as it was.
      REQUIRE(window.set_size({1000, 500}).has_value());
      co_await settle(loop);
      co_await settle(loop);
      CHECK(rect_of(seen, &root.slot).width == 1000);
      CHECK(rect_of(seen, &root.left.body).width == 150);
      CHECK(rect_of(seen, &root.document.body).width == 1000 - 150 - 4);

      // Sent home, the panel is where its parent mounts it, and the space is whole again.
      vui::redock(scope, root.left);
      co_await settle(loop);
      co_await settle(loop);
      CHECK(vui::docked(scope, root.left) == vui::docked_t::home);
      const auto whole = rect_of(seen, &root.slot);
      document = rect_of(seen, &root.document.body);
      CHECK(document.x == whole.x);
      CHECK(document.width == whole.width);
      CHECK(root.document.started == 1);
      CHECK(root.left.started == 1);
      CHECK(root.left.ended == 0);
    },
    {900, 500});
}

TEST_CASE("ui dock: a double click on a floating panel's tab takes it back beside the dock space it was last docked at")
{
  space_root_t root;
  std::vector<seen_t> seen;
  drive(
    root, seen,
    [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
    {
      auto &scope = *root.scope;
      // Out from home and back: home is where it was last docked.
      const auto at_home = rect_of(seen, &root.left.body);
      REQUIRE(vui::undock(scope, root.left));
      co_await settle(loop);
      co_await settle(loop);
      auto at = where(scope, &root.left);
      REQUIRE(at.floating);
      co_await double_click(loop, *at.window, {12, 8});
      CHECK(vui::docked(scope, root.left) == vui::docked_t::home);
      CHECK(rect_of(seen, &root.left.body) == at_home);

      // Dropped on the right of the space, and given another width by the divider.
      co_await tear_out(loop, window, {12, 8}, {1100, 150});
      at = where(scope, &root.left);
      REQUIRE(at.floating);
      const auto space = rect_of(seen, &root.slot);
      co_await drag_from(loop, *at.window, {12, 8});
      auto held = co_await carry_to(loop, *at.window, window, target(space, 2));
      button(*at.window, held, false);
      co_await settle(loop);
      co_await settle(loop);
      REQUIRE(vui::docked(scope, root.left) == vui::docked_t::elsewhere);
      const vui::point_t grip{space.x + space.width - 200 - 2.0, space.y + 300.0};
      move(window, grip);
      co_await settle(loop);
      button(window, grip, true);
      co_await settle(loop);
      move(window, {grip.x - 60, grip.y});
      co_await settle(loop);
      button(window, {grip.x - 60, grip.y}, false);
      co_await settle(loop);
      const auto panel = rect_of(seen, &root.left.body);
      const auto document = rect_of(seen, &root.document.body);
      REQUIRE(panel.width == 260);
      REQUIRE(panel.x + panel.width == space.x + space.width);

      // Out by a double click, and back by another: there, as wide as it was, and not home.
      co_await double_click(loop, window, {panel.x + 12.0, space.y + 8.0});
      at = where(scope, &root.left);
      REQUIRE(at.floating);
      CHECK(rect_of(seen, &root.document.body).width == space.width);
      co_await double_click(loop, *at.window, {12, 8});
      CHECK(vui::docked(scope, root.left) == vui::docked_t::elsewhere);
      CHECK(rect_of(seen, &root.left.body) == panel);
      CHECK(rect_of(seen, &root.document.body) == document);

      // The other panel below it, and both taken out. The last one out was beside the space by
      // then, and goes back there; the first goes back above it.
      const vui::rect_t leaf{panel.x, space.y, panel.width, space.height};
      const auto other = rect_of(seen, &root.right.body);
      co_await drag_from(loop, window, {other.x + 12.0, 8.0});
      at = where(scope, &root.right);
      REQUIRE(at.floating);
      // The space is wider with that home empty, and the panel beside it has moved along.
      const auto moved = rect_of(seen, &root.left.body);
      const auto below = target({moved.x, leaf.y, leaf.width, leaf.height}, 4);
      move(window, below);
      co_await settle(loop);
      move(window, below);
      co_await settle(loop);
      button(window, below, false);
      co_await settle(loop);
      co_await settle(loop);
      REQUIRE(vui::docked(scope, root.right) == vui::docked_t::elsewhere);
      const auto upper = rect_of(seen, &root.left.body);
      const auto lower = rect_of(seen, &root.right.body);
      REQUIRE(upper.x == lower.x);
      REQUIRE(upper.y < lower.y);
      REQUIRE(vui::undock(scope, root.left));
      REQUIRE(vui::undock(scope, root.right));
      co_await settle(loop);
      co_await settle(loop);
      CHECK(rect_of(seen, &root.document.body).width == rect_of(seen, &root.slot).width);
      co_await double_click(loop, *where(scope, &root.right).window, {12, 8});
      CHECK(rect_of(seen, &root.right.body).width == 260);
      co_await double_click(loop, *where(scope, &root.left).window, {12, 8});
      CHECK(rect_of(seen, &root.left.body) == upper);
      CHECK(rect_of(seen, &root.right.body) == lower);

      // With the neighbour away it goes to the side of the space the two were on. In a window that
      // has become too small for its width it has half.
      REQUIRE(vui::undock(scope, root.left));
      REQUIRE(vui::undock(scope, root.right));
      REQUIRE(window.set_size({280, 500}).has_value());
      co_await settle(loop);
      co_await settle(loop);
      co_await double_click(loop, *where(scope, &root.left).window, {12, 8});
      CHECK(vui::docked(scope, root.left) == vui::docked_t::elsewhere);
      const auto narrow = rect_of(seen, &root.left.body);
      CHECK(narrow.width == 140);
      CHECK(narrow.x + narrow.width == 280);
      CHECK(root.left.started == 1);
      CHECK(root.left.ended == 0);
      CHECK(root.right.started == 1);
      CHECK(root.right.ended == 0);
      CHECK(root.document.started == 1);
    },
    {900, 500});
}

TEST_CASE("ui dock: a double click takes a floating panel back among the tabs it was one of, and home when their place is gone")
{
  root_t root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          auto &scope = *root.scope;
          // The left panel among the right one's tabs, as the second.
          co_await drag_from(loop, window, tab_of(rect_of(seen, &root.slot_left)));
          const auto aim = target(rect_of(seen, &root.slot_right), 0);
          move(window, aim);
          co_await settle(loop);
          move(window, aim);
          co_await settle(loop);
          button(window, aim, false);
          co_await settle(loop);
          co_await settle(loop);
          REQUIRE(vui::docked(scope, root.left) == vui::docked_t::elsewhere);
          const auto shared = rect_of(seen, &root.slot_right);
          const auto tabs = tabs_in(seen, shared);
          REQUIRE(tabs.size() == 2);

          // The first of the tabs out and back: the first again, and the one shown.
          REQUIRE(vui::undock(scope, root.right));
          co_await settle(loop);
          co_await settle(loop);
          CHECK(tabs_in(seen, rect_of(seen, &root.slot_right)).size() == 1);
          co_await double_click(loop, *where(scope, &root.right).window, {12, 8});
          CHECK(vui::docked(scope, root.right) == vui::docked_t::home);
          CHECK(tabs_in(seen, rect_of(seen, &root.slot_right)) == tabs);
          CHECK(rect_of(seen, &root.right.body).width > 0);
          CHECK(rect_of(seen, &root.left.body).width == 0);

          // The second too: where it was last docked, which is not its home.
          REQUIRE(vui::undock(scope, root.left));
          co_await settle(loop);
          co_await settle(loop);
          co_await double_click(loop, *where(scope, &root.left).window, {12, 8});
          CHECK(vui::docked(scope, root.left) == vui::docked_t::elsewhere);
          CHECK(tabs_in(seen, rect_of(seen, &root.slot_right)) == tabs);
          CHECK(rect_of(seen, &root.left.body).width > 0);

          // Alone in that place when the other has left it, and home once it is not mounted.
          REQUIRE(vui::undock(scope, root.left));
          REQUIRE(vui::undock(scope, root.right));
          co_await settle(loop);
          co_await settle(loop);
          co_await double_click(loop, *where(scope, &root.left).window, {12, 8});
          CHECK(vui::docked(scope, root.left) == vui::docked_t::elsewhere);
          REQUIRE(vui::undock(scope, root.left));
          root.show_right = false;
          root.scope->invalidate();
          co_await settle(loop);
          co_await settle(loop);
          CHECK(root.right.ended == 1);
          REQUIRE(where(scope, &root.left).floating);
          co_await double_click(loop, *where(scope, &root.left).window, {12, 8});
          CHECK(vui::docked(scope, root.left) == vui::docked_t::home);
          CHECK(where(scope, &root.left).window == &window);
          CHECK(root.left.started == 1);
          CHECK(root.left.ended == 0);
        });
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
