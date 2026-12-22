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

// G81 on Linux: the D-Bus wire format, and the portal's FileChooser asked over a private bus that a
// fake portal answers. The fake is built from the same connection class, as a service.

#if defined(__linux__)

#include <doctest/doctest.h>

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <sys/types.h>

#include <vio/event_loop.h>
#include <vio/operation/sleep.h>
#include <vio/task.h>

#include "dbus_linux.h"
#include "gui_test_helpers.h"
#include "portal_linux.h"
#include "vui/vui.h"

using namespace std::chrono_literals;
namespace dbus = vui::internal::dbus;

namespace
{
// A session bus of the test's own, from dbus-daemon. Empty where there is no dbus-daemon.
struct private_bus_t
{
  std::string address;
  long pid = 0;

  private_bus_t()
  {
    FILE *out = ::popen("dbus-daemon --session --fork --print-address=1 --print-pid=1 2>/dev/null", "r");
    if (!out)
      return;
    char line[512];
    if (std::fgets(line, sizeof line, out))
    {
      address = line;
      while (!address.empty() && (address.back() == '\n' || address.back() == '\r'))
        address.pop_back();
    }
    if (std::fgets(line, sizeof line, out))
      pid = std::atol(line);
    ::pclose(out);
  }
  ~private_bus_t()
  {
    if (pid > 0)
      ::kill(pid_t(pid), SIGTERM);
  }
};

// What the fake portal was asked.
struct asked_t
{
  std::string member, parent, title, token, current_name, current_folder, closed_path;
  bool multiple = false;
  bool directory = false;
  std::vector<std::string> filter_names;
  std::vector<std::string> patterns;
};

struct fake_portal_t : asked_t
{
  explicit fake_portal_t(vio::event_loop_t &loop)
    : bus(loop)
  {
  }

  void start(const std::string &address)
  {
    bus.on_message([this](const dbus::message_t &message) { handle(message); });
    REQUIRE(bus.connect(address, [this](int error) {
      REQUIRE(error == 0);
      auto call = dbus::method_call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName");
      call.signature = "su";
      dbus::writer_t w;
      w.string("org.freedesktop.portal.Desktop");
      w.u32(4);
      call.body = std::move(w.bytes);
      bus.send(std::move(call), [this](const dbus::message_t &reply) { named = reply.type == dbus::message_type_t::method_return; });
    }) == 0);
  }

  void handle(const dbus::message_t &m)
  {
    if (m.type != dbus::message_type_t::method_call)
      return;
    if (m.iface == "org.freedesktop.portal.Request" && m.member == "Close")
    {
      closed_path = m.path;
      bus.send(dbus::method_return(m));
      return;
    }
    if (m.iface != "org.freedesktop.portal.FileChooser")
      return;
    member = m.member;
    dbus::reader_t r(m.body, m.big_endian);
    parent = r.string();
    title = r.string();
    const auto end = r.begin_array(8);
    while (r.more(end))
    {
      r.align(8);
      const auto key = r.string();
      const auto type = r.signature();
      if (key == "handle_token")
        token = r.string();
      else if (key == "multiple")
        multiple = r.boolean();
      else if (key == "directory")
        directory = r.boolean();
      else if (key == "current_name")
        current_name = r.string();
      else if (key == "current_folder")
      {
        const auto bytes_end = r.begin_array(1);
        while (r.more(bytes_end))
        {
          const auto c = r.byte();
          if (c)
            current_folder.push_back(char(c));
        }
      }
      else if (key == "filters")
      {
        const auto filters_end = r.begin_array(8);
        while (r.more(filters_end))
        {
          r.align(8);
          filter_names.push_back(r.string());
          const auto patterns_end = r.begin_array(8);
          while (r.more(patterns_end))
          {
            r.align(8);
            (void)r.u32();
            patterns.push_back(r.string());
          }
        }
      }
      else
        (void)r.skip(type);
    }
    CHECK(r.ok);

    std::string sender = m.sender.substr(1);
    for (char &c : sender)
    {
      if (c == '.')
        c = '_';
    }
    const std::string path = "/org/freedesktop/portal/desktop/request/" + sender + "/" + token;
    auto reply = dbus::method_return(m);
    reply.signature = "o";
    dbus::writer_t w;
    w.object_path(path);
    reply.body = std::move(w.bytes);
    bus.send(std::move(reply));
    if (!answer)
      return;

    auto response = dbus::make_signal(path, "org.freedesktop.portal.Request", "Response");
    response.signature = "ua{sv}";
    dbus::writer_t body;
    body.u32(code);
    const auto results = body.begin_array(8);
    // Something the client does not read first, which it has to skip.
    body.begin_struct();
    body.string("current_filter");
    body.signature("(sa(us))");
    body.begin_struct();
    body.string("Text");
    const auto globs = body.begin_array(8);
    body.begin_struct();
    body.u32(0);
    body.string("*.txt");
    body.end_array(globs);
    body.begin_struct();
    body.string("uris");
    body.signature("as");
    const auto list = body.begin_array(4);
    for (const auto &uri : uris)
      body.string(uri);
    body.end_array(list);
    body.end_array(results);
    response.body = std::move(body.bytes);
    bus.send(std::move(response));
  }

