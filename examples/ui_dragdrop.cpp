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

// Everything drag and drop can do in the toolkit, one panel each (G70, G72, G91, G95):
//
// - chips of text to drag onto zones that take copy only, move only, link only, an answer picked by
//   the keys (Ctrl copy, Shift move, both link) with a copy-only zone nested inside it, and one that
//   takes a drop only on its left half. A move takes the chip off the tray; a copy leaves it.
// - a list reordered by dragging its rows, with a marker where the row would go;
// - files: paths dropped from the file manager, and three files of our own to drag out;
// - text dragged out to other programs, and dropped in from them;
// - chips in a clipped, scrolled tray, which start their drag on the press itself;
// - a log of every drag event, the frames between a drop and the frame that showed it, and a
//   marker the program draws under the pointer while a drag is over the window.
//
//   vui_ui_dragdrop [milliseconds] [--carried] [--two] [--print]
//
// --carried turns run_config_t::system_drag off, so the toolkit carries drags inside the window;
// --two opens a second window on the same state, to drag between windows of one program; --print
// writes the log to stdout too.
//
// `--ui-test` drives the sample through its window's input queue (system_drag off) and checks what
// the drops did. `--real-drag-test`, Windows only and never in ctest, moves the real mouse with
// SendInput to drag between the sample's two windows through OLE, and checks the log.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <vio/event_loop.h>
#include <vui/vui.h>
#include <vui/ui/ui.h>
#include <vio/operation/sleep.h>
#include <vio/run.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace std::chrono_literals;
using vui::drop_action_t;

namespace
{
constexpr vui::color_t ink{0.92f, 0.92f, 0.95f, 1};
constexpr vui::color_t grey{0.6f, 0.6f, 0.65f, 1};
constexpr vui::color_t panel{0.16f, 0.16f, 0.19f, 1};
constexpr vui::color_t zone_idle{0.22f, 0.22f, 0.27f, 1};
constexpr vui::color_t zone_yes{0.18f, 0.42f, 0.25f, 1};
constexpr vui::color_t zone_no{0.45f, 0.18f, 0.18f, 1};
constexpr vui::color_t chip_color{0.25f, 0.4f, 0.65f, 1};
constexpr vui::color_t clear{0, 0, 0, 0};

constexpr drop_action_t all_actions = drop_action_t::copy | drop_action_t::move | drop_action_t::link;
constexpr int chip_count = 8;
constexpr int row_count = 6;
constexpr int file_count = 3;
constexpr int scrolled_count = 10;
constexpr float row_h = 26;

std::string actions(drop_action_t set)
{
  if (set == drop_action_t::none)
    return "none";
  std::string out;
  for (auto [action, name] : {std::pair{drop_action_t::copy, "copy"}, std::pair{drop_action_t::move, "move"}, std::pair{drop_action_t::link, "link"}})
  {
    if (vui::has(set, action))
      out += (out.empty() ? "" : "|") + std::string(name);
  }
  return out;
}

std::string mods(vui::modifier_t m)
{
  std::string out;
  if (vui::has(m, vui::modifier_t::control))
    out += "ctrl+";
  if (vui::has(m, vui::modifier_t::shift))
    out += "shift+";
  if (vui::has(m, vui::modifier_t::alt))
    out += "alt+";
  return out.empty() ? "-" : out.substr(0, out.size() - 1);
}

const char *phase_name(vui::drop_phase_t phase)
{
  switch (phase)
  {
  case vui::drop_phase_t::enter: return "enter";
  case vui::drop_phase_t::over: return "over";
  case vui::drop_phase_t::leave: return "leave";
  default: return "drop";
  }
}

std::string fixed(double value, int decimals)
{
  char text[32];
  std::snprintf(text, sizeof text, "%.*f", decimals, value);
  return text;
}

// The drop zones. Their names are what the log and the tests look for.
enum zone_t
{
  zone_copy,
  zone_move,
  zone_link,
  zone_keys,
  zone_inner,
  zone_half,
  zone_list,
  zone_files,
  zone_text,
  zone_count
};
const char *const zone_names[zone_count] = {"copy", "move", "link", "keys", "inner", "half", "list", "files", "text"};

// One line of the log. Fields are kept apart so the tests can check them, as well as read them.
struct log_entry_t
{
  double t = 0; // seconds since the start
  int window = 0;
  std::string where; // a zone name, or "source"
  std::string what;  // enter, over, leave, drop, start, end
  drop_action_t allowed = drop_action_t::none;
  drop_action_t answer = drop_action_t::none; // what the zone answered, or a drop's / end's action
  vui::modifier_t modifiers = vui::modifier_t::none;
  vui::point_t position;
  bool from_here = false;
  std::string data;
};

// What is being dragged from this program, so a drop can tell its own chip from text that only
// looks the same: the toolkit carries files and text, never an object (G95).
struct flight_t
{
  enum kind_t
  {
    chip,
    row,
    file,
    sentence,
    scrolled
  } kind = chip;
  int index = 0;
  int window = 0;
  std::string text;
  bool reordered = false; // the list took the row itself
};

// Latency of what follows the drag: from an event's arrival to the end of the frame that drew it.
struct lag_t
{
  int count = 0;
  double total_ms = 0;
  double max_ms = 0;
  void add(double ms)
  {
    ++count;
    total_ms += ms;
    max_ms = std::max(max_ms, ms);
  }
  [[nodiscard]] std::string text() const
  {
    if (count == 0)
      return "-";
    return fixed(total_ms / count, 1) + " ms avg, " + fixed(max_ms, 1) + " max (" + std::to_string(count) + ")";
  }
};

// State shared by both windows: what the chips, zones, list and files hold, and the log.
struct model_t
{
  std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
  bool print = false;
  bool carried = false;

  std::array<std::string, chip_count> chip_labels{"Apple", "Banana", "Cherry", "Damson", "Elder", "Fig", "Grape", "Hazel"};
  std::vector<int> tray{0, 1, 2, 3, 4, 5, 6, 7};
  std::array<std::vector<std::string>, zone_count> held;
  std::array<std::string, zone_count> last;
  std::vector<std::string> rows{"one", "two", "three", "four", "five", "six"};
  std::filesystem::path folder;
  std::array<std::string, file_count> files;
  std::string sentence = "Drag this sentence to another program";
  std::optional<flight_t> flight;

  mutable std::mutex log_mutex; // the real-drag test reads the log from its own thread
  std::vector<log_entry_t> log;

  // Per window: its scope (to rebuild it from the other), frames drawn, the marker, the lag.
  std::array<vui::scope_t *, 2> scopes{};
  std::array<std::uint64_t, 2> frames{};
  std::array<std::optional<vui::point_t>, 2> marker;
  std::array<std::optional<std::pair<std::uint64_t, std::chrono::steady_clock::time_point>>, 2> drop_pending;
  std::array<std::optional<std::chrono::steady_clock::time_point>, 2> marker_pending;
  int last_drop_frames = -1;
  double last_drop_ms = 0;
  lag_t marker_lag;
  lag_t drop_lag;

  double now() const
  {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  }

  void add(log_entry_t entry)
  {
    entry.t = now();
    if (print)
    {
      std::printf("%8.3f w%d %-6s %-5s pos=%.0f,%.0f mods=%s allowed=%s answer=%s%s %s\n", entry.t, entry.window, entry.where.c_str(), entry.what.c_str(), entry.position.x, entry.position.y, mods(entry.modifiers).c_str(),
                  actions(entry.allowed).c_str(), actions(entry.answer).c_str(), entry.from_here ? " here" : "", entry.data.c_str());
      std::fflush(stdout);
    }
    std::lock_guard lock(log_mutex);
    log.push_back(std::move(entry));
  }

