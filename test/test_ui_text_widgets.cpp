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

// G50: clipping, the input a text field needs, and the label, line edit and text edit built on it.

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <vio/event_loop.h>
#include <vio/operation/sleep.h>
#include <vio/task.h>
#include <vui/ui/ui.h>
#include <vui/ui/widgets.h>
#include <vui/vui.h>

#include "gui_test_helpers.h"

using namespace std::chrono_literals;

namespace
{
struct seen_t
{
  vui::rect_t rect;
  const vui::input_source_t *source = nullptr;
};

struct frame_t
{
  std::vector<seen_t> items;
  std::vector<vui::run_t> runs;
};

using act_t = std::function<vio::task_t<void>(vio::event_loop_t &, vui::window_t &)>;

template <typename C>
void drive(C &root, frame_t &frame, act_t act)
{
  vio::event_loop_t loop;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, C &root, frame_t &frame, act_t act) -> vio::task_t<void>
               {
                 vui::display_config_t display_config;
                 display_config.backend = "null";
                 display_config.frame_interval_ns = std::chrono::nanoseconds(2ms).count();
                 auto display = vui::display_t::open(loop, display_config);
                 REQUIRE(display.has_value());
                 {
                   auto window = vui::window_t::create(*display, {.size = {400, 300}});
                   vui::run_config_t config;
                   config.on_layout = [&frame](std::span<const vui::draw_item_t> items)
                   {
                     frame.items.clear();
                     for (const auto &item : items)
                       frame.items.push_back({item.rect, item.box->events.source});
                   };
                   config.on_display_list = [&frame](const vui::display_list_t &list) { frame.runs.assign(list.runs.begin(), list.runs.end()); };
                   auto running = vui::run(*window, root, std::move(config));
                   (void)co_await vio::sleep(loop, 40ms);
                   co_await act(loop, *window);
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, root, frame, std::move(act)));
}

vio::task_t<void> settle(vio::event_loop_t &loop)
{
  (void)co_await vio::sleep(loop, 40ms);
}

void click(vui::window_t &window, vui::point_t at, vui::modifier_t modifiers = vui::modifier_t::none)
{
  window.impl()->on_input(vui::pointer_move_event_t{at});
  window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, true, at, modifiers});
  window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, false, at, modifiers});
}

void key(vui::window_t &window, vui::key_t k, vui::modifier_t modifiers = vui::modifier_t::none)
{
  window.impl()->on_input(vui::key_event_t{k, 0, modifiers, true});
  window.impl()->on_input(vui::key_event_t{k, 0, modifiers, false});
}

void type(vui::window_t &window, std::string text)
{
  window.impl()->on_input(vui::text_event_t{std::move(text)});
}

vui::rect_t rect_of(const frame_t &frame, const vui::input_source_t *source)
{
  for (const auto &s : frame.items)
  {
    if (s.source == source)
      return s.rect;
  }
  return {};
}

constexpr auto ctrl = vui::modifier_t::control;
constexpr auto shift = vui::modifier_t::shift;
// What moves by word: Option on macOS, Control elsewhere.
#if defined(__APPLE__)
constexpr auto word = vui::modifier_t::alt;
#else
constexpr auto word = vui::modifier_t::control;
#endif
} // namespace

TEST_CASE("ui clip: a clipping box keeps its size, and cuts what it holds when drawn and hit-tested")
{
  struct root_t
  {
    vui::input_source_t inside;
    vui::input_source_t below;
    int presses = 0;

    vui::node_t view() const
    {
      return vui::column_t{.padding = 10,
                           .children = {vui::box_t{.size = {100, 40},
                                                   .color = {0.2f, 0.2f, 0.2f, 1},
                                                   .border_width = 2,
                                                   .align_x = vui::align_t::start,
                                                   .align_y = vui::align_t::start,
                                                   .clip = true,
                                                   .children = {vui::box_t{.size = {300, 200}, .color = {1, 0, 0, 1}, .events = inside}}},
                                        vui::box_t{.size = {50, 20}, .color = {0, 0, 1, 1}, .events = below}}};
    }
    vui::behaviour_t behave(vui::scope_t &)
    {
      auto presses_ = vui::subscribe<vui::press_event_t>(inside);
      while (co_await presses_)
        ++presses;
    }
  } root;
  frame_t frame;
  drive(root, frame,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          // Cut to the box less its border; what follows sits under the box's own 40, not the 200.
          CHECK(rect_of(frame, &root.inside) == vui::rect_t{12, 12, 96, 36});
          CHECK(rect_of(frame, &root.below) == vui::rect_t{10, 50, 50, 20});
          CHECK(root.inside.bounds() == vui::rect_t{12, 12, 96, 36});
          const auto cut = std::find_if(frame.runs.begin(), frame.runs.end(), [](const vui::run_t &run) { return run.clip[0] > -vui::run_t::clip_none; });
          REQUIRE(cut != frame.runs.end());
          CHECK(cut->clip[0] == doctest::Approx(12));
          CHECK(cut->clip[1] == doctest::Approx(12));
          CHECK(cut->clip[2] == doctest::Approx(108));
          CHECK(cut->clip[3] == doctest::Approx(48));
          // A press where the red box would be, were it not cut, reaches nothing.
          click(window, {200, 30});
          click(window, {50, 30});
          co_await settle(loop);
          CHECK(root.presses == 1);
        });
}

TEST_CASE("ui label: one text per line, quieter when muted")
{
  const auto one = vui::label("Name");
  REQUIRE(std::holds_alternative<vui::text_t>(one));
  CHECK(std::get<vui::text_t>(one).text == "Name");
  const auto two = vui::label({.text = "a\nb", .muted = true});
  REQUIRE(std::holds_alternative<vui::column_t>(two));
  const auto &lines = std::get<vui::column_t>(two).children;
  REQUIRE(lines.size() == 2);
  CHECK(std::get<vui::text_t>(lines[1]).text == "b");
  CHECK(std::get<vui::text_t>(lines[1]).color == vui::theme().text_muted);
  const auto mono = vui::label({.text = "0x1f", .monospace = true});
  CHECK(std::get<vui::text_t>(mono).font == vui::monospace_font());
}