  dbus::connection_t bus;
  bool named = false;
  bool answer = true;
  std::uint32_t code = 0;
  std::vector<std::string> uris;
};

vio::task_t<bool> until(vio::event_loop_t &loop, const std::function<bool()> &done)
{
  for (int i = 0; i < 300; ++i)
  {
    if (done())
      co_return true;
    (void)co_await vio::sleep(loop, 10ms);
  }
  co_return done();
}

using request_ptr = std::shared_ptr<vui::detail::file_dialog_request_t>;

// Asks the portal on `address` once and waits for the answer. With `setup`, a fake portal set up by
// it answers, and `asked` is what it was asked.
request_ptr ask(const std::string &address, vui::file_dialog_t options, asked_t &asked, const std::function<void(fake_portal_t &)> &setup)
{
  vio::event_loop_t loop;
  auto request = std::make_shared<vui::detail::file_dialog_request_t>(std::move(options));
  run_gui_test(loop, [](vio::event_loop_t &loop, std::string address, request_ptr request, asked_t &asked, std::function<void(fake_portal_t &)> setup) -> vio::task_t<void> {
    {
      std::unique_ptr<fake_portal_t> fake;
      if (setup)
      {
        fake = std::make_unique<fake_portal_t>(loop);
        setup(*fake);
        fake->start(address);
        REQUIRE(co_await until(loop, [&] { return fake->named; }));
      }
      {
        vui::internal::portal_t portal(loop, address);
        portal.open_file_dialog(request, "x11:2a");
        CHECK(co_await until(loop, [&] { return request->result.has_value(); }));
      }
      if (fake)
        asked = *fake;
    }
    loop.stop();
  }(loop, address, request, asked, setup));
  return request;
}
} // namespace

TEST_CASE("portal: file URIs become paths, percent escapes decoded, a host dropped, other schemes left out")
{
  const auto paths = vui::internal::paths_from_uris({"file:///tmp/a%20b.txt", "file://localhost/home/me/x", "https://example.com/y", "file:///%C3%A6%2", "file:///plain"});
  CHECK(paths == std::vector<std::string>{"/tmp/a b.txt", "/home/me/x", "/\xC3\xA6%2", "/plain"});
}