  // The other window shows the same state, so it is rebuilt too.
  void changed()
  {
    for (auto *scope : scopes)
    {
      if (scope)
        scope->invalidate();
    }
  }

  void make_files()
  {
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    for (int i = 0; i < file_count; ++i)
    {
      const auto path = folder / ("vui dragdrop " + std::to_string(i + 1) + ".txt");
      std::ofstream(path, std::ios::binary) << "File " << (i + 1) << " from vui_ui_dragdrop.\n";
      const auto utf8 = path.u8string();
      files[std::size_t(i)] = std::string(utf8.begin(), utf8.end());
    }
  }
};

std::filesystem::path from_utf8(const std::string &text)
{
  return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

std::string summary(const std::shared_ptr<const vui::drag_data_t> &data)
{
  if (!data)
    return "(no data yet)";
  std::string out;
  if (!data->paths.empty())
    out += std::to_string(data->paths.size()) + " path" + (data->paths.size() == 1 ? "" : "s");
  if (!data->text.empty())
    out += (out.empty() ? "" : ", ") + std::string("\"") + data->text.substr(0, 40) + "\"";
  return out.empty() ? "(empty)" : out;
}

// Windows' convention for a target that lets the keys choose: Ctrl copies, Shift moves, both link,
// and nothing held moves where that is allowed. The toolkit leaves this to the program (G95).
drop_action_t by_keys(vui::modifier_t m, drop_action_t allowed)
{
  const bool control = vui::has(m, vui::modifier_t::control);
  const bool shift = vui::has(m, vui::modifier_t::shift);
  drop_action_t wanted = drop_action_t::move;
  if (control && shift)
    wanted = drop_action_t::link;
  else if (control)
    wanted = drop_action_t::copy;
  else if (shift)
    wanted = drop_action_t::move;
  else if (!vui::has(allowed, drop_action_t::move))
    wanted = drop_action_t::copy;
  return vui::has(allowed, wanted) ? wanted : drop_action_t::none;
}

struct dragdrop_t
{
  model_t *model = nullptr;
  int index = 0; // which window

  std::array<vui::input_source_t, chip_count> chips;
  std::array<vui::input_source_t, row_count> row_press;
  std::array<vui::input_source_t, file_count> file_press;
  std::array<vui::input_source_t, scrolled_count> scrolled_press;
  vui::input_source_t sentence_press;
  vui::input_source_t scroller;
  std::array<vui::input_source_t, zone_count> zones;
  vui::input_source_t reset_press;

  // What each zone answered last, for its colour; where the list's marker is.
  std::array<std::optional<drop_action_t>, zone_count> answering;
  int insert_at = -1;
  float scroll = 0;

  // ---- view

  static vui::node_t heading(const std::string &text)
  {
    return vui::text_t{.text = text, .size = 15, .color = ink};
  }
  static vui::node_t note(const std::string &text)
  {
    return vui::text_t{.text = text, .size = 12, .color = grey};
  }
  static vui::node_t section(const std::string &title, vui::node_t body, int width = 0)
  {
    return vui::box_t{.size = {width, 0},
                      .color = panel,
                      .radius = 8,
                      .padding = 10,
                      .align_x = vui::align_t::start,
                      .align_y = vui::align_t::start,
                      .children = {vui::column_t{.gap = 6, .children = {heading(title), std::move(body)}}}};
  }

  static vui::node_t chip(const std::string &label, const vui::input_source_t &press, bool held)
  {
    return vui::box_t{.size = {0, 24},
                      .color = held ? vui::color_t{0.35f, 0.5f, 0.8f, 1} : chip_color,
                      .radius = 12,
                      .events = press,
                      .cursor = vui::cursor_t::hand,
                      .padding = {10, 0},
                      .children = {vui::text_t{.text = label, .size = 13, .color = ink}}};
  }

  vui::color_t zone_color(int zone) const
  {
    if (!answering[std::size_t(zone)])
      return zone_idle;
    return *answering[std::size_t(zone)] == drop_action_t::none ? zone_no : zone_yes;
  }

  vui::node_t zone(int z, const std::string &caption, int width, int height, std::vector<vui::node_t> extra = {}) const
  {
    std::vector<vui::node_t> lines{vui::text_t{.text = caption, .size = 13, .color = ink}};
    const auto &held = model->held[std::size_t(z)];
    std::string contents;
    for (std::size_t i = held.size() > 4 ? held.size() - 4 : 0; i < held.size(); ++i)
      contents += (contents.empty() ? "" : ", ") + held[i];
    lines.push_back(note(contents.empty() ? "(empty)" : contents));
    lines.push_back(note(model->last[std::size_t(z)]));
    for (auto &node : extra)
      lines.push_back(std::move(node));
    return vui::box_t{.size = {width, height},
                      .color = zone_color(z),
                      .radius = 6,
                      .border_width = 1,
                      .border_color = {0.4f, 0.4f, 0.5f, 1},
                      .events = zones[std::size_t(z)],
                      .padding = 8,
                      .align_x = vui::align_t::start,
                      .align_y = vui::align_t::start,
                      .clip = true,
                      .children = {vui::column_t{.gap = 3, .children = std::move(lines)}}};
  }

  vui::node_t chips_panel() const
  {
    std::vector<vui::node_t> items;
    for (int id : model->tray)
      items.push_back(chip(model->chip_labels[std::size_t(id)], chips[std::size_t(id)], chips[std::size_t(id)].held()));
    if (items.empty())
      items.push_back(note("(all moved away)"));
    return section("Chips", vui::column_t{.gap = 6, .children = {vui::grid_t{.columns = 2, .gap_x = 6, .gap_y = 6, .children = std::move(items)}, note("Drag onto a zone. Allowed: copy|move|link."), vui::box_t{.size = {0, 24}, .color = zone_idle, .radius = 4, .events = reset_press, .padding = {8, 0}, .children = {note("Reset everything")}}}}, 210);
  }

  vui::node_t zones_panel() const
  {
    // The keys zone holds a copy-only zone of its own: the topmost one under the pointer takes a drop.
    auto inner = zone(zone_inner, "inner: copy only", 150, 64);
    return section("Drop zones",
                   vui::column_t{.gap = 6,
                                 .children = {vui::row_t{.gap = 6, .children = {zone(zone_copy, "copy only", 130, 80), zone(zone_move, "move only", 130, 80), zone(zone_link, "link only", 130, 80)}},
                                              vui::row_t{.gap = 6, .children = {zone(zone_keys, "keys: ctrl copy, shift move", 200, 150, {std::move(inner)}), zone(zone_half, "half: only the left half takes it", 202, 150)}}}},
                   420);
  }

  vui::node_t list_panel() const
  {
    std::vector<vui::node_t> rows;
    for (int i = 0; i < row_count; ++i)
    {
      const bool marker_here = insert_at == i;
      rows.push_back(vui::box_t{.size = {150, 2}, .color = marker_here ? vui::color_t{1, 0.8f, 0.2f, 1} : clear});
      rows.push_back(vui::box_t{.size = {150, int(row_h) - 2},
                                .color = row_press[std::size_t(i)].held() ? vui::color_t{0.3f, 0.3f, 0.4f, 1} : vui::color_t{0.24f, 0.24f, 0.3f, 1},
                                .radius = 3,
                                .events = row_press[std::size_t(i)],
                                .padding = {8, 0},
                                .align_x = vui::align_t::start,
                                .children = {vui::text_t{.text = model->rows[std::size_t(i)], .size = 13, .color = ink}}});
    }
    rows.push_back(vui::box_t{.size = {150, 2}, .color = insert_at == row_count ? vui::color_t{1, 0.8f, 0.2f, 1} : clear});
    return section("Reorder", vui::column_t{.gap = 4, .children = {vui::box_t{.color = answering[zone_list] ? zone_idle : clear, .events = zones[zone_list], .children = {vui::column_t{.children = std::move(rows)}}}, note(model->last[zone_list])}}, 175);
  }

  vui::node_t files_panel() const
  {
    std::vector<vui::node_t> items;
    for (int i = 0; i < file_count; ++i)
    {
      std::error_code error;
      const bool there = std::filesystem::exists(from_utf8(model->files[std::size_t(i)]), error);
      const auto name = from_utf8(model->files[std::size_t(i)]).filename().u8string();
      items.push_back(chip(std::string(name.begin(), name.end()) + (there ? "" : " (gone)"), file_press[std::size_t(i)], file_press[std::size_t(i)].held()));
    }
    std::vector<vui::node_t> dropped;
    const auto &held = model->held[zone_files];
    for (std::size_t i = held.size() > 3 ? held.size() - 3 : 0; i < held.size(); ++i)
      dropped.push_back(note(held[i]));
    return section("Files",
                   vui::column_t{.gap = 6,
                                 .children = {vui::column_t{.gap = 4, .children = std::move(items)}, note("Drag out (copy|move); a move is the target's (G91)."),
                                              vui::box_t{.size = {230, 90},
                                                         .color = zone_color(zone_files),
                                                         .radius = 6,
                                                         .events = zones[zone_files],
                                                         .padding = 6,
                                                         .align_x = vui::align_t::start,
                                                         .align_y = vui::align_t::start,
                                                         .clip = true,
                                                         .children = {vui::column_t{.gap = 2, .children = {vui::text_t{.text = "Drop files here (copy|link)", .size = 13, .color = ink}, vui::column_t{.children = std::move(dropped)}, note(model->last[zone_files])}}}}}},
                   250);
  }

  vui::node_t text_panel() const
  {
    return section("Text with other programs",
                   vui::column_t{.gap = 6,
                                 .children = {model->sentence.empty() ? note("(moved away)") : chip(model->sentence, sentence_press, sentence_press.held()), note("Drag out: copy|move. A move deletes it here."),
                                              vui::box_t{.size = {230, 70},
                                                         .color = zone_color(zone_text),
                                                         .radius = 6,
                                                         .events = zones[zone_text],
                                                         .padding = 6,
                                                         .align_x = vui::align_t::start,
                                                         .align_y = vui::align_t::start,
                                                         .clip = true,
                                                         .children = {vui::column_t{.gap = 2,
                                                                                    .children = {vui::text_t{.text = "Drop text here (by keys)", .size = 13, .color = ink},
                                                                                                 note(model->held[zone_text].empty() ? "(nothing yet)" : model->held[zone_text].back().substr(0, 40)), note(model->last[zone_text])}}}}}},
                   250);
  }

  // Chips inside a clipped box scrolled by the wheel: their bounds are cut by the clip. These start
  // their drag on the press itself, with no distance moved first.
  vui::node_t scrolled_panel() const
  {
    std::vector<vui::node_t> items;
    for (int i = 0; i < scrolled_count; ++i)
      items.push_back(chip("Scrolled " + std::to_string(i + 1), scrolled_press[std::size_t(i)], scrolled_press[std::size_t(i)].held()));
    return section("Clipped, scrolled",
                   vui::column_t{.gap = 4,
                                 .children = {vui::box_t{.size = {150, 120},
                                                         .color = {0.12f, 0.12f, 0.15f, 1},
                                                         .events = scroller,
                                                         .align_x = vui::align_t::start,
                                                         .align_y = vui::align_t::start,
                                                         .clip = true,
                                                         .children = {vui::box_t{.color = clear, .padding = {4, 4 - int(scroll), 4, 4}, .children = {vui::column_t{.gap = 4, .children = std::move(items)}}}}},
                                              note("Wheel scrolls. Drag starts on press.")}},
                   175);
  }

  vui::node_t log_panel() const
  {
    std::vector<vui::node_t> lines;
    {
      std::lock_guard lock(model->log_mutex);
      const auto &log = model->log;
      for (std::size_t i = log.size() > 12 ? log.size() - 12 : 0; i < log.size(); ++i)
      {
        const auto &e = log[i];
        std::string line = fixed(e.t, 3) + " w" + std::to_string(e.window + 1) + " " + e.where + " " + e.what + " at " + fixed(e.position.x, 0) + "," + fixed(e.position.y, 0) + " mods " + mods(e.modifiers) + " offered " + actions(e.allowed) +
                           " -> " + actions(e.answer) + (e.from_here ? " (from here)" : "") + " " + e.data;
        lines.push_back(vui::text_t{.text = line, .size = 11, .color = grey});
      }
    }
    return section("Event log", vui::column_t{.gap = 1, .children = std::move(lines)}, 600);
  }

  vui::node_t stats_panel() const
  {
    const std::string drop_lag = model->last_drop_frames < 0 ? "-" : std::to_string(model->last_drop_frames) + " frame(s), " + fixed(model->last_drop_ms, 1) + " ms";
    return section("Feedback and lag",
                   vui::column_t{.gap = 4,
                                 .children = {note(std::string("Mode: ") + (model->carried ? "toolkit carries drags (--carried)" : "window system carries drags")), note("Drop to frame that showed it: " + drop_lag), note("Drops: " + model->drop_lag.text()),
                                              note("Pointer marker, event to frame: " + model->marker_lag.text()), note("The yellow ring is drawn by the program at the last drag position; compare it with the system cursor."),
                                              note("A drag image is the system's: the shell's picture of the first file, none for text.")}},
                   290);
  }

  vui::node_t view() const
  {
    auto content = vui::column_t{.gap = 10,
                                 .padding = 12,
                                 .children = {vui::text_t{.text = index == 0 ? "vui: drag and drop" : "vui: drag and drop, second window", .size = 18, .color = ink},
                                              vui::row_t{.gap = 10, .children = {chips_panel(), zones_panel(), scrolled_panel()}},
                                              vui::row_t{.gap = 10, .children = {list_panel(), files_panel(), text_panel()}},
                                              vui::row_t{.gap = 10, .children = {log_panel(), stats_panel()}}}};
    std::vector<vui::node_t> layers{std::move(content)};
    // The marker under the pointer while a drag is over the window, drawn by the program.
    if (const auto &at = model->marker[std::size_t(index)])
    {
      layers.push_back(vui::box_t{.color = clear,
                                  .padding = {std::max(0, int(at->x) - 8), std::max(0, int(at->y) - 8), 0, 0},
                                  .children = {vui::box_t{.size = {16, 16}, .color = clear, .radius = 8, .border_width = 3, .border_color = {1, 0.85f, 0.1f, 1}}}});
    }
    return vui::box_t{.color = clear, .align_x = vui::align_t::start, .align_y = vui::align_t::start, .children = std::move(layers)};
  }

  // ---- behaviour

  void log(std::string where, std::string what, drop_action_t allowed, drop_action_t answer, vui::modifier_t m, vui::point_t at, bool from_here, std::string data)
  {
    model->add(log_entry_t{0, index, std::move(where), std::move(what), allowed, answer, m, at, from_here, std::move(data)});
  }

  // A zone's answer to what is over it.
  drop_action_t answer_for(int z, const vui::drop_event_t &e) const
  {
    const bool has_text = e.data && !e.data->text.empty();
    const bool has_paths = e.data && !e.data->paths.empty();
    switch (z)
    {
    case zone_copy:
    case zone_inner: return drop_action_t::copy;
    case zone_move: return drop_action_t::move;
    case zone_link: return drop_action_t::link;
    case zone_keys: return by_keys(e.modifiers, e.allowed);
    case zone_half:
    {
      // The answer changes while the drag hovers: yes on the left half, no on the right.
      const auto box = zones[zone_half].bounds();
      return e.position.x < box.x + box.width / 2 ? by_keys(e.modifiers, e.allowed) : drop_action_t::none;
    }
    case zone_list: return model->flight && model->flight->kind == flight_t::row ? drop_action_t::move : drop_action_t::none;
    case zone_files:
      // Paths only, so a drag of text is refused here. Where the window system shows the data only
      // on the drop, there is nothing to look at yet, so accept and look then.
      return (has_paths || !e.data) ? drop_action_t::copy | drop_action_t::link : drop_action_t::none;
    case zone_text: return (has_text || !e.data) ? by_keys(e.modifiers, e.allowed) : drop_action_t::none;
    default: return drop_action_t::none;
    }
  }

  int insertion(const vui::drop_event_t &e) const
  {
    const auto box = zones[zone_list].bounds();
    const int at = int(std::floor((e.position.y - box.y) / row_h + 0.5));
    return std::clamp(at, 0, row_count);
  }

  void dropped(int z, const vui::drop_event_t &e, drop_action_t action)
  {
    auto &flight = model->flight;
    const std::string text = e.data ? e.data->text : std::string{};
    const auto stamp = std::string(phase_name(e.phase)) + " as " + actions(action) + ", mods " + mods(e.modifiers);
    model->last[std::size_t(z)] = "last: " + stamp;
    if (z == zone_list)
    {
      if (flight && flight->kind == flight_t::row)
      {
        const int from = flight->index;
        int to = insertion(e);
        auto row = model->rows[std::size_t(from)];
        model->rows.erase(model->rows.begin() + from);
        if (to > from)
          --to;
        model->rows.insert(model->rows.begin() + to, row);
        flight->reordered = true;
        model->last[zone_list] = "moved \"" + row + "\" from " + std::to_string(from + 1) + " to " + std::to_string(to + 1);
      }
    }
    else if (z == zone_files && e.data)
    {
      for (const auto &path : e.data->paths)
        model->held[zone_files].push_back(path);
    }
    else if (!text.empty())
      model->held[std::size_t(z)].push_back(text);
    model->changed();
  }

  // A drag from one of ours ended: a move of text is ours to finish (G91).
  void ended(const flight_t &flight, drop_action_t result)
  {
    if (result == drop_action_t::move)
    {
      if (flight.kind == flight_t::chip)
        std::erase(model->tray, flight.index);
      else if (flight.kind == flight_t::sentence)
        model->sentence.clear();
      else if (flight.kind == flight_t::row && !flight.reordered)
        model->rows[std::size_t(flight.index)] = "(moved away)";
    }
    model->changed();
  }

  void start(vui::scope_t &scope, flight_t flight, vui::drag_data_t data, drop_action_t allowed, vui::point_t at)
  {
    const auto summary_text = data.paths.empty() ? "\"" + data.text + "\"" : data.paths.front();
    const bool started = vui::start_drag(scope, std::move(data), allowed);
    log("source", started ? "start" : "start refused", allowed, drop_action_t::none, vui::modifier_t::none, at, true, summary_text);
    if (started)
      model->flight = std::move(flight);
  }

  // Drags from every source: a chip, a row or a file starts once the pointer has moved 5 units with
  // the button down; a scrolled chip on the press.
  vui::behaviour_t sources(vui::scope_t &scope)
  {
    auto chip_drags = vui::subscribe<vui::drag_event_t>(chips);
    auto row_drags = vui::subscribe<vui::drag_event_t>(row_press);
    auto file_drags = vui::subscribe<vui::drag_event_t>(file_press);
    auto scrolled_drags = vui::subscribe<vui::drag_event_t>(scrolled_press);
    auto sentence_drags = vui::subscribe<vui::drag_event_t>(sentence_press);
    auto events = vui::merge(scope, chip_drags, row_drags, file_drags, scrolled_drags, sentence_drags);
    vui::point_t pressed_at;
    bool started = false;
    while (auto event = co_await events)
    {
      const auto kind = flight_t::kind_t(event->index() == 0 ? flight_t::chip : event->index() == 1 ? flight_t::row : event->index() == 2 ? flight_t::file : event->index() == 3 ? flight_t::scrolled : flight_t::sentence);
      const vui::drag_event_t &drag = std::visit([](const auto &e) -> const vui::drag_event_t & { return e; }, *event);
      int i = 0;
      if (kind == flight_t::chip)
        i = int(drag.source - chips.data());
      else if (kind == flight_t::row)
        i = int(drag.source - row_press.data());
      else if (kind == flight_t::file)
        i = int(drag.source - file_press.data());
      else if (kind == flight_t::scrolled)
        i = int(drag.source - scrolled_press.data());
      if (model->print && drag.phase != vui::drag_phase_t::move)
        std::printf("%8.3f w%d press %s on source %d, dropped %s\n", model->now(), index, drag.phase == vui::drag_phase_t::begin ? "begin" : "end", i, actions(drag.dropped).c_str());
      if (drag.phase == vui::drag_phase_t::begin)
      {
        pressed_at = drag.position;
        started = false;
        if (kind != flight_t::scrolled)
          continue;
      }
      if (drag.phase == vui::drag_phase_t::end)
      {
        if (started && model->flight && model->flight->window == index)
        {
          const auto flight = *model->flight;
          model->flight.reset();
          log("source", "end", drop_action_t::none, drag.dropped, drag.modifiers, drag.position, true, flight.text);
          ended(flight, drag.dropped);
        }
        started = false;
        continue;
      }
      if (started || (kind != flight_t::scrolled && std::hypot(drag.position.x - pressed_at.x, drag.position.y - pressed_at.y) < 5))
        continue;
      started = true;
      switch (kind)
      {
      case flight_t::chip:
      {
        const auto &label = model->chip_labels[std::size_t(i)];
        start(scope, {flight_t::chip, i, index, label}, {{}, label}, all_actions, drag.position);
        break;
      }
      case flight_t::row:
        start(scope, {flight_t::row, i, index, model->rows[std::size_t(i)]}, {{}, model->rows[std::size_t(i)]}, drop_action_t::move | drop_action_t::copy, drag.position);
        break;
      case flight_t::file:
        start(scope, {flight_t::file, i, index, model->files[std::size_t(i)]}, {{model->files[std::size_t(i)]}, {}}, drop_action_t::copy | drop_action_t::move, drag.position);
        break;
      case flight_t::scrolled:
      {
        const auto label = "Scrolled " + std::to_string(i + 1);
        start(scope, {flight_t::scrolled, i, index, label}, {{}, label}, drop_action_t::copy, drag.position);
        break;
      }
      case flight_t::sentence: start(scope, {flight_t::sentence, 0, index, model->sentence}, {{}, model->sentence}, drop_action_t::copy | drop_action_t::move, drag.position); break;
      }
    }
  }

  // Every zone hears drops; each answers by its own rule.
  vui::behaviour_t targets(vui::scope_t &scope)
  {
    auto drops = vui::subscribe<vui::drop_event_t>(zones);
    auto resets = vui::subscribe<vui::press_event_t>(reset_press);
    auto wheels = vui::subscribe<vui::wheel_event_t>(scroller);
    auto events = vui::merge(scope, drops, resets, wheels);
    while (auto event = co_await events)
    {
      if (event->index() == 1)
      {
        reset();
        continue;
      }
      if (event->index() == 2)
      {
        scroll = std::clamp(scroll - float(std::get<2>(*event).dy) * 20, 0.0f, float(scrolled_count * 28 - 110));
        continue;
      }
      const auto &e = std::get<0>(*event);
      const int z = int(e.source - zones.data());
      switch (e.phase)
      {
      case vui::drop_phase_t::enter:
      case vui::drop_phase_t::over:
      {
        const auto answer = answer_for(z, e);
        zones[std::size_t(z)].accept_drop(answer);
        answering[std::size_t(z)] = answer;
        if (z == zone_list)
          insert_at = answer == drop_action_t::none ? -1 : insertion(e);
        log(zone_names[z], phase_name(e.phase), e.allowed, answer, e.modifiers, e.position, e.from_here, summary(e.data));
        break;
      }
      case vui::drop_phase_t::leave:
        answering[std::size_t(z)].reset();
        if (z == zone_list)
          insert_at = -1;
        log(zone_names[z], "leave", e.allowed, drop_action_t::none, e.modifiers, e.position, e.from_here, summary(e.data));
        break;
      case vui::drop_phase_t::drop:
      {
        // The action the dragging side was told (G95): not the zone's answer now, which may have
        // changed on seeing the drop's own keys.
        const auto action = e.action;
        answering[std::size_t(z)].reset();
        if (z == zone_list)
          insert_at = -1;
        log(zone_names[z], "drop", e.allowed, action, e.modifiers, e.position, e.from_here, summary(e.data));
        dropped(z, e, action);
        model->drop_pending[std::size_t(index)] = {model->frames[std::size_t(index)], std::chrono::steady_clock::now()};
        break;
      }
      }
    }
  }

  // The window's own drop events, which every subscriber sees (G19): the marker follows them, from
  // anywhere over the window. A drag the toolkit carries makes none, so pointer moves stand in.
  vui::behaviour_t marker(vui::scope_t &scope)
  {
    auto events = scope.window().subscribe<vui::drop_event_t, vui::pointer_move_event_t, vui::pointer_button_event_t>();
    while (auto event = co_await events)
    {
      auto &marker = model->marker[std::size_t(index)];
      if (auto *drop = std::get_if<vui::drop_event_t>(&*event))
      {
        if (model->print && drop->phase != vui::drop_phase_t::over)
          std::printf("%8.3f w%d window drop %s at %.0f,%.0f\n", model->now(), index, phase_name(drop->phase), drop->position.x, drop->position.y);
        if (drop->phase == vui::drop_phase_t::leave || drop->phase == vui::drop_phase_t::drop)
          marker.reset();
        else
          marker = scope.to_logical(drop->position);
      }
      else if (auto *move = std::get_if<vui::pointer_move_event_t>(&*event))
      {
        if (model->flight && model->flight->window == index && model->carried)
          marker = scope.to_logical(move->position);
        else
          continue;
      }
      else
      {
        // The button as the window reports it: after a system drag, the release the window system
        // took is reported once the drag has ended.
        const auto &button = std::get<vui::pointer_button_event_t>(*event);
        if (model->print)
          std::printf("%8.3f w%d button %s at %.0f,%.0f\n", model->now(), index, button.pressed ? "down" : "up", button.position.x, button.position.y);
        marker.reset();
      }
      model->marker_pending[std::size_t(index)] = std::chrono::steady_clock::now();
    }
  }

  void reset()
  {
    model->tray = {0, 1, 2, 3, 4, 5, 6, 7};
    for (auto &held : model->held)
      held.clear();
    for (auto &last : model->last)
      last.clear();
    model->rows = {"one", "two", "three", "four", "five", "six"};
    model->sentence = "Drag this sentence to another program";
    model->make_files();
    model->changed();
  }

  vui::behaviour_t behave(vui::scope_t &scope)
  {
    model->scopes[std::size_t(index)] = &scope;
    scope.spawn(sources(scope));
    scope.spawn(marker(scope));
    scope.spawn(targets(scope));
    co_return;
  }
};

// After each frame of window `index`: what it drew that was waiting.
void frame_drawn(model_t &model, int index)
{
  const auto now = std::chrono::steady_clock::now();
  const auto i = std::size_t(index);
  ++model.frames[i];
  if (auto &pending = model.drop_pending[i])
  {
    model.last_drop_frames = int(model.frames[i] - pending->first);
    model.last_drop_ms = std::chrono::duration<double, std::milli>(now - pending->second).count();
    model.drop_lag.add(model.last_drop_ms);
    pending.reset();
  }
  if (auto &pending = model.marker_pending[i])
  {
    model.marker_lag.add(std::chrono::duration<double, std::milli>(now - *pending).count());
    pending.reset();
  }
}

vui::run_config_t config_for(model_t &model, int index)
{
  return vui::run_config_t{.system_drag = !model.carried, .on_stats = [&model, index](const vui::frame_stats_t &) { frame_drawn(model, index); }};
}

std::filesystem::path own_folder()
{
  std::error_code error;
  return std::filesystem::temp_directory_path(error) / ("vui_ui_dragdrop_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count() % 1000000));
}

// ---- --ui-test: the window driven through its input queue, the toolkit carrying every drag

#if defined(_MSC_VER) && !defined(__clang__)
#pragma optimize("", off)
#endif

vio::task_t<void> pause(vio::event_loop_t &loop, int milliseconds)
{
  (void)co_await vio::sleep(loop, std::chrono::milliseconds(milliseconds));
}

// Layout units to the window system's, which is what input arrives in (G9).
vui::point_t window_point(vui::scope_t &scope, vui::rect_t box, double fx = 0.5, double fy = 0.5)
{
  const auto f = scope.to_logical({1000, 1000});
  return {(box.x + box.width * fx) * 1000 / f.x, (box.y + box.height * fy) * 1000 / f.y};
}

vio::task_t<void> drag(vio::event_loop_t &loop, vui::window_t &window, const model_t &model, vui::point_t from, vui::point_t to, vui::modifier_t m = vui::modifier_t::none, bool escape = false)
{
  window.impl()->on_input(vui::pointer_move_event_t{from, m});
  window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, true, from, m});
  co_await pause(loop, 60);
  for (int step = 1; step <= 3; ++step)
  {
    window.impl()->on_input(vui::pointer_move_event_t{{from.x + step * 4.0, from.y}, m});
    co_await pause(loop, 30);
  }
  for (int step = 1; step <= 6; ++step)
  {
    window.impl()->on_input(vui::pointer_move_event_t{{from.x + (to.x - from.x) * step / 6.0, from.y + (to.y - from.y) * step / 6.0}, m});
    co_await pause(loop, 30);
  }
  window.impl()->on_input(vui::pointer_move_event_t{{to.x + 1, to.y}, m});
  co_await pause(loop, 80);
  if (escape)
  {
    window.impl()->on_input(vui::key_event_t{vui::key_t::escape, 0, m, true});
    window.impl()->on_input(vui::key_event_t{vui::key_t::escape, 0, m, false});
    co_await pause(loop, 60);
  }
  // The next drag must find every box where the drop left it: bounds() are the last frame's, and a
  // loaded machine can take longer than the pause to draw the frame the drop rebuilt.
  const auto frames = model.frames[0];
  window.impl()->on_input(vui::pointer_button_event_t{vui::pointer_button_t::left, false, {to.x + 1, to.y}, m});
  co_await pause(loop, 120);
  for (int i = 0; i < 100 && model.frames[0] < frames + 1; ++i)
    co_await pause(loop, 10);
}

struct checker_t
{
  int failures = 0;
  void check(bool ok, const std::string &what)
  {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok)
      ++failures;
  }
};

