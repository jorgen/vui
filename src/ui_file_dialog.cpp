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

// The file dialog the toolkit draws, and vui::file_dialog, which prefers the window system's (G81).

#include "vui/ui/widgets.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string_view>
#include <system_error>

#if defined(_WIN32)
#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace vui
{
namespace
{
namespace fs = std::filesystem;

constexpr color_t clear{0, 0, 0, 0};
constexpr color_t folder_color{0.93f, 0.75f, 0.35f, 1};
constexpr int row_height = 26;
constexpr int list_border = 1;

fs::path to_path(std::string_view utf8)
{
  return fs::path(std::u8string(utf8.begin(), utf8.end()));
}

std::string to_utf8(const fs::path &path)
{
  const auto text = path.u8string();
  return std::string(text.begin(), text.end());
}

char lower(char c) noexcept
{
  return char(std::tolower(static_cast<unsigned char>(c)));
}

// A glob on a name: `*` any run, `?` any one byte, the rest without regard to ASCII case.
bool glob(std::string_view pattern, std::string_view name) noexcept
{
  std::size_t p = 0, n = 0, star = std::string_view::npos, resume = 0;
  while (n < name.size())
  {
    if (p < pattern.size() && (pattern[p] == '?' || lower(pattern[p]) == lower(name[n])))
    {
      ++p;
      ++n;
    }
    else if (p < pattern.size() && pattern[p] == '*')
    {
      star = p++;
      resume = n;
    }
    else if (star != std::string_view::npos)
    {
      p = star + 1;
      n = ++resume;
    }
    else
      return false;
  }
  while (p < pattern.size() && pattern[p] == '*')
    ++p;
  return p == pattern.size();
}

bool matches(const vui::file_filter_t &filter, std::string_view name) noexcept
{
  if (filter.patterns.empty())
    return true;
  return std::any_of(filter.patterns.begin(), filter.patterns.end(), [&](const std::string &pattern) { return glob(pattern, name); });
}

bool less_name(const std::string &a, const std::string &b) noexcept
{
  return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(), [](char x, char y) { return lower(x) < lower(y); });
}

bool hidden(const fs::directory_entry &entry, const std::string &name)
{
  if (name.starts_with('.'))
    return true;
#if defined(_WIN32)
  const DWORD attributes = GetFileAttributesW(entry.path().c_str());
  if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)))
    return true;
#else
  (void)entry;
#endif
  return false;
}

std::string size_text(std::uintmax_t size)
{
  static constexpr const char *units[] = {"bytes", "KB", "MB", "GB", "TB"};
  if (size < 1024)
    return std::to_string(size) + (size == 1 ? " byte" : " bytes");
  double value = double(size);
  int unit = 0;
  while (value >= 1024 && unit < 4)
  {
    value /= 1024;
    ++unit;
  }
  char text[32];
  std::snprintf(text, sizeof text, value < 10 ? "%.1f %s" : "%.0f %s", value, units[unit]);
  return text;
}

// The extension a save adds to a bare name: the first pattern of the filter in force, when it is
// "*.ext".
std::string default_extension(const vui::file_dialog_t &options, int filter)
{
  if (filter < 0 || std::size_t(filter) >= options.filters.size())
    return {};
  for (const auto &pattern : options.filters[std::size_t(filter)].patterns)
  {
    if (pattern.size() > 2 && pattern.starts_with("*.") && pattern.find_first_of("*?", 2) == std::string::npos)
      return pattern.substr(1);
  }
  return {};
}

std::shared_ptr<const path_t> folder_icon()
{
  static const auto path = [] {
    auto p = std::make_shared<path_t>();
    p->move_to(0.08f, 0.22f).line_to(0.4f, 0.22f).line_to(0.48f, 0.32f).line_to(0.92f, 0.32f).line_to(0.92f, 0.82f).line_to(0.08f, 0.82f).close();
    return std::shared_ptr<const path_t>(std::move(p));
  }();
  return path;
}

