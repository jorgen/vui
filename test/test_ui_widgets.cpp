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

// G46: keyboard focus, popups, and the widgets built on them.

#include <doctest/doctest.h>

#include <chrono>
#include <functional>
#include <string>
#include <vector>

#include <vio/event_loop.h>
#include <vui/vui.h>
#include <vui/ui/ui.h>
#include <vui/ui/widgets.h>
#include <vio/operation/sleep.h>
#include <vio/task.h>

#include "gui_test_helpers.h"

using namespace std::chrono_literals;

namespace
{
// What the last layout put where, and what each place reports to.
struct seen_t
{
  vui::rect_t rect;
  const vui::input_source_t *source = nullptr;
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
                   vui::run_config_t config;
                   config.on_layout = [&seen](std::span<const vui::draw_item_t> items)
                   {
                     seen.clear();
                     for (const auto &item : items)
                       seen.push_back({item.rect, item.box->events.source});
                   };
                   auto running = vui::run(*window, root, std::move(config));
                   (void)co_await vio::sleep(loop, 40ms);
                   co_await act(loop, *window);
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, root, seen, std::move(act)));
}

vio::task_t<void> settle(vio::event_loop_t &loop)
{
  (void)co_await vio::sleep(loop, 40ms);
}

vui::point_t centre(const vui::rect_t &r)
{
  return {r.x + r.width / 2.0, r.y + r.height / 2.0};
}

void click(vui::window_t &window, vui::point_t at)
{
  window.impl()->on_input(vui::pointer_move_event_t{at});
  window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, true, at});
  window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, false, at});
}

void key(vui::window_t &window, vui::key_t k, vui::modifier_t modifiers = vui::modifier_t::none)
{
  window.impl()->on_input(vui::key_event_t{k, 0, modifiers, true});
  window.impl()->on_input(vui::key_event_t{k, 0, modifiers, false});
}

// The rect of the first box reporting to `source`.
vui::rect_t rect_of(const std::vector<seen_t> &seen, const vui::input_source_t *source)
{
  for (const auto &s : seen)
  {
    if (s.source == source)
      return s.rect;
  }
  return {};
}

std::size_t count_of(const std::vector<seen_t> &seen, const vui::input_source_t *source)
{
  std::size_t n = 0;
  for (const auto &s : seen)
    n += s.source == source ? 1 : 0;
  return n;
}
} // namespace

TEST_CASE("ui focus: Tab walks the focusable boxes in drawing order, and Space presses the focused one")
{
  struct root_t
  {
    vui::input_source_t a{vui::focusable}, b, c{vui::focusable};
    int presses_a = 0, presses_c = 0;

    vui::node_t view() const
    {
      return vui::row_t{.children = {vui::box_t{.size = {40, 40}, .events = a}, vui::box_t{.size = {40, 40}, .events = b}, vui::box_t{.size = {40, 40}, .events = c}}};
    }
    vui::behaviour_t behave(vui::scope_t &)
    {
      auto presses = vui::subscribe<vui::press_event_t>(a, c);
      while (auto press = co_await presses)
        ++(press->source == &a ? presses_a : presses_c);
    }
  } root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&root](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          CHECK_FALSE(root.a.focused());
          key(window, vui::key_t::tab);
          co_await settle(loop);
          CHECK(root.a.focused());
          CHECK(root.a.focus_visible());
          // b is not focusable, so it is skipped.
          key(window, vui::key_t::tab);
          co_await settle(loop);
          CHECK_FALSE(root.a.focused());
          CHECK(root.c.focused());
          key(window, vui::key_t::space);
          co_await settle(loop);
          CHECK(root.presses_c == 1);
          // Back round to a, and a click on c focuses it without a ring.
          key(window, vui::key_t::tab, vui::modifier_t::shift);
          co_await settle(loop);
          CHECK(root.a.focused());
          click(window, {100, 20});
          co_await settle(loop);
          CHECK(root.c.focused());
          CHECK_FALSE(root.c.focus_visible());
          CHECK(root.presses_c == 2);
          CHECK(root.presses_a == 0);
        });
}

