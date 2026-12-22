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

// Lazy mounts (G112): a child whose view runs only while the place its parent gave it is in view.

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

namespace
{
constexpr vui::color_t red{1, 0, 0, 1};
constexpr vui::color_t green{0, 1, 0, 1};
constexpr vui::color_t blue{0, 0, 1, 1};
constexpr vui::color_t clear{0, 0, 0, 0};

// One frame: every box layout placed, with its colour to tell them apart, and what was drawn.
struct box_seen_t
{
  vui::rect_t rect;
  vui::color_t color;
};
struct frame_seen_t
{
  std::vector<box_seen_t> boxes;
  std::vector<vui::prim_t> prims;
};
using frames_t = std::vector<frame_seen_t>;

// The first box of a colour in a frame.
std::optional<vui::rect_t> box_of(const frame_seen_t &frame, vui::color_t color)
{
  for (const auto &box : frame.boxes)
  {
    if (box.color == color)
      return box.rect;
  }
  return std::nullopt;
}

std::size_t boxes_of(const frame_seen_t &frame, vui::color_t color)
{
  return std::size_t(std::count_if(frame.boxes.begin(), frame.boxes.end(), [&](const box_seen_t &box) { return box.color == color; }));
}

std::size_t drawn(const frame_seen_t &frame, vui::color_t color)
{
  return std::size_t(std::count_if(frame.prims.begin(), frame.prims.end(), [&](const vui::prim_t &prim) { return prim.kind == vui::prim_kind_t::shape && prim.fill == color; }));
}

// Run `root` in a 300x200 null window, keeping every frame: settle, then `act`, then close.
// Without `boxes` nothing asks for every box layout placed, and the runtime looks only for the
// ones a press can be aimed at, as it does for a program.
template <typename C>
void drive(C &root, frames_t &frames, std::function<vio::task_t<void>(vio::event_loop_t &, vui::window_t &)> act, bool boxes = true)
{
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, C &root, frames_t &frames, std::function<vio::task_t<void>(vio::event_loop_t &, vui::window_t &)> act, bool boxes) -> vio::task_t<void>
               {
                 vui::display_config_t display_config;
                 display_config.backend = "null";
                 display_config.frame_interval_ns = std::chrono::nanoseconds(2ms).count();
                 auto display = vui::display_t::open(loop, display_config);
                 REQUIRE(display.has_value());
                 {
                   auto window = vui::window_t::create(*display, {.size = {300, 200}});
                   vui::run_config_t config;
                   // The layout is reported first, then the display list it gave.
                   if (boxes)
                   {
                     config.on_layout = [&frames](std::span<const vui::draw_item_t> items)
                     {
                       auto &frame = frames.emplace_back();
                       for (const auto &item : items)
                         frame.boxes.push_back({item.rect, item.color});
                     };
                   }
                   config.on_display_list = [&frames, boxes](const vui::display_list_t &list)
                   {
                     auto &frame = boxes ? frames.back() : frames.emplace_back();
                     frame.prims.assign(list.prims.begin(), list.prims.end());
                   };
                   auto running = vui::run(*window, root, std::move(config));
                   (void)co_await vio::sleep(loop, 40ms);
                   co_await act(loop, *window);
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, root, frames, std::move(act), boxes));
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

// Counts the behaviours that have ended: a local of each, destroyed with its frame.
struct witness_t
{
  int *ended = nullptr;
  ~witness_t()
  {
    ++*ended;
  }
};

// A box fills what it is given, which for a lazy child is the size its mount states.
struct leaf_t
{
  mutable int views = 0;
  vui::node_t view() const
  {
    ++views;
    return vui::box_t{.size = {30, 20}, .color = green};
  }
};

struct moved_leaf_t : stepper_t
{
  leaf_t leaf;
  vui::node_t view() const
  {
    // Far to the right of a 300-wide window, then in it. The blue box follows the leaf in a row,
    // so where it is says how wide the leaf was taken to be.
    return stage({vui::at_t{.x = at({1000.0f, 50.0f}), .y = 40, .children = {vui::row_t{.children = {vui::mount(leaf).lazy({50, 40}), vui::box_t{.size = {4, 4}, .color = blue}}}}}});
  }
};
} // namespace