TEST_CASE("ui editor: keys move, select and edit by code point, word and line")
{
  vui::detail::text_editor_t e(true);
  e.set_text("hello w\xc3\xb6rld\nsecond");
  CHECK(e.lines.size() == 2);
  CHECK(e.caret == vui::detail::text_position_t{1, 6});
  const auto press = [&](vui::key_t k, vui::modifier_t m = vui::modifier_t::none) { return e.key(vui::key_event_t{k, 0, m, true}, 10, false); };

  press(vui::key_t::up);
  CHECK(e.caret == vui::detail::text_position_t{0, 6});
  press(vui::key_t::end);
  // "ö" is two bytes and one column.
  CHECK(e.column(e.caret) == 11);
  CHECK(e.caret.byte == 12);
  press(vui::key_t::left);
  press(vui::key_t::left);
  press(vui::key_t::left);
  press(vui::key_t::left);
  CHECK(e.caret.byte == 7);
  press(vui::key_t::left, word);
  CHECK(e.caret.byte == 6);
  press(vui::key_t::left, word);
  CHECK(e.caret.byte == 0);
  press(vui::key_t::right, word | shift);
  CHECK(e.selected_text() == "hello ");
  CHECK(e.type("bye ", false) == vui::detail::text_editor_t::outcome_t::edited);
  CHECK(e.text() == "bye w\xc3\xb6rld\nsecond");
  press(vui::key_t::end, ctrl);
  press(vui::key_t::up, shift);
  CHECK(e.selected_text() == "rld\nsecond");
  CHECK(press(vui::key_t::backspace) == vui::detail::text_editor_t::outcome_t::edited);
  CHECK(e.text() == "bye w\xc3\xb6");
  CHECK(press(vui::key_t::enter) == vui::detail::text_editor_t::outcome_t::edited);
  e.insert("a\tb\x01\r");
  CHECK(e.text() == "bye w\xc3\xb6\na   b");
  CHECK(press(vui::key_t::c, ctrl) == vui::detail::text_editor_t::outcome_t::none);
  press(vui::key_t::a, ctrl);
  CHECK(press(vui::key_t::c, ctrl) == vui::detail::text_editor_t::outcome_t::copy);
  CHECK(e.key(vui::key_event_t{vui::key_t::x, 0, ctrl, true}, 10, true) == vui::detail::text_editor_t::outcome_t::none);
  CHECK(e.type("z", true) == vui::detail::text_editor_t::outcome_t::none);

  vui::detail::text_editor_t line(false);
  line.insert("one\ntwo");
  CHECK(line.text() == "one two");
  CHECK(line.key(vui::key_event_t{vui::key_t::enter, 0, vui::modifier_t::none, true}, 1, false) == vui::detail::text_editor_t::outcome_t::submit);
  line.select_word({0, 5});
  CHECK(line.selected_text() == "two");
}

TEST_CASE("ui line edit: typed text is asked for, the parent decides, and Enter submits")
{
  struct root_t
  {
    std::string text = "ab";
    std::vector<std::string> submitted;
    bool digits_only = false;
    int refused = 0;
    vui::line_edit_t edit;

    vui::node_t view() const
    {
      return vui::column_t{.padding = 10, .children = {vui::label("Name"), vui::mount(edit, {.text = text, .placeholder = "nobody"})}};
    }
    vui::behaviour_t behave(vui::scope_t &scope)
    {
      auto changes = vui::subscribe<vui::line_edit_event_t>(edit.changed);
      auto submits = vui::subscribe<vui::line_edit_event_t>(edit.submitted);
      auto events = vui::merge(scope, changes, submits);
      while (auto event = co_await events)
      {
        const auto &e = event->index() == 0 ? std::get<0>(*event) : std::get<1>(*event);
        CHECK(e.source == &edit);
        if (event->index() == 1)
          submitted.push_back(e.text);
        else if (digits_only && !std::all_of(e.text.begin(), e.text.end(), [](char c) { return c >= '0' && c <= '9'; }))
          ++refused;
        else
          text = e.text;
      }
    }
  } root;
  frame_t frame;
  drive(root, frame,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          const auto field = rect_of(frame, &root.edit.field());
          REQUIRE(field.width > 0);
          // A click well past the end puts the caret at the end, and focuses it.
          click(window, {double(field.x + field.width - 4), double(field.y + field.height / 2)});
          co_await settle(loop);
          CHECK(root.edit.field().focused());
          CHECK(root.edit.caret() == 2);
          type(window, "cd");
          co_await settle(loop);
          CHECK(root.text == "abcd");
          key(window, vui::key_t::backspace);
          // Two keys in one turn: the second builds on the first, not on the props both saw.
          key(window, vui::key_t::left, shift);
          key(window, vui::key_t::left, shift);
          type(window, "X");
          co_await settle(loop);
          CHECK(root.text == "aX");
          // Space is text here, not a press.
          type(window, " ");
          key(window, vui::key_t::space);
          co_await settle(loop);
          CHECK(root.text == "aX ");
          key(window, vui::key_t::enter);
          co_await settle(loop);
          REQUIRE(root.submitted.size() == 1);
          CHECK(root.submitted[0] == "aX ");
          // Through the clipboard.
          key(window, vui::key_t::a, ctrl);
          key(window, vui::key_t::c, ctrl);
          key(window, vui::key_t::end);
          key(window, vui::key_t::v, ctrl);
          co_await settle(loop);
          CHECK(root.text == "aX aX ");
          // Refused: the edit shows the parent's text again, and the caret stays inside it.
          root.digits_only = true;
          type(window, "z");
          co_await settle(loop);
          CHECK(root.refused == 1);
          CHECK(root.text == "aX aX ");
          CHECK(root.edit.props.text == "aX aX ");
          CHECK(root.edit.caret() <= root.text.size());
        });
}