std::shared_ptr<const path_t> file_icon()
{
  static const auto path = [] {
    auto p = std::make_shared<path_t>();
    p->move_to(0.2f, 0.08f).line_to(0.62f, 0.08f).line_to(0.82f, 0.28f).line_to(0.82f, 0.92f).line_to(0.2f, 0.92f).close();
    return std::shared_ptr<const path_t>(std::move(p));
  }();
  return path;
}
} // namespace

// ---- the picker

bool file_picker_t::selected(int row) const noexcept
{
  return std::find(_selection.begin(), _selection.end(), row) != _selection.end();
}

float file_picker_t::list_height() const noexcept
{
  const auto bounds = _list.bounds();
  return bounds.height > 0 ? float(bounds.height - 2 * list_border) : float(10 * row_height);
}

int file_picker_t::row_at(point_t position) const noexcept
{
  const auto bounds = _list.bounds();
  const double y = position.y - bounds.y - list_border + _scroll;
  if (y < 0)
    return -1;
  const int row = int(y / row_height);
  return row < int(_entries.size()) ? row : -1;
}

node_t file_picker_t::view() const
{
  const auto &t = theme();
  const bool save = props.mode == vui::file_dialog_mode_t::save;
  const bool folders = props.mode == vui::file_dialog_mode_t::folder;

  const auto bounds = _list.bounds();
  const int width = bounds.width > 0 ? bounds.width - 2 * list_border : 400;
  const float height = list_height();
  const bool ring = _list.focus_visible();
  box_t list{.size = {240, 4 * row_height},
             .color = t.field,
             .radius = t.radius,
             .border_width = float(list_border),
             .border_color = ring ? t.focus_ring : t.border,
             .events = _list,
             .grow = 1,
             .padding = int(list_border),
             .align_x = align_t::start,
             .align_y = align_t::start,
             .clip = true};
  if (!_problem.empty() || _entries.empty())
  {
    std::string why = _problem;
    if (why.empty())
      why = folders ? "No folders here" : "Nothing here";
    list.children.push_back(box_t{.color = clear, .padding = {12, 10}, .children = {label({.text = why, .muted = true})}});
  }
  else
  {
    const float total = float(_entries.size() * row_height);
    const int first = std::max(0, int(_scroll / row_height));
    const int last = std::min(int(_entries.size()), first + int(height / row_height) + 2);
    column_t rows;
    for (int i = first; i < last; ++i)
    {
      const auto &entry = _entries[std::size_t(i)];
      const bool lit = selected(i);
      color_t fill = clear;
      if (lit)
        fill = t.selection;
      else if (i == _hover)
        fill = {1, 1, 1, 0.05f};
      row_t line{.gap = 8,
                 .align = align_t::center,
                 .children = {icon_t{.path = entry.folder ? folder_icon() : file_icon(), .size = 16, .color = entry.folder ? folder_color : t.text_muted},
                              text_t{.text = entry.name, .size = t.text_size, .color = t.text}}};
      if (!entry.folder)
      {
        line.children.push_back(spacer_t{});
        line.children.push_back(text_t{.text = size_text(entry.size), .size = t.text_size - 1, .color = t.text_muted});
      }
      rows.children.push_back(box_t{.size = {width, row_height},
                                    .color = fill,
                                    .radius = 4,
                                    .border_width = i == _cursor && ring ? 1.0f : 0.0f,
                                    .border_color = t.focus_ring,
                                    .padding = {8, 0},
                                    .align_x = align_t::stretch,
                                    .clip = true,
                                    .children = {std::move(line)}});
    }
    list.children.push_back(at_t{.x = 0, .y = float(first * row_height) - _scroll, .children = {std::move(rows)}});
    if (total > height && height > 0)
    {
      const float thumb = std::max(24.0f, height * height / total);
      const float y = (_scroll / (total - height)) * (height - thumb);
      list.children.push_back(at_t{.x = float(width - 8), .y = y, .children = {box_t{.size = {6, int(thumb)}, .color = t.scrollbar, .radius = 3}}});
    }
  }

  const bool has_parent = !_folder.empty() && to_path(_folder).has_relative_path();
  column_t page{.gap = 10,
                .align = align_t::stretch,
                .padding = 12,
                .children = {row_t{.gap = 8,
                                   .align = align_t::center,
                                   .children = {vui::mount(_up, {.label = "Up", .enabled = has_parent}),
                                                box_t{.color = clear,
                                                      .grow = 1,
                                                      .align_x = align_t::stretch,
                                                      .align_y = align_t::stretch,
                                                      .children = {vui::mount(_path_edit, {.text = _path_text, .placeholder = "A folder, then Enter", .columns = 30})}}}},
                             std::move(list)}};

  if (!folders)
  {
    row_t name_row{.gap = 8,
                   .align = align_t::center,
                   .children = {label(save ? "Save as" : "Name"),
                                box_t{.color = clear,
                                      .grow = 1,
                                      .align_x = align_t::stretch,
                                      .align_y = align_t::stretch,
                                      .children = {vui::mount(_name_edit, {.text = _name_text, .placeholder = save ? "File name" : "A name, or pick one above", .columns = 24})}}}};
    if (!props.filters.empty())
    {
      std::vector<std::string> names;
      for (const auto &filter : props.filters)
        names.push_back(filter.name);
      name_row.children.push_back(vui::mount(_filter_box, {.options = std::move(names), .selected = _filter}));
    }
    page.children.push_back(std::move(name_row));
  }

  std::string accept_label = save ? "Save" : folders ? "Choose" : "Open";
  if (!_replace.empty())
    accept_label = "Replace";
  page.children.push_back(row_t{.gap = 8,
                                .align = align_t::center,
                                .children = {label({.text = _status, .muted = true}), spacer_t{}, vui::mount(_cancel, {.label = "Cancel"}),
                                             vui::mount(_accept, {.label = std::move(accept_label), .primary = true})}});

  // The page is the size it is given: a clipping box, so nothing in it grows what is measured.
  return box_t{.color = clear, .align_x = align_t::stretch, .align_y = align_t::stretch, .clip = true, .children = {std::move(page)}};
}