std::optional<log_entry_t> last_of(model_t &model, const std::string &where, const std::string &what)
{
  std::lock_guard lock(model.log_mutex);
  for (auto it = model.log.rbegin(); it != model.log.rend(); ++it)
  {
    if (it->where == where && it->what == what)
      return *it;
  }
  return std::nullopt;
}

std::size_t log_size(model_t &model)
{
  std::lock_guard lock(model.log_mutex);
  return model.log.size();
}

bool logged_since(model_t &model, std::size_t from, const std::string &where, const std::string &what)
{
  std::lock_guard lock(model.log_mutex);
  for (std::size_t i = from; i < model.log.size(); ++i)
  {
    if (model.log[i].where == where && model.log[i].what == what)
      return true;
  }
  return false;
}

vio::task_t<void> ui_test(vio::event_loop_t &loop, vui::window_t &window, dragdrop_t &root, model_t &model, checker_t &c)
{
  while (!model.scopes[0] || root.zones[zone_copy].bounds().width <= 0 || root.chips[0].bounds().width <= 0)
    co_await pause(loop, 20);
  // The window may still be resized to its monitor's scale: wait until the layout holds still.
  for (int still = 0; still < 4;)
  {
    const auto before = root.zones[zone_text].bounds();
    co_await pause(loop, 50);
    const auto after = root.zones[zone_text].bounds();
    still = before.x == after.x && before.y == after.y && before.width == after.width ? still + 1 : 0;
  }
  auto &scope = *model.scopes[0];
  const auto at = [&](const vui::input_source_t &p, double fx = 0.5, double fy = 0.5) { return window_point(scope, p.bounds(), fx, fy); };

  // A copy leaves the chip on the tray.
  co_await drag(loop, window, model, at(root.chips[0]), at(root.zones[zone_copy]));
  c.check(model.held[zone_copy] == std::vector<std::string>{"Apple"}, "copy zone holds Apple");
  c.check(std::ranges::count(model.tray, 0) == 1, "a copied chip stays on the tray");
  auto end = last_of(model, "source", "end");
  c.check(end && end->answer == drop_action_t::copy, "the source hears copy");

  // A move takes it off.
  co_await drag(loop, window, model, at(root.chips[1]), at(root.zones[zone_move]));
  c.check(model.held[zone_move] == std::vector<std::string>{"Banana"}, "move zone holds Banana");
  c.check(std::ranges::count(model.tray, 1) == 0, "a moved chip leaves the tray");
  end = last_of(model, "source", "end");
  c.check(end && end->answer == drop_action_t::move, "the source hears move");

  co_await drag(loop, window, model, at(root.chips[2]), at(root.zones[zone_link]));
  end = last_of(model, "source", "end");
  c.check(model.held[zone_link] == std::vector<std::string>{"Cherry"} && end && end->answer == drop_action_t::link, "link zone takes a link");

  // The keys decide: Ctrl copies.
  co_await drag(loop, window, model, at(root.chips[3]), at(root.zones[zone_keys], 0.5, 0.9), vui::modifier_t::control);
  end = last_of(model, "source", "end");
  c.check(model.held[zone_keys] == std::vector<std::string>{"Damson"} && end && end->answer == drop_action_t::copy, "Ctrl over the keys zone copies");
  c.check(std::ranges::count(model.tray, 3) == 1, "the chip copied with Ctrl stays");

  // The nested zone takes the drop rather than the zone around it.
  co_await drag(loop, window, model, at(root.chips[4]), at(root.zones[zone_inner]));
  c.check(model.held[zone_inner] == std::vector<std::string>{"Elder"} && model.held[zone_keys].size() == 1, "the inner zone takes a drop over it");

  // Refused: the right half of the half zone.
  const auto tray_before = model.tray;
  co_await drag(loop, window, model, at(root.chips[5]), at(root.zones[zone_half], 0.85, 0.5));
  end = last_of(model, "source", "end");
  c.check(model.held[zone_half].empty() && model.tray == tray_before && end && end->answer == drop_action_t::none, "a refused drop leaves everything in place");
  // Accepted on its left half.
  co_await drag(loop, window, model, at(root.chips[5]), at(root.zones[zone_half], 0.15, 0.5));
  c.check(model.held[zone_half] == std::vector<std::string>{"Fig"}, "the left half of the half zone takes it");

  // Escape cancels.
  const auto before = log_size(model);
  co_await drag(loop, window, model, at(root.chips[6]), at(root.zones[zone_copy]), vui::modifier_t::none, true);
  end = last_of(model, "source", "end");
  c.check(model.held[zone_copy].size() == 1 && end && end->answer == drop_action_t::none && !logged_since(model, before, "copy", "drop"), "Escape cancels the drag");

  // The list: "one" dropped below "three".
  co_await drag(loop, window, model, at(root.row_press[0]), at(root.row_press[2], 0.5, 0.9));
  c.check(model.rows == std::vector<std::string>{"two", "three", "one", "four", "five", "six"}, "the list reorders");

  // A chip refused by the list, which takes only its own rows.
  co_await drag(loop, window, model, at(root.chips[7]), at(root.row_press[4]));
  c.check(model.rows[4] == "five" && std::ranges::count(model.tray, 7) == 1, "the list refuses a chip");

  // A file onto the file zone; text refused there.
  co_await drag(loop, window, model, at(root.file_press[0]), at(root.zones[zone_files]));
  c.check(model.held[zone_files].size() == 1 && model.held[zone_files][0] == model.files[0], "the file zone takes our file's path");
  end = last_of(model, "source", "end");
  c.check(end && end->answer == drop_action_t::copy, "the file was copied, not moved");
  co_await drag(loop, window, model, at(root.chips[7]), at(root.zones[zone_files]));
  c.check(model.held[zone_files].size() == 1, "the file zone refuses text");

  // A chip from the clipped tray, which starts on the press.
  co_await drag(loop, window, model, at(root.scrolled_press[0]), at(root.zones[zone_copy]));
  c.check(model.held[zone_copy].size() == 2 && model.held[zone_copy].back() == "Scrolled 1", "a drag starts from a clipped tray on the press");

  // The sentence moved into the text zone: deleted at its source.
  co_await drag(loop, window, model, at(root.sentence_press), at(root.zones[zone_text]));
  c.check(model.held[zone_text].size() == 1 && model.sentence.empty(), "moved text is deleted at its source");

  c.check(model.last_drop_frames >= 1, "a drop showed in a frame (" + std::to_string(model.last_drop_frames) + " frames)");
  std::printf("drop to frame: %s\nmarker event to frame: %s\n", model.drop_lag.text().c_str(), model.marker_lag.text().c_str());
  window.close();
}

