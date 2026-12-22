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

// Panels that leave their window (G111): four parts of a window, each mounted with dockable(),
// around a document mounted with dock_space().
//
// Drag a tab out and its panel is a window of its own, which goes with the pointer; let it go
// anywhere and it stays there. Drag it by its tab over the first window and squares show where
// it can go. Over the document there are four, one for each side: dropped on one, the panel
// stands on that side of the document, as large as it was, and the document has the rest. Over a
// panel, in the first window or in a floating one, there are five: the middle one puts it among
// that panel's tabs, the others beside it. Either way there is a divider to drag between the two.
// A home that holds nothing takes no room and shows nothing: beside the document is where a panel
// is dragged back to. A double click on a tab takes the panel out, and another takes it back to
// where it was last docked; closing a floating window sends home what it holds; "Reset layout"
// sends everything home.
//
// The two panels at the bottom have a look of their own (dock_style_t): tabs in the fixed-width
// font, bold, with a line under the one that is shown. The other two are drawn as the theme does.
//
// Each panel keeps running through all of it: the console's lines keep coming whether it is at
// home, in a tab nobody looks at, or in another window, and the counters keep their counts.
//
// `vui_ui_dock <ms>` closes by itself after that long. `--ui-test` drives the panels from code
// (out into windows and back, with a real renderer in each) and exits 0 when all of it held; a
// drag by the pointer is checked by test/test_ui_dock.cpp, where the pointer is the test's.

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <vio/event_loop.h>
#include <vio/operation/sleep.h>
#include <vio/run.h>
#include <vio/task.h>
#include <vui/ui/ui.h>
#include <vui/ui/widgets.h>
#include <vui/vui.h>

using namespace std::chrono_literals;

namespace
{
vui::node_t panel_body(std::vector<vui::node_t> rows, vui::extent_t size)
{
  const auto &t = vui::theme();
  return vui::box_t{.size = size,
                    .color = t.control_disabled,
                    .padding = 12,
                    .align_x = vui::align_t::start,
                    .align_y = vui::align_t::start,
                    .clip = true,
                    .children = {vui::column_t{.gap = 8, .children = std::move(rows)}}};
}

// How the tabs of the console and the notes are drawn, and the strip they stand in. What a style
// leaves unsaid is the theme's.
vui::dock_style_t log_tabs()
{
  vui::dock_style_t style;
  style.strip = {0.09f, 0.11f, 0.15f, 1};
  style.tab_shown = {0.15f, 0.19f, 0.27f, 1};
  style.tab_hovered = {0.12f, 0.15f, 0.21f, 1};
  style.text_shown = {0.78f, 0.89f, 1.0f, 1};
  style.font = vui::monospace_font();
  style.font_style = vui::font_style_t::bold;
  style.padding = {14, 6, 14, 6};
  style.line = {0.35f, 0.65f, 1.0f, 1};
  style.line_width = 2;
  return style;
}

// A list of names; a press picks one.
struct files_t
{
  std::vector<std::string> names{"main.cpp", "window.cpp", "layout.cpp", "renderer.cpp", "README.md"};
  std::vector<vui::input_source_t> rows = std::vector<vui::input_source_t>(5);
  std::size_t picked = 0;

  vui::node_t view() const
  {
    const auto &t = vui::theme();
    std::vector<vui::node_t> list;
    for (std::size_t i = 0; i < names.size(); ++i)
    {
      const bool on = i == picked;
      list.push_back(vui::box_t{.size = {180, 0},
                                .color = on ? t.selection : (rows[i].hovered() ? t.control_hovered : vui::color_t{0, 0, 0, 0}),
                                .radius = 4,
                                .events = rows[i],
                                .padding = {8, 4},
                                .align_x = vui::align_t::start,
                                .children = {vui::label(names[i])}});
    }
    return panel_body(std::move(list), {204, 200});
  }
  vui::behaviour_t behave(vui::scope_t &)
  {
    auto presses = vui::subscribe<vui::press_event_t>(rows);
    while (auto press = co_await presses)
      picked = std::size_t(press->source - rows.data());
  }
};

// Lines that keep coming: a behaviour that runs whether the panel is looked at or not.
struct console_t
{
  std::vector<std::string> lines;
  std::uint64_t ticks = 0;
  int started = 0;
  vui::window_t *window = nullptr;