void file_picker_t::reload()
{
  _entries.clear();
  _problem.clear();
  _selection.clear();
  _cursor = -1;
  _anchor = -1;
  _hover = -1;
  _scroll = 0;
  const bool folders_only = props.mode == vui::file_dialog_mode_t::folder;
  const vui::file_filter_t *filter = nullptr;
  if (!folders_only && _filter >= 0 && std::size_t(_filter) < props.filters.size())
    filter = &props.filters[std::size_t(_filter)];

  std::error_code error;
  fs::directory_iterator it(to_path(_folder), fs::directory_options::skip_permission_denied, error);
  if (error)
  {
    _problem = "Cannot list this folder: " + error.message();
    return;
  }
  for (const fs::directory_iterator end; it != end; it.increment(error))
  {
    if (error)
    {
      _problem = "Cannot list this folder: " + error.message();
      break;
    }
    const auto &entry = *it;
    std::string name = to_utf8(entry.path().filename());
    if (hidden(entry, name))
      continue;
    std::error_code ignored;
    const bool folder = entry.is_directory(ignored);
    if (!folder && (folders_only || (filter && !matches(*filter, name))))
      continue;
    const auto size = folder ? 0 : entry.file_size(ignored);
    _entries.push_back({std::move(name), folder, ignored ? 0 : size});
  }
  std::sort(_entries.begin(), _entries.end(), [](const entry_t &a, const entry_t &b) {
    if (a.folder != b.folder)
      return a.folder;
    return less_name(a.name, b.name);
  });
}

void file_picker_t::navigate(std::string folder)
{
  std::error_code error;
  auto path = to_path(folder);
  if (auto absolute = fs::absolute(path, error); !error)
    path = absolute.lexically_normal();
  // "C:" names the drive's current folder; "C:\" is what was meant.
  if (path.has_root_name() && !path.has_root_directory())
    path /= fs::path(u8"/").make_preferred();
  _folder = to_utf8(path);
  _path_text = _folder;
  _status.clear();
  _replace.clear();
  reload();
}