#if defined(_MSC_VER) && !defined(__clang__)
#pragma optimize("", on)
#endif

int ui_test_main()
{
  model_t model;
  model.carried = true;
  model.folder = own_folder();
  model.make_files();
  checker_t c;
  const int code = vio::run(
    [&](vio::event_loop_t &loop) -> vio::task_t<int>
    {
      auto display = vui::display_t::open(loop);
      if (!display)
      {
        std::fprintf(stderr, "no display: %s\n", display.error().msg.c_str());
        co_return 1;
      }
      auto window = vui::window_t::create(*display, {.title = "vui: drag and drop test", .size = {1800, 1350}});
      if (!window)
        co_return 1;
      dragdrop_t root{&model, 0};
      auto test = ui_test(loop, *window, root, model, c);
      co_await vui::run(*window, root, config_for(model, 0));
      co_await std::move(test);
      co_return 0;
    });
  std::error_code error;
  std::filesystem::remove_all(model.folder, error);
  // What the drags did, to tell a failure apart from the ones it causes after it.
  if (c.failures > 0)
  {
    for (const auto &e : model.log)
    {
      if (e.what != "over")
        std::printf("  %8.3f %s %s at %.0f,%.0f mods %s -> %s %s\n", e.t, e.where.c_str(), e.what.c_str(), e.position.x, e.position.y, mods(e.modifiers).c_str(), actions(e.answer).c_str(), e.data.c_str());
    }
  }
  std::printf("ui test: %d failed\n", c.failures);
  return code != 0 ? code : (c.failures == 0 ? 0 : 1);
}