TEST_CASE("ui raw input: keeps Tab and Shift+Tab, in order with its text, and focus stays on it")
{
  struct root_t
  {
    vui::input_source_t terminal{vui::raw_input}, other{vui::focusable};
    std::vector<std::string> typed;

    vui::node_t view() const
    {
      return vui::row_t{.children = {vui::box_t{.size = {80, 40}, .events = terminal}, vui::box_t{.size = {40, 40}, .events = other}}};
    }
    vui::behaviour_t behave(vui::scope_t &)
    {
      auto typing = vui::subscribe<vui::typing_event_t>(terminal);
      while (auto event = co_await typing)
      {
        if (const auto *k = std::get_if<vui::key_event_t>(&event->input))
        {
          if (k->pressed)
            typed.push_back(k->key == vui::key_t::tab ? (has(k->modifiers, vui::modifier_t::shift) ? "S-tab" : "tab") : "key");
        }
        else
          typed.push_back(std::get<vui::text_event_t>(event->input).text);
      }
    }
  } root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&root, &seen](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          CHECK(root.terminal.raw_input());
          CHECK(root.terminal.text_input());
          click(window, centre(rect_of(seen, &root.terminal)));
          co_await settle(loop);
          REQUIRE(root.terminal.focused());
          key(window, vui::key_t::tab);
          window.impl()->on_input(vui::text_event_t{"x"});
          key(window, vui::key_t::tab, vui::modifier_t::shift);
          co_await settle(loop);
          CHECK(root.terminal.focused());
          CHECK_FALSE(root.other.focused());
          CHECK(root.typed == std::vector<std::string>{"tab", "x", "S-tab"});
          // A press elsewhere still takes focus from it.
          click(window, centre(rect_of(seen, &root.other)));
          co_await settle(loop);
          CHECK(root.other.focused());
        });
}

TEST_CASE("ui raw input: every mouse button is pressed and released on the input source that took it")
{
  struct root_t
  {
    vui::input_source_t terminal, beside;
    std::vector<vui::mouse_event_t> events;
    int contexts = 0;
    int navigates = 0;

    vui::node_t view() const
    {
      return vui::row_t{.children = {vui::box_t{.size = {80, 40}, .events = terminal}, vui::box_t{.size = {80, 40}, .events = beside}}};
    }
    vui::behaviour_t behave(vui::scope_t &scope)
    {
      scope.spawn(others(scope));
      auto mice = vui::subscribe<vui::mouse_event_t>(terminal);
      while (auto event = co_await mice)
        events.push_back(*event);
    }
    vui::behaviour_t others(vui::scope_t &scope)
    {
      auto contexts_seen = vui::subscribe<vui::context_event_t>(terminal);
      auto navigates_seen = vui::subscribe<vui::navigate_event_t>(terminal);
      auto both = vui::merge(scope, contexts_seen, navigates_seen);
      while (auto event = co_await both)
        ++(event->index() == 0 ? contexts : navigates);
    }
  } root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&root, &seen](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          const auto on = centre(rect_of(seen, &root.terminal));
          const auto off = centre(rect_of(seen, &root.beside));
          auto *impl = window.impl();
          using vui::pointer_button_t;
          impl->on_input(vui::pointer_move_event_t{on});
          co_await settle(loop);
          impl->on_input(vui::pointer_button_event_t{pointer_button_t::middle, true, on, vui::modifier_t::control});
          co_await settle(loop);
          // Dragged off with the middle button down, the moves and the right button stay with it.
          impl->on_input(vui::pointer_move_event_t{off});
          co_await settle(loop);
          impl->on_input(vui::pointer_button_event_t{pointer_button_t::right, true, off});
          impl->on_input(vui::pointer_button_event_t{pointer_button_t::middle, false, off});
          impl->on_input(vui::pointer_button_event_t{pointer_button_t::right, false, off});
          co_await settle(loop);
          // With nothing down, a move off it is not its; a move over it is, and a back button too.
          impl->on_input(vui::pointer_move_event_t{{off.x + 5, off.y}});
          co_await settle(loop);
          impl->on_input(vui::pointer_move_event_t{on});
          co_await settle(loop);
          impl->on_input(vui::pointer_button_event_t{pointer_button_t::back, true, on});
          impl->on_input(vui::pointer_button_event_t{pointer_button_t::back, false, on});
          co_await settle(loop);
        });
  const auto bit = [](vui::pointer_button_t b) { return std::uint8_t(1u << unsigned(b)); };
  using phase = vui::mouse_phase_t;
  const auto &e = root.events;
  REQUIRE(e.size() == 9);
  // The first move, over it with nothing down.
  CHECK(e[0].phase == phase::move);
  CHECK(e[0].held == 0);
  CHECK(e[0].button == vui::pointer_button_t::other);
  CHECK(e[1].phase == phase::press);
  CHECK(e[1].button == vui::pointer_button_t::middle);
  CHECK(e[1].held == bit(vui::pointer_button_t::middle));
  CHECK(e[1].modifiers == vui::modifier_t::control);
  CHECK(e[2].phase == phase::move);
  CHECK(e[2].button == vui::pointer_button_t::middle);
  CHECK(e[2].position.x > 80);
  CHECK(e[3].phase == phase::press);
  CHECK(e[3].button == vui::pointer_button_t::right);
  CHECK(e[3].held == (bit(vui::pointer_button_t::middle) | bit(vui::pointer_button_t::right)));
  CHECK(e[4].phase == phase::release);
  CHECK(e[4].button == vui::pointer_button_t::middle);
  CHECK(e[5].phase == phase::release);
  CHECK(e[5].button == vui::pointer_button_t::right);
  CHECK(e[5].held == 0);
  CHECK(e[6].phase == phase::move);
  CHECK(e[7].phase == phase::press);
  CHECK(e[7].button == vui::pointer_button_t::back);
  CHECK(e[8].phase == phase::release);
  // The right press off it opened no context menu on it; the back button still navigates.
  CHECK(root.contexts == 0);
  CHECK(root.navigates == 1);
}