void file_picker_t::up()
{
  const auto path = to_path(_folder);
  if (!path.has_relative_path())
    return;
  auto parent = path.parent_path();
  // "/home/me/" has "/home/me" for a parent; one more step is the parent meant.
  if (!path.has_filename())
    parent = parent.parent_path();
  const std::string from = to_utf8(path.has_filename() ? path.filename() : path.parent_path().filename());
  navigate(to_utf8(parent));
  // Land on the folder that was left.
  for (std::size_t i = 0; i < _entries.size(); ++i)
  {
    if (_entries[i].name == from)
    {
      select_row(int(i), modifier_t::none);
      keep_in_view(int(i));
      break;
    }
  }
}

void file_picker_t::keep_in_view(int row)
{
  if (row < 0)
    return;
  const float height = list_height();
  const float top = float(row * row_height);
  if (top < _scroll)
    _scroll = top;
  else if (top + row_height > _scroll + height)
    _scroll = top + row_height - height;
  _scroll = std::max(0.0f, _scroll);
}

void file_picker_t::select_row(int row, modifier_t modifiers)
{
  if (row < 0 || row >= int(_entries.size()))
    return;
  const bool add = multiple() && (has(modifiers, modifier_t::control) || has(modifiers, modifier_t::super));
  const bool range = multiple() && has(modifiers, modifier_t::shift) && _anchor >= 0;
  if (range)
  {
    _selection.clear();
    for (int i = std::min(_anchor, row); i <= std::max(_anchor, row); ++i)
      _selection.push_back(i);
  }
  else if (add)
  {
    if (auto it = std::find(_selection.begin(), _selection.end(), row); it != _selection.end())
      _selection.erase(it);
    else
      _selection.push_back(row);
    _anchor = row;
  }
  else
  {
    _selection.assign(1, row);
    _anchor = row;
  }
  _cursor = row;
  _status.clear();
  _replace.clear();
  // The name field follows a chosen file, as it does in the system's dialogs.
  const auto &entry = _entries[std::size_t(row)];
  if (!entry.folder && props.mode != vui::file_dialog_mode_t::folder)
    _name_text = _selection.size() == 1 ? entry.name : std::string();
}

void file_picker_t::move_cursor(int row, modifier_t modifiers)
{
  if (_entries.empty())
    return;
  row = std::clamp(row, 0, int(_entries.size()) - 1);
  // Moving with Ctrl alone would only move the cursor; here every move selects.
  select_row(row, has(modifiers, modifier_t::shift) ? modifier_t::shift : modifier_t::none);
  keep_in_view(row);
}

void file_picker_t::answer(std::vector<std::string> paths, scope_t &scope)
{
  if (_answered)
    return;
  _answered = true;
  emit(chosen, file_chosen_event_t{this, std::move(paths)}, scope);
}

void file_picker_t::open_row(int row, scope_t &scope)
{
  if (row < 0 || row >= int(_entries.size()))
    return;
  const auto &entry = _entries[std::size_t(row)];
  const auto path = to_utf8(to_path(_folder) / to_path(entry.name));
  if (entry.folder)
  {
    navigate(path);
    return;
  }
  if (props.mode == vui::file_dialog_mode_t::save)
  {
    _name_text = entry.name;
    accept(scope);
    return;
  }
  answer({path}, scope);
}