TEST_CASE("dbus: a message survives encoding and decoding, and a reader skips what it does not want")
{
  auto call = dbus::method_call("org.example.Dest", "/org/example/obj", "org.example.Iface", "Do");
  call.signature = "sa{sv}u";
  dbus::writer_t w;
  w.string("first");
  const auto entries = w.begin_array(8);
  w.begin_struct();
  w.string("skip me");
  w.signature("a(sa(us))");
  const auto outer = w.begin_array(8);
  w.begin_struct();
  w.string("name");
  const auto inner = w.begin_array(8);
  w.begin_struct();
  w.u32(7);
  w.string("*.png");
  w.end_array(inner);
  w.end_array(outer);
  w.begin_struct();
  w.string("flag");
  w.signature("b");
  w.boolean(true);
  w.end_array(entries);
  w.u32(42);
  call.body = std::move(w.bytes);

  const auto bytes = dbus::encode(call, 9);
  dbus::message_t back;
  CHECK(dbus::decode(std::span(bytes).first(bytes.size() - 1), back) == 0);
  REQUIRE(dbus::decode(bytes, back) == std::ptrdiff_t(bytes.size()));
  CHECK(back.type == dbus::message_type_t::method_call);
  CHECK(back.serial == 9);
  CHECK(back.destination == "org.example.Dest");
  CHECK(back.path == "/org/example/obj");
  CHECK(back.iface == "org.example.Iface");
  CHECK(back.member == "Do");
  CHECK(back.signature == "sa{sv}u");

  dbus::reader_t r(back.body, back.big_endian);
  CHECK(r.string() == "first");
  const auto end = r.begin_array(8);
  bool flag = false;
  while (r.more(end))
  {
    r.align(8);
    const auto key = r.string();
    const auto type = r.signature();
    if (key == "flag")
      flag = r.boolean();
    else
      CHECK(r.skip(type).empty());
  }
  CHECK(flag);
  CHECK(r.u32() == 42);
  CHECK(r.ok);
}

TEST_CASE("portal: OpenFile asks with the options and answers with the paths the portal chose")
{
  private_bus_t bus;
  if (bus.address.empty())
  {
    MESSAGE("no dbus-daemon: skipped");
    return;
  }
  asked_t fake_seen;
  const auto *fake = &fake_seen;
  auto request = ask(bus.address, {.mode = vui::file_dialog_mode_t::open_multiple, .title = "Pick some", .folder = "/tmp", .filters = {{"Images", {"*.png", "*.jpg"}}, {"All", {"*"}}}}, fake_seen,
                     [](fake_portal_t &f) { f.uris = {"file:///tmp/one.png", "file:///tmp/two%20words.jpg"}; });
  CHECK(fake->member == "OpenFile");
  CHECK(fake->parent == "x11:2a");
  CHECK(fake->title == "Pick some");
  CHECK(fake->multiple);
  CHECK_FALSE(fake->directory);
  CHECK(fake->current_folder == "/tmp");
  CHECK(fake->filter_names == std::vector<std::string>{"Images", "All"});
  CHECK(fake->patterns == std::vector<std::string>{"*.png", "*.jpg", "*"});
  REQUIRE(request->result.has_value());
  REQUIRE(request->result->has_value());
  CHECK(**request->result == std::vector<std::string>{"/tmp/one.png", "/tmp/two words.jpg"});
}

TEST_CASE("portal: SaveFile suggests the name, and a cancelled dialog answers with no paths")
{
  private_bus_t bus;
  if (bus.address.empty())
  {
    MESSAGE("no dbus-daemon: skipped");
    return;
  }
  asked_t fake_seen;
  const auto *fake = &fake_seen;
  auto request = ask(bus.address, {.mode = vui::file_dialog_mode_t::save, .name = "notes.txt"}, fake_seen, [](fake_portal_t &f) {
    f.code = 1;
    f.uris = {"file:///ignored"};
  });
  CHECK(fake->member == "SaveFile");
  CHECK(fake->current_name == "notes.txt");
  CHECK(fake->title == "Save");
  REQUIRE(request->result.has_value());
  REQUIRE(request->result->has_value());
  CHECK((*request->result)->empty());
}

