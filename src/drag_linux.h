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

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "vui/events.h"

namespace vui::internal
{
inline constexpr std::string_view uri_list_name = "text/uri-list";
inline constexpr std::string_view plain_text_name = "text/plain";
inline constexpr std::array<std::string_view, 3> utf8_text_names{"text/plain;charset=utf-8", "UTF8_STRING", "text/plain"};

[[nodiscard]] constexpr drop_action_t first_of(drop_action_t set) noexcept
{
  for (auto action : {drop_action_t::copy, drop_action_t::move, drop_action_t::link})
  {
    if (has(set, action))
      return action;
  }
  return drop_action_t::none;
}

[[nodiscard]] constexpr drop_action_t proposed_by_keys(drop_action_t allowed, modifier_t modifiers) noexcept
{
  const bool keyed = has(modifiers, modifier_t::control) || has(modifiers, modifier_t::shift) || has(modifiers, modifier_t::alt);
  const auto asked = keyed ? by_keys(allowed, modifiers) : drop_action_t::none;
  return asked != drop_action_t::none ? asked : first_of(allowed);
}

[[nodiscard]] inline std::string to_uri_list(const std::vector<std::string> &paths)
{
  constexpr std::string_view hex = "0123456789ABCDEF";
  std::string out;
  for (const auto &path : paths)
  {
    const auto absolute = std::filesystem::absolute(std::filesystem::path(path)).string();
    out += "file://";
    for (const unsigned char c : absolute)
    {
      const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/' || c == '-' || c == '.' || c == '_' || c == '~';
      if (plain)
        out.push_back(static_cast<char>(c));
      else
      {
        out.push_back('%');
        out.push_back(hex[c >> 4]);
        out.push_back(hex[c & 15]);
      }
    }
    out += "\r\n";
  }
  return out;
}

[[nodiscard]] inline std::vector<std::string> paths_from_uri_list(std::string_view list)
{
  const auto digit = [](char c) -> int {
    if (c >= '0' && c <= '9')
      return c - '0';
    if (c >= 'a' && c <= 'f')
      return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
      return c - 'A' + 10;
    return -1;
  };
  std::vector<std::string> out;
  while (!list.empty())
  {
    const auto end = list.find_first_of("\r\n");
    std::string_view line = list.substr(0, end);
    list.remove_prefix(end == std::string_view::npos ? list.size() : end + 1);
    constexpr std::string_view scheme = "file://";
    if (!line.starts_with(scheme))
      continue;
    line.remove_prefix(scheme.size());
    const auto root = line.find('/');
    if (root == std::string_view::npos)
      continue;
    line.remove_prefix(root);
    std::string path;
    for (std::size_t i = 0; i < line.size(); ++i)
    {
      if (line[i] == '%' && i + 2 < line.size() && digit(line[i + 1]) >= 0 && digit(line[i + 2]) >= 0)
      {
        path.push_back(static_cast<char>(digit(line[i + 1]) * 16 + digit(line[i + 2])));
        i += 2;
      }
      else
        path.push_back(line[i]);
    }
    out.push_back(std::move(path));
  }
  return out;
}

struct drag_payload_t
{
  std::string name;
  std::shared_ptr<const std::string> bytes;
};

[[nodiscard]] inline std::vector<drag_payload_t> drag_payloads(const drag_data_t &data)
{
  std::vector<drag_payload_t> out;
  const auto named = [&out](std::string_view name) { return std::any_of(out.begin(), out.end(), [name](const drag_payload_t &each) { return each.name == name; }); };
  for (const auto &format : data.formats)
  {
    if (format.bytes.empty() || named(format.name))
      continue;
    out.push_back({format.name, std::make_shared<const std::string>(reinterpret_cast<const char *>(format.bytes.data()), format.bytes.size())});
  }
  if (!data.paths.empty() && !named(uri_list_name))
    out.push_back({std::string(uri_list_name), std::make_shared<const std::string>(to_uri_list(data.paths))});
  if (!data.text.empty())
  {
    const auto text = std::make_shared<const std::string>(data.text);
    for (const auto name : utf8_text_names)
    {
      if (!named(name))
        out.push_back({std::string(name), text});
    }
  }
  return out;
}

[[nodiscard]] inline std::vector<std::string> offered_names(const std::vector<std::string> &names)
{
  std::vector<std::string> out;
  for (const auto &name : names)
  {
    if (std::find(out.begin(), out.end(), name) == out.end())
      out.push_back(name);
  }
  const bool text = std::any_of(utf8_text_names.begin(), utf8_text_names.end(), [&out](std::string_view name) { return std::find(out.begin(), out.end(), name) != out.end(); });
  if (text && std::find(out.begin(), out.end(), plain_text_name) == out.end())
    out.emplace_back(plain_text_name);
  return out;
}

enum class drag_read_kind_t : std::uint8_t
{
  paths,
  text,
  format
};

struct drag_read_t
{
  drag_read_kind_t kind = drag_read_kind_t::format;
  std::string name;
};

[[nodiscard]] inline std::vector<drag_read_t> drag_reads(const std::vector<std::string> &names, const std::vector<std::string> &wanted)
{
  const auto offered = [&names](std::string_view name) { return std::find(names.begin(), names.end(), name) != names.end(); };
  std::vector<drag_read_t> out;
  if (offered(uri_list_name))
    out.push_back({drag_read_kind_t::paths, std::string(uri_list_name)});
  for (const auto name : utf8_text_names)
  {
    if (!offered(name))
      continue;
    out.push_back({drag_read_kind_t::text, std::string(name)});
    break;
  }
  for (const auto &name : wanted)
  {
    const bool queued = std::any_of(out.begin(), out.end(), [&name](const drag_read_t &each) { return each.kind == drag_read_kind_t::format && each.name == name; });
    if (offered(name) && !queued)
      out.push_back({drag_read_kind_t::format, name});
  }
  return out;
}

inline void store_drag_read(drag_data_t &into, const drag_read_t &read, std::string bytes)
{
  switch (read.kind)
  {
  case drag_read_kind_t::paths:
    into.paths = paths_from_uri_list(bytes);
    break;
  case drag_read_kind_t::text:
    while (!bytes.empty() && bytes.back() == '\0')
      bytes.pop_back();
    into.text = std::move(bytes);
    break;
  case drag_read_kind_t::format:
    into.formats.push_back({read.name, std::vector<std::byte>(reinterpret_cast<const std::byte *>(bytes.data()), reinterpret_cast<const std::byte *>(bytes.data()) + bytes.size())});
    break;
  }
}
} // namespace vui::internal
