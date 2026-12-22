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

// G81: the file dialog the toolkit draws, and vui::file_dialog falling back to it.

#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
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
namespace fs = std::filesystem;

namespace
{
constexpr int row_height = 26;

std::string utf8(const fs::path &path)
{
  const auto text = path.u8string();
  return std::string(text.begin(), text.end());
}

// A UTF-8 path as the picker gives one, as a path: std::filesystem::u8path without its deprecation.
fs::path to_path(std::string_view text)
{
  return fs::path(std::u8string(text.begin(), text.end()));
}

// A folder of its own for each test, filled with `files` (empty files) and `folders`.
struct tree_t
{
  fs::path root;

  tree_t(const char *name, std::vector<std::string> files, std::vector<std::string> folders)
    : root(fs::temp_directory_path() / name)
  {
    fs::remove_all(root);
    fs::create_directories(root);
    for (const auto &folder : folders)
      fs::create_directories(root / folder);
    for (const auto &file : files)
      std::ofstream(root / file) << file;
  }
  ~tree_t()
  {
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }
  [[nodiscard]] std::string path(const std::string &name = {}) const
  {
    return utf8(name.empty() ? root : root / name);
  }
};

struct picker_root_t
{
  vui::file_dialog_t options;
  vui::file_picker_t picker;
  std::optional<std::vector<std::string>> answer;
  int answers = 0;