TEST_CASE("ui lazy: out of view a child is its stated size and no more, and its view runs in the frame that brings it into view")
{
  moved_leaf_t root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          CHECK(root.leaf.views == 0);
          CHECK_FALSE(box_of(frames.back(), green).has_value());
          CHECK(drawn(frames.back(), green) == 0);
          // 50 wide by its mount, though nothing has said what is in it.
          CHECK(box_of(frames.back(), blue) == vui::rect_t{1050, 40, 4, 4});
          co_await press_next(loop, window);
          CHECK(root.leaf.views == 1);
          CHECK(box_of(frames.back(), green) == vui::rect_t{50, 40, 50, 40});
          CHECK(box_of(frames.back(), blue) == vui::rect_t{100, 40, 4, 4});
          // Left alone, it is not made again.
          co_await settle(loop);
          CHECK(root.leaf.views == 1);
        });
  // No frame showed its place without it.
  std::size_t shown = 0;
  for (const auto &frame : frames)
  {
    if (box_of(frame, blue) != vui::rect_t{100, 40, 4, 4})
      continue;
    ++shown;
    CHECK(box_of(frame, green) == vui::rect_t{50, 40, 50, 40});
    CHECK(drawn(frame, green) == 1);
  }
  CHECK(shown > 0);
}

namespace
{
struct inner_t
{
  int started = 0;
  int ended = 0;
  vui::node_t view() const
  {
    return vui::box_t{.size = {10, 10}, .color = blue};
  }
  vui::behaviour_t behave(vui::scope_t &scope)
  {
    ++started;
    witness_t witness{&ended};
    (void)co_await vio::sleep(scope.loop(), 1h, scope.token());
  }
};

// A lazy child that mounts another, and has a behaviour of its own.
struct holder_t
{
  inner_t inner;
  mutable int views = 0;
  int ended = 0;
  vui::node_t view() const
  {
    ++views;
    return vui::box_t{.size = {30, 20}, .color = green, .align_x = vui::align_t::start, .align_y = vui::align_t::start, .children = {vui::mount(inner)}};
  }
  vui::behaviour_t behave(vui::scope_t &scope)
  {
    witness_t witness{&ended};
    (void)co_await vio::sleep(scope.loop(), 1h, scope.token());
  }
};

struct moved_holder_t : stepper_t
{
  holder_t holder;
  std::vector<float> xs;
  vui::node_t view() const
  {
    return stage({vui::at_t{.x = at(xs), .y = 40, .children = {vui::mount(holder).lazy({50, 40})}}});
  }
};
} // namespace

TEST_CASE("ui lazy: well out of view a child lets go of what its view made, and what it mounted is unmounted")
{
  moved_holder_t root;
  root.xs = {50.0f, 2000.0f, 50.0f};
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          CHECK(root.holder.views == 1);
          CHECK(root.holder.inner.started == 1);
          CHECK(box_of(frames.back(), blue) == vui::rect_t{50, 40, 10, 10});
          co_await press_next(loop, window);
          // What it mounted has ended; the child itself is still mounted, and its behaviour runs.
          CHECK(root.holder.inner.ended == 1);
          CHECK(root.holder.ended == 0);
          CHECK(root.holder.views == 1);
          CHECK_FALSE(box_of(frames.back(), green).has_value());
          CHECK_FALSE(box_of(frames.back(), blue).has_value());
          co_await press_next(loop, window);
          // Back in view it is made again, and what it mounts starts again.
          CHECK(root.holder.views == 2);
          CHECK(root.holder.inner.started == 2);
          CHECK(root.holder.inner.ended == 1);
          CHECK(box_of(frames.back(), blue) == vui::rect_t{50, 40, 10, 10});
        });
  CHECK(root.holder.ended == 1);
}

namespace
{
// A lazy child that mounts another and then, by itself, no longer does.
struct shedding_t
{
  inner_t inner;
  bool with_inner = true;
  mutable int views = 0;
  vui::node_t view() const
  {
    ++views;
    std::vector<vui::node_t> children;
    if (with_inner)
      children.push_back(vui::mount(inner));
    return vui::box_t{.size = {30, 20}, .color = green, .align_x = vui::align_t::start, .align_y = vui::align_t::start, .children = std::move(children)};
  }
  vui::behaviour_t behave(vui::scope_t &scope)
  {
    if (co_await vio::sleep(scope.loop(), 120ms, scope.token()))
      with_inner = false;
  }
};

struct shedding_root_t
{
  shedding_t shedding;
  vui::node_t view() const
  {
    return vui::box_t{.size = {300, 200}, .color = clear, .align_x = vui::align_t::start, .align_y = vui::align_t::start, .children = {vui::at_t{.x = 50, .y = 40, .children = {vui::mount(shedding).lazy({50, 40})}}}};
  }
};
} // namespace