// What a popup covers cannot be seen, so a drag over the popup is not over what lies under it.
TEST_CASE("ui popup: a drag over a popup does not reach a drop target under it")
{
  // Most of the popup is no input source: the drag below is over its plain part.
  struct menu_t
  {
    vui::input_source_t item;
    vui::node_t view() const
    {
      return vui::box_t{.size = {150, 100}, .color = {1, 0, 0, 1}, .align_x = vui::align_t::end, .align_y = vui::align_t::end, .children = {vui::box_t{.size = {20, 20}, .events = item}}};
    }
  };
  struct root_t
  {
    std::shared_ptr<menu_t> menu = std::make_shared<menu_t>();
    vui::input_source_t under, close;
    bool open = true;
    int heard = 0;

    vui::node_t view() const
    {
      vui::column_t column{.children = {vui::box_t{.size = {50, 20}}}};
      if (open)
        column.children.push_back(vui::mount(menu).on_top(close));
      column.children.push_back(vui::box_t{.size = {50, 20}, .events = under});
      return vui::at_t{.x = 300, .y = 0, .children = {std::move(column)}};
    }
    vui::behaviour_t behave(vui::scope_t &scope)
    {
      auto drops = vui::subscribe<vui::drop_event_t>(under);
      auto presses = vui::subscribe<vui::press_event_t>(close);
      auto events = vui::merge(scope, drops, presses);
      while (auto event = co_await events)
      {
        if (event->index() == 1)
        {
          open = false;
          continue;
        }
        ++heard;
        under.accept_drop(vui::drop_action_t::copy);
      }
    }
  } root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          // `under` is at 300,20 and the popup lies over it.
          const vui::point_t on{320, 30};
          const auto data = std::make_shared<const vui::drag_data_t>(vui::drag_data_t{{}, "text"});
          const auto drag = [&](vui::drop_phase_t phase) { window.impl()->on_input(vui::drop_event_t{phase, on, vui::modifier_t::none, vui::drop_action_t::copy, data, vui::drop_action_t::none}); };
          drag(vui::drop_phase_t::enter);
          co_await settle(loop);
          drag(vui::drop_phase_t::over);
          co_await settle(loop);
          CHECK(root.heard == 0);
          CHECK(window.impl()->drop_answer == vui::drop_action_t::none);
          drag(vui::drop_phase_t::leave);
          co_await settle(loop);

          // A press on the popup's plain part is on the popup: it does not dismiss it.
          window.impl()->on_input(vui::pointer_move_event_t{on});
          window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, true, on});
          window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, false, on});
          co_await settle(loop);
          CHECK(root.open);
          // A press outside the popup dismisses it, and then the same drag is over `under`.
          window.impl()->on_input(vui::pointer_move_event_t{{10, 200}});
          window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, true, {10, 200}});
          window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, false, {10, 200}});
          co_await settle(loop);
          REQUIRE_FALSE(root.open);
          drag(vui::drop_phase_t::enter);
          co_await settle(loop);
          CHECK(root.heard == 1);
          CHECK(window.impl()->drop_answer == vui::drop_action_t::copy);
          drag(vui::drop_phase_t::leave);
          co_await settle(loop);
        });
}