  vui::node_t view() const
  {
    std::vector<vui::node_t> rows;
    const std::size_t from = lines.size() > 6 ? lines.size() - 6 : 0;
    for (std::size_t i = from; i < lines.size(); ++i)
      rows.push_back(vui::label({.text = lines[i], .monospace = true}));
    if (rows.empty())
      rows.push_back(vui::label({.text = "...", .muted = true}));
    return panel_body(std::move(rows), {300, 150});
  }
  vui::behaviour_t behave(vui::scope_t &scope)
  {
    ++started;
    auto beats = vui::every(scope, 400ms);
    while (co_await beats)
    {
      ++ticks;
      // Asked each time: the window is another one once the panel has been taken out.
      window = &scope.window();
      lines.push_back("[" + std::to_string(ticks) + "] still running");
      if (lines.size() > 64)
        lines.erase(lines.begin());
    }
  }
};

// A count the user makes, kept by the component wherever it is shown.
struct counter_t
{
  std::string what;
  int count = 0;
  vui::button_t more;

  vui::node_t view() const
  {
    return panel_body({vui::label(what + ": " + std::to_string(count)), vui::mount(more, {.label = "One more"})}, {204, 110});
  }
  vui::behaviour_t behave(vui::scope_t &)
  {
    auto presses = vui::subscribe<vui::press_event_t>(more.press);
    while (co_await presses)
      ++count;
  }
};

// What the panels are docked around. It is mounted as a dock space: it stays where it is, with no
// tab, and a panel dragged over it is shown a square for each of its sides.
struct document_t
{
  vui::node_t view() const
  {
    return vui::box_t{.color = vui::theme().field, .clip = true, .children = {vui::label({.text = "The document", .muted = true})}};
  }
};

struct app_t
{
  files_t files;
  document_t document;
  console_t console;
  counter_t inspector{.what = "Inspected"};
  counter_t notes{.what = "Notes"};
  vui::button_t reset;
  // Where the console's home is, for the test to find its tab.
  vui::input_source_t console_home;
  bool test = false;
  int *failures = nullptr;

  vui::node_t view() const
  {
    const auto &t = vui::theme();
    vui::row_t top{.gap = 12, .align = vui::align_t::center, .padding = {12, 8}};
    top.children.push_back(vui::label({.text = "Drag a tab out, onto another panel, or onto a side of the document.", .muted = true}));
    top.children.push_back(vui::spacer_t{.grow = 1});
    top.children.push_back(vui::mount(reset, {.label = "Reset layout"}));

    vui::row_t middle{.align = vui::align_t::stretch, .grow = 1};
    middle.children.push_back(vui::mount(files).dockable({.title = "Files"}));
    // The document has the room the panels leave, and shares it with the ones dropped on it.
    middle.children.push_back(vui::box_t{.color = {0, 0, 0, 0}, .grow = 1, .align_x = vui::align_t::stretch, .align_y = vui::align_t::stretch, .children = {vui::mount(document).dock_space()}});
    middle.children.push_back(vui::mount(inspector).dockable({.title = "Inspector"}));

    vui::row_t bottom{.align = vui::align_t::stretch};
    bottom.children.push_back(
      vui::box_t{.color = {0, 0, 0, 0}, .events = console_home, .grow = 1, .align_x = vui::align_t::stretch, .align_y = vui::align_t::stretch, .children = {vui::mount(console).dockable({.title = "Console", .style = log_tabs()})}});
    bottom.children.push_back(vui::mount(notes).dockable({.title = "Notes", .style = log_tabs()}));

    return vui::column_t{.align = vui::align_t::stretch, .children = {std::move(top), std::move(middle), std::move(bottom)}};
  }

  vui::behaviour_t behave(vui::scope_t &scope)
  {
    if (test)
      scope.spawn(run_test(scope));
    auto presses = vui::subscribe<vui::press_event_t>(reset.press);
    while (co_await presses)
    {
      vui::redock(scope, files);
      vui::redock(scope, inspector);
      vui::redock(scope, console);
      vui::redock(scope, notes);
    }
  }

