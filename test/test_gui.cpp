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

#include <doctest/doctest.h>

#include <chrono>
#include <optional>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

#include <vio/event_loop.h>
#include <vui/vui.h>
#include <vio/operation/sleep.h>
#include <vio/task.h>

#include "gui_test_helpers.h"

using namespace std::chrono_literals;

namespace
{
vui::display_t open_null(vio::event_loop_t &loop, vui::display_config_t config = {})
{
  config.backend = "null";
  auto display = vui::display_t::open(loop, config);
  REQUIRE(display.has_value());
  return std::move(*display);
}
} // namespace

TEST_CASE("input recorded before an await is delivered to a subscription in order")
{
  vio::event_loop_t loop;
  std::vector<vui::window_event_t> seen;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::vector<vui::window_event_t> &seen) -> vio::task_t<void> {
    auto display = open_null(loop);
    {
      auto window = vui::window_t::create(display);
      REQUIRE(window.has_value());
      auto all = window->subscribe<>();
      window->impl()->on_input(vui::key_event_t{.key = vui::key_t::a, .pressed = true});
      window->impl()->on_input(vui::text_event_t{"a"});
      window->impl()->on_input(vui::key_event_t{.key = vui::key_t::a, .pressed = false});
      for (int i = 0; i < 3; ++i)
      {
        auto event = co_await all;
        REQUIRE(event.has_value());
        seen.push_back(*event);
      }
    }
    loop.stop();
  }(loop, seen));
  REQUIRE(seen.size() == 3);
  CHECK(std::get<vui::key_event_t>(seen[0]).pressed);
  CHECK(std::get<vui::text_event_t>(seen[1]).text == "a");
  CHECK(!std::get<vui::key_event_t>(seen[2]).pressed);
}

TEST_CASE("input arriving while a coroutine waits resumes it in the same turn")
{
  vio::event_loop_t loop;
  int resumed = 0;
  run_gui_test(loop, [](vio::event_loop_t &loop, int &resumed) -> vio::task_t<void> {
    auto display = open_null(loop);
    {
      auto window = vui::window_t::create(display);
      REQUIRE(window.has_value());
      auto focus = window->subscribe<vui::focus_event_t>();
      auto *impl = window->impl();
      loop.run_in_loop([impl] { impl->on_input(vui::focus_event_t{true}); });
      auto event = co_await focus;
      REQUIRE(event.has_value());
      CHECK(event->focused);
      ++resumed;
    }
    loop.stop();
  }(loop, resumed));
  CHECK(resumed == 1);
}

TEST_CASE("pointer moves that nobody has taken yet are merged")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_null(loop);
    {
      auto window = vui::window_t::create(display);
      auto pointer = window->subscribe<vui::pointer_move_event_t, vui::pointer_button_event_t>();
      auto *impl = window->impl();
      impl->on_input(vui::pointer_move_event_t{{1, 1}});
      impl->on_input(vui::pointer_move_event_t{{2, 2}});
      impl->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, true, {2, 2}});
      impl->on_input(vui::pointer_move_event_t{{3, 3}});
      auto first = co_await pointer;
      auto second = co_await pointer;
      auto third = co_await pointer;
      REQUIRE((first && second && third));
      CHECK(std::get<vui::pointer_move_event_t>(*first).position == vui::point_t{2, 2});
      CHECK(std::get<vui::pointer_button_event_t>(*second).pressed);
      CHECK(std::get<vui::pointer_move_event_t>(*third).position == vui::point_t{3, 3});
      CHECK(pointer.dropped() == 0);
    }
    loop.stop();
  }(loop));
}

TEST_CASE("a subscription nobody reads is bounded and counts what it dropped")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_null(loop, {.input_queue_limit = 8});
    {
      auto window = vui::window_t::create(display);
      auto keys = window->subscribe<vui::key_event_t>();
      for (int i = 0; i < 20; ++i)
        window->impl()->on_input(vui::key_event_t{.scancode = static_cast<std::uint32_t>(i), .pressed = true});
      CHECK(keys.dropped() == 12);
      auto oldest = co_await keys;
      REQUIRE(oldest.has_value());
      CHECK(oldest->scancode == 12);
    }
    loop.stop();
    co_return;
  }(loop));
}

