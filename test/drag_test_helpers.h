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

// What a window reports of a drag, written down as it comes: for the tests of a drag among the
// program's own windows (G111), on every backend.

#ifndef VUI_DRAG_TEST_HELPERS_H
#define VUI_DRAG_TEST_HELPERS_H

#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <vio/task.h>
#include <vui/vui.h>

namespace drag_test
{
// What a window reported, in the order it did: "enter 50,50", "drop 60,60 move", "end move",
// "press", "release", "move 10,10", "key down", "key up".
struct heard_t
{
  std::vector<std::string> said;
  std::shared_ptr<const vui::drag_data_t> data;

  std::vector<std::string> take()
  {
    return std::exchange(said, {});
  }
};

inline std::string at(vui::point_t point)
{
  return std::to_string(static_cast<int>(point.x)) + "," + std::to_string(static_cast<int>(point.y));
}

inline vio::task_t<void> listen(vui::window_t &window, heard_t &heard)
{
  auto events = window.subscribe<vui::drop_event_t, vui::drag_end_event_t, vui::pointer_button_event_t, vui::pointer_move_event_t, vui::key_event_t>();
  while (auto event = co_await events)
  {
    if (const auto *drop = std::get_if<vui::drop_event_t>(&*event))
    {
      static constexpr const char *phases[] = {"enter", "over", "leave", "drop"};
      std::string line = phases[static_cast<int>(drop->phase)];
      if (drop->phase != vui::drop_phase_t::leave)
        line += " " + at(drop->position);
      if (drop->phase == vui::drop_phase_t::drop)
        line += drop->action == vui::drop_action_t::move ? " move" : " other";
      heard.said.push_back(line);
      heard.data = drop->data;
    }
    else if (const auto *end = std::get_if<vui::drag_end_event_t>(&*event))
      heard.said.push_back(end->action == vui::drop_action_t::move ? "end move" : end->action == vui::drop_action_t::none ? "end none" : "end other");
    else if (const auto *button = std::get_if<vui::pointer_button_event_t>(&*event))
      heard.said.push_back(button->pressed ? "press" : "release");
    else if (const auto *move = std::get_if<vui::pointer_move_event_t>(&*event))
      heard.said.push_back("move " + at(move->position));
    else if (const auto *key = std::get_if<vui::key_event_t>(&*event))
      heard.said.push_back(key->pressed ? "key down" : "key up");
  }
}

using lines_t = std::vector<std::string>;
} // namespace drag_test

#endif