  // ---- --ui-test

  void check(bool held, const char *what)
  {
    std::printf("%s: %s\n", held ? "ok" : "FAILED", what);
    if (!held)
      ++*failures;
  }

  vui::behaviour_t run_test(vui::scope_t &scope)
  {
    auto &window = scope.window();
    const auto pause = [&](std::chrono::milliseconds time) { return vio::sleep(scope.loop(), time); };
    (void)co_await pause(600ms);
    check(vui::docked(scope, console) == vui::docked_t::home, "the console starts at home");
    check(vui::docked(scope, reset) == vui::docked_t::none, "a component that is no panel is none");

    // A double click on the console's tab, through the window's own input: out it goes.
    const auto home = console_home.bounds();
    const auto unit = scope.to_logical({1, 1});
    const vui::point_t tab{(home.x + 14.0) / unit.x, (home.y + 9.0) / unit.y};
    window.impl()->on_input(vui::pointer_move_event_t{tab});
    (void)co_await pause(100ms);
    for (int i = 0; i < 2; ++i)
    {
      window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, true, tab});
      window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, false, tab});
      (void)co_await pause(60ms);
    }
    (void)co_await pause(1200ms);
    check(vui::docked(scope, console) == vui::docked_t::floating, "a double click on its tab floats the console");
    const auto ticks = console.ticks;
    (void)co_await pause(1000ms);
    check(console.ticks > ticks, "the console keeps running in its own window");
    check(console.window && console.window != &window, "and its scope is in that window now");
    check(console.started == 1, "without having been started again");

    vui::redock(scope, console);
    (void)co_await pause(600ms);
    check(vui::docked(scope, console) == vui::docked_t::home, "sent home, the console is home");
    (void)co_await pause(600ms);
    check(console.window == &window, "and in the first window again");

    // From code: two panels out at once, one put back, the other left for the window's close.
    check(vui::undock(scope, files), "the files panel is taken out from code");
    check(vui::undock(scope, notes), "and the notes");
    (void)co_await pause(1000ms);
    check(vui::docked(scope, files) == vui::docked_t::floating, "the files panel floats");
    check(!vui::undock(scope, files), "a panel that floats is not taken out again");
    vui::redock(scope, files);
    (void)co_await pause(500ms);
    check(vui::docked(scope, files) == vui::docked_t::home, "and is home again");
    check(vui::docked(scope, notes) == vui::docked_t::floating, "while the notes still float");
    check(console.started == 1, "the console ran through all of it");
    window.close();
  }
};
} // namespace

int main(int argc, char **argv)
{
  bool test = false;
  int limit_ms = 0;
  for (int i = 1; i < argc; ++i)
  {
    if (std::strcmp(argv[i], "--ui-test") == 0)
      test = true;
    else
      limit_ms = std::atoi(argv[i]);
  }
  int failures = 0;
  const int code = vio::run(
    [&](vio::event_loop_t &loop) -> vio::task_t<int>
    {
      auto display = vui::display_t::open(loop);
      if (!display)
      {
        std::fprintf(stderr, "no display: %s\n", display.error().msg.c_str());
        co_return 1;
      }
      auto window = vui::window_t::create(*display, {.title = "vui: dockable panels", .size = {1080, 720}});
      if (!window)
        co_return 1;
      auto closing = [](vui::window_t &window, std::chrono::milliseconds limit) -> vio::task_t<void>
      {
        auto requests = window.subscribe<vui::close_request_t>();
        if (limit.count() > 0)
          (void)co_await vio::sleep(*window.impl()->display.loop, limit);
        else
          co_await requests;
        window.close();
      }(*window, std::chrono::milliseconds(test ? 30000 : limit_ms));
      app_t app;
      app.test = test;
      app.failures = &failures;
      co_await vui::run(*window, app);
      co_await std::move(closing);
      co_return 0;
    });
  if (code != 0)
    return code;
  return failures == 0 ? 0 : 1;
}
