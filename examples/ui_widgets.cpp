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

// The widgets (G46): a settings form of buttons, checkboxes and comboboxes. Every value lives here
// in the form and goes down to its widget as props; every change comes up as an event, which one
// behaviour applies. Tab moves between them, Space presses, the arrows work a combobox. Below the
// form, file dialogs (G81): the system's own, or with the box ticked the one the toolkit draws.

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include <vio/event_loop.h>
#include <vui/vui.h>
#include <vui/ui/ui.h>
#include <vui/ui/widgets.h>
#include <vio/operation/sleep.h>
#include <vio/run.h>

using namespace std::chrono_literals;

namespace
{
constexpr vui::color_t ink{0.92f, 0.92f, 0.95f, 1};
constexpr vui::color_t grey{0.6f, 0.6f, 0.65f, 1};
constexpr vui::color_t panel{0.16f, 0.16f, 0.19f, 1};

const std::vector<std::string> qualities{"Low", "Medium", "High", "Ultra"};
const std::vector<std::string> fruits{"Apple", "Banana", "Cherry", "Dragon fruit", "Elderberry", "Fig", "Grape"};
const std::vector<std::string> themes{"Follow the system", "Light", "Dark"};

struct form_t
{
  // The values.
  bool notify = true;
  bool autosave = false;
  bool advanced = false;
  bool beta = false;
  int quality = 2;
  int fruit = -1;
  int theme = 0;
  bool drawn_dialog = false;
  std::string status = "Nothing changed yet.";

  // The widgets that show them.
  vui::checkbox_t notify_box, autosave_box, advanced_box, beta_box;
  vui::combobox_t quality_box, fruit_box, theme_box;
  vui::button_t save, reset, remove;
  vui::checkbox_t drawn_box;
  vui::button_t open_file, open_files, save_as, choose_folder;

  static vui::node_t label(const char *text)
  {
    return vui::box_t{.size = {120, 0}, .color = {0, 0, 0, 0}, .align_x = vui::align_t::start, .children = {vui::text_t{.text = text, .size = 14, .color = grey}}};
  }
  static vui::node_t line(const char *text, vui::node_t control)
  {
    return vui::row_t{.gap = 12, .align = vui::align_t::center, .children = {label(text), std::move(control)}};
  }

  vui::node_t view() const
  {
    return vui::column_t{.gap = 16,
                         .padding = 24,
                         .children =
                           {
                             vui::text_t{.text = "vui: widgets", .size = 22, .color = ink},
                             vui::box_t{.color = panel,
                                        .radius = 10,
                                        .padding = 20,
                                        .align_x = vui::align_t::start,
                                        .children = {vui::column_t{.gap = 14,
                                                                   .children =
                                                                     {
                                                                       vui::mount(notify_box, {.label = "Notify me when a render finishes", .checked = notify}),
                                                                       vui::mount(autosave_box, {.label = "Save automatically", .checked = autosave}),
                                                                       vui::mount(advanced_box, {.label = "Show advanced settings", .checked = advanced}),
                                                                       vui::mount(beta_box, {.label = "Beta features (needs advanced)", .checked = beta, .enabled = advanced}),
                                                                       line("Quality", vui::mount(quality_box, {.options = qualities, .selected = quality})),
                                                                       line("Favourite fruit", vui::mount(fruit_box, {.options = fruits, .selected = fruit, .placeholder = "Pick one"})),
                                                                       line("Theme", vui::mount(theme_box, {.options = themes, .selected = theme, .enabled = advanced})),
                                                                     }}}},
                             vui::row_t{.gap = 10, .children = {vui::mount(save, {.label = "Save", .primary = true}), vui::mount(reset, {.label = "Reset"}), vui::mount(remove, {.label = "Delete", .enabled = advanced})}},
                             vui::box_t{.color = panel,
                                        .radius = 10,
                                        .padding = 20,
                                        .align_x = vui::align_t::start,
                                        .children = {vui::column_t{.gap = 14,
                                                                   .children = {vui::row_t{.gap = 10,
                                                                                           .children = {vui::mount(open_file, {.label = "Open..."}), vui::mount(open_files, {.label = "Open several..."}),
                                                                                                        vui::mount(save_as, {.label = "Save as..."}), vui::mount(choose_folder, {.label = "Choose a folder..."})}},
                                                                                vui::mount(drawn_box, {.label = "Draw the dialog in vui rather than asking the system", .checked = drawn_dialog})}}}},
                             vui::text_t{.text = status, .size = 14, .color = grey},
                           }};
  }

