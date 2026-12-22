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

// The file dialog on X11 and Wayland (G81): org.freedesktop.portal.FileChooser on the session bus,
// which GNOME, KDE and the wlroots desktops each answer with their own dialog. Without a session
// bus, or without a portal on it, a dialog is errc::not_supported, and vui::file_dialog draws one.

#pragma once

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "dbus_linux.h"
#include "vui/detail/core.h"

namespace vui::internal
{
class portal_t
{
public:
  // `address` is the bus to use; the session bus when empty.
  explicit portal_t(vio::event_loop_t &loop, std::string address = {});
  portal_t(const portal_t &) = delete;
  portal_t &operator=(const portal_t &) = delete;
  ~portal_t();

  // `parent` names the window it is for, as the portal spells it: "x11:<hex id>", or empty.
  void open_file_dialog(std::shared_ptr<detail::file_dialog_request_t> request, std::string parent);

private:
  struct pending_t
  {
    std::shared_ptr<detail::file_dialog_request_t> request;
    std::string parent;
    std::string path;
  };

  void connect();
  void start(std::shared_ptr<pending_t> pending);
  void on_message(const dbus::message_t &message);
  void finish(const std::shared_ptr<pending_t> &pending, detail::file_dialog_result_t result);
  void fail_all(int error);
  [[nodiscard]] std::string request_path(const std::string &token) const;

  vio::event_loop_t &_loop;
  std::string _address;
  std::unique_ptr<dbus::connection_t> _bus;
  bool _connecting = false;
  unsigned _tokens = 0;
  // Waiting for the bus to say hello.
  std::vector<std::shared_ptr<pending_t>> _waiting;
  // Shown, by the request object path the Response signal comes from.
  std::map<std::string, std::shared_ptr<pending_t>> _shown;
};

// What the portal answers with: file:// URIs, as paths. Anything else is left out.
[[nodiscard]] std::vector<std::string> paths_from_uris(const std::vector<std::string> &uris);
} // namespace vui::internal