TEST_CASE("portal: a bus with no portal on it, or no bus at all, is not_supported")
{
  private_bus_t bus;
  asked_t fake;
  if (!bus.address.empty())
  {
    auto request = ask(bus.address, {}, fake, {});
    REQUIRE(request->result.has_value());
    REQUIRE_FALSE(request->result->has_value());
    CHECK(request->result->error() == vio::errc::not_supported);
  }
  auto request = ask("unix:path=/nonexistent/vui-test-bus", {}, fake, {});
  REQUIRE(request->result.has_value());
  REQUIRE_FALSE(request->result->has_value());
  CHECK(request->result->error() == vio::errc::not_supported);
}

TEST_CASE("portal: a window closing under its dialog asks the portal to close it")
{
  private_bus_t bus;
  if (bus.address.empty())
  {
    MESSAGE("no dbus-daemon: skipped");
    return;
  }
  vio::event_loop_t loop;
  std::string closed;
  int error = 0;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::string address, std::string &closed, int &error) -> vio::task_t<void> {
    fake_portal_t fake(loop);
    fake.answer = false;
    fake.start(address);
    REQUIRE(co_await until(loop, [&] { return fake.named; }));
    {
      vui::internal::portal_t portal(loop, address);
      auto request = std::make_shared<vui::detail::file_dialog_request_t>(vui::file_dialog_t{.mode = vui::file_dialog_mode_t::folder});
      portal.open_file_dialog(request, {});
      REQUIRE(co_await until(loop, [&] { return !fake.token.empty(); }));
      // What a window closing under its dialog does.
      request->window_closing();
      REQUIRE(request->result.has_value());
      error = request->result->has_value() ? 0 : request->result->error();
      CHECK(co_await until(loop, [&] { return !fake.closed_path.empty(); }));
      closed = fake.closed_path;
    }
    loop.stop();
  }(loop, bus.address, closed, error));
  CHECK(error == vio::errc::canceled);
  CHECK(closed.starts_with("/org/freedesktop/portal/desktop/request/"));
  CHECK(closed.ends_with("/vui1"));
}

#if defined(VUI_HAVE_X11)
TEST_CASE("portal: an X11 window's file dialog goes to the portal, named as the window's parent")
{
  if (!std::getenv("DISPLAY"))
  {
    MESSAGE("no X display: skipped");
    return;
  }
  private_bus_t bus;
  if (bus.address.empty())
  {
    MESSAGE("no dbus-daemon: skipped");
    return;
  }
  // The display reaches the session bus the first time a dialog is asked for.
  const char *before = std::getenv("DBUS_SESSION_BUS_ADDRESS");
  const std::string saved = before ? before : "";
  ::setenv("DBUS_SESSION_BUS_ADDRESS", bus.address.c_str(), 1);

  vio::event_loop_t loop;
  asked_t asked;
  std::string expected_parent;
  std::optional<std::expected<std::vector<std::string>, vio::error_t>> answer;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::string address, asked_t &asked, std::string &expected_parent, auto &answer) -> vio::task_t<void> {
    {
      fake_portal_t fake(loop);
      fake.uris = {"file:///home/me/chosen.txt"};
      fake.start(address);
      REQUIRE(co_await until(loop, [&] { return fake.named; }));
      auto display = vui::display_t::open(loop, {.backend = "x11"});
      REQUIRE(display.has_value());
      {
        auto window = vui::window_t::create(*display);
        REQUIRE(window.has_value());
        char parent[32];
        std::snprintf(parent, sizeof parent, "x11:%lx", static_cast<unsigned long>(window->native().id));
        expected_parent = parent;
        answer = co_await window->file_dialog({.mode = vui::file_dialog_mode_t::open});
      }
      asked = fake;
    }
    loop.stop();
  }(loop, bus.address, asked, expected_parent, answer));

  if (before)
    ::setenv("DBUS_SESSION_BUS_ADDRESS", saved.c_str(), 1);
  else
    ::unsetenv("DBUS_SESSION_BUS_ADDRESS");
  CHECK(asked.member == "OpenFile");
  CHECK(asked.parent == expected_parent);
  REQUIRE(answer.has_value());
  REQUIRE(answer->has_value());
  CHECK(**answer == std::vector<std::string>{"/home/me/chosen.txt"});
}
#endif

#endif