TEST_CASE("sizes that arrive while nobody waits merge into the latest")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_null(loop);
    {
      auto window = vui::window_t::create(display, {.size = {100, 100}});
      CHECK(window->size() == vui::extent_t{100, 100});
      auto sizes = window->subscribe<vui::resize_event_t>();
      REQUIRE(window->set_size({200, 150}).has_value());
      REQUIRE(window->set_size({300, 250}).has_value());
      auto latest = co_await sizes;
      REQUIRE(latest.has_value());
      CHECK(latest->size == vui::extent_t{300, 250});
      CHECK(window->size() == vui::extent_t{300, 250});
      CHECK(sizes.dropped() == 0);
    }
    loop.stop();
  }(loop));
}

TEST_CASE("the first frame is immediate and the next waits for the clock")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_null(loop, {.frame_interval_ns = std::chrono::nanoseconds(20ms).count()});
    {
      auto window = vui::window_t::create(display);
      auto start = std::chrono::steady_clock::now();
      auto first = co_await window->frame();
      REQUIRE(first.has_value());
      CHECK(first->damaged);
      CHECK(first->number == 1);
      CHECK(std::chrono::steady_clock::now() - start < 15ms);
      std::vector<std::int64_t> times;
      for (int i = 0; i < 5; ++i)
      {
        auto frame = co_await window->frame();
        REQUIRE(frame.has_value());
        CHECK(!frame->damaged);
        CHECK(frame->number == static_cast<std::uint64_t>(i + 2));
        times.push_back(frame->time_ns);
      }
      for (std::size_t i = 1; i < times.size(); ++i)
        CHECK(times[i] > times[i - 1]);
      CHECK(times.back() - times.front() >= std::chrono::nanoseconds(60ms).count());
    }
    loop.stop();
  }(loop));
}

// The clock keeps frames an interval apart; it does not hold the first one after a pause for a
// tick of its own, which only made everything the user did half a refresh later (G96).
TEST_CASE("a frame after a pause comes at once, and the next an interval after it")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_null(loop, {.frame_interval_ns = std::chrono::nanoseconds(100ms).count()});
    {
      auto window = vui::window_t::create(display);
      (void)co_await window->frame();
      // Six times: on a grid one pause in four would land this close to a tick by chance. One
      // may be late, since a shared machine stalls now and then; on a grid most would be.
      int late = 0;
      for (int i = 0; i < 6; ++i)
      {
        (void)co_await vio::sleep(loop, 150ms);
        const auto asked = std::chrono::steady_clock::now();
        auto frame = co_await window->frame();
        REQUIRE(frame.has_value());
        late += std::chrono::steady_clock::now() - asked < 25ms ? 0 : 1;
        const auto again = std::chrono::steady_clock::now();
        frame = co_await window->frame();
        REQUIRE(frame.has_value());
        CHECK(std::chrono::steady_clock::now() - again > 70ms);
      }
      CHECK(late <= 1);
    }
    loop.stop();
  }(loop));
}

TEST_CASE("by_keys answers a drop as the keys ask, within what the drag allows")
{
  using vui::drop_action_t;
  using vui::modifier_t;
  const auto all = drop_action_t::copy | drop_action_t::move | drop_action_t::link;
  CHECK(vui::by_keys(all, modifier_t::none) == drop_action_t::move);
  CHECK(vui::by_keys(all, modifier_t::control) == drop_action_t::copy);
  CHECK(vui::by_keys(all, modifier_t::shift) == drop_action_t::move);
  CHECK(vui::by_keys(all, modifier_t::control | modifier_t::shift) == drop_action_t::link);
  CHECK(vui::by_keys(all, modifier_t::alt) == drop_action_t::link);
  // With no key, what there is: a drag that only copies is a copy.
  CHECK(vui::by_keys(drop_action_t::copy, modifier_t::none) == drop_action_t::copy);
  // A key that asks for what the drag does not allow gets nothing.
  CHECK(vui::by_keys(drop_action_t::copy, modifier_t::shift) == drop_action_t::none);
  CHECK(vui::by_keys(drop_action_t::copy | drop_action_t::move, modifier_t::alt) == drop_action_t::none);
}