TEST_CASE("ui popup: takes no room, is drawn last and kept in the window, and a press outside it dismisses")
{
  struct menu_t
  {
    vui::input_source_t item;
    vui::node_t view() const
    {
      return vui::box_t{.size = {150, 100}, .color = {1, 0, 0, 1}, .events = item};
    }
  };
  struct root_t
  {
    std::shared_ptr<menu_t> menu = std::make_shared<menu_t>();
    vui::input_source_t under, close;
    bool open = true;
    int under_presses = 0, closes = 0;

    vui::node_t view() const
    {
      vui::column_t column{.children = {vui::box_t{.size = {50, 20}}}};
      if (open)
        column.children.push_back(vui::mount(menu).on_top(close));
      column.children.push_back(vui::box_t{.size = {50, 20}, .events = under});
      // Placed at x 300, which leaves the 150-wide popup 100 short of the 400-wide window.
      return vui::at_t{.x = 300, .y = 0, .children = {std::move(column)}};
    }
    vui::behaviour_t behave(vui::scope_t &)
    {
      auto presses = vui::subscribe<vui::press_event_t>(under, close);
      while (auto press = co_await presses)
      {
        if (press->source == &under)
          ++under_presses;
        else
        {
          ++closes;
          open = false;
        }
      }
    }
  } root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          // The box after the popup sits right under the first: the popup took no room.
          CHECK(rect_of(seen, &root.under) == vui::rect_t{300, 20, 50, 20});
          // Moved left to fit, and drawn after `under`, which comes later in the view.
          CHECK(rect_of(seen, &root.menu->item) == vui::rect_t{250, 20, 150, 100});
          CHECK(rect_of(seen, &root.close) == vui::rect_t{0, 0, 400, 300});
          std::size_t under_at = 0, item_at = 0;
          for (std::size_t i = 0; i < seen.size(); ++i)
          {
            under_at = seen[i].source == &root.under ? i : under_at;
            item_at = seen[i].source == &root.menu->item ? i : item_at;
          }
          CHECK(item_at > under_at);
          // `under` is covered by the popup, so this lands on the popup and nothing happens.
          click(window, {320, 30});
          co_await settle(loop);
          CHECK(root.under_presses == 0);
          CHECK(root.closes == 0);
          // Outside the popup: the backdrop takes it, not what is under it.
          click(window, {20, 250});
          co_await settle(loop);
          CHECK(root.closes == 1);
          CHECK(count_of(seen, &root.close) == 0);
          click(window, {320, 30});
          co_await settle(loop);
          CHECK(root.under_presses == 1);
        });
}

TEST_CASE("ui widgets: a checkbox asks to change and the parent decides; disabled, it asks nothing")
{
  struct root_t
  {
    bool on = false;
    bool enabled = true;
    int changes = 0;
    vui::checkbox_t box;
    vui::node_t view() const
    {
      return vui::mount(box, {.label = "Remember", .checked = on, .enabled = enabled});
    }
    vui::behaviour_t behave(vui::scope_t &)
    {
      auto changes_ = vui::subscribe<vui::toggle_event_t>(box.changed);
      while (auto change = co_await changes_)
      {
        CHECK(change->source == &box);
        on = change->checked;
        // Disabled after the second, from here, so that the parent is rebuilt with it.
        if (++changes == 2)
          enabled = false;
      }
    }
  } root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          REQUIRE(!seen.empty());
          // The first hit-testable box is the whole checkbox, label and all.
          vui::rect_t whole;
          for (const auto &s : seen)
          {
            if (s.source)
            {
              whole = s.rect;
              break;
            }
          }
          CHECK(whole.width > 60);
          click(window, centre(whole));
          co_await settle(loop);
          CHECK(root.on);
          CHECK(root.box.props.checked);
          key(window, vui::key_t::space);
          co_await settle(loop);
          CHECK_FALSE(root.on);
          CHECK(root.changes == 2);
          CHECK_FALSE(root.enabled);
          click(window, centre(whole));
          key(window, vui::key_t::space);
          co_await settle(loop);
          CHECK(root.changes == 2);
        });
}