TEST_CASE("ui lazy: what a child in view stops mounting is unmounted, with nothing else asking for a frame")
{
  // Its view runs from emit, after the frame's unmounting: the frame that does it has to be asked for.
  shedding_root_t root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &) -> vio::task_t<void>
        {
          CHECK(root.shedding.views == 1);
          CHECK(root.shedding.inner.started == 1);
          CHECK(root.shedding.inner.ended == 0);
          CHECK(box_of(frames.back(), blue).has_value());
          (void)co_await vio::sleep(loop, 300ms);
          CHECK(root.shedding.views == 2);
          CHECK(root.shedding.inner.ended == 1);
          CHECK_FALSE(box_of(frames.back(), blue).has_value());
        });
}

TEST_CASE("ui lazy: just out of view a child keeps what it has, and is not made again when it comes back")
{
  moved_holder_t root;
  // The window is 300 wide: at 380 the child is out of view, and within half a window of it.
  root.xs = {50.0f, 380.0f, 50.0f};
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          CHECK(root.holder.views == 1);
          co_await press_next(loop, window);
          CHECK(drawn(frames.back(), green) == 0);
          CHECK(root.holder.inner.ended == 0);
          co_await press_next(loop, window);
          CHECK(root.holder.views == 1);
          CHECK(root.holder.inner.started == 1);
          CHECK(drawn(frames.back(), green) == 1);
          CHECK(box_of(frames.back(), blue) == vui::rect_t{50, 40, 10, 10});
        });
}

namespace
{
// Grows by 15 each time a button of the root's is pressed, wherever it is itself.
struct grown_inner_t
{
  vui::input_source_t *grow = nullptr;
  int width = 10;
  vui::node_t view() const
  {
    return vui::box_t{.size = {width, 10}, .color = blue};
  }
  vui::behaviour_t behave(vui::scope_t &)
  {
    auto presses = vui::subscribe<vui::press_event_t>(*grow);
    while (co_await presses)
      width += 15;
  }
};

struct grown_holder_t
{
  grown_inner_t inner;
  mutable int views = 0;
  vui::node_t view() const
  {
    ++views;
    return vui::at_t{.children = {vui::mount(inner)}};
  }
};

struct grown_root_t : stepper_t
{
  vui::input_source_t grow;
  grown_holder_t holder;
  grown_root_t()
  {
    holder.inner.grow = &grow;
  }
  vui::node_t view() const
  {
    return stage({vui::at_t{.x = 30, .y = 0, .children = {vui::box_t{.size = {20, 20}, .color = red, .events = grow}}}, vui::at_t{.x = at({50.0f, 380.0f, 50.0f}), .y = 40, .children = {vui::mount(holder).lazy({50, 40})}}});
  }
};
} // namespace

TEST_CASE("ui lazy: what changed below a child that is kept out of view is there when it comes back")
{
  grown_root_t root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          CHECK(box_of(frames.back(), blue) == vui::rect_t{50, 40, 10, 10});
          co_await press_next(loop, window);
          // Out of view and kept: what it mounts is still mounted, and hears the press.
          click(window, {40, 10});
          co_await settle(loop);
          CHECK(root.holder.inner.width == 25);
          co_await press_next(loop, window);
          // Its own view did not run for any of it, and what it shows is what is there now.
          CHECK(root.holder.views == 1);
          CHECK(box_of(frames.back(), blue) == vui::rect_t{50, 40, 25, 10});
        });
}