TEST_CASE("ui text edit: lines are typed, navigated and selected, and a click places the caret")
{
  struct root_t
  {
    vui::text_edit_t edit{"one\ntwo"};
    int changes = 0;

    vui::node_t view() const
    {
      return vui::column_t{.padding = 10, .children = {vui::mount(edit, {.columns = 20, .rows = 4})}};
    }
    vui::behaviour_t behave(vui::scope_t &)
    {
      auto changes_ = vui::subscribe<vui::text_edit_event_t>(edit.changed);
      while (co_await changes_)
        ++changes;
    }
  } root;
  frame_t frame;
  drive(root, frame,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          const auto area = rect_of(frame, &root.edit.area());
          REQUIRE(area.width > 0);
          CHECK(root.edit.area().bounds() == area);
          // The top left of the text: line 0, column 0.
          click(window, {double(area.x + 7), double(area.y + 5)});
          co_await settle(loop);
          CHECK(root.edit.area().focused());
          CHECK(root.edit.caret() == vui::detail::text_position_t{0, 0});
          key(window, vui::key_t::end);
          key(window, vui::key_t::enter);
          type(window, "x");
          co_await settle(loop);
          CHECK(root.edit.text() == "one\nx\ntwo");
          CHECK(root.changes == 2);
          key(window, vui::key_t::end, ctrl);
          key(window, vui::key_t::up, shift);
          co_await settle(loop);
          CHECK(root.edit.selected_text() == "\ntwo");
          // A click below the last line lands on it.
          click(window, {double(area.x + 7), double(area.y + area.height - 3)});
          co_await settle(loop);
          CHECK(root.edit.caret() == vui::detail::text_position_t{2, 0});
          // A double click selects the word under it.
          click(window, {double(area.x + 7), double(area.y + 5)});
          click(window, {double(area.x + 7), double(area.y + 5)});
          co_await settle(loop);
          CHECK(root.edit.selected_text() == "one");
        });
}

TEST_CASE("ui text edit: a read-only log takes lines from its parent, keeps the newest and scrolls")
{
  struct root_t
  {
    vui::text_edit_t log;
    int fed = 0;
    bool done = false;

    vui::node_t view() const
    {
      return vui::column_t{.padding = 10, .children = {vui::mount(log, {.read_only = true, .columns = 30, .rows = 3, .follow = true, .max_lines = 50})}};
    }
    vui::behaviour_t behave(vui::scope_t &scope)
    {
      auto ticks = vui::every(scope, 1ms);
      while (fed < 100 && co_await ticks)
      {
        // Two at a time, so a frame often sees more than one arrive.
        log.append_line(scope, "line " + std::to_string(fed++));
        log.append_line(scope, "line " + std::to_string(fed++));
      }
      done = true;
    }
  } root;
  frame_t frame;
  drive(root, frame,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          for (int i = 0; i < 100 && !root.done; ++i)
            co_await settle(loop);
          REQUIRE(root.done);
          co_await settle(loop);
          CHECK(root.log.line_count() == 50);
          CHECK(root.log.line(0) == "line 50");
          CHECK(root.log.line(49) == "line 99");
          // More than fits: a scrollbar, a second source in the hit-test list.
          const auto area = rect_of(frame, &root.log.area());
          std::size_t sources = 0;
          for (const auto &s : frame.items)
            sources += s.source && s.source != &root.log.area() ? 1 : 0;
          CHECK(sources == 1);
          // Read-only: typing changes nothing, the wheel and keys still move.
          click(window, {double(area.x + 20), double(area.y + 10)});
          type(window, "nope");
          key(window, vui::key_t::backspace);
          window.impl()->on_input(vui::scroll_event_t{0, 2, {double(area.x + 20), double(area.y + 10)}});
          co_await settle(loop);
          CHECK(root.log.line_count() == 50);
          CHECK(root.log.line(49) == "line 99");
          key(window, vui::key_t::a, ctrl);
          co_await settle(loop);
          CHECK(root.log.selected_text().starts_with("line 50\nline 51\n"));
        });
}

TEST_CASE("ui hover: a subscriber is told where the pointer is over its input source, and when it leaves")
{
  struct root_t
  {
    vui::input_source_t area;
    std::vector<vui::hover_event_t> seen;

    vui::node_t view() const
    {
      return vui::column_t{.padding = 10, .children = {vui::box_t{.size = {100, 50}, .color = {0.2f, 0.2f, 0.2f, 1}, .events = area}}};
    }
    vui::behaviour_t behave(vui::scope_t &)
    {
      auto hovers = vui::subscribe<vui::hover_event_t>(area);
      while (auto hover = co_await hovers)
        seen.push_back(*hover);
    }
  } root;
  frame_t frame;
  drive(root, frame,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          // The window keeps only the latest of the moves queued in one turn, so one per turn.
          window.impl()->on_input(vui::pointer_move_event_t{{30, 20}});
          co_await settle(loop);
          window.impl()->on_input(vui::pointer_move_event_t{{60, 40}});
          co_await settle(loop);
          window.impl()->on_input(vui::pointer_move_event_t{{300, 200}});
          co_await settle(loop);
          REQUIRE(root.seen.size() == 3);
          CHECK(root.seen[0].source == &root.area);
          CHECK(root.seen[0].inside);
          CHECK(root.seen[0].position == vui::point_t{30, 20});
          CHECK(root.seen[1].position == vui::point_t{60, 40});
          CHECK_FALSE(root.seen[2].inside);
        });
}