// ---- --real-drag-test: real system drags between the two windows, with SendInput (Windows)

#ifdef _WIN32
struct real_point_t
{
  int x = 0;
  int y = 0;
};

// A point of an input source in window `w`, on the screen in physical pixels.
real_point_t screen_point(vui::window_t &window, vui::scope_t &scope, const vui::input_source_t &p, double fx = 0.5, double fy = 0.5)
{
  const auto at = window_point(scope, p.bounds(), fx, fy);
  POINT point{LONG(at.x), LONG(at.y)};
  ClientToScreen(static_cast<HWND>(window.native().handle), &point);
  return {point.x, point.y};
}

void mouse_to(real_point_t p)
{
  const int left = GetSystemMetrics(SM_XVIRTUALSCREEN);
  const int top = GetSystemMetrics(SM_YVIRTUALSCREEN);
  const int width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
  const int height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
  INPUT input{};
  input.type = INPUT_MOUSE;
  input.mi.dx = LONG(double(p.x - left) * 65535.0 / double(width - 1) + 0.5);
  input.mi.dy = LONG(double(p.y - top) * 65535.0 / double(height - 1) + 0.5);
  input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
  SendInput(1, &input, sizeof input);
}

void mouse_button(bool down)
{
  INPUT input{};
  input.type = INPUT_MOUSE;
  input.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
  SendInput(1, &input, sizeof input);
}