namespace
{
// A scaled child holds a chunk of its own, which is not drawn at all when it is out of view: the
// lazy child in it is then never reached.
struct group_t
{
  holder_t holder;
  vui::node_t view() const
  {
    return vui::box_t{.size = {60, 50}, .color = clear, .align_x = vui::align_t::start, .align_y = vui::align_t::start, .children = {vui::mount(holder).lazy({50, 40})}};
  }
};

struct moved_group_t : stepper_t
{
  group_t group;
  vui::node_t view() const
  {
    return stage({vui::at_t{.x = at({50.0f, 3000.0f, 50.0f}), .y = 40, .children = {vui::mount(group).scaled(2)}}});
  }
};
} // namespace

TEST_CASE("ui lazy: a child in a subtree that is not drawn at all lets go too")
{
  moved_group_t root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          auto &holder = root.group.holder;
          CHECK(holder.views == 1);
          // Drawn at twice its size.
          CHECK(box_of(frames.back(), green) == vui::rect_t{50, 40, 100, 80});
          co_await press_next(loop, window);
          CHECK(holder.inner.ended == 1);
          CHECK(holder.views == 1);
          co_await press_next(loop, window);
          CHECK(holder.views == 2);
          CHECK(holder.inner.started == 2);
          CHECK(box_of(frames.back(), green) == vui::rect_t{50, 40, 100, 80});
        });
}

namespace
{
// Makes a box far wider than the size it is mounted with.
struct wide_t
{
  vui::node_t view() const
  {
    return vui::at_t{.children = {vui::box_t{.size = {400, 20}, .color = green}}};
  }
};

struct moved_wide_t : stepper_t
{
  wide_t wide;
  vui::node_t view() const
  {
    // In view, then with its 50 units to the left of the window, out of view and kept, while the
    // box its view made still reaches 250 units into the window.
    return stage({vui::at_t{.x = at({50.0f, -150.0f}), .y = 40, .children = {vui::mount(wide).lazy({50, 40})}}});
  }
};
} // namespace

TEST_CASE("ui lazy: a child is in view by its stated size, and what is not drawn of it cannot be pressed")
{
  moved_wide_t root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          CHECK(drawn(frames.back(), green) == 1);
          CHECK(boxes_of(frames.back(), green) == 1);
          co_await press_next(loop, window);
          CHECK(drawn(frames.back(), green) == 0);
          CHECK(boxes_of(frames.back(), green) == 0);
        });
}

namespace
{
struct pressed_leaf_t
{
  vui::input_source_t press;
  int presses = 0;
  mutable int views = 0;
  vui::node_t view() const
  {
    ++views;
    // As wide as it has been pressed, so a press shows.
    return vui::at_t{.x = 5, .y = 5, .children = {vui::box_t{.size = {10 + presses, 10}, .color = green, .events = press}}};
  }
  vui::behaviour_t behave(vui::scope_t &)
  {
    auto presses_of = vui::subscribe<vui::press_event_t>(press);
    while (co_await presses_of)
      ++presses;
  }
};

struct pressed_root_t
{
  pressed_leaf_t leaf;
  vui::node_t view() const
  {
    return vui::row_t{.children = {vui::box_t{.size = {10, 10}, .color = red}, vui::mount(leaf).lazy({15, 15}).scaled(2), vui::box_t{.size = {4, 4}, .color = blue}}};
  }
};
} // namespace

TEST_CASE("ui lazy: a press reaches a box in a lazy child, which is made again for what the press changed")
{
  // The width its box was last drawn with, in its own units.
  const auto width = [](const frame_seen_t &frame)
  {
    for (const auto &prim : frame.prims)
    {
      if (prim.fill == green)
        return prim.width;
    }
    return 0.0f;
  };
  pressed_root_t root;
  frames_t frames;
  // Its parent was laid out before it was: the press must find its box all the same.
  drive(
    root, frames,
    [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
    {
      CHECK(width(frames.back()) == 10);
      // 15 units laid out, 30 drawn: the box is 20 to 40 across and 10 to 30 down.
      click(window, {37, 27});
      co_await settle(loop);
      CHECK(root.leaf.presses == 1);
      CHECK(width(frames.back()) == 11);
    },
    false);
}

TEST_CASE("ui lazy: a scaled lazy child takes up and is drawn at its stated size, scaled")
{
  pressed_root_t root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &, vui::window_t &) -> vio::task_t<void>
        {
          CHECK(box_of(frames.back(), green) == vui::rect_t{10 + 10, 10, 20, 20});
          CHECK(box_of(frames.back(), blue) == vui::rect_t{40, 0, 4, 4});
          co_return;
        });
}