TEST_CASE("ui press: an input source nothing listens to for presses lets the press through to the one under it")
{
  struct root_t
  {
    vui::input_source_t card;
    vui::input_source_t chart;
    vui::input_source_t button;
    int card_presses = 0;
    int button_presses = 0;
    int hovers = 0;

    vui::node_t view() const
    {
      // The chart only tracks the pointer; the button is listened to.
      return vui::column_t{.padding = 10,
                           .children = {vui::box_t{.size = {200, 80},
                                                   .color = {0.2f, 0.2f, 0.2f, 1},
                                                   .events = card,
                                                   .children = {vui::row_t{.gap = 10,
                                                                           .children = {vui::box_t{.size = {80, 40}, .color = {0, 0, 1, 1}, .events = chart},
                                                                                        vui::box_t{.size = {80, 40}, .color = {0, 1, 0, 1}, .events = button}}}}}}};
    }
    vui::behaviour_t behave(vui::scope_t &scope)
    {
      auto presses = vui::subscribe<vui::press_event_t>(card, button);
      auto moves = vui::subscribe<vui::hover_event_t>(chart);
      auto events = vui::merge(scope, presses, moves);
      while (auto event = co_await events)
      {
        if (event->index() == 1)
          ++hovers;
        else
          ++(std::get<0>(*event).source == &card ? card_presses : button_presses);
      }
    }
  } root;
  frame_t frame;
  drive(root, frame,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          const auto chart = rect_of(frame, &root.chart);
          const auto button = rect_of(frame, &root.button);
          REQUIRE(chart.width > 0);
          click(window, {chart.x + chart.width / 2.0, chart.y + chart.height / 2.0});
          co_await settle(loop);
          CHECK(root.card_presses == 1);
          CHECK(root.hovers > 0);
          // A listened-to input source on top still takes its own presses.
          click(window, {button.x + button.width / 2.0, button.y + button.height / 2.0});
          co_await settle(loop);
          CHECK(root.button_presses == 1);
          CHECK(root.card_presses == 1);
        });
}

TEST_CASE("ui context: the right button goes to the topmost input source with a context subscriber")
{
  struct root_t
  {
    vui::input_source_t list;
    vui::input_source_t row;
    std::vector<vui::context_event_t> seen;

    vui::node_t view() const
    {
      // The row only tracks the pointer, so the list under it takes the right button.
      return vui::column_t{.padding = 10,
                           .children = {vui::box_t{.size = {200, 100}, .color = {0.2f, 0.2f, 0.2f, 1}, .events = list, .children = {vui::box_t{.size = {100, 30}, .color = {0, 0, 1, 1}, .events = row}}}}};
    }
    vui::behaviour_t behave(vui::scope_t &scope)
    {
      auto menus = vui::subscribe<vui::context_event_t>(list);
      auto moves = vui::subscribe<vui::hover_event_t>(row);
      auto events = vui::merge(scope, menus, moves);
      while (auto event = co_await events)
      {
        if (event->index() == 0)
          seen.push_back(std::get<0>(*event));
      }
    }
  } root;
  frame_t frame;
  drive(root, frame,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          const auto row = rect_of(frame, &root.row);
          const vui::point_t at{row.x + 20.0, row.y + 10.0};
          window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::right, true, at});
          window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::right, false, at});
          co_await settle(loop);
          REQUIRE(root.seen.size() == 1);
          CHECK(root.seen[0].source == &root.list);
          CHECK(root.seen[0].position == at);
          // A left click is not a context event.
          click(window, at);
          co_await settle(loop);
          CHECK(root.seen.size() == 1);
        });
}

TEST_CASE("ui cursor: the box under the pointer sets it, and a held press keeps it")
{
  struct root_t
  {
    vui::input_source_t grip;
    vui::input_source_t plain;

    vui::node_t view() const
    {
      return vui::row_t{.padding = 10,
                        .children = {vui::box_t{.size = {20, 60}, .color = {1, 1, 1, 1}, .events = grip, .cursor = vui::cursor_t::resize_horizontal},
                                     vui::box_t{.size = {100, 60}, .color = {0.2f, 0.2f, 0.2f, 1}, .events = plain}}};
    }
    vui::behaviour_t behave(vui::scope_t &scope)
    {
      auto drags = vui::subscribe<vui::drag_event_t>(grip);
      auto events = vui::merge(scope, drags);
      while (co_await events)
      {
      }
    }
  } root;
  frame_t frame;
  drive(root, frame,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          const auto grip = rect_of(frame, &root.grip);
          const auto plain = rect_of(frame, &root.plain);
          const vui::point_t on_grip{grip.x + grip.width / 2.0, grip.y + grip.height / 2.0};
          const vui::point_t on_plain{plain.x + plain.width / 2.0, plain.y + plain.height / 2.0};
          window.impl()->on_input(vui::pointer_move_event_t{on_plain});
          co_await settle(loop);
          CHECK(window.cursor() == vui::cursor_t::arrow);
          window.impl()->on_input(vui::pointer_move_event_t{on_grip});
          co_await settle(loop);
          CHECK(window.cursor() == vui::cursor_t::resize_horizontal);
          // Dragged off the grip, it stays until the button is let go.
          window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, true, on_grip});
          window.impl()->on_input(vui::pointer_move_event_t{on_plain});
          co_await settle(loop);
          CHECK(window.cursor() == vui::cursor_t::resize_horizontal);
          window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, false, on_plain});
          co_await settle(loop);
          CHECK(window.cursor() == vui::cursor_t::arrow);
        });
}

TEST_CASE("ui navigate: back and forward go to the topmost input source with a subscriber")
{
  struct root_t
  {
    vui::input_source_t window;
    vui::input_source_t row;
    std::vector<vui::navigate_event_t> seen;

    vui::node_t view() const
    {
      return vui::column_t{.padding = 10,
                           .children = {vui::box_t{.size = {200, 100}, .color = {0.2f, 0.2f, 0.2f, 1}, .events = window, .children = {vui::box_t{.size = {100, 30}, .color = {0, 0, 1, 1}, .events = row}}}}};
    }
    vui::behaviour_t behave(vui::scope_t &scope)
    {
      auto navigations = vui::subscribe<vui::navigate_event_t>(window);
      auto moves = vui::subscribe<vui::hover_event_t>(row);
      auto events = vui::merge(scope, navigations, moves);
      while (auto event = co_await events)
      {
        if (event->index() == 0)
          seen.push_back(std::get<0>(*event));
      }
    }
  } root;
  frame_t frame;
  drive(root, frame,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          const auto row = rect_of(frame, &root.row);
          const vui::point_t at{row.x + 20.0, row.y + 10.0};
          for (const auto button : {vui::pointer_button_t::back, vui::pointer_button_t::forward})
          {
            window.impl()->on_input(vui::pointer_button_event_t{button, true, at});
            window.impl()->on_input(vui::pointer_button_event_t{button, false, at});
          }
          co_await settle(loop);
          REQUIRE(root.seen.size() == 2);
          CHECK(root.seen[0].source == &root.window);
          CHECK_FALSE(root.seen[0].forward);
          CHECK(root.seen[1].forward);
          click(window, at);
          co_await settle(loop);
          CHECK(root.seen.size() == 2);
        });
}