void key(WORD vk, bool down)
{
  INPUT input{};
  input.type = INPUT_KEYBOARD;
  input.ki.wVk = vk;
  input.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
  SendInput(1, &input, sizeof input);
}

struct real_case_t
{
  std::string name;
  real_point_t from;
  real_point_t to;
  WORD hold = 0;       // a key held from the middle of the drag to the release
  bool escape = false; // Escape before the release
  bool quick = false;  // let go 15 ms after arriving, as a hurried hand does
  // Wait here, off any zone, then jump onto `to` and let go 5 ms later: the program cannot have
  // answered by then, so this is the drop that depends on the answer arriving in time (G95).
  std::optional<real_point_t> approach;
};

struct real_shared_t
{
  std::atomic<bool> done{false};
  std::atomic<int> stage{-1}; // which case runs; the loop thread checks after each
  std::vector<real_case_t> cases;
};

// The real mouse, from a thread of its own, as a user's hand: the event loop meanwhile runs OLE's
// drag loop on the window's thread.
void real_drags(real_shared_t &shared, model_t &model)
{
  for (std::size_t i = 0; i < shared.cases.size(); ++i)
  {
    const auto &c = shared.cases[i];
    shared.stage = int(i);
    const auto before = log_size(model);
    mouse_to(c.from);
    std::this_thread::sleep_for(150ms);
    POINT now{};
    GetCursorPos(&now);
    std::printf("%8.3f case %zu: from %d,%d to %d,%d, the cursor is at %ld,%ld\n", model.now(), i + 1, c.from.x, c.from.y, c.to.x, c.to.y, now.x, now.y);
    std::fflush(stdout);
    mouse_button(true);
    std::this_thread::sleep_for(60ms);
    for (int step = 1; step <= 4; ++step)
    {
      mouse_to({c.from.x + step * 4, c.from.y + step});
      std::this_thread::sleep_for(25ms);
    }
    for (int step = 1; step <= 16; ++step)
    {
      if (step == 8 && c.hold)
        key(c.hold, true);
      mouse_to({c.from.x + (c.to.x - c.from.x) * step / 16, c.from.y + (c.to.y - c.from.y) * step / 16});
      std::this_thread::sleep_for(c.quick ? 12ms : 30ms);
    }
    if (c.approach)
    {
      mouse_to(*c.approach);
      std::this_thread::sleep_for(200ms);
      mouse_to(c.to);
      std::this_thread::sleep_for(5ms);
    }
    else
    {
      mouse_to({c.to.x + 2, c.to.y + 1});
      std::this_thread::sleep_for(c.quick ? 15ms : 150ms);
    }
    if (c.escape)
    {
      key(VK_ESCAPE, true);
      key(VK_ESCAPE, false);
      std::this_thread::sleep_for(100ms);
    }
    mouse_button(false);
    if (c.hold)
    {
      // Held past the drop, as a hand that means the key holds it: let go with the button, OLE may
      // hear of the key first and ask once more without it, and the answer to that is the drop's.
      std::this_thread::sleep_for(60ms);
      key(c.hold, false);
    }
    // The drag's end, in the log, or the watchdog's verdict.
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (!logged_since(model, before, "source", "end") && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(20ms);
    std::this_thread::sleep_for(250ms);
  }
  shared.done = true;
}

vio::task_t<void> real_test(vio::event_loop_t &loop, std::array<vui::window_t *, 2> windows, std::array<dragdrop_t *, 2> roots, model_t &model, checker_t &c)
{
  while (!model.scopes[0] || !model.scopes[1] || roots[1]->zones[zone_copy].bounds().width <= 0 || roots[0]->chips[0].bounds().width <= 0)
    co_await pause(loop, 20);
  // Fixed places, topmost: the first window on the left, the second to its right.
  const int screen_w = GetSystemMetrics(SM_CXSCREEN);
  RECT first{};
  GetWindowRect(static_cast<HWND>(windows[0]->native().handle), &first);
  const int w = first.right - first.left;
  SetWindowPos(static_cast<HWND>(windows[0]->native().handle), HWND_TOPMOST, 0, 0, 0, 0, SWP_NOSIZE);
  SetWindowPos(static_cast<HWND>(windows[1]->native().handle), HWND_TOPMOST, std::max(screen_w - w, 520), 40, 0, 0, SWP_NOSIZE);
  co_await pause(loop, 500);
  auto &s0 = *model.scopes[0];
  auto &s1 = *model.scopes[1];
  auto &a = *roots[0];
  auto &b = *roots[1];

  real_shared_t shared;
  shared.cases = {
    {"text move to the second window", screen_point(*windows[0], s0, a.chips[7]), screen_point(*windows[1], s1, b.zones[zone_move])},
    {"text copy with Ctrl", screen_point(*windows[0], s0, a.chips[6]), screen_point(*windows[1], s1, b.zones[zone_keys], 0.5, 0.9), VK_CONTROL},
    {"file copy", screen_point(*windows[0], s0, a.file_press[0]), screen_point(*windows[1], s1, b.zones[zone_files])},
    {"refused (right half)", screen_point(*windows[0], s0, a.chips[5]), screen_point(*windows[1], s1, b.zones[zone_half], 0.85, 0.5)},
    {"Escape cancels", screen_point(*windows[0], s0, a.chips[4]), screen_point(*windows[1], s1, b.zones[zone_copy]), 0, true},
    {"text move inside one window", screen_point(*windows[0], s0, a.chips[3]), screen_point(*windows[0], s0, a.zones[zone_move])},
    {"quick copy to the second window", screen_point(*windows[0], s0, a.chips[2]), screen_point(*windows[1], s1, b.zones[zone_copy]), 0, false, true},
    {"quick copy inside one window", screen_point(*windows[0], s0, a.chips[1]), screen_point(*windows[0], s0, a.zones[zone_copy]), 0, false, true},
    {"instant copy to the second window", screen_point(*windows[0], s0, a.chips[0]), screen_point(*windows[1], s1, b.zones[zone_copy]), 0, false, false, screen_point(*windows[1], s1, b.zones[zone_copy], -0.15, 0.5)},
    {"instant copy inside one window", screen_point(*windows[0], s0, a.scrolled_press[0]), screen_point(*windows[0], s0, a.zones[zone_copy]), 0, false, false, screen_point(*windows[0], s0, a.zones[zone_copy], -0.15, 0.5)},
  };
  POINT saved{};
  GetCursorPos(&saved);
  const auto log_start = log_size(model);
  std::thread hand(real_drags, std::ref(shared), std::ref(model));
  const auto deadline = std::chrono::steady_clock::now() + 40s;
  while (!shared.done && std::chrono::steady_clock::now() < deadline)
    co_await pause(loop, 30);
  if (!shared.done)
  {
    std::printf("FAIL watchdog: the drags did not finish (stuck in case %d)\n", shared.stage.load());
    mouse_button(false);
    SetCursorPos(saved.x, saved.y);
    std::fflush(stdout);
    std::_Exit(3);
  }
  hand.join();
  SetCursorPos(saved.x, saved.y);
  co_await pause(loop, 300);

  // What each case left in the log, in order: find each end and the drops before it.
  std::vector<log_entry_t> log;
  {
    std::lock_guard lock(model.log_mutex);
    log.assign(model.log.begin() + std::ptrdiff_t(log_start), model.log.end());
  }
  std::vector<std::vector<log_entry_t>> runs(1);
  for (const auto &e : log)
  {
    runs.back().push_back(e);
    if (e.where == "source" && e.what == "end")
      runs.emplace_back();
  }
  const auto find = [](const std::vector<log_entry_t> &run, const std::string &where, const std::string &what) -> const log_entry_t *
  {
    for (const auto &e : run)
    {
      if (e.where == where && e.what == what)
        return &e;
    }
    return nullptr;
  };
  const auto run = [&](std::size_t i) -> const std::vector<log_entry_t> & { return runs[std::min(i, runs.size() - 1)]; };
  for (std::size_t i = 0; i < shared.cases.size(); ++i)
  {
    std::string seq;
    for (const auto &e : run(i))
    {
      if (e.what != "over")
        seq += " w" + std::to_string(e.window + 1) + ":" + e.where + "/" + e.what + (e.what == "drop" || e.what == "end" ? "=" + actions(e.answer) : "");
    }
    std::printf("case %zu (%s):%s\n", i + 1, shared.cases[i].name.c_str(), seq.c_str());
  }
  c.check(runs.size() > shared.cases.size(), "every drag ended (" + std::to_string(runs.size() - 1) + " of " + std::to_string(shared.cases.size()) + ")");
  {
    const auto *drop = find(run(0), "move", "drop");
    const auto *end = find(run(0), "source", "end");
    c.check(drop && drop->window == 1 && drop->answer == drop_action_t::move, "1: the second window's move zone took a move");
    c.check(end && end->answer == drop_action_t::move, "1: the source heard move");
    c.check(std::ranges::count(model.tray, 7) == 0, "1: the chip left the tray");
  }
  {
    const auto *drop = find(run(1), "keys", "drop");
    const auto *end = find(run(1), "source", "end");
    c.check(drop && drop->answer == drop_action_t::copy, "2: Ctrl made it a copy at the target");
    c.check(end && end->answer == drop_action_t::copy, "2: the source heard copy");
    c.check(std::ranges::count(model.tray, 6) == 1, "2: the copied chip stayed");
  }
  {
    const auto *drop = find(run(2), "files", "drop");
    const auto *end = find(run(2), "source", "end");
    c.check(drop && drop->data.find("1 path") != std::string::npos, "3: the file zone got one path");
    c.check(end && end->answer == drop_action_t::copy, "3: the source heard copy");
  }
  {
    const auto *drop = find(run(3), "half", "drop");
    const auto *end = find(run(3), "source", "end");
    c.check(!drop && end && end->answer == drop_action_t::none, "4: the refused drop did nothing");
  }
  {
    const auto *drop = find(run(4), "copy", "drop");
    const auto *end = find(run(4), "source", "end");
    c.check(!drop && end && end->answer == drop_action_t::none, "5: Escape cancelled");
  }
  {
    const auto *drop = find(run(5), "move", "drop");
    const auto *end = find(run(5), "source", "end");
    c.check(drop && drop->window == 0 && drop->from_here, "6: the window's own move zone took it, from here");
    c.check(end && end->answer == drop_action_t::move, "6: the source heard move");
  }
  for (std::size_t i = 6; i < 8; ++i)
  {
    const auto *drop = find(run(i), "copy", "drop");
    const auto *end = find(run(i), "source", "end");
    c.check(drop && end && end->answer == drop_action_t::copy, std::to_string(i + 1) + ": a drop let go 15 ms after arriving is taken");
  }
  for (std::size_t i = 8; i < 10; ++i)
  {
    const auto *drop = find(run(i), "copy", "drop");
    const auto *end = find(run(i), "source", "end");
    c.check(drop && end && end->answer == drop_action_t::copy, std::to_string(i + 1) + ": a drop let go 5 ms after jumping onto the zone is taken");
  }
  std::printf("drop to frame: %s\nmarker event to frame: %s\n", model.drop_lag.text().c_str(), model.marker_lag.text().c_str());
  windows[0]->close();
  windows[1]->close();
}
#endif

int windows_main(model_t &model, int limit_ms, bool two, bool real_test_mode)
{
  checker_t c;
  const int code = vio::run(
    [&](vio::event_loop_t &loop) -> vio::task_t<int>
    {
      auto display = vui::display_t::open(loop);
      if (!display)
      {
        std::fprintf(stderr, "no display: %s\n", display.error().msg.c_str());
        co_return 1;
      }
      auto first = vui::window_t::create(*display, {.title = "vui: drag and drop", .size = {1800, 1350}});
      if (!first)
        co_return 1;
      std::optional<vui::window_t> second;
      if (two)
      {
        auto made = vui::window_t::create(*display, {.title = "vui: drag and drop, second window", .size = {1800, 1350}});
        if (made)
          second = std::move(*made);
      }
      bool closed = false;
      auto closing = [](vui::window_t &window, vio::event_loop_t &loop, int limit_ms, bool &closed) -> vio::task_t<void>
      {
        auto requests = window.subscribe<vui::close_request_t>();
        if (limit_ms > 0)
          (void)co_await vio::sleep(loop, std::chrono::milliseconds(limit_ms));
        else
          co_await requests;
        closed = true;
        window.close();
      }(*first, loop, limit_ms, closed);
      dragdrop_t a{&model, 0};
      dragdrop_t b{&model, 1};
      std::optional<vio::task_t<void>> test;
#ifdef _WIN32
      if (real_test_mode && second)
        test.emplace(real_test(loop, {&*first, &*second}, {&a, &b}, model, c));
#else
      (void)real_test_mode;
#endif
      if (second)
      {
        auto other = vui::run(*second, b, config_for(model, 1));
        co_await vui::run(*first, a, config_for(model, 0));
        // The first window closing ends the second too.
        second->close();
        co_await std::move(other);
      }
      else
        co_await vui::run(*first, a, config_for(model, 0));
      if (test)
        co_await std::move(*test);
      if (!closed)
        first->close();
      co_await std::move(closing);
      co_return 0;
    });
  if (real_test_mode)
    std::printf("real drag test: %d failed\n", c.failures);
  return code != 0 ? code : (c.failures == 0 ? 0 : 1);
}
} // namespace

int main(int argc, char **argv)
{
  if (argc > 1 && std::strcmp(argv[1], "--ui-test") == 0)
    return ui_test_main();
  model_t model;
  int limit_ms = 0;
  bool two = false;
  bool real = false;
  for (int i = 1; i < argc; ++i)
  {
    if (std::strcmp(argv[i], "--carried") == 0)
      model.carried = true;
    else if (std::strcmp(argv[i], "--two") == 0)
      two = true;
    else if (std::strcmp(argv[i], "--print") == 0)
      model.print = true;
    else if (std::strcmp(argv[i], "--real-drag-test") == 0)
      real = two = true;
    else
      limit_ms = std::atoi(argv[i]);
  }
#ifndef _WIN32
  if (real)
  {
    std::fprintf(stderr, "--real-drag-test is only on Windows\n");
    return 2;
  }
#endif
  model.folder = own_folder();
  model.make_files();
  const int code = windows_main(model, limit_ms, two, real);
  std::error_code error;
  std::filesystem::remove_all(model.folder, error);
  return code;
}