  // One dialog, in a behaviour of its own so the form keeps answering while it is open.
  vui::behaviour_t ask(vui::scope_t &scope, vui::file_dialog_t options)
  {
    auto paths = co_await vui::file_dialog(scope.window(), std::move(options), !drawn_dialog);
    if (!paths)
      status = "No dialog: " + paths.error().msg;
    else if (paths->empty())
      status = "Cancelled.";
    else
    {
      status = "Chose " + paths->front();
      if (paths->size() > 1)
        status += " and " + std::to_string(paths->size() - 1) + " more";
      status += ".";
    }
  }

  vui::behaviour_t watch_files(vui::scope_t &scope)
  {
    const std::vector<vui::file_filter_t> filters{{"Text files", {"*.txt", "*.md"}}, {"Images", {"*.png", "*.jpg", "*.jpeg"}}, {"Everything", {"*"}}};
    auto toggles = vui::subscribe<vui::toggle_event_t>(drawn_box.changed);
    auto presses = vui::subscribe<vui::press_event_t>(open_file.press, open_files.press, save_as.press, choose_folder.press);
    auto events = vui::merge(scope, toggles, presses);
    while (auto event = co_await events)
    {
      if (event->index() == 0)
      {
        drawn_dialog = std::get<0>(*event).checked;
        continue;
      }
      const auto *source = std::get<1>(*event).source;
      if (source == &open_file.press)
        scope.spawn(ask(scope, {.mode = vui::file_dialog_mode_t::open, .filters = filters}));
      else if (source == &open_files.press)
        scope.spawn(ask(scope, {.mode = vui::file_dialog_mode_t::open_multiple, .title = "Open several files", .filters = filters}));
      else if (source == &save_as.press)
        scope.spawn(ask(scope, {.mode = vui::file_dialog_mode_t::save, .name = "settings.txt", .filters = filters}));
      else
        scope.spawn(ask(scope, {.mode = vui::file_dialog_mode_t::folder}));
    }
  }

  vui::behaviour_t behave(vui::scope_t &scope)
  {
    scope.spawn(watch_files(scope));
    auto toggles = vui::subscribe<vui::toggle_event_t>(notify_box.changed, autosave_box.changed, advanced_box.changed, beta_box.changed);
    auto selections = vui::subscribe<vui::select_event_t>(quality_box.changed, fruit_box.changed, theme_box.changed);
    auto presses = vui::subscribe<vui::press_event_t>(save.press, reset.press, remove.press);
    auto events = vui::merge(scope, toggles, selections, presses);
    while (auto event = co_await events)
    {
      if (event->index() == 0)
      {
        const auto &toggle = std::get<0>(*event);
        if (toggle.source == &notify_box)
          notify = toggle.checked;
        else if (toggle.source == &autosave_box)
          autosave = toggle.checked;
        else if (toggle.source == &advanced_box)
          advanced = toggle.checked;
        else
          beta = toggle.checked;
        status = std::string(toggle.checked ? "Ticked " : "Unticked ") + toggle.source->props.label + ".";
      }
      else if (event->index() == 1)
      {
        const auto &selection = std::get<1>(*event);
        if (selection.source == &quality_box)
          quality = int(selection.index);
        else if (selection.source == &fruit_box)
          fruit = int(selection.index);
        else
          theme = int(selection.index);
        status = "Chose " + selection.source->props.options[selection.index] + ".";
      }
      else
      {
        const auto *source = std::get<2>(*event).source;
        if (source == &save.press)
          status = "Saved: quality " + qualities[std::size_t(quality)] + (notify ? ", notifying" : "") + (autosave ? ", autosaving" : "") + ".";
        else if (source == &reset.press)
        {
          notify = true;
          autosave = false;
          advanced = false;
          beta = false;
          quality = 2;
          fruit = -1;
          theme = 0;
          status = "Reset to the defaults.";
        }
        else
          status = "Deleted nothing; this is a demo.";
      }
    }
  }
};
} // namespace

int main(int argc, char **argv)
{
  const auto limit = std::chrono::milliseconds(argc > 1 ? std::atoi(argv[1]) : 0);
  return vio::run(
    [limit](vio::event_loop_t &loop) -> vio::task_t<int>
    {
      auto display = vui::display_t::open(loop);
      if (!display)
      {
        std::fprintf(stderr, "no display: %s\n", display.error().msg.c_str());
        co_return 1;
      }
      auto window = vui::window_t::create(*display, {.title = "vui: widgets", .size = {720, 960}});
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
      }(*window, limit);
      co_await vui::run(*window, form_t{});
      co_await std::move(closing);
      co_return 0;
    });
}