TEST_CASE("ui context menu: opens where placed, chooses by pointer and keyboard, and is dismissed outside")
{
  struct root_t
  {
    vui::context_menu_t menu;
    vui::input_source_t keys{vui::focusable};
    bool open = true;
    std::vector<std::size_t> chosen;
    int dismissed = 0;

    vui::node_t view() const
    {
      vui::box_t page{.size = {400, 300}, .color = {0, 0, 0, 0}, .events = keys, .align_x = vui::align_t::start, .align_y = vui::align_t::start};
      if (open)
        page.children.push_back(vui::at_t{.x = 50,
                                          .y = 40,
                                          .children = {vui::mount(menu, {.items = {{.label = "Open"},
                                                                                   {.kind = vui::menu_item_t::kind_t::separator},
                                                                                   {.label = "Open with", .kind = vui::menu_item_t::kind_t::header},
                                                                                   {.label = "Unavailable", .enabled = false},
                                                                                   {.label = "Notepad", .detail = "default"}}})
                                                          .on_top(menu.dismiss)}});
      return page;
    }
    vui::behaviour_t behave(vui::scope_t &scope)
    {
      auto choices = vui::subscribe<vui::menu_choice_t>(menu.chosen);
      auto outside = vui::subscribe<vui::press_event_t>(menu.dismiss);
      auto typed = vui::subscribe<vui::key_event_t>(keys);
      auto events = vui::merge(scope, choices, outside, typed);
      while (auto event = co_await events)
      {
        if (event->index() == 0)
          chosen.push_back(std::get<0>(*event).index);
        else if (event->index() == 1)
        {
          ++dismissed;
          open = false;
        }
        else
          menu.key(std::get<2>(*event), scope);
      }
    }
  } root;
  frame_t frame;
  drive(root, frame,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          // Rows that can be chosen report to their own input sources; the header, the rule and the
          // disabled row report to nothing.
          std::vector<vui::rect_t> rows;
          for (const auto &s : frame.items)
          {
            // The panel itself reports where it is, for placing a submenu; it is the tall one.
            if (s.source && s.source != &root.keys && s.source != &root.menu.dismiss && s.rect.height < 40)
              rows.push_back(s.rect);
          }
          REQUIRE(rows.size() == 2);
          CHECK(rows[0].x >= 50);
          CHECK(rows[0].y >= 40);
          click(window, {rows[1].x + 10.0, rows[1].y + 5.0});
          co_await settle(loop);
          REQUIRE(root.chosen.size() == 1);
          CHECK(root.chosen[0] == 4);
          // From the keyboard, handed over by the parent: Down lands on Open, Down again skips the
          // rule, the header and the disabled row.
          key(window, vui::key_t::tab);
          key(window, vui::key_t::down);
          key(window, vui::key_t::down);
          key(window, vui::key_t::enter);
          co_await settle(loop);
          REQUIRE(root.chosen.size() == 2);
          CHECK(root.chosen[1] == 4);
          click(window, {380, 280});
          co_await settle(loop);
          CHECK(root.dismissed == 1);
          CHECK_FALSE(root.open);
        });
}

