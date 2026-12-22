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

// A drag among the program's own windows as the display carries it (G111), on the null backend:
// it has places for its windows but no pointer and no stacking order of its own, so this is the
// display's own reckoning of where the pointer is and which window is under it.

#include <doctest/doctest.h>

#include <any>
#include <chrono>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <vio/event_loop.h>
#include <vio/operation/sleep.h>
#include <vio/task.h>
#include <vui/vui.h>

#include "drag_test_helpers.h"
#include "gui_test_helpers.h"

using namespace std::chrono_literals;
using namespace drag_test;

namespace
{
vui::display_t open_null(vio::event_loop_t &loop)
{
  auto display = vui::display_t::open(loop, {.backend = "null", .frame_interval_ns = 2'000'000});
  REQUIRE(display.has_value());
  return std::move(*display);
}

struct stage_t
{
  vui::display_t &display;
  vui::window_t source;
  vui::window_t target;
  vui::window_t carried;
  heard_t source_heard;
  heard_t target_heard;
  heard_t carried_heard;
  std::vector<vio::task_t<void>> listeners;

  // The source at 100,100 and the target at 500,100, both 300 by 200; the carried window is small
  // and starts far from both.
  explicit stage_t(vui::display_t &display)
    : display(display)
  {
    source = make("source", {300, 200}, {100, 100});
    target = make("target", {300, 200}, {500, 100});
    carried = make("carried", {120, 80}, {2000, 2000});
    listeners.push_back(listen(source, source_heard));
    listeners.push_back(listen(target, target_heard));
    listeners.push_back(listen(carried, carried_heard));
  }

  vui::window_t make(const char *title, vui::extent_t size, vui::point_t place, const vui::window_t *owner = nullptr)
  {
    auto window = vui::window_t::create(display, {.title = title, .size = size, .owner = owner});
    REQUIRE(window.has_value());
    REQUIRE(window->set_position(place).has_value());
    return std::move(*window);
  }

  static void press(vui::window_t &window, vui::point_t point)
  {
    window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, true, point, vui::modifier_t::none});
  }
  static void release(vui::window_t &window, vui::point_t point)
  {
    window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, false, point, vui::modifier_t::none});
  }
  static void move(vui::window_t &window, vui::point_t point)
  {
    window.impl()->on_input(vui::pointer_move_event_t{point, vui::modifier_t::none});
  }
  static void key(vui::window_t &window, vui::key_t which, bool pressed)
  {
    vui::key_event_t event;
    event.key = which;
    event.pressed = pressed;
    window.impl()->on_input(event);
  }

  // Close every window and let the listeners see it.
  vio::task_t<void> close()
  {
    source.close();
    target.close();
    carried.close();
    for (auto &listener : listeners)
      co_await std::move(listener);
  }
};

vui::drag_data_t panel(int which)
{
  vui::drag_data_t data;
  data.object = which;
  return data;
}

vio::task_t<void> settle(vio::event_loop_t &loop)
{
  co_await vio::sleep(loop, 10ms);
}
} // namespace

TEST_CASE("local drag: the carried window follows the pointer and the window under it takes the drop")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_null(loop);
    {
      stage_t stage(display);
      CHECK(stage.source.carries_window());

      // The drag is the pointer's while the left button is down on the window it starts on.
      CHECK_FALSE(stage.source.start_local_drag(panel(7), {.carry = &stage.carried, .grab = {10, 5}}));
      stage.press(stage.source, {20, 30});
      REQUIRE(stage.source.start_local_drag(panel(7), {.carry = &stage.carried, .grab = {10, 5}}));
      CHECK_FALSE(stage.source.start_local_drag(panel(8)));

      // The carried window is under the pointer at once, held where it was grabbed, and the window
      // the pointer is over hears the drag before the pointer moves.
      CHECK(*stage.carried.position() == vui::point_t{110, 125});
      co_await settle(loop);
      CHECK(stage.source_heard.take() == lines_t{"press", "enter 20,30"});
      REQUIRE(stage.source_heard.data);
      CHECK(std::any_cast<int>(stage.source_heard.data->object) == 7);

      // The moves are the drag's: the source hears none of them. The pointer goes where no window
      // is, then over the target.
      stage.move(stage.source, {350, 30});
      co_await settle(loop);
      CHECK(stage.source_heard.take() == lines_t{"leave"});
      CHECK(*stage.carried.position() == vui::point_t{440, 125});
      stage.move(stage.source, {450, 50});
      co_await settle(loop);
      CHECK(stage.target_heard.take() == lines_t{"enter 50,50"});
      CHECK(*stage.carried.position() == vui::point_t{540, 145});

      stage.target.accept_drop(vui::drop_action_t::move);
      stage.move(stage.source, {460, 60});
      co_await settle(loop);
      CHECK(stage.target_heard.take() == lines_t{"over 60,60"});

      // The release is the drop, by the answer given before it; the source hears how the drag ended
      // and then the release it came with.
      stage.release(stage.source, {460, 60});
      co_await settle(loop);
      CHECK(stage.target_heard.take() == lines_t{"drop 60,60 move"});
      CHECK(std::any_cast<int>(stage.target_heard.data->object) == 7);
      CHECK(stage.source_heard.take() == lines_t{"end move", "release"});
      CHECK(*stage.carried.position() == vui::point_t{550, 155});
      CHECK(stage.carried_heard.take().empty());

      // The drag is over: moves are the window's again, and the carried window stays.
      stage.move(stage.source, {40, 40});
      co_await settle(loop);
      CHECK(stage.source_heard.take() == lines_t{"move 40,40"});
      CHECK(*stage.carried.position() == vui::point_t{550, 155});
      CHECK_FALSE(stage.source.start_local_drag(panel(9)));
      co_await stage.close();
    }
    loop.stop();
  }(loop));
}