TEST_CASE("ui widgets: a combobox opens over what follows, picks by pointer and by keyboard, and closes")
{
  struct root_t
  {
    int selected = -1;
    std::vector<std::size_t> picks;
    vui::combobox_t combo;
    vui::button_t after;
    int after_presses = 0;
    vui::node_t view() const
    {
      return vui::column_t{.gap = 8, .children = {vui::mount(combo, {.options = {"one", "two", "three"}, .selected = selected, .placeholder = "choose"}), vui::mount(after, {.label = "after"})}};
    }
    vui::behaviour_t behave(vui::scope_t &scope)
    {
      auto selections = vui::subscribe<vui::select_event_t>(combo.changed);
      auto presses = vui::subscribe<vui::press_event_t>(after.press);
      auto events = vui::merge(scope, selections, presses);
      while (auto event = co_await events)
      {
        if (event->index() == 0)
        {
          selected = int(std::get<0>(*event).index);
          picks.push_back(std::get<0>(*event).index);
        }
        else
          ++after_presses;
      }
    }
  } root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          const auto after_rect = rect_of(seen, &root.after.press);
          REQUIRE(after_rect.width > 0);
          // The field is the box that is neither the button nor anything else input source yet.
          vui::rect_t field;
          for (const auto &s : seen)
          {
            if (s.source && s.source != &root.after.press)
            {
              field = s.rect;
              break;
            }
          }
          REQUIRE(field.width > 0);
          click(window, centre(field));
          co_await settle(loop);
          REQUIRE(root.combo.open());
          // Opening moved nothing.
          CHECK(rect_of(seen, &root.after.press) == after_rect);
          // Three rows under the field, as wide as it, the second over the button.
          std::vector<vui::rect_t> rows;
          bool past_backdrop = false;
          for (const auto &s : seen)
          {
            if (s.rect == vui::rect_t{0, 0, 400, 300} && s.source)
              past_backdrop = true;
            else if (past_backdrop && s.source)
              rows.push_back(s.rect);
          }
          REQUIRE(rows.size() == 3);
          CHECK(rows[0].y >= field.y + field.height);
          // Inside the menu's 1-unit border; the menu itself is as wide as the field, which the
          // placeholder, wider than any option, decides.
          CHECK(rows[0].width == field.width - 2);
          click(window, centre(rows[1]));
          co_await settle(loop);
          CHECK_FALSE(root.combo.open());
          CHECK(root.selected == 1);
          CHECK(root.after_presses == 0);

          // The keyboard: it has focus from the click. Down changes it closed; Enter opens, Down
          // moves, Enter picks; Escape closes without picking.
          key(window, vui::key_t::down);
          co_await settle(loop);
          CHECK(root.selected == 2);
          key(window, vui::key_t::up);
          key(window, vui::key_t::up);
          co_await settle(loop);
          CHECK(root.selected == 0);
          key(window, vui::key_t::enter);
          co_await settle(loop);
          CHECK(root.combo.open());
          key(window, vui::key_t::down);
          key(window, vui::key_t::down);
          key(window, vui::key_t::enter);
          co_await settle(loop);
          CHECK_FALSE(root.combo.open());
          CHECK(root.selected == 2);
          key(window, vui::key_t::enter);
          key(window, vui::key_t::up);
          key(window, vui::key_t::escape);
          co_await settle(loop);
          CHECK_FALSE(root.combo.open());
          CHECK(root.selected == 2);

          // A press outside the open menu closes it and reaches nothing else.
          click(window, centre(field));
          co_await settle(loop);
          REQUIRE(root.combo.open());
          click(window, {390, 290});
          co_await settle(loop);
          CHECK_FALSE(root.combo.open());
          CHECK(root.picks == std::vector<std::size_t>{1, 2, 1, 0, 2});
        });
}