namespace
{
struct sized_t
{
  struct props_t
  {
    int width = 10;
    friend bool operator==(const props_t &, const props_t &) = default;
  };
  props_t props;
  mutable int views = 0;
  vui::node_t view() const
  {
    ++views;
    return vui::at_t{.children = {vui::box_t{.size = {props.width, 10}, .color = green}}};
  }
};

struct resized_t : stepper_t
{
  sized_t child;
  vui::node_t view() const
  {
    // In view; just out of it; given other props there; back.
    return stage({vui::at_t{.x = at({50.0f, 380.0f, 380.0f, 50.0f}), .y = 40, .children = {vui::mount(child, {.width = at({10, 10, 25, 25})}).lazy({50, 40})}}});
  }
};
} // namespace

TEST_CASE("ui lazy: a child changed while out of view is made again when it comes back, and not before")
{
  resized_t root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          CHECK(root.child.views == 1);
          co_await press_next(loop, window);
          co_await press_next(loop, window);
          CHECK(root.child.props.width == 25);
          CHECK(root.child.views == 1);
          co_await press_next(loop, window);
          CHECK(root.child.views == 2);
          CHECK(box_of(frames.back(), green) == vui::rect_t{50, 40, 25, 10});
        });
}

namespace
{
struct label_t
{
  struct props_t
  {
    int width = 0;
    friend bool operator==(const props_t &, const props_t &) = default;
  };
  props_t props;
  vui::node_t view() const
  {
    return vui::box_t{.size = {props.width, 5}, .color = blue};
  }
};

// Passes its props on to a child of its own.
struct panel_t
{
  using props_t = label_t::props_t;
  props_t props;
  label_t label;
  vui::node_t view() const
  {
    return vui::column_t{.children = {vui::box_t{.size = {props.width, 5}, .color = green}, vui::mount(label, {.width = props.width})}};
  }
};

struct panel_root_t : stepper_t
{
  panel_t panel;
  vui::node_t view() const
  {
    return stage({vui::at_t{.x = 50, .y = 40, .children = {vui::mount(panel, {.width = at({10, 30})}).lazy({100, 50})}}});
  }
};
} // namespace

TEST_CASE("ui lazy: what a lazy child mounts gets its new props in the frame the child is made again")
{
  panel_root_t root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          CHECK(box_of(frames.back(), blue) == vui::rect_t{50, 45, 10, 5});
          co_await press_next(loop, window);
          CHECK(box_of(frames.back(), blue) == vui::rect_t{50, 45, 30, 5});
        });
  // The label was reached, with its old props, before the panel's view ran: no frame may show
  // the panel's new width over the label's old one.
  for (const auto &frame : frames)
  {
    const auto panel = box_of(frame, green);
    const auto label = box_of(frame, blue);
    REQUIRE(panel.has_value());
    REQUIRE(label.has_value());
    CHECK(panel->width == label->width);
  }
}

namespace
{
struct nest_t
{
  leaf_t leaf;
  mutable int views = 0;
  vui::node_t view() const
  {
    ++views;
    return vui::at_t{.x = 10, .y = 10, .children = {vui::mount(leaf).lazy({30, 20})}};
  }
};

struct nest_root_t : stepper_t
{
  nest_t nest;
  vui::node_t view() const
  {
    return stage({vui::at_t{.x = at({1000.0f, 50.0f}), .y = 40, .children = {vui::mount(nest).lazy({100, 100}), vui::box_t{.size = {4, 4}, .color = blue}}}});
  }
};
} // namespace

TEST_CASE("ui lazy: a lazy child in a lazy child is made in the same frame as the one around it")
{
  nest_root_t root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          CHECK(root.nest.views == 0);
          CHECK(root.nest.leaf.views == 0);
          co_await press_next(loop, window);
          CHECK(root.nest.views == 1);
          CHECK(root.nest.leaf.views == 1);
        });
  for (const auto &frame : frames)
  {
    if (box_of(frame, blue) == vui::rect_t{50, 40, 4, 4})
      CHECK(box_of(frame, green) == vui::rect_t{60, 50, 30, 20});
  }
}