TEST_CASE("local drag: a release nobody answered and Escape both end it as none")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_null(loop);
    {
      stage_t stage(display);

      // Over the target, which does not answer.
      stage.press(stage.source, {20, 30});
      REQUIRE(stage.source.start_local_drag(panel(1), {.carry = &stage.carried, .grab = {10, 5}}));
      stage.move(stage.source, {450, 50});
      stage.release(stage.source, {450, 50});
      co_await settle(loop);
      CHECK(stage.target_heard.take() == lines_t{"enter 50,50", "leave"});
      CHECK(stage.source_heard.take() == lines_t{"press", "enter 20,30", "leave", "end none", "release"});
      CHECK(*stage.carried.position() == vui::point_t{540, 145});

      // Over no window at all: the carried window comes to rest there.
      stage.press(stage.source, {20, 30});
      REQUIRE(stage.source.start_local_drag(panel(1), {.carry = &stage.carried, .grab = {10, 5}}));
      stage.move(stage.source, {20, 400});
      stage.release(stage.source, {20, 400});
      co_await settle(loop);
      CHECK(stage.source_heard.take() == lines_t{"press", "enter 20,30", "leave", "end none", "release"});
      CHECK(stage.target_heard.take().empty());
      CHECK(*stage.carried.position() == vui::point_t{110, 495});

      // Escape, in whichever window has the keyboard: the answer the target gave counts for nothing,
      // and the press of the key is nobody's.
      stage.press(stage.source, {20, 30});
      REQUIRE(stage.source.start_local_drag(panel(1), {.carry = &stage.carried, .grab = {10, 5}}));
      stage.move(stage.source, {450, 50});
      co_await settle(loop);
      stage.target.accept_drop(vui::drop_action_t::move);
      stage.key(stage.target, vui::key_t::escape, true);
      co_await settle(loop);
      CHECK(stage.target_heard.take() == lines_t{"enter 50,50", "leave"});
      CHECK(stage.source_heard.take() == lines_t{"press", "enter 20,30", "leave", "end none"});
      // The button is still down, and its release is an ordinary one.
      stage.move(stage.source, {450, 50});
      stage.release(stage.source, {450, 50});
      co_await settle(loop);
      CHECK(stage.source_heard.take() == lines_t{"move 450,50", "release"});
      CHECK(stage.target_heard.take().empty());
      co_await stage.close();
    }
    loop.stop();
  }(loop));
}

TEST_CASE("local drag: the window held may be the one carried")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_null(loop);
    {
      stage_t stage(display);
      REQUIRE(stage.carried.set_position({110, 125}).has_value());

      // Held at 10,5 over the source, which is what the drag is over: the carried window is no
      // target of its own drag.
      stage.press(stage.carried, {10, 5});
      REQUIRE(stage.carried.start_local_drag(panel(3), {.carry = &stage.carried, .grab = {10, 5}}));
      co_await settle(loop);
      CHECK(stage.source_heard.take() == lines_t{"enter 20,30"});
      CHECK(*stage.carried.position() == vui::point_t{110, 125});

      // The pointer moves 400 right and 20 down. The window follows, so the next move finds the
      // pointer where it holds the window again.
      stage.move(stage.carried, {410, 25});
      co_await settle(loop);
      CHECK(*stage.carried.position() == vui::point_t{510, 145});
      CHECK(stage.source_heard.take() == lines_t{"leave"});
      CHECK(stage.target_heard.take() == lines_t{"enter 20,50"});
      stage.target.accept_drop(vui::drop_action_t::move);
      stage.move(stage.carried, {10, 5});
      co_await settle(loop);
      CHECK(*stage.carried.position() == vui::point_t{510, 145});
      CHECK(stage.target_heard.take() == lines_t{"over 20,50"});

      stage.release(stage.carried, {10, 5});
      co_await settle(loop);
      CHECK(stage.target_heard.take() == lines_t{"drop 20,50 move"});
      CHECK(stage.carried_heard.take() == lines_t{"press", "end move", "release"});
      co_await stage.close();
    }
    loop.stop();
  }(loop));
}