// ---- G110: a drawer, and the mount it takes among its props.

namespace
{
// The rect of the first box of this size: for a widget's parts, whose input sources are its own.
vui::rect_t rect_sized(const std::vector<seen_t> &seen, int width, int height)
{
  for (const auto &s : seen)
  {
    if (s.rect.width == width && s.rect.height == height)
      return s.rect;
  }
  return {};
}

void drag(vui::window_t &window, vui::point_t from, vui::point_t to)
{
  window.impl()->on_input(vui::pointer_move_event_t{from});
  window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, true, from});
  window.impl()->on_input(vui::pointer_move_event_t{{(from.x + to.x) / 2, (from.y + to.y) / 2}});
  window.impl()->on_input(vui::pointer_move_event_t{to});
  window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, false, to});
}

void wheel(vui::window_t &window, vui::point_t at, double lines)
{
  window.impl()->on_input(vui::pointer_move_event_t{at});
  window.impl()->on_input(vui::scroll_event_t{0, lines, at});
}

// What a drawer holds in these tests: a box as wide and as tall as it is told to be.
struct drawer_content_t
{
  struct props_t
  {
    int width = 100;
    int height = 50;
    friend bool operator==(const props_t &, const props_t &) = default;
  };
  props_t props;
  vui::input_source_t inside;

  vui::node_t view() const
  {
    return vui::box_t{.size = {props.width, props.height}, .events = inside};
  }
};

// A box that fills the window, and over it a drawer the root holds the state of. A press on the
// box changes `open` from the parent's side; the wheel over it is counted.
struct drawer_root_t
{
  vui::drawer_t drawer;
  drawer_content_t content;
  vui::input_source_t under{vui::focusable};
  bool open = true;
  int width = 200;
  int content_height = 50;
  std::vector<vui::drawer_event_t> asked;
  int under_presses = 0;
  int under_wheels = 0;

  vui::node_t view() const
  {
    return vui::column_t{.align = vui::align_t::stretch,
                         .children = {vui::box_t{.size = {1, 1},
                                                 .events = under,
                                                 .grow = 1,
                                                 .align_x = vui::align_t::start,
                                                 .align_y = vui::align_t::start,
                                                 .clip = true,
                                                 .children = {vui::mount(drawer, {.content = vui::mount(content, {.width = 100, .height = content_height}),
                                                                                  .open = open,
                                                                                  .width = width,
                                                                                  .height = 300,
                                                                                  .min_width = 100,
                                                                                  .max_width = 300})}}}};
  }
  vui::behaviour_t behave(vui::scope_t &scope)
  {
    auto changes = vui::subscribe<vui::drawer_event_t>(drawer.changed);
    auto presses = vui::subscribe<vui::press_event_t>(under);
    auto wheels = vui::subscribe<vui::wheel_event_t>(under);
    auto events = vui::merge(scope, changes, presses, wheels);
    while (auto event = co_await events)
    {
      if (event->index() == 0)
      {
        asked.push_back(std::get<0>(*event));
        open = asked.back().open;
        width = asked.back().width;
      }
      else if (event->index() == 1)
      {
        ++under_presses;
        open = !open;
      }
      else
        ++under_wheels;
    }
  }
};

// A drawer that was given nothing to hold.
struct empty_drawer_root_t
{
  vui::drawer_t drawer;
  vui::input_source_t area;

  vui::node_t view() const
  {
    return vui::column_t{.align = vui::align_t::stretch,
                         .children = {vui::box_t{.size = {1, 1},
                                                 .events = area,
                                                 .grow = 1,
                                                 .align_x = vui::align_t::start,
                                                 .align_y = vui::align_t::start,
                                                 .clip = true,
                                                 .children = {vui::mount(drawer, {.width = 120, .height = 300})}}}};
  }
};

constexpr int handle = 28;
} // namespace