TEST_CASE("ui context menu: a submenu opens beside its row, by pointer and by keyboard")
{
  struct root_t
  {
    vui::context_menu_t menu;
    vui::input_source_t keys{vui::focusable};
    std::vector<std::pair<std::size_t, std::size_t>> chosen;

    vui::node_t view() const
    {
      vui::box_t page{.size = {400, 300}, .color = {0, 0, 0, 0}, .events = keys, .align_x = vui::align_t::start, .align_y = vui::align_t::start};
      page.children.push_back(vui::at_t{.x = 0,
                                        .y = 20,
                                        .children = {vui::mount(menu, {.items = {{.label = "Open"},
                                                                                 {.label = "Manage",
                                                                                  .kind = vui::menu_item_t::kind_t::submenu,
                                                                                  .items = {{.label = "Header", .kind = vui::menu_item_t::kind_t::header},
                                                                                            {.label = "Remove"},
                                                                                            {.label = "Reset"}}},
                                                                                 {.label = "Copy"}}})
                                                        .on_top(menu.dismiss)}});
      return page;
    }
    vui::behaviour_t behave(vui::scope_t &scope)
    {
      auto choices = vui::subscribe<vui::menu_choice_t>(menu.chosen);
      auto typed = vui::subscribe<vui::key_event_t>(keys);
      auto events = vui::merge(scope, choices, typed);
      while (auto event = co_await events)
      {
        if (event->index() == 0)
          chosen.emplace_back(std::get<0>(*event).index, std::get<0>(*event).sub);
        else
          menu.key(std::get<1>(*event), scope);
      }
    }
  } root;
  frame_t frame;
  const auto rows = [&]
  {
    std::vector<vui::rect_t> found;
    for (const auto &s : frame.items)
    {
      if (s.source && s.source != &root.keys && s.source != &root.menu.dismiss && s.rect.height < 40)
        found.push_back(s.rect);
    }
    std::sort(found.begin(), found.end(), [](const vui::rect_t &a, const vui::rect_t &b) { return a.x != b.x ? a.x < b.x : a.y < b.y; });
    return found;
  };
  drive(root, frame,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          auto shown = rows();
          REQUIRE(shown.size() == 3);
          const auto manage = shown[1];
          // Pressing the submenu's row chooses nothing.
          click(window, {manage.x + 10.0, manage.y + 5.0});
          co_await settle(loop);
          CHECK(root.chosen.empty());
          // Resting on it opens the submenu beside it, its first row level with it.
          window.impl()->on_input(vui::pointer_move_event_t{{manage.x + 20.0, manage.y + 6.0}});
          co_await settle(loop);
          shown = rows();
          REQUIRE(shown.size() == 5);
          // The menu stays where it was.
          CHECK(shown[1].x == manage.x);
          CHECK(shown[1].y == manage.y);
          const auto remove = shown[3];
          CHECK(remove.x >= manage.x + manage.width - 4);
          CHECK(remove.y >= manage.y);
          CHECK(remove.y < manage.y + 2 * manage.height + 8);
          click(window, {shown[4].x + 10.0, shown[4].y + 5.0});
          co_await settle(loop);
          REQUIRE(root.chosen.size() == 1);
          CHECK(root.chosen[0] == std::pair<std::size_t, std::size_t>{1, 2});
          // Resting on another row closes it.
          window.impl()->on_input(vui::pointer_move_event_t{{shown[0].x + 20.0, shown[0].y + 6.0}});
          co_await settle(loop);
          CHECK(rows().size() == 3);
          // Keys: Down twice reaches Manage, Right opens it on its first usable row, Down moves on,
          // Enter chooses; Left goes back out.
          window.impl()->on_input(vui::pointer_move_event_t{{390, 290}});
          key(window, vui::key_t::tab);
          key(window, vui::key_t::down);
          key(window, vui::key_t::down);
          key(window, vui::key_t::right);
          key(window, vui::key_t::enter);
          co_await settle(loop);
          REQUIRE(root.chosen.size() == 2);
          CHECK(root.chosen[1] == std::pair<std::size_t, std::size_t>{1, 1});
          key(window, vui::key_t::down);
          key(window, vui::key_t::enter);
          co_await settle(loop);
          REQUIRE(root.chosen.size() == 3);
          CHECK(root.chosen[2] == std::pair<std::size_t, std::size_t>{1, 2});
          key(window, vui::key_t::left);
          key(window, vui::key_t::down);
          key(window, vui::key_t::enter);
          co_await settle(loop);
          REQUIRE(root.chosen.size() == 4);
          CHECK(root.chosen[3] == std::pair<std::size_t, std::size_t>{2, vui::menu_choice_t::top});
        });
}

namespace
{
// An input source to drag from, one that takes drops, and the events each saw (G70).
struct drag_root_t
{
  vui::input_source_t from, to;
  vui::drop_action_t answer = vui::drop_action_t::move;
  vui::drag_data_t dragged{{"/x/a.txt"}, {}};
  bool started = false;
  int presses = 0;
  int moves_after_start = 0;
  std::vector<vui::drop_event_t> drops;
  std::vector<vui::drag_event_t> ends;

  vui::node_t view() const
  {
    return vui::box_t{.size = {400, 300},
                      .color = {0, 0, 0, 0},
                      .align_x = vui::align_t::start,
                      .align_y = vui::align_t::start,
                      .children = {vui::row_t{.gap = 50,
                                              .children = {vui::box_t{.size = {100, 100}, .color = {1, 0, 0, 1}, .events = from},
                                                           vui::box_t{.size = {100, 100}, .color = {0, 1, 0, 1}, .events = to}}}}};
  }
  vui::behaviour_t behave(vui::scope_t &scope)
  {
    auto drags = vui::subscribe<vui::drag_event_t>(from);
    auto dropped = vui::subscribe<vui::drop_event_t>(to);
    auto pressed = vui::subscribe<vui::press_event_t>(from, to);
    auto events = vui::merge(scope, drags, dropped, pressed);
    while (auto event = co_await events)
    {
      if (event->index() == 0)
      {
        const auto &drag = std::get<0>(*event);
        if (drag.phase == vui::drag_phase_t::begin)
          started = false;
        else if (drag.phase == vui::drag_phase_t::move && started)
          ++moves_after_start;
        else if (drag.phase == vui::drag_phase_t::move)
          started = vui::start_drag(scope, dragged, vui::drop_action_t::copy | vui::drop_action_t::move);
        else if (drag.phase == vui::drag_phase_t::end)
          ends.push_back(drag);
      }
      else if (event->index() == 1)
      {
        const auto &drop = std::get<1>(*event);
        drops.push_back(drop);
        if (drop.phase == vui::drop_phase_t::enter || drop.phase == vui::drop_phase_t::over)
          to.accept_drop(answer);
      }
      else
        ++presses;
    }
  }
};

vio::task_t<void> drag_across(vio::event_loop_t &loop, vui::window_t &window, const frame_t &frame, const drag_root_t &root, bool via_outside)
{
  const auto a = rect_of(frame, &root.from);
  const auto b = rect_of(frame, &root.to);
  const vui::point_t start{a.x + 50.0, a.y + 50.0};
  const vui::point_t end{b.x + 50.0, b.y + 50.0};
  window.impl()->on_input(vui::pointer_move_event_t{start});
  window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, true, start});
  window.impl()->on_input(vui::pointer_move_event_t{{start.x + 10, start.y}});
  co_await settle(loop);
  if (via_outside)
  {
    window.impl()->on_input(vui::pointer_move_event_t{{-20, start.y}});
    co_await settle(loop);
  }
  window.impl()->on_input(vui::pointer_move_event_t{end});
  co_await settle(loop);
  window.impl()->on_input(vui::pointer_move_event_t{{end.x + 5, end.y}});
  co_await settle(loop);
  window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, false, {end.x + 5, end.y}});
  co_await settle(loop);
}
} // namespace

