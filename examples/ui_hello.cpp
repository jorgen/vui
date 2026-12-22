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

// The smallest program with a component in it: two boxes to press and a count. It is the program
// the documentation starts from (docs/start.md), so it has nothing that is not needed.

#include <string>

#include <vio/run.h>
#include <vui/ui/ui.h>
#include <vui/vui.h>

namespace ui = vui::ui;

constexpr ui::color_t red{0.85f, 0.25f, 0.25f, 1};
constexpr ui::color_t dark_red{0.55f, 0.12f, 0.12f, 1};
constexpr ui::color_t green{0.25f, 0.75f, 0.35f, 1};
constexpr ui::color_t dark_green{0.12f, 0.45f, 0.2f, 1};

struct counter_t
{
  int count = 0;
  ui::input_source_t inc, dec;

  ui::node_t view() const
  {
    return ui::row_t{.gap = 8,
                     .align = ui::align_t::center,
                     .padding = 16,
                     .children = {
                       ui::box_t{.size = {60, 60}, .color = dec.held() ? dark_red : red, .radius = 8, .events = dec},
                       ui::box_t{.size = {60, 60}, .color = inc.held() ? dark_green : green, .radius = 8, .events = inc},
                       ui::text_t{.text = "count: " + std::to_string(count), .size = 16},
                     }};
  }

  ui::behaviour_t behave(ui::scope_t &)
  {
    auto presses = ui::subscribe<ui::press_event_t>(inc, dec);
    while (auto press = co_await presses)
      count += press->source == &inc ? 1 : -1;
  }
};

int main()
{
  return vio::run([](vio::event_loop_t &loop) -> vio::task_t<int> {
    auto display = vui::display_t::open(loop);
    if (!display)
      co_return 1;
    auto window = vui::window_t::create(*display, {.title = "hello", .size = {480, 200}});
    if (!window)
      co_return 1;
    auto closing = [](vui::window_t &window) -> vio::task_t<void> {
      auto requests = window.subscribe<vui::close_request_t>();
      co_await requests;
      window.close();
    }(*window);
    co_await ui::run(*window, counter_t{});
    co_await std::move(closing);
    co_return 0;
  });
}