TEST_CASE("ui widgets: a drawer with nothing in it is an empty panel")
{
  empty_drawer_root_t root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&root, &seen](vio::event_loop_t &loop, vui::window_t &) -> vio::task_t<void>
        {
          co_await settle(loop);
          CHECK(root.drawer.edge() == 120);
          CHECK(rect_sized(seen, 120, 300) == vui::rect_t{0, 0, 120, 300});
          CHECK(rect_sized(seen, handle, handle) == vui::rect_t{128, 8, handle, handle});
        });
}

TEST_CASE("ui mount: two mounts are equal until the child, how it is mounted or what it is given changes")
{
  drawer_content_t a, b;
  CHECK(vui::mount(a) == vui::mount(a));
  CHECK_FALSE(vui::mount(a) == vui::mount(b));
  CHECK_FALSE(vui::mount(a) == vui::mount(a).scaled(2));
  CHECK_FALSE(vui::mount(a) == vui::mount(a).on_top());
  // Props the child has are no change, whichever side they are on; props it has not are one.
  CHECK(vui::mount(a, {.width = 100, .height = 50}) == vui::mount(a, {.width = 100, .height = 50}));
  CHECK(vui::mount(a) == vui::mount(a, {.width = 100, .height = 50}));
  CHECK_FALSE(vui::mount(a, {.width = 100, .height = 50}) == vui::mount(a, {.width = 120, .height = 50}));
  CHECK_FALSE(vui::mount(a, {.width = 120, .height = 50}) == vui::mount(a, {.width = 100, .height = 50}));
  a.props.width = 120;
  CHECK(vui::mount(a, {.width = 120, .height = 50}) == vui::mount(a, {.width = 120, .height = 50}));
}

TEST_CASE("ui widgets: a drawer asks to be shut and open through its handle, slides there, and leaves only the handle")
{
  drawer_root_t root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&root, &seen](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          // Open, as it was given: no slide at the start. The handle is beside the edge.
          CHECK(root.drawer.edge() == 200);
          CHECK(rect_of(seen, &root.content.inside) == vui::rect_t{0, 0, 100, 50});
          CHECK(rect_sized(seen, handle, handle) == vui::rect_t{208, 8, handle, handle});

          // The handle asks, the parent applies, and the panel is on its way for a while: frames
          // are laid out with it part of the way, the handle beside its edge, without anything
          // else waking them.
          click(window, centre(rect_sized(seen, handle, handle)));
          bool part_way = false;
          for (int i = 0; i < 100 && root.drawer.edge() > 0; ++i)
          {
            (void)co_await vio::sleep(loop, 4ms);
            const int x = rect_sized(seen, handle, handle).x;
            part_way = part_way || (x > 8 && x < 208);
          }
          co_await settle(loop);
          REQUIRE(root.asked.size() == 1);
          CHECK(root.asked[0].source == &root.drawer);
          CHECK_FALSE(root.asked[0].open);
          CHECK(root.asked[0].width == 200);
          CHECK_FALSE(root.open);
          CHECK(part_way);
          // Shut: the panel is not laid out at all, and the handle is in the corner.
          CHECK(root.drawer.edge() == 0);
          CHECK(count_of(seen, &root.content.inside) == 0);
          CHECK(rect_sized(seen, handle, handle) == vui::rect_t{8, 8, handle, handle});

          // And back, by the keyboard this time: the handle has the focus from the click.
          key(window, vui::key_t::space);
          for (int i = 0; i < 100 && root.drawer.edge() < 200; ++i)
            (void)co_await vio::sleep(loop, 4ms);
          co_await settle(loop);
          REQUIRE(root.asked.size() == 2);
          CHECK(root.asked[1].open);
          CHECK(root.open);
          CHECK(root.drawer.edge() == 200);
          CHECK(rect_of(seen, &root.content.inside) == vui::rect_t{0, 0, 100, 50});
        });
}