TEST_CASE("local drag: of two windows at the pointer the one that belongs to the other, or was focused last, is on top")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_null(loop);
    {
      stage_t stage(display);
      // A window of the target's, over its left half, and one that is nobody's over its right half.
      auto owned = stage.make("owned", {150, 200}, {500, 100}, &stage.target);
      auto other = stage.make("other", {150, 200}, {650, 100});
      heard_t owned_heard;
      heard_t other_heard;
      auto owned_listening = listen(owned, owned_heard);
      auto other_listening = listen(other, other_heard);

      stage.press(stage.source, {20, 30});
      REQUIRE(stage.source.start_local_drag(panel(4)));
      stage.move(stage.source, {450, 50});
      co_await settle(loop);
      CHECK(owned_heard.take() == lines_t{"enter 50,50"});
      CHECK(stage.target_heard.take().empty());

      // Neither is the other's on the right: the focus has been in neither, so the first one made
      // stays; once the other has had it, that one is on top.
      stage.move(stage.source, {600, 50});
      co_await settle(loop);
      CHECK(owned_heard.take() == lines_t{"leave"});
      CHECK(stage.target_heard.take() == lines_t{"enter 200,50"});
      other.impl()->on_input(vui::focus_event_t{true});
      stage.move(stage.source, {601, 50});
      co_await settle(loop);
      CHECK(stage.target_heard.take() == lines_t{"leave"});
      CHECK(other_heard.take() == lines_t{"enter 51,50"});
      stage.target.impl()->on_input(vui::focus_event_t{true});
      stage.move(stage.source, {602, 50});
      co_await settle(loop);
      CHECK(other_heard.take() == lines_t{"leave"});
      CHECK(stage.target_heard.take() == lines_t{"enter 202,50"});

      // A window that is not shown is under nothing.
      stage.target.hide();
      stage.move(stage.source, {603, 50});
      co_await settle(loop);
      CHECK(stage.target_heard.take() == lines_t{"leave"});
      CHECK(other_heard.take() == lines_t{"enter 53,50"});

      stage.release(stage.source, {603, 50});
      co_await settle(loop);
      CHECK(other_heard.take() == lines_t{"leave"});
      owned.close();
      other.close();
      co_await std::move(owned_listening);
      co_await std::move(other_listening);
      co_await stage.close();
    }
    loop.stop();
  }(loop));
}

TEST_CASE("local drag: a window of the drag that closes, and a release that never came")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_null(loop);
    {
      stage_t stage(display);

      // The carried window closes: the drag goes on without it. Then the window it is over closes:
      // the release finds nothing there.
      stage.press(stage.source, {20, 30});
      REQUIRE(stage.source.start_local_drag(panel(5), {.carry = &stage.carried, .grab = {10, 5}}));
      stage.carried.close();
      stage.move(stage.source, {450, 50});
      co_await settle(loop);
      CHECK(stage.target_heard.take() == lines_t{"enter 50,50"});
      stage.target.accept_drop(vui::drop_action_t::move);
      stage.target.close();
      stage.release(stage.source, {450, 50});
      co_await settle(loop);
      CHECK(stage.source_heard.take() == lines_t{"press", "enter 20,30", "leave", "end none", "release"});

      // The button comes down again while a drag is on, so its release was lost: the drag is over,
      // and the press is an ordinary one.
      stage.press(stage.source, {20, 30});
      REQUIRE(stage.source.start_local_drag(panel(5)));
      stage.press(stage.source, {25, 35});
      co_await settle(loop);
      CHECK(stage.source_heard.take() == lines_t{"press", "enter 20,30", "leave", "end none", "press"});

      // The window the drag is held on closes: it just ends.
      auto late = stage.make("late", {300, 200}, {500, 100});
      heard_t late_heard;
      auto late_listening = listen(late, late_heard);
      REQUIRE(stage.source.start_local_drag(panel(5)));
      stage.move(stage.source, {450, 50});
      co_await settle(loop);
      CHECK(late_heard.take() == lines_t{"enter 50,50"});
      stage.source.close();
      co_await settle(loop);
      CHECK(late_heard.take() == lines_t{"leave"});
      stage.press(late, {5, 5});
      CHECK(late.start_local_drag(panel(6)));
      late.close();
      co_await std::move(late_listening);
      co_await stage.close();
    }
    loop.stop();
  }(loop));
}