TEST_CASE("a hidden window gets no frames until it is shown")
{
  vio::event_loop_t loop;
  bool got_frame_while_hidden = false;
  run_gui_test(loop, [](vio::event_loop_t &loop, bool &early) -> vio::task_t<void> {
    auto display = open_null(loop);
    {
      auto window = vui::window_t::create(display, {.visible = false});
      bool shown = false;
      auto *impl = window->impl();
      auto show = [](vio::event_loop_t &loop, vui::window_t &window, bool &shown) -> vio::task_t<void> {
        co_await vio::sleep(loop, 60ms);
        shown = true;
        window.show();
      }(loop, *window, shown);
      auto frame = co_await window->frame();
      REQUIRE(frame.has_value());
      early = !shown;
      CHECK(impl->visible);
      co_await std::move(show);
    }
    loop.stop();
  }(loop, got_frame_while_hidden));
  CHECK(!got_frame_while_hidden);
}

TEST_CASE("a close request closes the window, which ends every await")
{
  vio::event_loop_t loop;
  bool requested = false;
  bool keys_ended = false;
  bool frame_ended = false;
  run_gui_test(loop, [](vio::event_loop_t &loop, bool &requested, bool &keys_ended, bool &frame_ended) -> vio::task_t<void> {
    auto display = open_null(loop);
    {
      auto window = vui::window_t::create(display);
      auto reader = [](vui::window_t &window, bool &keys_ended) -> vio::task_t<void> {
        auto keys = window.subscribe<vui::key_event_t>();
        keys_ended = !(co_await keys).has_value();
      }(*window, keys_ended);
      auto closer = [](vui::window_t &window, bool &requested) -> vio::task_t<void> {
        auto requests = window.subscribe<vui::close_request_t>();
        requested = (co_await requests).has_value();
        window.close();
      }(*window, requested);
      window->impl()->on_close_request();
      co_await std::move(closer);
      co_await std::move(reader);
      frame_ended = !(co_await window->frame()).has_value();
    }
    loop.stop();
  }(loop, requested, keys_ended, frame_ended));
  CHECK(requested);
  CHECK(keys_ended);
  CHECK(frame_ended);
}

TEST_CASE("every subscriber sees a close request and a resize, in order with input")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_null(loop);
    {
      auto window = vui::window_t::create(display, {.size = {100, 100}});
      auto dialog = window->subscribe<vui::key_event_t, vui::close_request_t>();
      auto layout = window->subscribe<vui::resize_event_t>();
      auto renderer = window->subscribe<vui::resize_event_t>();
      auto *impl = window->impl();
      impl->on_input(vui::key_event_t{.key = vui::key_t::escape, .pressed = true});
      impl->on_close_request();
      impl->on_close_request();
      REQUIRE(window->set_size({300, 200}).has_value());

      auto first = co_await dialog;
      auto second = co_await dialog;
      REQUIRE((first && second));
      CHECK(std::get<vui::key_event_t>(*first).key == vui::key_t::escape);
      CHECK(std::holds_alternative<vui::close_request_t>(*second));
      for (auto *sizes : {&layout, &renderer})
      {
        auto resized = co_await *sizes;
        REQUIRE(resized.has_value());
        CHECK(resized->size == vui::extent_t{300, 200});
      }
      window->close();
      CHECK(!(co_await dialog).has_value());
    }
    loop.stop();
  }(loop));
}

