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

#include "portal_linux.h"

#include <cstdlib>

#include <vio/errc.h>

namespace vui::internal
{
namespace
{
constexpr const char *portal_name = "org.freedesktop.portal.Desktop";
constexpr const char *portal_path = "/org/freedesktop/portal/desktop";
constexpr const char *request_interface = "org.freedesktop.portal.Request";

std::string match_rule(const std::string &path)
{
  return "type='signal',interface='org.freedesktop.portal.Request',member='Response',path='" + path + "'";
}

dbus::message_t bus_call(const char *member, const std::string &argument)
{
  auto call = dbus::method_call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", member);
  call.signature = "s";
  dbus::writer_t w;
  w.string(argument);
  call.body = std::move(w.bytes);
  return call;
}

// An error that means there is no file chooser to ask, so the toolkit should draw its own.
bool no_portal(const std::string &error) noexcept
{
  static constexpr const char *names[] = {
    "org.freedesktop.DBus.Error.ServiceUnknown", "org.freedesktop.DBus.Error.NameHasNoOwner",   "org.freedesktop.DBus.Error.UnknownMethod",
    "org.freedesktop.DBus.Error.UnknownInterface", "org.freedesktop.DBus.Error.UnknownObject", "org.freedesktop.DBus.Error.Spawn.ServiceNotFound",
  };
  for (const char *name : names)
  {
    if (error == name)
      return true;
  }
  return false;
}

std::string default_title(file_dialog_mode_t mode)
{
  switch (mode)
  {
  case file_dialog_mode_t::save:
    return "Save";
  case file_dialog_mode_t::folder:
    return "Choose a folder";
  case file_dialog_mode_t::open_multiple:
    return "Open files";
  default:
    return "Open";
  }
}

// a(sa(us)): each filter's name and its globs, type 0.
void write_filter(dbus::writer_t &w, const file_filter_t &filter)
{
  w.begin_struct();
  w.string(filter.name);
  const auto patterns = w.begin_array(8);
  for (const auto &pattern : filter.patterns)
  {
    w.begin_struct();
    w.u32(0);
    w.string(pattern);
  }
  w.end_array(patterns);
}

int hex_digit(char c) noexcept
{
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}
} // namespace

std::vector<std::string> paths_from_uris(const std::vector<std::string> &uris)
{
  std::vector<std::string> paths;
  for (const auto &uri : uris)
  {
    std::string_view rest(uri);
    if (!rest.starts_with("file://"))
      continue;
    rest.remove_prefix(7);
    // file://host/path: the host, usually empty or localhost, is not part of the path.
    if (const auto slash = rest.find('/'); slash != 0)
    {
      if (slash == std::string_view::npos)
        continue;
      rest.remove_prefix(slash);
    }
    std::string path;
    for (std::size_t i = 0; i < rest.size(); ++i)
    {
      int high = 0, low = 0;
      if (rest[i] == '%' && i + 2 < rest.size() && (high = hex_digit(rest[i + 1])) >= 0 && (low = hex_digit(rest[i + 2])) >= 0)
      {
        path.push_back(char(high * 16 + low));
        i += 2;
      }
      else
        path.push_back(rest[i]);
    }
    paths.push_back(std::move(path));
  }
  return paths;
}

portal_t::portal_t(vio::event_loop_t &loop, std::string address)
  : _loop(loop)
  , _address(std::move(address))
{
}

portal_t::~portal_t() = default;

std::string portal_t::request_path(const std::string &token) const
{
  std::string sender = _bus ? _bus->unique_name() : std::string();
  if (!sender.empty() && sender.front() == ':')
    sender.erase(0, 1);
  for (char &c : sender)
  {
    if (c == '.')
      c = '_';
  }
  return std::string(portal_path) + "/request/" + sender + "/" + token;
}

void portal_t::open_file_dialog(std::shared_ptr<detail::file_dialog_request_t> request, std::string parent)
{
  auto pending = std::make_shared<pending_t>(pending_t{std::move(request), std::move(parent), {}});
  if (_bus && _bus->connected())
  {
    start(std::move(pending));
    return;
  }
  _waiting.push_back(std::move(pending));
  if (!_connecting)
    connect();
}

void portal_t::connect()
{
  const std::string address = _address.empty() ? dbus::session_bus_address() : _address;
  if (address.empty())
  {
    fail_all(vio::errc::not_supported);
    return;
  }
  // Never inside one of the old connection's callbacks: only open_file_dialog gets here.
  _bus = std::make_unique<dbus::connection_t>(_loop);
  _bus->on_message([this](const dbus::message_t &message) { on_message(message); });
  _bus->on_closed([this] {
    _connecting = false;
    fail_all(vio::errc::io_error);
  });
  _connecting = true;
  const int opened = _bus->connect(address, [this](int error) {
    _connecting = false;
    if (error)
    {
      fail_all(vio::errc::not_supported);
      return;
    }
    for (auto &pending : std::exchange(_waiting, {}))
      start(std::move(pending));
  });
  if (opened < 0)
  {
    _connecting = false;
    fail_all(vio::errc::not_supported);
  }
}

void portal_t::start(std::shared_ptr<pending_t> pending)
{
  auto &request = *pending->request;
  // The window closed while the bus was being reached.
  if (request.result)
    return;
  const auto &options = request.options;
  const bool save = options.mode == file_dialog_mode_t::save;
  const std::string token = "vui" + std::to_string(++_tokens);
  pending->path = request_path(token);
  // Listen before asking, so the answer cannot arrive before anyone listens.
  _bus->send(bus_call("AddMatch", match_rule(pending->path)));

  auto call = dbus::method_call(portal_name, portal_path, "org.freedesktop.portal.FileChooser", save ? "SaveFile" : "OpenFile");
  call.signature = "ssa{sv}";
  dbus::writer_t w;
  w.string(pending->parent);
  w.string(options.title.empty() ? default_title(options.mode) : options.title);
  const auto entries = w.begin_array(8);
  const auto entry = [&w](const char *key, const char *type) {
    w.begin_struct();
    w.string(key);
    w.signature(type);
  };
  entry("handle_token", "s");
  w.string(token);
  entry("modal", "b");
  w.boolean(true);
  if (!save)
  {
    entry("multiple", "b");
    w.boolean(options.mode == file_dialog_mode_t::open_multiple);
    entry("directory", "b");
    w.boolean(options.mode == file_dialog_mode_t::folder);
  }
  if (options.mode != file_dialog_mode_t::folder && !options.filters.empty())
  {
    entry("filters", "a(sa(us))");
    const auto filters = w.begin_array(8);
    for (const auto &filter : options.filters)
      write_filter(w, filter);
    w.end_array(filters);
    entry("current_filter", "(sa(us))");
    write_filter(w, options.filters.front());
  }
  if (!options.folder.empty())
  {
    // A byte string, with its terminating NUL.
    entry("current_folder", "ay");
    const auto bytes = w.begin_array(1);
    for (char c : options.folder)
      w.byte(std::uint8_t(c));
    w.byte(0);
    w.end_array(bytes);
  }
  if (save && !options.name.empty())
  {
    entry("current_name", "s");
    w.string(options.name);
  }
  w.end_array(entries);
  call.body = std::move(w.bytes);

  _shown[pending->path] = pending;
  std::weak_ptr<pending_t> weak = pending;
  request.abandon = [this, weak] {
    auto pending = weak.lock();
    if (!pending || !_shown.contains(pending->path))
      return;
    _shown.erase(pending->path);
    _bus->send(dbus::method_call(portal_name, pending->path, request_interface, "Close"));
    _bus->send(bus_call("RemoveMatch", match_rule(pending->path)));
  };
  _bus->send(std::move(call), [this, pending](const dbus::message_t &reply) {
    if (reply.type == dbus::message_type_t::error)
    {
      finish(pending, std::unexpected(no_portal(reply.error_name) ? vio::errc::not_supported : vio::errc::io_error));
      return;
    }
    dbus::reader_t r(reply.body, reply.big_endian);
    const auto handle = r.string();
    // A portal older than handle_token picks its own path; listen there instead.
    if (r.ok && !handle.empty() && handle != pending->path && _shown.contains(pending->path))
    {
      _shown.erase(pending->path);
      _bus->send(bus_call("RemoveMatch", match_rule(pending->path)));
      pending->path = handle;
      _shown[handle] = pending;
      _bus->send(bus_call("AddMatch", match_rule(handle)));
    }
  });
}

void portal_t::on_message(const dbus::message_t &message)
{
  if (message.type != dbus::message_type_t::signal || message.iface != request_interface || message.member != "Response")
    return;
  const auto it = _shown.find(message.path);
  if (it == _shown.end())
    return;
  const auto pending = it->second;

  // Response(u code, a{sv} results): 0 chosen, 1 cancelled, 2 ended some other way.
  dbus::reader_t r(message.body, message.big_endian);
  const auto code = r.u32();
  std::vector<std::string> uris;
  const auto end = r.begin_array(8);
  while (r.more(end))
  {
    r.align(8);
    const auto key = r.string();
    const auto type = r.signature();
    if (key == "uris" && type == "as")
    {
      const auto list_end = r.begin_array(4);
      while (r.more(list_end))
        uris.push_back(r.string());
    }
    else
      (void)r.skip(type);
  }
  if (!r.ok)
  {
    finish(pending, std::unexpected(vio::errc::protocol_error));
    return;
  }
  finish(pending, code == 0 ? paths_from_uris(uris) : std::vector<std::string>{});
}

void portal_t::finish(const std::shared_ptr<pending_t> &pending, detail::file_dialog_result_t result)
{
  if (auto it = _shown.find(pending->path); it != _shown.end() && it->second == pending)
  {
    _shown.erase(it);
    if (_bus && _bus->connected())
      _bus->send(bus_call("RemoveMatch", match_rule(pending->path)));
  }
  pending->request->finish(std::move(result));
}

void portal_t::fail_all(int error)
{
  auto waiting = std::exchange(_waiting, {});
  auto shown = std::exchange(_shown, {});
  for (auto &pending : waiting)
    pending->request->finish(std::unexpected(error));
  for (auto &[path, pending] : shown)
    pending->request->finish(std::unexpected(error));
}
} // namespace vui::internal