TEST_CASE("ui widgets: a drawer slides when its parent changes open, and from where it is when that is turned back")
{
  drawer_root_t root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&root, &seen](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          // A press outside the panel is the parent's, which shuts the drawer itself: the drawer
          // asked nothing, and no behaviour of its own woke up.
          click(window, {350, 150});
          float part = 200;
          for (int i = 0; i < 100 && part > 150; ++i)
          {
            (void)co_await vio::sleep(loop, 4ms);
            part = root.drawer.edge();
          }
          CHECK(root.under_presses == 1);
          CHECK_FALSE(root.open);
          CHECK(part > 0);
          // What is in it is where the panel is: its box as layout put it, before the clip.
          const int x = root.content.inside.laid_out().x;
          CHECK(x < 0);
          CHECK(x > -200);
          // Turned back on its way, it comes back from where it is: started again from shut it
          // would be a unit or two out by now.
          click(window, {350, 150});
          (void)co_await vio::sleep(loop, 8ms);
          CHECK(root.drawer.edge() >= part - 60);
          for (int i = 0; i < 100 && root.drawer.edge() < 200; ++i)
            (void)co_await vio::sleep(loop, 4ms);
          co_await settle(loop);
          CHECK(root.open);
          CHECK(root.drawer.edge() == 200);
          CHECK(root.content.inside.laid_out().x == 0);
          CHECK(root.asked.empty());
        });
}

TEST_CASE("ui widgets: a drawer's edge is dragged to another width, within its limits")
{
  drawer_root_t root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&root, &seen](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          // The strip around the edge, the height of the panel.
          const auto strip = rect_sized(seen, 8, 300);
          CHECK(strip == vui::rect_t{196, 0, 8, 300});
          // Taken hold of two units right of the edge, it stays two units left of the pointer.
          drag(window, {202, 150}, {262, 150});
          co_await settle(loop);
          CHECK(root.width == 260);
          CHECK(root.open);
          CHECK(root.drawer.edge() == 260);
          CHECK(rect_sized(seen, 8, 300).x == 256);
          CHECK(rect_sized(seen, handle, handle).x == 268);
          CHECK(root.asked.back().source == &root.drawer);
          // Past either limit it stops there.
          drag(window, {260, 150}, {390, 150});
          co_await settle(loop);
          CHECK(root.width == 300);
          drag(window, {300, 150}, {20, 150});
          co_await settle(loop);
          CHECK(root.width == 100);
          CHECK(rect_sized(seen, 8, 300).x == 96);
          // Nothing of it reached what the panel covers.
          CHECK(root.under_presses == 0);
        });
}

TEST_CASE("ui widgets: a drawer takes the pointer over its panel, scrolls what is taller than it, and hands its content what the parent gives")
{
  drawer_root_t root;
  std::vector<seen_t> seen;
  drive(root, seen,
        [&root, &seen](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void>
        {
          // On the panel, beside what is in it: not a press on the box underneath, nor a wheel.
          click(window, {150, 250});
          wheel(window, {150, 250}, -1);
          co_await settle(loop);
          CHECK(root.under_presses == 0);
          CHECK(root.under_wheels == 0);
          CHECK_FALSE(root.under.hovered());
          // It fits, so the wheel moved nothing.
          CHECK(root.content.inside.laid_out().y == 0);
          // Outside the panel both are the box's.
          wheel(window, {350, 150}, -1);
          co_await settle(loop);
          CHECK(root.under_wheels == 1);
          CHECK(root.under.hovered());

          // The parent makes the content taller, and is rebuilt by the wheel that wakes it: new
          // props for the child, which reach it through the drawer's own.
          root.content_height = 500;
          wheel(window, {350, 150}, -1);
          co_await settle(loop);
          CHECK(root.under_wheels == 2);
          CHECK(root.content.props.height == 500);
          // All of it is laid out, and the panel shows what its height has room for.
          CHECK(root.content.inside.laid_out() == vui::rect_t{0, 0, 100, 500});
          CHECK(rect_of(seen, &root.content.inside) == vui::rect_t{0, 0, 100, 300});

          // Two lines towards the user bring what is below into view, 40 units a line; and it
          // stops where the content's end is at the panel's.
          wheel(window, {50, 250}, -2);
          co_await settle(loop);
          CHECK(root.content.inside.laid_out().y == -80);
          wheel(window, {50, 250}, -20);
          co_await settle(loop);
          CHECK(root.content.inside.laid_out().y == -200);
          wheel(window, {50, 250}, 100);
          co_await settle(loop);
          CHECK(root.content.inside.laid_out().y == 0);
          CHECK(root.under_wheels == 2);
        });
}