TEST_CASE("a waiting coroutine does not keep the loop alive after stop")
{
  vio::event_loop_t loop;
  std::optional<vui::display_t> display;
  std::optional<vui::window_t> window;
  std::optional<vio::task_t<void>> waiter;
  loop.run_in_loop([&] {
    display.emplace(open_null(loop));
    window.emplace(std::move(*vui::window_t::create(*display)));
    waiter.emplace([](vui::window_t &window) -> vio::task_t<void> {
      auto all = window.subscribe<>();
      co_await all;
    }(*window));
    loop.stop();
  });
  auto start = std::chrono::steady_clock::now();
  loop.run();
  CHECK(std::chrono::steady_clock::now() - start < 1s);
  CHECK(!waiter->done());
  window->close();
  window.reset();
  display.reset();
  loop.stop();
  loop.run();
  CHECK(waiter->done());
}

TEST_CASE("the clipboard round-trips through the display")
{
  vio::event_loop_t loop;
  std::string text;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::string &text) -> vio::task_t<void> {
    auto display = open_null(loop);
    display.set_clipboard_text("hello");
    auto got = co_await display.clipboard_text();
    REQUIRE(got.has_value());
    text = *got;
    loop.stop();
  }(loop, text));
  CHECK(text == "hello");
}

TEST_CASE("the primary selection is kept apart from the clipboard")
{
  vio::event_loop_t loop;
  std::string clipboard, primary;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::string &clipboard, std::string &primary) -> vio::task_t<void> {
    auto display = open_null(loop);
    CHECK(display.has_primary_selection());
    display.set_clipboard_text("copied");
    display.set_primary_text("selected");
    auto got_primary = co_await display.primary_text();
    auto got_clipboard = co_await display.clipboard_text();
    REQUIRE(got_primary.has_value());
    REQUIRE(got_clipboard.has_value());
    primary = *got_primary;
    clipboard = *got_clipboard;
    loop.stop();
  }(loop, clipboard, primary));
  CHECK(clipboard == "copied");
  CHECK(primary == "selected");
}

TEST_CASE("a coroutine can drop its window from inside a resumed await")
{
  vio::event_loop_t loop;
  bool finished = false;
  run_gui_test(loop, [](vio::event_loop_t &loop, bool &finished) -> vio::task_t<void> {
    auto display = open_null(loop);
    {
      std::optional<vui::window_t> window(std::move(*vui::window_t::create(display)));
      auto focus = window->subscribe<vui::focus_event_t>();
      auto *impl = window->impl();
      impl->on_input(vui::focus_event_t{true});
      impl->on_input(vui::focus_event_t{false});
      auto event = co_await focus;
      CHECK(event.has_value());
      window.reset();
      CHECK(!focus);
    }
    finished = true;
    loop.stop();
  }(loop, finished));
  CHECK(finished);
}

TEST_CASE("subscriptions each see every event of their types")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_null(loop);
    {
      auto window = vui::window_t::create(display);
      REQUIRE(window.has_value());
      auto keys_a = window->subscribe<vui::key_event_t>();
      auto keys_b = window->subscribe<vui::key_event_t>();
      auto focus = window->subscribe<vui::focus_event_t>();
      auto *impl = window->impl();
      impl->on_input(vui::key_event_t{.key = vui::key_t::a, .pressed = true});
      impl->on_input(vui::focus_event_t{true});
      impl->on_input(vui::key_event_t{.key = vui::key_t::b, .pressed = true});

      for (auto *keys : {&keys_a, &keys_b})
      {
        auto first = co_await *keys;
        auto second = co_await *keys;
        REQUIRE(first.has_value());
        REQUIRE(second.has_value());
        CHECK(first->key == vui::key_t::a);
        CHECK(second->key == vui::key_t::b);
      }
      auto focused = co_await focus;
      REQUIRE(focused.has_value());
      CHECK(focused->focused);
    }
    loop.stop();
  }(loop));
}