void file_picker_t::accept(scope_t &scope)
{
  const auto folder = to_path(_folder);
  const bool save = props.mode == vui::file_dialog_mode_t::save;

  if (props.mode == vui::file_dialog_mode_t::folder)
  {
    if (_selection.size() == 1 && _entries[std::size_t(_selection.front())].folder)
      answer({to_utf8(folder / to_path(_entries[std::size_t(_selection.front())].name))}, scope);
    else
      answer({_folder}, scope);
    return;
  }

  // What was typed, unless it is only the name of the one row selected.
  const bool typed = !_name_text.empty() && !(_selection.size() == 1 && _entries[std::size_t(_selection.front())].name == _name_text);
  if (typed || save)
  {
    if (_name_text.empty())
    {
      _status = "Type a name to save under";
      return;
    }
    auto path = folder / to_path(_name_text);
    std::error_code error;
    if (fs::is_directory(path, error))
    {
      navigate(to_utf8(path));
      _name_text.clear();
      return;
    }
    if (save)
    {
      if (!path.has_extension())
        path += to_path(default_extension(props, _filter));
      const auto chosen_path = to_utf8(path);
      if (fs::exists(path, error) && _replace != chosen_path)
      {
        _replace = chosen_path;
        _status = to_utf8(path.filename()) + " is already there";
        return;
      }
      if (!fs::is_directory(path.parent_path(), error))
      {
        _status = "There is no folder " + to_utf8(path.parent_path());
        return;
      }
      answer({chosen_path}, scope);
      return;
    }
    if (!fs::is_regular_file(path, error))
    {
      _status = "There is no file " + _name_text;
      return;
    }
    answer({to_utf8(path)}, scope);
    return;
  }

  if (_selection.empty())
  {
    _status = multiple() ? "Pick one or more files" : "Pick a file";
    return;
  }
  if (_selection.size() == 1 && _entries[std::size_t(_selection.front())].folder)
  {
    open_row(_selection.front(), scope);
    return;
  }
  std::vector<std::string> paths;
  auto rows = _selection;
  std::sort(rows.begin(), rows.end());
  for (int row : rows)
  {
    const auto &entry = _entries[std::size_t(row)];
    if (!entry.folder)
      paths.push_back(to_utf8(folder / to_path(entry.name)));
  }
  if (paths.empty())
  {
    _status = "Pick a file, not a folder";
    return;
  }
  if (!multiple())
    paths.resize(1);
  answer(std::move(paths), scope);
}

behaviour_t file_picker_t::behave(scope_t &scope)
{
  _filter = props.filters.empty() ? -1 : 0;
  std::string start = props.folder;
  std::error_code error;
  if (start.empty() || !fs::is_directory(to_path(start), error))
    start = to_utf8(fs::current_path(error));
  if (props.mode == vui::file_dialog_mode_t::save || props.mode == vui::file_dialog_mode_t::open)
    _name_text = props.name;
  navigate(start);
  if (props.mode == vui::file_dialog_mode_t::save && !_name_text.empty())
  {
    // A name to change: everything before its extension, ready to be typed over.
    _name_edit.select(0, to_utf8(to_path(_name_text).stem()).size());
    request_focus(scope, _name_edit.field());
  }
  else
    request_focus(scope, _list);

  scope.spawn(watch_buttons(scope));
  scope.spawn(watch_list(scope));
  scope.spawn(watch_keys(scope));
  scope.spawn(watch_wheel(scope));
  scope.spawn(watch_hover(scope));
  scope.spawn(watch_path(scope));
  scope.spawn(watch_name(scope));
  scope.spawn(watch_filter(scope));
  scope.spawn(watch_escape(scope, _path_edit.field()));
  scope.spawn(watch_escape(scope, _name_edit.field()));
  co_return;
}

behaviour_t file_picker_t::watch_buttons(scope_t &scope)
{
  auto presses = subscribe<press_event_t>(_up.press, _cancel.press, _accept.press);
  while (auto press = co_await presses)
  {
    if (press->source == &_up.press)
      up();
    else if (press->source == &_cancel.press)
      answer({}, scope);
    else
      accept(scope);
  }
}

behaviour_t file_picker_t::watch_list(scope_t &scope)
{
  auto drags = subscribe<drag_event_t>(_list);
  while (auto drag = co_await drags)
  {
    if (drag->phase != drag_phase_t::begin)
      continue;
    const int row = row_at(drag->position);
    if (row < 0)
      continue;
    if (drag->clicks >= 2)
      open_row(row, scope);
    else
      select_row(row, drag->modifiers);
  }
}