TEST_CASE("ui drag and drop: a drag inside the window drops where it is accepted")
{
  drag_root_t root;
  frame_t frame;
  drive(root, frame,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          co_await drag_across(loop, window, frame, root, false);
          REQUIRE(root.drops.size() >= 2);
          CHECK(root.drops.front().phase == vui::drop_phase_t::enter);
          CHECK(root.drops.back().phase == vui::drop_phase_t::drop);
          REQUIRE(root.drops.back().data);
          CHECK(root.drops.back().data->paths == std::vector<std::string>{"/x/a.txt"});
          CHECK(root.drops.back().from_here);
          CHECK(root.drops.back().allowed == (vui::drop_action_t::copy | vui::drop_action_t::move));
          CHECK(root.drops.back().action == vui::drop_action_t::move);
          REQUIRE(root.ends.size() == 1);
          CHECK(root.ends[0].dropped == vui::drop_action_t::move);
          // A drag is not a press, on either end.
          CHECK(root.presses == 0);
        });
}

// A program drags its own object: it arrives at the drop as it was given, with no paths or text
// standing in for it.
TEST_CASE("ui drag and drop: a drag carries the program's own object to a drop in the program")
{
  struct chip_t
  {
    int id = 0;
    std::string name;
  };
  drag_root_t root;
  root.dragged = vui::drag_data_t{{}, {}, chip_t{7, "seven"}};
  frame_t frame;
  drive(root, frame,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          co_await drag_across(loop, window, frame, root, false);
          REQUIRE(!root.drops.empty());
          CHECK(root.drops.back().phase == vui::drop_phase_t::drop);
          REQUIRE(root.drops.back().data);
          const auto *chip = std::any_cast<chip_t>(&root.drops.back().data->object);
          REQUIRE(chip != nullptr);
          CHECK(chip->id == 7);
          CHECK(chip->name == "seven");
          // The target sees it from the start, so it can answer by what is dragged.
          CHECK(std::any_cast<chip_t>(&root.drops.front().data->object) != nullptr);
          REQUIRE(root.ends.size() == 1);
          CHECK(root.ends[0].dropped == vui::drop_action_t::move);
        });
}

// Views name the formats they take, and the window reads those of the views that are shown and
// listen for drops, each name once.
TEST_CASE("ui drag and drop: the window reads the formats its views name")
{
  struct takers_t
  {
    vui::input_source_t clips, notes, deaf;
    vui::node_t view() const
    {
      return vui::row_t{.children = {vui::box_t{.size = {50, 50}, .events = clips}, vui::box_t{.size = {50, 50}, .events = notes}, vui::box_t{.size = {50, 50}, .events = deaf}}};
    }
    vui::behaviour_t behave(vui::scope_t &scope)
    {
      clips.take_formats({"application/x-clip", "text/html"});
      notes.take_formats({"text/html", "application/x-note"});
      // Named, but it does not listen for drops, so the window does not read for it.
      deaf.take_formats({"application/x-unheard"});
      auto drops = vui::subscribe<vui::drop_event_t>(clips, notes);
      while (co_await drops)
      {
      }
      (void)scope;
    }
  } root;
  frame_t frame;
  drive(root, frame,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          window.request_frame();
          co_await settle(loop);
          CHECK(window.impl()->drop_formats == std::vector<std::string>{"application/x-clip", "application/x-note", "text/html"});
        });
}

TEST_CASE("drag data says what it offers by name")
{
  vui::drag_data_t own{{"/x/a.txt"}, "words", {}, {{"application/x-clip", {std::byte{1}, std::byte{2}}}}};
  CHECK(own.offers("text/plain"));
  CHECK(own.offers("text/uri-list"));
  CHECK(own.offers("application/x-clip"));
  CHECK_FALSE(own.offers("text/html"));
  REQUIRE(own.format("application/x-clip") != nullptr);
  CHECK(own.format("application/x-clip")->size() == 2);
  // From another program the list is the drag's, whatever was read of it.
  vui::drag_data_t brought;
  brought.offered = {"text/html", "application/x-clip"};
  CHECK(brought.offers("text/html"));
  CHECK_FALSE(brought.offers("text/plain"));
  CHECK(brought.format("text/html") == nullptr);
}

TEST_CASE("ui drag and drop: an answer of several actions drops as one, and text can be dragged")
{
  drag_root_t root;
  root.answer = vui::drop_action_t::copy | vui::drop_action_t::move;
  root.dragged = vui::drag_data_t{{}, "some words"};
  frame_t frame;
  drive(root, frame,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          co_await drag_across(loop, window, frame, root, false);
          REQUIRE(!root.drops.empty());
          CHECK(root.drops.back().phase == vui::drop_phase_t::drop);
          REQUIRE(root.drops.back().data);
          CHECK(root.drops.back().data->text == "some words");
          CHECK(root.drops.back().data->paths.empty());
          REQUIRE(root.ends.size() == 1);
          // Move before copy, as the window system picks (G91).
          CHECK(root.ends[0].dropped == vui::drop_action_t::move);
        });
}

TEST_CASE("ui drag and drop: Escape cancels a drag the runtime carries, and the release is no press")
{
  drag_root_t root;
  frame_t frame;
  drive(root, frame,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          const auto a = rect_of(frame, &root.from);
          const auto b = rect_of(frame, &root.to);
          const vui::point_t start{a.x + 50.0, a.y + 50.0};
          const vui::point_t over{b.x + 50.0, b.y + 50.0};
          window.impl()->on_input(vui::pointer_move_event_t{start});
          window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, true, start});
          window.impl()->on_input(vui::pointer_move_event_t{{start.x + 10, start.y}});
          co_await settle(loop);
          window.impl()->on_input(vui::pointer_move_event_t{over});
          co_await settle(loop);
          REQUIRE(root.started);
          REQUIRE(!root.drops.empty());
          CHECK(root.drops.back().phase != vui::drop_phase_t::leave);
          window.impl()->on_input(vui::key_event_t{vui::key_t::escape, 0, vui::modifier_t::none, true});
          co_await settle(loop);
          REQUIRE(root.ends.size() == 1);
          CHECK(root.ends[0].dropped == vui::drop_action_t::none);
          CHECK(root.drops.back().phase == vui::drop_phase_t::leave);
          const auto drops_before = root.drops.size();
          // Still held: moving and letting go over the target drops nothing and presses nothing.
          window.impl()->on_input(vui::pointer_move_event_t{{over.x + 5, over.y}});
          co_await settle(loop);
          window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, false, {over.x + 5, over.y}});
          co_await settle(loop);
          CHECK(root.drops.size() == drops_before);
          CHECK(root.ends.size() == 1);
          CHECK(root.presses == 0);
          CHECK(root.moves_after_start == 0);
          CHECK(window.cursor() == vui::cursor_t::arrow);
        });
}