TEST_CASE("a subscription to several types keeps their order and yields only those types")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_null(loop);
    {
      auto window = vui::window_t::create(display);
      REQUIRE(window.has_value());
      auto edit = window->subscribe<vui::key_event_t, vui::text_event_t>();
      static_assert(std::is_same_v<decltype(edit)::event_t, std::variant<vui::key_event_t, vui::text_event_t>>);
      auto *impl = window->impl();
      impl->on_input(vui::key_event_t{.key = vui::key_t::a, .pressed = true});
      impl->on_input(vui::pointer_move_event_t{{1, 1}});
      impl->on_input(vui::text_event_t{"a"});
      impl->on_input(vui::key_event_t{.key = vui::key_t::a, .pressed = false});
      auto first = co_await edit;
      auto second = co_await edit;
      auto third = co_await edit;
      REQUIRE((first && second && third));
      CHECK(std::get<vui::key_event_t>(*first).pressed);
      CHECK(std::get<vui::text_event_t>(*second).text == "a");
      CHECK(!std::get<vui::key_event_t>(*third).pressed);
    }
    loop.stop();
  }(loop));
}

TEST_CASE("a subscription sees only what arrives after it, and counts its own drops")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_null(loop, {.input_queue_limit = 4});
    {
      auto window = vui::window_t::create(display);
      REQUIRE(window.has_value());
      auto *impl = window->impl();
      impl->on_input(vui::key_event_t{.scancode = 100, .pressed = true});
      auto keys = window->subscribe<vui::key_event_t>();
      auto all = window->subscribe<>();
      for (int i = 0; i < 6; ++i)
        impl->on_input(vui::key_event_t{.scancode = static_cast<std::uint32_t>(i), .pressed = true});
      CHECK(keys.dropped() == 2);
      CHECK(all.dropped() == 2);
      auto oldest = co_await keys;
      REQUIRE(oldest.has_value());
      CHECK(oldest->scancode == 2);
      auto any = co_await all;
      REQUIRE(any.has_value());
      CHECK(std::get<vui::key_event_t>(*any).scancode == 2);
    }
    loop.stop();
  }(loop));
}

TEST_CASE("closing the window ends a subscription loop, and later awaits end at once")
{
  vio::event_loop_t loop;
  std::vector<vui::key_t> seen;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::vector<vui::key_t> &seen) -> vio::task_t<void> {
    auto display = open_null(loop);
    {
      auto window = vui::window_t::create(display);
      REQUIRE(window.has_value());
      auto keys = window->subscribe<vui::key_event_t>();
      auto reader = [](vui::window_subscription_t<vui::key_event_t> &keys, std::vector<vui::key_t> &seen) -> vio::task_t<void> {
        while (auto key = co_await keys)
          seen.push_back(key->key);
      }(keys, seen);
      auto *impl = window->impl();
      loop.run_in_loop([impl] { impl->on_input(vui::key_event_t{.key = vui::key_t::x, .pressed = true}); });
      co_await vio::sleep(loop, 10ms);
      window->close();
      co_await std::move(reader);
      CHECK(!keys);
      CHECK(!(co_await keys).has_value());
      auto late = window->subscribe<vui::text_event_t>();
      CHECK(!late);
      CHECK(!(co_await late).has_value());
    }
    loop.stop();
  }(loop, seen));
  CHECK(seen == std::vector<vui::key_t>{vui::key_t::x});
}

TEST_CASE("dropping a subscription while a coroutine awaits it ends that await")
{
  vio::event_loop_t loop;
  bool ended = false;
  run_gui_test(loop, [](vio::event_loop_t &loop, bool &ended) -> vio::task_t<void> {
    auto display = open_null(loop);
    {
      auto window = vui::window_t::create(display);
      REQUIRE(window.has_value());
      std::optional<vui::window_subscription_t<vui::scroll_event_t>> scrolls(window->subscribe<vui::scroll_event_t>());
      auto reader = [](vui::window_subscription_t<vui::scroll_event_t> &scrolls, bool &ended) -> vio::task_t<void> {
        ended = !(co_await scrolls).has_value();
      }(*scrolls, ended);
      scrolls.reset();
      CHECK(window->impl()->subscriptions.empty());
      co_await std::move(reader);
    }
    loop.stop();
  }(loop, ended));
  CHECK(ended);
}