  vui::node_t view() const
  {
    return vui::box_t{.color = {0, 0, 0, 0}, .align_x = vui::align_t::stretch, .align_y = vui::align_t::stretch, .children = {vui::mount(picker, options)}};
  }
  vui::behaviour_t behave(vui::scope_t &)
  {
    auto chosen = vui::subscribe<vui::file_chosen_event_t>(picker.chosen);
    while (auto event = co_await chosen)
    {
      answer = event->paths;
      ++answers;
    }
  }
};

struct seen_t
{
  vui::rect_t rect;
  const vui::input_source_t *source = nullptr;
};

using act_t = std::function<vio::task_t<void>(vio::event_loop_t &, vui::window_t &, const std::vector<seen_t> &)>;

void drive(picker_root_t &root, act_t act)
{
  vio::event_loop_t loop;
  std::vector<seen_t> seen;
  run_gui_test(loop, [](vio::event_loop_t &loop, picker_root_t &root, std::vector<seen_t> &seen, act_t act) -> vio::task_t<void> {
    vui::display_config_t display_config;
    display_config.backend = "null";
    display_config.frame_interval_ns = std::chrono::nanoseconds(2ms).count();
    auto display = vui::display_t::open(loop, display_config);
    REQUIRE(display.has_value());
    {
      auto window = vui::window_t::create(*display, {.size = {640, 420}});
      vui::run_config_t config;
      config.on_layout = [&seen](std::span<const vui::draw_item_t> items) {
        seen.clear();
        for (const auto &item : items)
          seen.push_back({item.rect, item.box->events.source});
      };
      auto running = vui::run(*window, root, std::move(config));
      (void)co_await vio::sleep(loop, 60ms);
      co_await act(loop, *window, seen);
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

vui::rect_t rect_of(const std::vector<seen_t> &seen, const vui::input_source_t *source)
{
  for (const auto &s : seen)
  {
    if (s.source == source)
      return s.rect;
  }
  return {};
}

vui::point_t centre(const vui::rect_t &r)
{
  return {r.x + r.width / 2.0, r.y + r.height / 2.0};
}

// The middle of row `row` of the picker's list.
vui::point_t row_point(const std::vector<seen_t> &seen, const vui::file_picker_t &picker, int row)
{
  const auto list = rect_of(seen, &picker.list());
  return {list.x + 40.0, list.y + 1.0 + row * row_height + row_height / 2.0};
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

std::vector<std::string> names(const vui::file_picker_t &picker)
{
  std::vector<std::string> out;
  for (const auto &entry : picker.entries())
    out.push_back(entry.name);
  return out;
}
} // namespace

TEST_CASE("ui file picker: folders first, by name without case, hidden names left out, files narrowed by the filter")
{
  tree_t tree("vui_picker_list", {"b.txt", "A.png", ".hidden", "c.TXT"}, {"beta", "Alpha"});
  picker_root_t root{.options = {.mode = vui::file_dialog_mode_t::open, .folder = tree.path(), .filters = {{"Text", {"*.txt"}}, {"Everything", {"*"}}}}};
  drive(root, [&](vio::event_loop_t &, vui::window_t &, const std::vector<seen_t> &) -> vio::task_t<void> {
    CHECK(fs::equivalent(to_path(root.picker.folder()), tree.root));
    CHECK(names(root.picker) == std::vector<std::string>{"Alpha", "beta", "b.txt", "c.TXT"});
    co_return;
  });
}

TEST_CASE("ui file picker: a double click enters a folder, Backspace comes back to it, and a double click on a file answers")
{
  tree_t tree("vui_picker_walk", {"top.txt", "inner/deep.txt"}, {"inner"});
  picker_root_t root{.options = {.mode = vui::file_dialog_mode_t::open, .folder = tree.path()}};
  drive(root, [&](vio::event_loop_t &loop, vui::window_t &window, const std::vector<seen_t> &seen) -> vio::task_t<void> {
    REQUIRE(names(root.picker) == std::vector<std::string>{"inner", "top.txt"});
    const auto at = row_point(seen, root.picker, 0);
    click(window, at);
    click(window, at);
    co_await settle(loop);
    CHECK(fs::equivalent(to_path(root.picker.folder()), tree.root / "inner"));
    CHECK(names(root.picker) == std::vector<std::string>{"deep.txt"});

    key(window, vui::key_t::backspace);
    co_await settle(loop);
    CHECK(fs::equivalent(to_path(root.picker.folder()), tree.root));

    const auto file = row_point(seen, root.picker, 1);
    click(window, file);
    click(window, file);
    co_await settle(loop);
    REQUIRE(root.answer.has_value());
    REQUIRE(root.answer->size() == 1);
    CHECK(fs::equivalent(to_path(root.answer->front()), tree.root / "top.txt"));
  });
}

TEST_CASE("ui file picker: open_multiple adds rows with Ctrl and answers with every file picked, in list order")
{
  tree_t tree("vui_picker_multiple", {"a.txt", "b.txt", "c.txt"}, {});
  picker_root_t root{.options = {.mode = vui::file_dialog_mode_t::open_multiple, .folder = tree.path()}};
  drive(root, [&](vio::event_loop_t &loop, vui::window_t &window, const std::vector<seen_t> &seen) -> vio::task_t<void> {
    click(window, row_point(seen, root.picker, 2));
    co_await settle(loop);
    click(window, row_point(seen, root.picker, 0), vui::modifier_t::control);
    co_await settle(loop);
    click(window, centre(rect_of(seen, &root.picker.accept_button())));
    co_await settle(loop);
    REQUIRE(root.answer.has_value());
    REQUIRE(root.answer->size() == 2);
    CHECK(fs::equivalent(to_path((*root.answer)[0]), tree.root / "a.txt"));
    CHECK(fs::equivalent(to_path((*root.answer)[1]), tree.root / "c.txt"));
  });
}

TEST_CASE("ui file picker: the keyboard walks the list and Enter opens the file it is on")
{
  tree_t tree("vui_picker_keys", {"one.txt", "two.txt", "three.txt"}, {});
  picker_root_t root{.options = {.mode = vui::file_dialog_mode_t::open, .folder = tree.path()}};
  drive(root, [&](vio::event_loop_t &loop, vui::window_t &window, const std::vector<seen_t> &) -> vio::task_t<void> {
    // one, three, two: Down twice from nothing lands on the second row.
    key(window, vui::key_t::down);
    key(window, vui::key_t::down);
    key(window, vui::key_t::enter);
    co_await settle(loop);
    REQUIRE(root.answer.has_value());
    REQUIRE(root.answer->size() == 1);
    CHECK(fs::equivalent(to_path(root.answer->front()), tree.root / "three.txt"));
  });
}

TEST_CASE("ui file picker: a save adds the filter's extension, and asks again before it answers with a file that is there")
{
  tree_t tree("vui_picker_save", {"taken.txt"}, {});
  picker_root_t root{.options = {.mode = vui::file_dialog_mode_t::save, .folder = tree.path(), .name = "fresh", .filters = {{"Text", {"*.txt"}}}}};
  drive(root, [&](vio::event_loop_t &loop, vui::window_t &window, const std::vector<seen_t> &) -> vio::task_t<void> {
    // The name is focused, its whole stem selected: Enter saves it as it is.
    key(window, vui::key_t::enter);
    co_await settle(loop);
    REQUIRE(root.answer.has_value());
    REQUIRE(root.answer->size() == 1);
    CHECK(to_path(root.answer->front()) == tree.root / "fresh.txt");
  });

  // A file that is there: the first press only says so.

  picker_root_t again{.options = {.mode = vui::file_dialog_mode_t::save, .folder = tree.path(), .name = "taken.txt"}};
  drive(again, [&](vio::event_loop_t &loop, vui::window_t &window, const std::vector<seen_t> &seen) -> vio::task_t<void> {
    click(window, centre(rect_of(seen, &again.picker.accept_button())));
    co_await settle(loop);
    CHECK_FALSE(again.answer.has_value());
    click(window, centre(rect_of(seen, &again.picker.accept_button())));
    co_await settle(loop);
    REQUIRE(again.answer.has_value());
    REQUIRE(again.answer->size() == 1);
    CHECK(fs::equivalent(to_path(again.answer->front()), tree.root / "taken.txt"));
  });
}

TEST_CASE("ui file picker: Escape cancels, which answers with no paths, and only once")
{
  tree_t tree("vui_picker_escape", {"x.txt"}, {});
  picker_root_t root{.options = {.mode = vui::file_dialog_mode_t::open, .folder = tree.path()}};
  drive(root, [&](vio::event_loop_t &loop, vui::window_t &window, const std::vector<seen_t> &) -> vio::task_t<void> {
    key(window, vui::key_t::escape);
    key(window, vui::key_t::escape);
    co_await settle(loop);
    REQUIRE(root.answer.has_value());
    CHECK(root.answer->empty());
    CHECK(root.answers == 1);
  });
}

TEST_CASE("ui file picker: a folder dialog lists only folders and answers with the folder shown")
{
  tree_t tree("vui_picker_folder", {"file.txt"}, {"sub"});
  picker_root_t root{.options = {.mode = vui::file_dialog_mode_t::folder, .folder = tree.path()}};
  drive(root, [&](vio::event_loop_t &loop, vui::window_t &window, const std::vector<seen_t> &seen) -> vio::task_t<void> {
    CHECK(names(root.picker) == std::vector<std::string>{"sub"});
    click(window, centre(rect_of(seen, &root.picker.accept_button())));
    co_await settle(loop);
    REQUIRE(root.answer.has_value());
    REQUIRE(root.answer->size() == 1);
    CHECK(fs::equivalent(to_path(root.answer->front()), tree.root));
  });
}

TEST_CASE("vui::file_dialog draws its own where the window system has none, and closing the parent cancels it")
{
  vio::event_loop_t loop;
  std::optional<std::expected<std::vector<std::string>, vio::error_t>> answer;
  std::size_t windows_while_open = 0;
  run_gui_test(loop, [](vio::event_loop_t &loop, auto &answer, std::size_t &windows_while_open) -> vio::task_t<void> {
    vui::display_config_t display_config;
    display_config.backend = "null";
    display_config.frame_interval_ns = std::chrono::nanoseconds(2ms).count();
    auto display = vui::display_t::open(loop, display_config);
    REQUIRE(display.has_value());
    {
      auto parent = vui::window_t::create(*display);
      REQUIRE(parent.has_value());
      auto asking = vui::file_dialog(*parent, {.mode = vui::file_dialog_mode_t::open});
      (void)co_await vio::sleep(loop, 60ms);
      windows_while_open = display->impl()->windows;
      parent->close();
      answer = co_await std::move(asking);
      // The drawn dialog's window went with it.
      CHECK(display->impl()->windows == 0);
    }
    loop.stop();
  }(loop, answer, windows_while_open));
  CHECK(windows_while_open == 2);
  REQUIRE(answer.has_value());
  REQUIRE_FALSE(answer->has_value());
  CHECK(answer->error().code == vio::errc::canceled);
}