behaviour_t file_picker_t::watch_keys(scope_t &scope)
{
  auto keys = subscribe<key_event_t>(_list);
  while (auto key = co_await keys)
  {
    if (!key->pressed)
      continue;
    const int page = std::max(1, int(list_height() / row_height) - 1);
    switch (key->key)
    {
    case key_t::up:
      move_cursor(_cursor < 0 ? 0 : _cursor - 1, key->modifiers);
      break;
    case key_t::down:
      move_cursor(_cursor + 1, key->modifiers);
      break;
    case key_t::home:
      move_cursor(0, key->modifiers);
      break;
    case key_t::end:
      move_cursor(int(_entries.size()) - 1, key->modifiers);
      break;
    case key_t::page_up:
      move_cursor(_cursor - page, key->modifiers);
      break;
    case key_t::page_down:
      move_cursor(_cursor + page, key->modifiers);
      break;
    case key_t::enter:
    case key_t::keypad_enter:
      if (_selection.size() > 1)
        accept(scope);
      else
        open_row(_cursor, scope);
      break;
    case key_t::backspace:
      up();
      break;
    case key_t::escape:
      answer({}, scope);
      break;
    case key_t::a:
      if (multiple() && (has(key->modifiers, modifier_t::control) || has(key->modifiers, modifier_t::super)))
      {
        _selection.clear();
        for (int i = 0; i < int(_entries.size()); ++i)
        {
          if (!_entries[std::size_t(i)].folder)
            _selection.push_back(i);
        }
        _name_text.clear();
      }
      break;
    default:
      break;
    }
  }
}

behaviour_t file_picker_t::watch_wheel(scope_t &)
{
  auto wheels = subscribe<wheel_event_t>(_list);
  while (auto wheel = co_await wheels)
  {
    const float total = float(_entries.size() * row_height);
    const float most = std::max(0.0f, total - list_height());
    _scroll = std::clamp(_scroll - float(wheel->dy) * 3 * row_height, 0.0f, most);
  }
}

behaviour_t file_picker_t::watch_hover(scope_t &)
{
  auto hovers = subscribe<hover_event_t>(_list);
  while (auto hover = co_await hovers)
    _hover = hover->inside ? row_at(hover->position) : -1;
}

behaviour_t file_picker_t::watch_path(scope_t &scope)
{
  auto typed = subscribe<line_edit_event_t>(_path_edit.changed);
  auto entered = subscribe<line_edit_event_t>(_path_edit.submitted);
  auto events = merge(scope, typed, entered);
  while (auto event = co_await events)
  {
    if (event->index() == 0)
    {
      _path_text = std::get<0>(*event).text;
      continue;
    }
    const auto path = to_path(std::get<1>(*event).text);
    std::error_code error;
    if (fs::is_directory(path, error))
    {
      navigate(to_utf8(path));
      request_focus(scope, _list);
    }
    else if (fs::is_regular_file(path, error) && props.mode != vui::file_dialog_mode_t::folder)
    {
      navigate(to_utf8(path.parent_path()));
      _name_text = to_utf8(path.filename());
      accept(scope);
    }
    else
      _status = "There is no folder " + std::get<1>(*event).text;
  }
}

behaviour_t file_picker_t::watch_name(scope_t &scope)
{
  auto typed = subscribe<line_edit_event_t>(_name_edit.changed);
  auto entered = subscribe<line_edit_event_t>(_name_edit.submitted);
  auto events = merge(scope, typed, entered);
  while (auto event = co_await events)
  {
    if (event->index() == 0)
    {
      _name_text = std::get<0>(*event).text;
      _replace.clear();
      _status.clear();
    }
    else
      accept(scope);
  }
}

behaviour_t file_picker_t::watch_filter(scope_t &)
{
  auto changes = subscribe<select_event_t>(_filter_box.changed);
  while (auto change = co_await changes)
  {
    _filter = int(change->index);
    reload();
  }
}

behaviour_t file_picker_t::watch_escape(scope_t &scope, input_source_t &source)
{
  auto keys = subscribe<key_event_t>(source);
  while (auto key = co_await keys)
  {
    if (key->pressed && key->key == key_t::escape)
      answer({}, scope);
  }
}

// ---- vui::file_dialog

namespace
{
// Who the host waits for: the picker's answer, or the parent going away.
struct answer_signal_t
{
  vui::detail::display_impl_t *display = nullptr;
  vui::detail::waiter_t *waiter = nullptr;
  bool fired = false;