namespace
{
struct clipped_root_t : stepper_t
{
  leaf_t leaf;
  vui::node_t view() const
  {
    // A clipping box 100 units square at the window's top left. The leaf is under its lower edge
    // by more than what may draw outside its box, and inside the window all the while.
    return stage({vui::box_t{.size = {100, 100}, .color = clear, .align_x = vui::align_t::start, .align_y = vui::align_t::start, .clip = true, .children = {vui::at_t{.x = 30, .y = at({170.0f, 60.0f}), .children = {vui::mount(leaf).lazy({50, 40})}}}}});
  }
};
} // namespace

TEST_CASE("ui lazy: what a clipping box cuts away is out of view, though it is inside the window")
{
  clipped_root_t root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          CHECK(root.leaf.views == 0);
          co_await press_next(loop, window);
          CHECK(root.leaf.views == 1);
          CHECK(box_of(frames.back(), green) == vui::rect_t{30, 60, 50, 40});
        });
}

namespace
{
// A list as tall as all its rows, that makes the rows it is told are in view.
struct rows_t
{
  static constexpr int row = 10;
  vui::rect_t in_view;
  mutable std::vector<vui::rect_t> told;
  vui::node_t view() const
  {
    told.push_back(in_view);
    std::vector<vui::node_t> rows;
    for (int i = in_view.y / row; i * row < in_view.y + in_view.height; ++i)
      rows.push_back(vui::at_t{.x = 0, .y = float(i * row), .children = {vui::box_t{.size = {80, row - 2}, .color = green}}});
    return vui::at_t{.children = std::move(rows)};
  }
};

struct scrolled_t : stepper_t
{
  rows_t rows;
  vui::node_t view() const
  {
    // Seen through a clipping box 100 units square, 100 units from the window's left edge.
    const float scroll = at({0.0f, 30.0f, 50.0f, 60.0f, 5000.0f});
    return stage({vui::at_t{.x = 100,
                            .y = 0,
                            .children = {vui::box_t{.size = {100, 100},
                                                    .color = clear,
                                                    .align_x = vui::align_t::start,
                                                    .align_y = vui::align_t::start,
                                                    .clip = true,
                                                    .children = {vui::at_t{.x = 0, .y = -scroll, .children = {vui::mount(rows).lazy({80, 10000})}}}}}}});
  }
};
} // namespace

TEST_CASE("ui lazy: a child with in_view is told what is in view and around it, and is made again only when the view leaves that")
{
  scrolled_t root;
  frames_t frames;
  drive(root, frames,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          // 100 units are seen; 64 more may draw into them, and half of what is seen, 50, is
          // made on top of that: 214 from the top, all 80 across.
          REQUIRE(root.rows.told.size() == 1);
          CHECK(root.rows.told[0] == vui::rect_t{0, 0, 80, 214});
          CHECK(boxes_of(frames.back(), green) == 10);
          CHECK(drawn(frames.back(), green) == 22);
          // 30 down, and then 50: what is in view, to 164 and to 214 past the scroll, was made.
          co_await press_next(loop, window);
          co_await press_next(loop, window);
          CHECK(root.rows.told.size() == 1);
          // The rows moved all the same: the one at 50 is at the top of the box.
          CHECK(box_of(frames.back(), green) == vui::rect_t{100, 0, 80, 8});
          // 60 down, 224 is in view: told again, with the same room around where it now is.
          co_await press_next(loop, window);
          REQUIRE(root.rows.told.size() == 2);
          CHECK(root.rows.told[1] == vui::rect_t{0, 0, 80, 274});
          // A long way down in one step.
          co_await press_next(loop, window);
          REQUIRE(root.rows.told.size() == 3);
          CHECK(root.rows.told[2] == vui::rect_t{0, 5000 - 114, 80, 114 + 214});
          CHECK(boxes_of(frames.back(), green) == 10);
          CHECK(box_of(frames.back(), green) == vui::rect_t{100, 0, 80, 8});
        });
}

TEST_CASE("ui lazy: a mount that is lazy, or of another size, is another mount")
{
  leaf_t a;
  CHECK(vui::mount(a).lazy({10, 10}) == vui::mount(a).lazy({10, 10}));
  CHECK_FALSE(vui::mount(a) == vui::mount(a).lazy({10, 10}));
  CHECK_FALSE(vui::mount(a).lazy({10, 10}) == vui::mount(a).lazy({10, 12}));
}