TEST_CASE("ui drag and drop: a refused drag leaves, and its source hears nothing was done")
{
  drag_root_t root;
  root.answer = vui::drop_action_t::none;
  frame_t frame;
  drive(root, frame,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          co_await drag_across(loop, window, frame, root, false);
          REQUIRE(!root.drops.empty());
          CHECK(root.drops.back().phase == vui::drop_phase_t::leave);
          REQUIRE(root.ends.size() == 1);
          CHECK(root.ends[0].dropped == vui::drop_action_t::none);
          CHECK(window.cursor() == vui::cursor_t::arrow);
        });
}

TEST_CASE("ui drag and drop: where the window system cannot take a drag, leaving the window keeps it")
{
  drag_root_t root;
  frame_t frame;
  drive(root, frame,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          co_await drag_across(loop, window, frame, root, true);
          REQUIRE(root.ends.size() == 1);
          CHECK(root.ends[0].dropped == vui::drop_action_t::move);
          CHECK(root.drops.back().phase == vui::drop_phase_t::drop);
        });
}

TEST_CASE("ui drag and drop: a drop the window system carries is the action the dragging side was told")
{
  // The window system answers the dragging side from the answer given before the drop. An input
  // source that would answer otherwise on seeing the drop -- a key let go with the button -- still
  // gets the drop as that action, and a drop the window system refused is a leave (G95).
  drag_root_t root;
  root.answer = vui::drop_action_t::copy;
  frame_t frame;
  drive(root, frame,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          const auto b = rect_of(frame, &root.to);
          const vui::point_t at{b.x + 40.0, b.y + 40.0};
          auto data = std::make_shared<const vui::drag_data_t>(vui::drag_data_t{{}, "words"});
          const auto all = vui::drop_action_t::copy | vui::drop_action_t::move;
          const auto offer = [&](vui::drop_phase_t phase, vui::drop_action_t action = vui::drop_action_t::none)
          { window.impl()->on_input(vui::drop_event_t{phase, at, vui::modifier_t::none, all, data, action}); };
          offer(vui::drop_phase_t::enter);
          co_await settle(loop);
          offer(vui::drop_phase_t::over);
          co_await settle(loop);
          CHECK(window.impl()->drop_answer == vui::drop_action_t::copy);
          root.answer = vui::drop_action_t::move;
          offer(vui::drop_phase_t::drop, vui::drop_action_t::copy);
          co_await settle(loop);
          REQUIRE(!root.drops.empty());
          CHECK(root.drops.back().phase == vui::drop_phase_t::drop);
          CHECK(root.drops.back().action == vui::drop_action_t::copy);

          // Refused by the window system although the input source has accepted by now.
          offer(vui::drop_phase_t::enter);
          co_await settle(loop);
          offer(vui::drop_phase_t::drop, vui::drop_action_t::none);
          co_await settle(loop);
          CHECK(root.drops.back().phase == vui::drop_phase_t::leave);
          CHECK(root.drops.back().action == vui::drop_action_t::none);
        });
}

TEST_CASE("ui drag and drop: a drag from another program goes to the input source under it, and is answered")
{
  drag_root_t root;
  root.answer = vui::drop_action_t::copy;
  frame_t frame;
  drive(root, frame,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          const auto b = rect_of(frame, &root.to);
          const vui::point_t at{b.x + 40.0, b.y + 40.0};
          auto data = std::make_shared<const vui::drag_data_t>(vui::drag_data_t{{"C:/in/one.txt", "C:/in/two.txt"}, {}});
          const auto offer = [&](vui::drop_phase_t phase, vui::point_t p)
          {
            const auto action = phase == vui::drop_phase_t::drop ? vui::drop_action_t::copy : vui::drop_action_t::none;
            window.impl()->on_input(vui::drop_event_t{phase, p, vui::modifier_t::none, vui::drop_action_t::copy | vui::drop_action_t::link, data, action});
          };
          offer(vui::drop_phase_t::enter, {10, 10});
          co_await settle(loop);
          CHECK(root.drops.empty());
          offer(vui::drop_phase_t::over, at);
          co_await settle(loop);
          offer(vui::drop_phase_t::over, {at.x + 2, at.y});
          co_await settle(loop);
          CHECK(window.impl()->drop_answer == vui::drop_action_t::copy);
          offer(vui::drop_phase_t::drop, {at.x + 2, at.y});
          co_await settle(loop);
          REQUIRE(!root.drops.empty());
          CHECK(root.drops.front().phase == vui::drop_phase_t::enter);
          CHECK(root.drops.back().phase == vui::drop_phase_t::drop);
          CHECK_FALSE(root.drops.back().from_here);
          REQUIRE(root.drops.back().data);
          CHECK(root.drops.back().data->paths.size() == 2);
          CHECK(root.ends.empty());
          // Off the input source again, the answer is no.
          offer(vui::drop_phase_t::enter, at);
          co_await settle(loop);
          offer(vui::drop_phase_t::over, {10, 10});
          co_await settle(loop);
          CHECK(window.impl()->drop_answer == vui::drop_action_t::none);
          CHECK(root.drops.back().phase == vui::drop_phase_t::leave);
        });
}