  void fire() noexcept
  {
    fired = true;
    if (auto *w = std::exchange(waiter, nullptr))
      display->ready(*w);
  }
};

class answer_awaitable_t : vui::detail::waiter_t
{
public:
  explicit answer_awaitable_t(answer_signal_t &signal) noexcept
    : _signal(&signal)
  {
  }
  answer_awaitable_t(const answer_awaitable_t &) = delete;
  answer_awaitable_t &operator=(const answer_awaitable_t &) = delete;
  ~answer_awaitable_t()
  {
    if (list)
      list->remove(*this);
    if (_signal->waiter == this)
      _signal->waiter = nullptr;
  }
  [[nodiscard]] bool await_ready() const noexcept
  {
    return _signal->fired;
  }
  void await_suspend(std::coroutine_handle<> continuation) noexcept
  {
    handle = continuation;
    _signal->waiter = this;
  }
  void await_resume() const noexcept
  {
  }

private:
  answer_signal_t *_signal;
};

// Closes the drawn dialog with the window it belongs to.
struct parent_watch_t final : vui::detail::window_attachment_t
{
  answer_signal_t *signal = nullptr;
  bool closed = false;

  void window_closing() noexcept override
  {
    closed = true;
    signal->fire();
  }
};

// The drawn dialog's window: the picker, with the close button as Cancel.
struct dialog_root_t
{
  vui::file_dialog_t options;
  file_picker_t picker;
  answer_signal_t *signal = nullptr;
  std::vector<std::string> paths;

  node_t view() const
  {
    return box_t{.color = clear, .align_x = align_t::stretch, .align_y = align_t::stretch, .children = {vui::mount(picker, options)}};
  }

  behaviour_t behave(scope_t &scope)
  {
    scope.spawn(watch_close(scope));
    auto chosen = subscribe<file_chosen_event_t>(picker.chosen);
    if (auto event = co_await chosen)
    {
      paths = std::move(event->paths);
      signal->fire();
    }
  }

  behaviour_t watch_close(scope_t &scope)
  {
    auto requests = scope.window().subscribe<vui::close_request_t>();
    if (co_await requests)
      signal->fire();
  }
};

std::string dialog_title(const vui::file_dialog_t &options)
{
  if (!options.title.empty())
    return options.title;
  switch (options.mode)
  {
  case vui::file_dialog_mode_t::save:
    return "Save";
  case vui::file_dialog_mode_t::folder:
    return "Choose a folder";
  default:
    return "Open";
  }
}
} // namespace

vio::task_t<std::expected<std::vector<std::string>, vio::error_t>> file_dialog(vui::window_t &parent, vui::file_dialog_t options, bool native)
{
  if (native)
  {
    auto answer = co_await parent.file_dialog(options);
    if (answer || answer.error().code != vio::errc::not_supported)
      co_return answer;
  }
  if (!parent)
    co_return std::unexpected(vio::make_error(vio::errc::canceled));

  auto &display = parent.impl()->display;
  const vui::extent_t size{720, 480};
  auto made = vui::window_t::create(display, vui::window_config_t{.title = dialog_title(options), .size = size, .min_size = {420, 300}});
  if (!made)
    co_return std::unexpected(made.error());
  auto window = std::move(*made);
  // Over the middle of the window it belongs to, where the window system lets a program say.
  if (auto at = parent.position())
  {
    const auto over = parent.size();
    (void)window.set_position({at->x + (over.width - size.width) / 2, at->y + (over.height - size.height) / 2});
  }

  answer_signal_t signal{.display = &display};
  parent_watch_t watch;
  watch.signal = &signal;
  parent.impl()->attach(watch);

  dialog_root_t root{.options = std::move(options), .signal = &signal};
  auto shown = vui::run(window, root);
  co_await answer_awaitable_t(signal);
  window.close();
  co_await std::move(shown);
  if (watch.closed)
    co_return std::unexpected(vio::make_error(vio::errc::canceled));
  co_return std::move(root.paths);
}
} // namespace vui
