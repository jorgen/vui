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

#if defined(VUI_HAVE_X11)

#include <doctest/doctest.h>

#include <algorithm>
#include <any>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <vio/event_loop.h>
#include <vui/vui.h>
#include <vio/operation/sleep.h>
#include <vio/task.h>

#include "drag_test_helpers.h"
#include "gui_test_helpers.h"

#include <dlfcn.h>

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

using namespace std::chrono_literals;
using namespace drag_test;

namespace
{
bool x11_available()
{
  Display *probe = XOpenDisplay(nullptr);
  if (!probe)
    return false;
  XCloseDisplay(probe);
  return true;
}

vui::display_t open_x11(vio::event_loop_t &loop)
{
  auto display = vui::display_t::open(loop, {.backend = "x11"});
  REQUIRE(display.has_value());
  CHECK(std::string(display->backend_name()) == "x11");
  return std::move(*display);
}

struct other_client_t
{
  Display *display = XOpenDisplay(nullptr);
  ~other_client_t()
  {
    XCloseDisplay(display);
  }

  void send_close(Window window)
  {
    XEvent event{};
    event.xclient.type = ClientMessage;
    event.xclient.window = window;
    event.xclient.message_type = XInternAtom(display, "WM_PROTOCOLS", False);
    event.xclient.format = 32;
    event.xclient.data.l[0] = static_cast<long>(XInternAtom(display, "WM_DELETE_WINDOW", False));
    event.xclient.data.l[1] = CurrentTime;
    XSendEvent(display, window, False, NoEventMask, &event);
    XFlush(display);
  }

  void send_key(Window window, KeySym sym, bool pressed)
  {
    XEvent event{};
    event.xkey.type = pressed ? KeyPress : KeyRelease;
    event.xkey.display = display;
    event.xkey.window = window;
    event.xkey.root = DefaultRootWindow(display);
    event.xkey.keycode = XKeysymToKeycode(display, sym);
    event.xkey.same_screen = True;
    XSendEvent(display, window, True, pressed ? KeyPressMask : KeyReleaseMask, &event);
    XFlush(display);
  }
};

struct xdnd_peer_t
{
  Display *display = XOpenDisplay(nullptr);
  Window root = DefaultRootWindow(display);
  Window window = None;
  std::map<std::string, std::string> offers;
  std::vector<XClientMessageEvent> messages;
  std::vector<std::string> requested;
  std::optional<std::string> converted;

  xdnd_peer_t(int x, int y, bool aware)
  {
    XSetWindowAttributes attributes{};
    attributes.override_redirect = True;
    attributes.event_mask = PropertyChangeMask;
    window = XCreateWindow(display, root, x, y, 120, 90, 0, CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect | CWEventMask, &attributes);
    if (aware)
    {
      long version = 5;
      XChangeProperty(display, window, atom("XdndAware"), XA_ATOM, 32, PropModeReplace, reinterpret_cast<unsigned char *>(&version), 1);
      XMapRaised(display, window);
    }
    XSync(display, False);
  }

  ~xdnd_peer_t()
  {
    XDestroyWindow(display, window);
    XCloseDisplay(display);
  }

  Atom atom(const std::string &name)
  {
    return XInternAtom(display, name.c_str(), False);
  }

  std::string name(Atom value)
  {
    if (value == None)
      return {};
    char *raw = XGetAtomName(display, value);
    std::string out = raw ? raw : "";
    if (raw)
      XFree(raw);
    return out;
  }

  void send(Window to, const char *type, long l1, long l2, long l3, long l4)
  {
    XEvent event{};
    event.xclient.type = ClientMessage;
    event.xclient.window = to;
    event.xclient.message_type = atom(type);
    event.xclient.format = 32;
    event.xclient.data.l[0] = static_cast<long>(window);
    event.xclient.data.l[1] = l1;
    event.xclient.data.l[2] = l2;
    event.xclient.data.l[3] = l3;
    event.xclient.data.l[4] = l4;
    XSendEvent(display, to, False, NoEventMask, &event);
    XFlush(display);
  }

  void offer(std::vector<std::string> actions)
  {
    XSetSelectionOwner(display, atom("XdndSelection"), window, CurrentTime);
    std::vector<Atom> types;
    for (const auto &[type, bytes] : offers)
      types.push_back(atom(type));
    XChangeProperty(display, window, atom("XdndTypeList"), XA_ATOM, 32, PropModeReplace, reinterpret_cast<unsigned char *>(types.data()), static_cast<int>(types.size()));
    std::vector<Atom> listed;
    for (const auto &action : actions)
      listed.push_back(atom(action));
    XChangeProperty(display, window, atom("XdndActionList"), XA_ATOM, 32, PropModeReplace, reinterpret_cast<unsigned char *>(listed.data()), static_cast<int>(listed.size()));
    XSync(display, False);
  }

  void enter(Window to)
  {
    std::vector<Atom> types;
    for (const auto &[type, bytes] : offers)
      types.push_back(atom(type));
    types.resize(std::max<std::size_t>(types.size(), 3), None);
    send(to, "XdndEnter", (5L << 24) | (offers.size() > 3 ? 1 : 0), static_cast<long>(types[0]), static_cast<long>(types[1]), static_cast<long>(types[2]));
  }

  void position(Window to, vui::point_t at, const char *action)
  {
    send(to, "XdndPosition", 0, (static_cast<long>(at.x) << 16) | static_cast<long>(at.y), 1000, static_cast<long>(atom(action)));
  }

  void convert(const char *target, Time time)
  {
    converted.reset();
    XConvertSelection(display, atom("XdndSelection"), atom(target), atom("VUI_TEST_DND"), window, time);
    XFlush(display);
  }

  std::vector<std::string> atoms_on(Window of, const char *property)
  {
    std::vector<std::string> out;
    Atom type = None;
    int format = 0;
    unsigned long count = 0;
    unsigned long remaining = 0;
    unsigned char *data = nullptr;
    XGetWindowProperty(display, of, atom(property), 0, 1024, False, XA_ATOM, &type, &format, &count, &remaining, &data);
    for (unsigned long i = 0; data && format == 32 && i < count; ++i)
      out.push_back(name(reinterpret_cast<Atom *>(data)[i]));
    if (data)
      XFree(data);
    return out;
  }

  void pump()
  {
    while (XPending(display) > 0)
    {
      XEvent event;
      XNextEvent(display, &event);
      if (event.type == ClientMessage)
        messages.push_back(event.xclient);
      else if (event.type == SelectionRequest)
        serve(event.xselectionrequest);
      else if (event.type == SelectionNotify)
        read(event.xselection);
    }
  }

  void serve(XSelectionRequestEvent &request)
  {
    requested.push_back(name(request.target));
    XSelectionEvent reply{};
    reply.type = SelectionNotify;
    reply.requestor = request.requestor;
    reply.selection = request.selection;
    reply.target = request.target;
    reply.time = request.time;
    const auto found = offers.find(name(request.target));
    if (found != offers.end())
    {
      XChangeProperty(display, request.requestor, request.property, request.target, 8, PropModeReplace, reinterpret_cast<const unsigned char *>(found->second.data()), static_cast<int>(found->second.size()));
      reply.property = request.property;
    }
    XSendEvent(display, request.requestor, False, 0, reinterpret_cast<XEvent *>(&reply));
    XFlush(display);
  }

  void read(XSelectionEvent &event)
  {
    converted.emplace();
    if (event.property == None)
      return;
    Atom type = None;
    int format = 0;
    unsigned long count = 0;
    unsigned long remaining = 0;
    unsigned char *data = nullptr;
    XGetWindowProperty(display, window, event.property, 0, 0x1fffffff, True, AnyPropertyType, &type, &format, &count, &remaining, &data);
    if (data && format == 8)
      converted->assign(reinterpret_cast<char *>(data), count);
    if (data)
      XFree(data);
  }

  std::optional<XClientMessageEvent> take(const char *type)
  {
    const Atom wanted = atom(type);
    const auto found = std::find_if(messages.begin(), messages.end(), [wanted](const XClientMessageEvent &each) { return each.message_type == wanted; });
    if (found == messages.end())
      return std::nullopt;
    const XClientMessageEvent out = *found;
    messages.erase(found);
    return out;
  }

  void move_pointer(Window to, vui::point_t at, unsigned state)
  {
    XEvent event{};
    event.xmotion.type = MotionNotify;
    event.xmotion.display = display;
    event.xmotion.window = to;
    event.xmotion.root = root;
    event.xmotion.time = 2000;
    event.xmotion.x_root = static_cast<int>(at.x);
    event.xmotion.y_root = static_cast<int>(at.y);
    event.xmotion.state = state | Button1Mask;
    event.xmotion.same_screen = True;
    XSendEvent(display, to, False, PointerMotionMask, &event);
    XFlush(display);
  }

  void release_button(Window to, vui::point_t at, unsigned state = 0)
  {
    XEvent event{};
    event.xbutton.type = ButtonRelease;
    event.xbutton.display = display;
    event.xbutton.window = to;
    event.xbutton.root = root;
    event.xbutton.time = 3000;
    event.xbutton.x_root = static_cast<int>(at.x);
    event.xbutton.y_root = static_cast<int>(at.y);
    event.xbutton.state = state | Button1Mask;
    event.xbutton.button = Button1;
    event.xbutton.same_screen = True;
    XSendEvent(display, to, False, ButtonReleaseMask, &event);
    XFlush(display);
  }

  void press_button(Window to)
  {
    XEvent event{};
    event.xbutton.type = ButtonPress;
    event.xbutton.display = display;
    event.xbutton.window = to;
    event.xbutton.root = root;
    event.xbutton.time = 2000;
    event.xbutton.x = 10;
    event.xbutton.y = 10;
    event.xbutton.button = Button1;
    event.xbutton.same_screen = True;
    XSendEvent(display, to, False, ButtonPressMask, &event);
    XFlush(display);
  }
};

vio::task_t<void> hold_left_button(xdnd_peer_t &peer, vui::window_t &window)
{
  auto buttons = window.subscribe<vui::pointer_button_event_t>();
  peer.press_button(static_cast<Window>(window.native().id));
  const auto pressed = co_await buttons;
  REQUIRE(pressed.has_value());
  REQUIRE(pressed->pressed);
}

vio::task_t<vui::point_t> placed(vio::event_loop_t &loop, vui::window_t &window)
{
  co_await vio::sleep(loop, 100ms);
  co_return *window.position();
}

vio::task_t<void> pump(vio::event_loop_t &loop, xdnd_peer_t &peer, const bool &stop)
{
  while (!stop)
  {
    peer.pump();
    co_await vio::sleep(loop, 1ms);
  }
}

vio::task_t<XClientMessageEvent> message(vio::event_loop_t &loop, xdnd_peer_t &peer, const char *type)
{
  for (;;)
  {
    if (auto found = peer.take(type))
      co_return *found;
    co_await vio::sleep(loop, 1ms);
  }
}

vio::task_t<std::string> conversion(vio::event_loop_t &loop, xdnd_peer_t &peer, const char *target, Time time)
{
  peer.convert(target, time);
  while (!peer.converted)
    co_await vio::sleep(loop, 1ms);
  co_return *peer.converted;
}

std::vector<std::byte> bytes_of(std::string_view text)
{
  return {reinterpret_cast<const std::byte *>(text.data()), reinterpret_cast<const std::byte *>(text.data()) + text.size()};
}

constexpr auto every_action = vui::drop_action_t::copy | vui::drop_action_t::move | vui::drop_action_t::link;
} // namespace

TEST_CASE("x11: a mapped window delivers its first frame at the size asked for")
{
  if (!x11_available())
    return;
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_x11(loop);
    {
      auto window = vui::window_t::create(display, {.title = "first frame", .size = {320, 200}});
      REQUIRE(window.has_value());
      auto frame = co_await window->frame();
      REQUIRE(frame.has_value());
      CHECK(frame->framebuffer == vui::extent_t{320, 200});
      CHECK(window->visible());
      auto native = window->native();
      CHECK(native.platform == vui::platform_t::x11);
      CHECK(native.id != 0);
    }
    loop.stop();
  }(loop));
}

TEST_CASE("x11: a size change comes back as a resize")
{
  if (!x11_available())
    return;
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_x11(loop);
    {
      auto window = vui::window_t::create(display, {.size = {200, 200}});
      co_await window->frame();
      auto sizes = window->subscribe<vui::resize_event_t>();
      REQUIRE(window->set_size({410, 270}).has_value());
      for (;;)
      {
        auto resized = co_await sizes;
        REQUIRE(resized.has_value());
        if (resized->size == vui::extent_t{410, 270})
          break;
      }
      CHECK(window->framebuffer_size() == vui::extent_t{410, 270});
      auto frame = co_await window->frame();
      CHECK(frame->damaged);
    }
    loop.stop();
  }(loop));
}

TEST_CASE("x11: WM_DELETE_WINDOW from another client is a close request")
{
  if (!x11_available())
    return;
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_x11(loop);
    {
      auto window = vui::window_t::create(display);
      co_await window->frame();
      other_client_t other;
      auto requests = window->subscribe<vui::close_request_t>();
      other.send_close(static_cast<Window>(window->native().id));
      auto request = co_await requests;
      CHECK(request.has_value());
    }
    loop.stop();
  }(loop));
}

TEST_CASE("x11: a key press yields a key event and its text")
{
  if (!x11_available())
    return;
  vio::event_loop_t loop;
  std::vector<vui::window_event_t> events;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::vector<vui::window_event_t> &events) -> vio::task_t<void> {
    auto display = open_x11(loop);
    {
      auto window = vui::window_t::create(display);
      co_await window->frame();
      auto keys = window->subscribe<vui::key_event_t, vui::text_event_t>();
      other_client_t other;
      const auto handle = static_cast<Window>(window->native().id);
      other.send_key(handle, XK_q, true);
      other.send_key(handle, XK_q, false);
      while (events.size() < 3)
      {
        auto event = co_await keys;
        REQUIRE(event.has_value());
        std::visit([&](auto &typed) { events.push_back(typed); }, *event);
      }
    }
    loop.stop();
  }(loop, events));
  REQUIRE(events.size() == 3);
  CHECK(std::get<vui::key_event_t>(events[0]).key == vui::key_t::q);
  CHECK(std::get<vui::key_event_t>(events[0]).pressed);
  CHECK(std::get<vui::text_event_t>(events[1]).text == "q");
  CHECK(!std::get<vui::key_event_t>(events[2]).pressed);
}

TEST_CASE("x11: clipboard text moves between two displays")
{
  if (!x11_available())
    return;
  vio::event_loop_t loop;
  std::string received;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::string &received) -> vio::task_t<void> {
    auto owner = open_x11(loop);
    auto reader = open_x11(loop);
    owner.set_clipboard_text("from vio \xc3\xa6\xc3\xb8\xc3\xa5");
    co_await vio::sleep(loop, 20ms);
    auto text = co_await reader.clipboard_text();
    REQUIRE(text.has_value());
    received = *text;
    loop.stop();
  }(loop, received));
  CHECK(received == "from vio \xc3\xa6\xc3\xb8\xc3\xa5");
}

TEST_CASE("x11: the primary selection moves between two displays apart from the clipboard")
{
  if (!x11_available())
    return;
  vio::event_loop_t loop;
  std::string primary, clipboard;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::string &primary, std::string &clipboard) -> vio::task_t<void> {
    auto owner = open_x11(loop);
    auto reader = open_x11(loop);
    CHECK(reader.has_primary_selection());
    owner.set_clipboard_text("copied");
    owner.set_primary_text("selected \xc3\xa6");
    co_await vio::sleep(loop, 20ms);
    auto got_primary = co_await reader.primary_text();
    auto got_clipboard = co_await reader.clipboard_text();
    REQUIRE(got_primary.has_value());
    REQUIRE(got_clipboard.has_value());
    primary = *got_primary;
    clipboard = *got_clipboard;
    loop.stop();
  }(loop, primary, clipboard));
  CHECK(primary == "selected \xc3\xa6");
  CHECK(clipboard == "copied");
}

TEST_CASE("x11: frames follow the clock while shown and stop while hidden")
{
  if (!x11_available())
    return;
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = vui::display_t::open(loop, {.backend = "x11", .frame_interval_ns = std::chrono::nanoseconds(10ms).count()});
    REQUIRE(display.has_value());
    {
      auto window = vui::window_t::create(*display);
      for (int i = 0; i < 5; ++i)
        REQUIRE((co_await window->frame()).has_value());
      window->hide();
      while (window->visible())
        co_await vio::sleep(loop, 5ms);
      bool hidden_frame = false;
      auto watcher = [](vui::window_t &window, bool &hidden_frame) -> vio::task_t<void> {
        auto frame = co_await window.frame();
        hidden_frame = frame.has_value() && !window.visible();
      }(*window, hidden_frame);
      co_await vio::sleep(loop, 80ms);
      CHECK(!watcher.done());
      window->show();
      co_await std::move(watcher);
      CHECK(!hidden_frame);
    }
    loop.stop();
  }(loop));
}

TEST_CASE("x11: timers keep running beside an open window")
{
  if (!x11_available())
    return;
  vio::event_loop_t loop;
  int ticks = 0;
  run_gui_test(loop, [](vio::event_loop_t &loop, int &ticks) -> vio::task_t<void> {
    auto display = open_x11(loop);
    {
      auto window = vui::window_t::create(display);
      co_await window->frame();
      for (int i = 0; i < 10; ++i)
      {
        co_await vio::sleep(loop, 5ms);
        ++ticks;
      }
    }
    loop.stop();
  }(loop, ticks));
  CHECK(ticks == 10);
}

TEST_CASE("x11: a drag from another client is reported with its data, answered and dropped")
{
  if (!x11_available())
    return;
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_x11(loop);
    {
      auto window = vui::window_t::create(display, {.title = "drop target", .size = {320, 200}});
      REQUIRE(window.has_value());
      co_await window->frame();
      window->drop_formats({"application/x-vui-test", "application/x-not-offered"});
      auto drops = window->subscribe<vui::drop_event_t>();
      const auto handle = static_cast<Window>(window->native().id);
      const auto origin = co_await placed(loop, *window);

      xdnd_peer_t source(0, 0, false);
      source.offers = {{"text/uri-list", "file:///tmp/vui%20test/a.txt\r\n# a comment\r\nfile://localhost/tmp/b\r\nhttps://example.org/c\r\n"},
                       {"text/plain;charset=utf-8", "dragged \xc3\xa6"},
                       {"application/x-vui-test", std::string("\x01\x00\x02", 3)},
                       {"text/html", "<b>dragged</b>"}};
      source.offer({"XdndActionCopy", "XdndActionMove"});
      bool stop = false;
      auto pumping = pump(loop, source, stop);

      source.enter(handle);
      source.position(handle, {origin.x + 12, origin.y + 20}, "XdndActionMove");
      auto entered = co_await drops;
      REQUIRE(entered.has_value());
      CHECK(entered->phase == vui::drop_phase_t::enter);
      CHECK(entered->position == vui::point_t{12, 20});
      CHECK(entered->allowed == (vui::drop_action_t::copy | vui::drop_action_t::move));
      CHECK(entered->action == vui::drop_action_t::none);
      REQUIRE(entered->data);
      CHECK(entered->data->paths == std::vector<std::string>{"/tmp/vui test/a.txt", "/tmp/b"});
      CHECK(entered->data->text == "dragged \xc3\xa6");
      REQUIRE(entered->data->formats.size() == 1);
      CHECK(entered->data->formats.front().name == "application/x-vui-test");
      CHECK(entered->data->formats.front().bytes == bytes_of(std::string("\x01\x00\x02", 3)));
      CHECK(entered->data->offers("text/html"));
      CHECK(entered->data->offers("text/plain"));
      CHECK(entered->data->offers("text/uri-list"));
      CHECK_FALSE(entered->data->offers("image/png"));
      CHECK(std::find(source.requested.begin(), source.requested.end(), "text/html") == source.requested.end());

      auto status = co_await message(loop, source, "XdndStatus");
      CHECK(static_cast<Window>(status.data.l[0]) == handle);
      CHECK((status.data.l[1] & 1) == 0);

      window->accept_drop(vui::drop_action_t::copy | vui::drop_action_t::move);
      status = co_await message(loop, source, "XdndStatus");
      CHECK((status.data.l[1] & 1) == 1);
      CHECK(source.name(static_cast<Atom>(status.data.l[4])) == "XdndActionMove");

      source.position(handle, {origin.x + 30, origin.y + 40}, "XdndActionCopy");
      auto over = co_await drops;
      REQUIRE(over.has_value());
      CHECK(over->phase == vui::drop_phase_t::over);
      CHECK(over->position == vui::point_t{30, 40});
      CHECK(over->data == entered->data);
      status = co_await message(loop, source, "XdndStatus");
      CHECK(source.name(static_cast<Atom>(status.data.l[4])) == "XdndActionCopy");

      window->accept_drop(vui::drop_action_t::link);
      status = co_await message(loop, source, "XdndStatus");
      CHECK((status.data.l[1] & 1) == 0);

      window->accept_drop(vui::drop_action_t::move);
      status = co_await message(loop, source, "XdndStatus");
      CHECK(source.name(static_cast<Atom>(status.data.l[4])) == "XdndActionMove");

      source.send(handle, "XdndDrop", 0, 1234, 0, 0);
      auto dropped = co_await drops;
      REQUIRE(dropped.has_value());
      CHECK(dropped->phase == vui::drop_phase_t::drop);
      CHECK(dropped->action == vui::drop_action_t::move);
      CHECK(dropped->position == vui::point_t{30, 40});
      CHECK(dropped->data == entered->data);
      auto finished = co_await message(loop, source, "XdndFinished");
      CHECK((finished.data.l[1] & 1) == 1);
      CHECK(source.name(static_cast<Atom>(finished.data.l[2])) == "XdndActionMove");
      CHECK(std::find(source.requested.begin(), source.requested.end(), "DELETE") == source.requested.end());
      CHECK(window->impl()->drop_answer == vui::drop_action_t::none);

      stop = true;
      co_await std::move(pumping);
    }
    loop.stop();
  }(loop));
}

TEST_CASE("x11: text dropped as a move is the dragging side's to delete, and a refused drop is a leave")
{
  if (!x11_available())
    return;
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_x11(loop);
    {
      auto window = vui::window_t::create(display, {.title = "drop target", .size = {320, 200}});
      REQUIRE(window.has_value());
      co_await window->frame();
      auto drops = window->subscribe<vui::drop_event_t>();
      const auto handle = static_cast<Window>(window->native().id);
      const auto origin = co_await placed(loop, *window);

      xdnd_peer_t source(0, 0, false);
      source.offers = {{"UTF8_STRING", "moved words"}};
      source.offer({});
      bool stop = false;
      auto pumping = pump(loop, source, stop);

      source.enter(handle);
      source.position(handle, {origin.x + 5, origin.y + 6}, "XdndActionMove");
      auto entered = co_await drops;
      REQUIRE(entered.has_value());
      REQUIRE(entered->data);
      CHECK(entered->data->text == "moved words");
      CHECK(entered->data->paths.empty());
      CHECK(entered->allowed == (vui::drop_action_t::copy | vui::drop_action_t::move));
      (void)co_await message(loop, source, "XdndStatus");
      window->accept_drop(vui::drop_action_t::move);
      (void)co_await message(loop, source, "XdndStatus");
      source.send(handle, "XdndDrop", 0, 1234, 0, 0);
      auto moved = co_await drops;
      REQUIRE(moved.has_value());
      CHECK(moved->action == vui::drop_action_t::move);
      auto finished = co_await message(loop, source, "XdndFinished");
      CHECK(source.name(static_cast<Atom>(finished.data.l[2])) == "XdndActionMove");
      while (std::find(source.requested.begin(), source.requested.end(), "DELETE") == source.requested.end())
        co_await vio::sleep(loop, 1ms);

      source.enter(handle);
      source.position(handle, {origin.x + 5, origin.y + 6}, "XdndActionCopy");
      auto again = co_await drops;
      REQUIRE(again.has_value());
      CHECK(again->phase == vui::drop_phase_t::enter);
      auto status = co_await message(loop, source, "XdndStatus");
      CHECK((status.data.l[1] & 1) == 0);
      source.send(handle, "XdndDrop", 0, 1234, 0, 0);
      auto refused = co_await drops;
      REQUIRE(refused.has_value());
      CHECK(refused->phase == vui::drop_phase_t::leave);
      finished = co_await message(loop, source, "XdndFinished");
      CHECK((finished.data.l[1] & 1) == 0);

      source.enter(handle);
      source.position(handle, {origin.x + 5, origin.y + 6}, "XdndActionCopy");
      (void)co_await drops;
      source.send(handle, "XdndLeave", 0, 0, 0, 0);
      auto left = co_await drops;
      REQUIRE(left.has_value());
      CHECK(left->phase == vui::drop_phase_t::leave);

      stop = true;
      co_await std::move(pumping);
    }
    loop.stop();
  }(loop));
}

TEST_CASE("x11: start_drag offers its data to the window under the pointer and reports what it did")
{
  if (!x11_available())
    return;
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_x11(loop);
    {
      auto window = vui::window_t::create(display, {.title = "drag source", .size = {200, 150}});
      REQUIRE(window.has_value());
      co_await window->frame();
      auto ends = window->subscribe<vui::drag_end_event_t, vui::pointer_button_event_t>();
      const auto handle = static_cast<Window>(window->native().id);

      xdnd_peer_t target(700, 500, true);
      const vui::point_t inside{740, 530};
      const vui::point_t outside{1100, 700};
      bool stop = false;
      auto pumping = pump(loop, target, stop);

      vui::drag_data_t data;
      data.paths = {"/tmp/vui test/a.txt"};
      data.text = "dragged";
      data.formats.push_back({"application/x-vui-test", bytes_of("five!")});
      CHECK_FALSE(window->start_drag(data, every_action));
      target.press_button(handle);
      (void)co_await ends;
      REQUIRE(window->start_drag(data, every_action));
      CHECK_FALSE(window->start_drag(data, every_action));

      target.move_pointer(handle, inside, 0);
      auto enter = co_await message(loop, target, "XdndEnter");
      CHECK(static_cast<Window>(enter.data.l[0]) == handle);
      CHECK((enter.data.l[1] >> 24) == 5);
      CHECK((enter.data.l[1] & 1) == 1);
      const auto types = target.atoms_on(handle, "XdndTypeList");
      for (const char *type : {"application/x-vui-test", "text/uri-list", "text/plain;charset=utf-8", "UTF8_STRING", "text/plain"})
        CHECK(std::find(types.begin(), types.end(), type) != types.end());
      CHECK(target.atoms_on(handle, "XdndActionList") == std::vector<std::string>{"XdndActionCopy", "XdndActionMove", "XdndActionLink"});
      auto position = co_await message(loop, target, "XdndPosition");
      CHECK((position.data.l[2] >> 16) == 740);
      CHECK((position.data.l[2] & 0xffff) == 530);
      CHECK(target.name(static_cast<Atom>(position.data.l[4])) == "XdndActionCopy");
      const auto early = co_await conversion(loop, target, "text/plain", CurrentTime);
      CHECK(early == "dragged");

      target.move_pointer(handle, {745, 535}, ShiftMask);
      co_await vio::sleep(loop, 20ms);
      CHECK_FALSE(target.take("XdndPosition").has_value());
      target.send(handle, "XdndStatus", 1, 0, 0, static_cast<long>(target.atom("XdndActionCopy")));
      position = co_await message(loop, target, "XdndPosition");
      CHECK((position.data.l[2] >> 16) == 745);
      CHECK(target.name(static_cast<Atom>(position.data.l[4])) == "XdndActionMove");

      target.release_button(handle, {745, 535}, ShiftMask);
      co_await vio::sleep(loop, 20ms);
      CHECK_FALSE(target.take("XdndDrop").has_value());
      target.send(handle, "XdndStatus", 1, 0, 0, static_cast<long>(target.atom("XdndActionMove")));
      auto drop = co_await message(loop, target, "XdndDrop");
      CHECK(drop.data.l[2] == 3000);
      const auto uris = co_await conversion(loop, target, "text/uri-list", 3000);
      CHECK(uris == "file:///tmp/vui%20test/a.txt\r\n");
      const auto own_format = co_await conversion(loop, target, "application/x-vui-test", 3000);
      CHECK(own_format == "five!");
      const auto not_offered = co_await conversion(loop, target, "image/png", 3000);
      CHECK(not_offered.empty());
      target.send(handle, "XdndFinished", 1, static_cast<long>(target.atom("XdndActionMove")), 0, 0);
      auto ended = co_await ends;
      REQUIRE(ended.has_value());
      REQUIRE(std::holds_alternative<vui::drag_end_event_t>(*ended));
      CHECK(std::get<vui::drag_end_event_t>(*ended).action == vui::drop_action_t::move);
      auto released = co_await ends;
      REQUIRE(released.has_value());
      REQUIRE(std::holds_alternative<vui::pointer_button_event_t>(*released));
      CHECK_FALSE(std::get<vui::pointer_button_event_t>(*released).pressed);
      CHECK_FALSE(window->start_drag(data, every_action));

      target.press_button(handle);
      (void)co_await ends;
      REQUIRE(window->start_drag(data, vui::drop_action_t::copy));
      target.move_pointer(handle, inside, 0);
      (void)co_await message(loop, target, "XdndEnter");
      position = co_await message(loop, target, "XdndPosition");
      CHECK(target.name(static_cast<Atom>(position.data.l[4])) == "XdndActionCopy");
      target.send(handle, "XdndStatus", 0, 0, 0, 0);
      target.release_button(handle, inside);
      (void)co_await message(loop, target, "XdndLeave");
      ended = co_await ends;
      REQUIRE(ended.has_value());
      CHECK(std::get<vui::drag_end_event_t>(*ended).action == vui::drop_action_t::none);
      (void)co_await ends;

      target.press_button(handle);
      (void)co_await ends;
      REQUIRE(window->start_drag(data, every_action));
      target.move_pointer(handle, inside, 0);
      (void)co_await message(loop, target, "XdndEnter");
      target.move_pointer(handle, outside, 0);
      (void)co_await message(loop, target, "XdndLeave");
      target.move_pointer(handle, inside, 0);
      (void)co_await message(loop, target, "XdndEnter");
      other_client_t keyboard;
      keyboard.send_key(handle, XK_Escape, true);
      (void)co_await message(loop, target, "XdndLeave");
      ended = co_await ends;
      REQUIRE(ended.has_value());
      CHECK(std::get<vui::drag_end_event_t>(*ended).action == vui::drop_action_t::none);

      stop = true;
      co_await std::move(pumping);
    }
    loop.stop();
  }(loop));
}

TEST_CASE("x11: a drag between two displays carries paths, text and a large format")
{
  if (!x11_available())
    return;
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto dragging = open_x11(loop);
    auto taking = open_x11(loop);
    {
      auto source = vui::window_t::create(dragging, {.title = "drag source", .size = {200, 150}});
      auto target = vui::window_t::create(taking, {.title = "drop target", .size = {200, 150}});
      REQUIRE(source.has_value());
      REQUIRE(target.has_value());
      co_await source->frame();
      co_await target->frame();
      (void)source->set_position({40, 40});
      (void)target->set_position({500, 300});
      const auto at = co_await placed(loop, *target);
      target->drop_formats({"application/x-vui-large"});
      auto drops = target->subscribe<vui::drop_event_t>();
      auto ends = source->subscribe<vui::drag_end_event_t>();
      xdnd_peer_t hand(0, 0, false);
      const auto handle = static_cast<Window>(source->native().id);

      std::string large(700'000, '\0');
      for (std::size_t i = 0; i < large.size(); ++i)
        large[i] = static_cast<char>(i * 31 + i / 251);
      vui::drag_data_t data;
      data.paths = {"/tmp/one", "/tmp/two \xc3\xa6"};
      data.text = "between displays";
      data.formats.push_back({"application/x-vui-large", bytes_of(large)});
      co_await hold_left_button(hand, *source);
      REQUIRE(source->start_drag(data, vui::drop_action_t::copy | vui::drop_action_t::move));

      hand.move_pointer(handle, {at.x + 50, at.y + 60}, 0);
      auto entered = co_await drops;
      REQUIRE(entered.has_value());
      CHECK(entered->phase == vui::drop_phase_t::enter);
      CHECK(entered->position == vui::point_t{50, 60});
      CHECK(entered->allowed == (vui::drop_action_t::copy | vui::drop_action_t::move));
      REQUIRE(entered->data);
      CHECK(entered->data->paths == data.paths);
      CHECK(entered->data->text == "between displays");
      REQUIRE(entered->data->formats.size() == 1);
      CHECK(entered->data->formats.front().bytes == bytes_of(large));
      CHECK_FALSE(entered->data->object.has_value());

      target->accept_drop(vui::drop_action_t::copy);
      co_await vio::sleep(loop, 50ms);
      hand.release_button(handle, {at.x + 55, at.y + 65});
      for (;;)
      {
        auto event = co_await drops;
        REQUIRE(event.has_value());
        if (event->phase == vui::drop_phase_t::over)
          continue;
        CHECK(event->phase == vui::drop_phase_t::drop);
        CHECK(event->action == vui::drop_action_t::copy);
        CHECK(event->position == vui::point_t{55, 65});
        break;
      }
      auto ended = co_await ends;
      REQUIRE(ended.has_value());
      CHECK(ended->action == vui::drop_action_t::copy);
    }
    loop.stop();
  }(loop));
}

TEST_CASE("x11: a drag dropped on a window of its own display hands back what it was started with")
{
  if (!x11_available())
    return;
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_x11(loop);
    {
      auto window = vui::window_t::create(display, {.title = "drag to itself", .size = {200, 150}});
      REQUIRE(window.has_value());
      co_await window->frame();
      (void)window->set_position({300, 200});
      const auto at = co_await placed(loop, *window);
      auto events = window->subscribe<vui::drop_event_t, vui::drag_end_event_t>();
      xdnd_peer_t hand(0, 0, false);
      const auto handle = static_cast<Window>(window->native().id);

      vui::drag_data_t data;
      data.object = 42;
      data.text = "its own";
      co_await hold_left_button(hand, *window);
      REQUIRE(window->start_drag(data, vui::drop_action_t::move));
      hand.move_pointer(handle, {at.x + 10, at.y + 10}, 0);
      auto entered = co_await events;
      REQUIRE(entered.has_value());
      const auto &enter = std::get<vui::drop_event_t>(*entered);
      CHECK(enter.phase == vui::drop_phase_t::enter);
      CHECK(enter.allowed == vui::drop_action_t::move);
      REQUIRE(enter.data);
      REQUIRE(enter.data->object.has_value());
      CHECK(std::any_cast<int>(enter.data->object) == 42);
      CHECK(enter.data->text == "its own");
      CHECK(enter.data->offers("text/plain"));

      window->accept_drop(vui::drop_action_t::move);
      hand.release_button(handle, {at.x + 10, at.y + 10});
      auto dropped = co_await events;
      REQUIRE(dropped.has_value());
      const auto &drop = std::get<vui::drop_event_t>(*dropped);
      CHECK(drop.phase == vui::drop_phase_t::drop);
      CHECK(drop.action == vui::drop_action_t::move);
      CHECK(drop.data == enter.data);
      auto ended = co_await events;
      REQUIRE(ended.has_value());
      CHECK(std::get<vui::drag_end_event_t>(*ended).action == vui::drop_action_t::move);
    }
    loop.stop();
  }(loop));
}

// ---- owner windows and a drag among the program's own windows (G111)

namespace
{
// The pointer while a button is held, played by another client. The server reports every move and
// the release to the window the button went down on, wherever the pointer is, saying where that is
// in the window and on the root: these are those events, sent rather than made by a pointer.
struct held_pointer_t
{
  Display *display = XOpenDisplay(nullptr);
  Window root = DefaultRootWindow(display);

  ~held_pointer_t()
  {
    XCloseDisplay(display);
  }

  // Where the window's content is on the root, as the server has it.
  vui::point_t origin(Window window)
  {
    int x = 0;
    int y = 0;
    Window child = None;
    XTranslateCoordinates(display, window, root, 0, 0, &x, &y, &child);
    return {static_cast<double>(x), static_cast<double>(y)};
  }

  void button(Window to, vui::point_t on_root, bool pressed)
  {
    const auto from = origin(to);
    XEvent event{};
    event.xbutton.type = pressed ? ButtonPress : ButtonRelease;
    event.xbutton.display = display;
    event.xbutton.window = to;
    event.xbutton.root = root;
    event.xbutton.time = 2000;
    event.xbutton.x = static_cast<int>(on_root.x - from.x);
    event.xbutton.y = static_cast<int>(on_root.y - from.y);
    event.xbutton.x_root = static_cast<int>(on_root.x);
    event.xbutton.y_root = static_cast<int>(on_root.y);
    event.xbutton.state = pressed ? 0 : Button1Mask;
    event.xbutton.button = Button1;
    event.xbutton.same_screen = True;
    XSendEvent(display, to, False, pressed ? ButtonPressMask : ButtonReleaseMask, &event);
    XFlush(display);
  }

  void move(Window to, vui::point_t on_root)
  {
    const auto from = origin(to);
    XEvent event{};
    event.xmotion.type = MotionNotify;
    event.xmotion.display = display;
    event.xmotion.window = to;
    event.xmotion.root = root;
    event.xmotion.time = 2000;
    event.xmotion.x = static_cast<int>(on_root.x - from.x);
    event.xmotion.y = static_cast<int>(on_root.y - from.y);
    event.xmotion.x_root = static_cast<int>(on_root.x);
    event.xmotion.y_root = static_cast<int>(on_root.y);
    event.xmotion.state = Button1Mask;
    event.xmotion.same_screen = True;
    XSendEvent(display, to, False, PointerMotionMask, &event);
    XFlush(display);
  }

  std::vector<std::string> atoms(Window of, const char *property)
  {
    std::vector<std::string> out;
    Atom type = None;
    int format = 0;
    unsigned long count = 0;
    unsigned long remaining = 0;
    unsigned char *data = nullptr;
    XGetWindowProperty(display, of, XInternAtom(display, property, False), 0, 1024, False, XA_ATOM, &type, &format, &count, &remaining, &data);
    for (unsigned long i = 0; data && format == 32 && i < count; ++i)
    {
      char *name = XGetAtomName(display, reinterpret_cast<Atom *>(data)[i]);
      out.emplace_back(name ? name : "");
      if (name)
        XFree(name);
    }
    if (data)
      XFree(data);
    return out;
  }

  // A CARDINAL/32 property's one value, std::nullopt when the window has none.
  std::optional<unsigned long> cardinal(Window of, const char *property)
  {
    Atom type = None;
    int format = 0;
    unsigned long count = 0;
    unsigned long remaining = 0;
    unsigned char *data = nullptr;
    XGetWindowProperty(display, of, XInternAtom(display, property, False), 0, 1, False, XA_CARDINAL, &type, &format, &count, &remaining, &data);
    std::optional<unsigned long> out;
    // Xlib hands a 32-bit item back in a long, sign-extended.
    if (data && type == XA_CARDINAL && format == 32 && count == 1)
      out = reinterpret_cast<unsigned long *>(data)[0] & 0xffffffffUL;
    if (data)
      XFree(data);
    return out;
  }

  // The window this one is transient for, None when it says none.
  Window transient_for(Window of)
  {
    Window owner = None;
    return XGetTransientForHint(display, of, &owner) ? owner : None;
  }
};

template <typename Done>
vio::task_t<bool> until(vio::event_loop_t &loop, Done done, std::chrono::milliseconds limit = 3s)
{
  for (auto waited = 0ms; waited < limit; waited += 2ms)
  {
    if (done())
      co_return true;
    co_await vio::sleep(loop, 2ms);
  }
  co_return done();
}

Window id_of(vui::window_t &window)
{
  return static_cast<Window>(window.native().id);
}

vui::window_t placed_window(vui::display_t &display, const char *title, vui::extent_t size, vui::point_t place, const vui::window_t *owner = nullptr)
{
  auto window = vui::window_t::create(display, {.title = title, .size = size, .owner = owner});
  REQUIRE(window.has_value());
  REQUIRE(window->impl()->backend->move_content_to(place) == 0);
  return std::move(*window);
}

// A window to drag from, one to drop on and a small one to carry, and what each of them hears.
struct drag_stage_t
{
  vui::window_t source;
  vui::window_t target;
  vui::window_t carried;
  heard_t source_heard;
  heard_t target_heard;
  heard_t carried_heard;
  std::vector<vio::task_t<void>> listeners;
  held_pointer_t pointer;
  Window source_id = None;
  Window target_id = None;
  Window carried_id = None;
  vui::point_t source_at;
  vui::point_t target_at;

  vio::task_t<void> open(vio::event_loop_t &loop, vui::display_t &display)
  {
    source = placed_window(display, "drag source", {200, 150}, {60, 60});
    target = placed_window(display, "drag target", {200, 150}, {400, 80});
    carried = placed_window(display, "carried", {100, 70}, {700, 500});
    (void)co_await source.frame();
    (void)co_await target.frame();
    (void)co_await carried.frame();
    source_id = id_of(source);
    target_id = id_of(target);
    carried_id = id_of(carried);
    REQUIRE(co_await until(loop, [&] { return pointer.origin(source_id) == vui::point_t{60, 60} && pointer.origin(target_id) == vui::point_t{400, 80} && pointer.origin(carried_id) == vui::point_t{700, 500}; }));
    source_at = pointer.origin(source_id);
    target_at = pointer.origin(target_id);
    listeners.push_back(listen(source, source_heard));
    listeners.push_back(listen(target, target_heard));
    listeners.push_back(listen(carried, carried_heard));
  }

  vio::task_t<void> close()
  {
    source.close();
    target.close();
    carried.close();
    for (auto &listener : listeners)
      co_await std::move(listener);
  }

  [[nodiscard]] vui::point_t over_source(double x, double y) const
  {
    return {source_at.x + x, source_at.y + y};
  }
  [[nodiscard]] vui::point_t over_target(double x, double y) const
  {
    return {target_at.x + x, target_at.y + y};
  }
};

vui::drag_data_t panel_data(int which)
{
  vui::drag_data_t data;
  data.object = which;
  return data;
}

// XTEST, which makes the server's own pointer move and press, loaded if it is there: nothing links
// it, and only the test that is asked for by name in the environment uses it.
struct xtest_t
{
  void *library = dlopen("libXtst.so.6", RTLD_LAZY | RTLD_LOCAL);
  int (*motion)(Display *, int, int, int, unsigned long) = library ? reinterpret_cast<int (*)(Display *, int, int, int, unsigned long)>(dlsym(library, "XTestFakeMotionEvent")) : nullptr;
  int (*button)(Display *, unsigned, Bool, unsigned long) = library ? reinterpret_cast<int (*)(Display *, unsigned, Bool, unsigned long)>(dlsym(library, "XTestFakeButtonEvent")) : nullptr;

  explicit operator bool() const noexcept
  {
    return motion && button;
  }
};
} // namespace

TEST_CASE("x11: a window that belongs to another is transient for it, and stays when its owner closes")
{
  if (!x11_available())
    return;
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_x11(loop);
    {
      auto owner = vui::window_t::create(display, {.title = "owner", .size = {200, 150}});
      REQUIRE(owner.has_value());
      auto owned = vui::window_t::create(display, {.title = "owned", .size = {120, 90}, .owner = &*owner});
      REQUIRE(owned.has_value());
      auto plain = vui::window_t::create(display, {.title = "plain", .size = {120, 90}});
      REQUIRE(plain.has_value());
      (void)co_await owned->frame();
      (void)co_await plain->frame();
      held_pointer_t other;
      const auto owned_id = id_of(*owned);

      CHECK(other.transient_for(owned_id) == id_of(*owner));
      const auto state = other.atoms(owned_id, "_NET_WM_STATE");
      CHECK(std::find(state.begin(), state.end(), "_NET_WM_STATE_SKIP_TASKBAR") != state.end());
      CHECK(other.atoms(owned_id, "_NET_WM_WINDOW_TYPE") == std::vector<std::string>{"_NET_WM_WINDOW_TYPE_NORMAL"});
      CHECK(other.transient_for(id_of(*plain)) == None);
      CHECK(other.atoms(id_of(*plain), "_NET_WM_WINDOW_TYPE").empty());

      // The owner closes first: the window it owned is nobody's, and still there.
      owner->close();
      CHECK(co_await until(loop, [&] { return other.transient_for(owned_id) == None; }));
      owned->request_frame();
      CHECK((co_await owned->frame()).has_value());
    }
    loop.stop();
  }(loop));
}

TEST_CASE("x11: a see-through window says how much in _NET_WM_WINDOW_OPACITY, and an opaque one says nothing")
{
  if (!x11_available())
    return;
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_x11(loop);
    {
      auto window = vui::window_t::create(display, {.title = "opacity", .size = {200, 150}});
      REQUIRE(window.has_value());
      (void)co_await window->frame();
      held_pointer_t other;
      const auto id = id_of(*window);
      const auto opacity = [&] { return other.cardinal(id, "_NET_WM_WINDOW_OPACITY"); };
      CHECK_FALSE(opacity().has_value());
      window->set_opacity(0.5f);
      REQUIRE(co_await until(loop, [&] { return opacity().has_value(); }));
      CHECK(*opacity() >= 0x7fffffffUL);
      CHECK(*opacity() <= 0x80000000UL);
      window->set_opacity(0.0f);
      CHECK(co_await until(loop, [&] { return opacity() == 0UL; }));
      window->set_opacity(1.0f);
      CHECK(co_await until(loop, [&] { return !opacity().has_value(); }));
      // Hidden, it is still the window's.
      window->hide();
      window->set_opacity(0.25f);
      window->show();
      CHECK(co_await until(loop, [&] { return opacity() == 0x40000000UL; }));
    }
    loop.stop();
  }(loop));
}

TEST_CASE("x11: a window's content is put where it is asked to be, shown or not yet, and its place is kept as it changes")
{
  if (!x11_available())
    return;
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_x11(loop);
    {
      held_pointer_t server;
      auto window = vui::window_t::create(display, {.title = "placed", .size = {200, 150}});
      REQUIRE(window.has_value());
      (void)co_await window->frame();
      const auto id = id_of(*window);
      auto *backend = window->impl()->backend.get();

      // The content's place, whatever frame a window manager has put around it.
      REQUIRE(backend->move_content_to({300, 220}) == 0);
      CHECK(co_await until(loop, [&] { return server.origin(id) == vui::point_t{300, 220}; }));
      CHECK(co_await until(loop, [&] { return *backend->content_position() == vui::point_t{300, 220}; }));

      // set_position() is the frame's corner, so the content is at it or right of and below it.
      REQUIRE(window->set_position({40, 60}).has_value());
      CHECK(co_await until(loop, [&] { return server.origin(id) != vui::point_t{300, 220}; }));
      co_await vio::sleep(loop, 50ms);
      const auto moved = server.origin(id);
      CHECK(moved.x >= 40);
      CHECK(moved.y >= 60);
      CHECK(moved.x < 140);
      CHECK(moved.y < 160);
      CHECK(*backend->content_position() == moved);

      // A window that is given its place before it is first shown comes up there.
      auto late = vui::window_t::create(display, {.title = "placed before shown", .size = {120, 90}, .visible = false});
      REQUIRE(late.has_value());
      auto *late_backend = late->impl()->backend.get();
      REQUIRE(late_backend->move_content_to({500, 300}) == 0);
      late->show();
      (void)co_await late->frame();
      CHECK(co_await until(loop, [&] { return server.origin(id_of(*late)) == vui::point_t{500, 300}; }));
      CHECK(co_await until(loop, [&] { return *late_backend->content_position() == vui::point_t{500, 300}; }));
    }
    loop.stop();
  }(loop));
}

TEST_CASE("x11: a drag among the program's windows carries one of them under the pointer, and the window below takes the drop")
{
  if (!x11_available())
    return;
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_x11(loop);
    {
      drag_stage_t stage;
      co_await stage.open(loop, display);
      auto &pointer = stage.pointer;

      CHECK(stage.source.carries_window());
      CHECK_FALSE(stage.source.start_local_drag(panel_data(7), {.carry = &stage.carried, .grab = {10, 5}}));
      pointer.button(stage.source_id, stage.over_source(20, 30), true);
      REQUIRE(co_await until(loop, [&] { return !stage.source_heard.said.empty(); }));
      REQUIRE(stage.source.start_local_drag(panel_data(7), {.carry = &stage.carried, .grab = {10, 5}}));

      // The carried window comes under the pointer, held where it was grabbed, and is no target:
      // the drag is over the source, which lies under it.
      CHECK(co_await until(loop, [&] { return pointer.origin(stage.carried_id) == stage.over_source(10, 25); }));
      CHECK(co_await until(loop, [&] { return stage.source_heard.said.size() >= 2; }));
      CHECK(stage.source_heard.take() == lines_t{"press", "enter 20,30"});
      REQUIRE(stage.source_heard.data);
      CHECK(std::any_cast<int>(stage.source_heard.data->object) == 7);

      // Over the target, with the pointer far outside the window it is held on.
      pointer.move(stage.source_id, stage.over_target(50, 50));
      CHECK(co_await until(loop, [&] { return !stage.target_heard.said.empty(); }));
      CHECK(stage.target_heard.take() == lines_t{"enter 50,50"});
      CHECK(stage.source_heard.take() == lines_t{"leave"});
      CHECK(co_await until(loop, [&] { return pointer.origin(stage.carried_id) == stage.over_target(40, 45); }));

      stage.target.accept_drop(vui::drop_action_t::move);
      pointer.move(stage.source_id, stage.over_target(60, 60));
      CHECK(co_await until(loop, [&] { return !stage.target_heard.said.empty(); }));
      CHECK(stage.target_heard.take() == lines_t{"over 60,60"});

      pointer.button(stage.source_id, stage.over_target(60, 60), false);
      CHECK(co_await until(loop, [&] { return stage.source_heard.said.size() >= 2; }));
      CHECK(stage.target_heard.take() == lines_t{"drop 60,60 move"});
      CHECK(stage.source_heard.take() == lines_t{"end move", "release"});
      CHECK(co_await until(loop, [&] { return pointer.origin(stage.carried_id) == stage.over_target(50, 55); }));
      CHECK(stage.carried_heard.take().empty());

      // A release the target did not answer leaves the carried window where it was let go.
      pointer.button(stage.source_id, stage.over_source(20, 30), true);
      REQUIRE(co_await until(loop, [&] { return !stage.source_heard.said.empty(); }));
      REQUIRE(stage.source.start_local_drag(panel_data(8), {.carry = &stage.carried, .grab = {10, 5}}));
      pointer.move(stage.source_id, stage.over_target(50, 50));
      CHECK(co_await until(loop, [&] { return !stage.target_heard.said.empty(); }));
      pointer.button(stage.source_id, stage.over_target(50, 50), false);
      CHECK(co_await until(loop, [&] { return stage.source_heard.said.size() >= 5; }));
      CHECK(stage.target_heard.take() == lines_t{"enter 50,50", "leave"});
      CHECK(stage.source_heard.take() == lines_t{"press", "enter 20,30", "leave", "end none", "release"});
      CHECK(co_await until(loop, [&] { return pointer.origin(stage.carried_id) == stage.over_target(40, 45); }));

      // Escape ends it whatever the target answered, and the key is nobody's.
      pointer.button(stage.source_id, stage.over_source(20, 30), true);
      REQUIRE(co_await until(loop, [&] { return !stage.source_heard.said.empty(); }));
      REQUIRE(stage.source.start_local_drag(panel_data(9), {.carry = &stage.carried, .grab = {10, 5}}));
      pointer.move(stage.source_id, stage.over_target(50, 50));
      CHECK(co_await until(loop, [&] { return !stage.target_heard.said.empty(); }));
      stage.target.accept_drop(vui::drop_action_t::move);
      other_client_t keyboard;
      keyboard.send_key(stage.source_id, XK_Escape, true);
      CHECK(co_await until(loop, [&] { return stage.source_heard.said.size() >= 4; }));
      CHECK(stage.target_heard.take() == lines_t{"enter 50,50", "leave"});
      CHECK(stage.source_heard.take() == lines_t{"press", "enter 20,30", "leave", "end none"});
      pointer.button(stage.source_id, stage.over_target(50, 50), false);
      CHECK(co_await until(loop, [&] { return !stage.source_heard.said.empty(); }));
      CHECK(stage.source_heard.take() == lines_t{"release"});
      CHECK_FALSE(stage.source.start_local_drag(panel_data(9)));
      co_await stage.close();
    }
    loop.stop();
  }(loop));
}

TEST_CASE("x11: the window a drag is held on may be the one it carries")
{
  if (!x11_available())
    return;
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_x11(loop);
    {
      drag_stage_t stage;
      co_await stage.open(loop, display);
      auto &pointer = stage.pointer;
      REQUIRE(stage.carried.impl()->backend->move_content_to(stage.over_source(10, 25)) == 0);
      REQUIRE(co_await until(loop, [&] { return pointer.origin(stage.carried_id) == stage.over_source(10, 25); }));

      // Held at 10,5, over the source.
      pointer.button(stage.carried_id, stage.over_source(20, 30), true);
      REQUIRE(co_await until(loop, [&] { return !stage.carried_heard.said.empty(); }));
      REQUIRE(stage.carried.start_local_drag(panel_data(3), {.carry = &stage.carried, .grab = {10, 5}}));
      CHECK(co_await until(loop, [&] { return !stage.source_heard.said.empty(); }));
      CHECK(stage.source_heard.take() == lines_t{"enter 20,30"});

      // The window moves under the pointer that holds it, so where the pointer is in that window
      // says nothing: where it is on the root does.
      pointer.move(stage.carried_id, stage.over_target(50, 50));
      CHECK(co_await until(loop, [&] { return !stage.target_heard.said.empty(); }));
      CHECK(stage.target_heard.take() == lines_t{"enter 50,50"});
      CHECK(stage.source_heard.take() == lines_t{"leave"});
      CHECK(co_await until(loop, [&] { return pointer.origin(stage.carried_id) == stage.over_target(40, 45); }));

      stage.target.accept_drop(vui::drop_action_t::move);
      pointer.move(stage.carried_id, stage.over_target(51, 50));
      CHECK(co_await until(loop, [&] { return !stage.target_heard.said.empty(); }));
      CHECK(stage.target_heard.take() == lines_t{"over 51,50"});
      pointer.button(stage.carried_id, stage.over_target(51, 50), false);
      CHECK(co_await until(loop, [&] { return stage.carried_heard.said.size() >= 3; }));
      CHECK(stage.target_heard.take() == lines_t{"drop 51,50 move"});
      CHECK(stage.carried_heard.take() == lines_t{"press", "end move", "release"});
      CHECK(co_await until(loop, [&] { return pointer.origin(stage.carried_id) == stage.over_target(41, 45); }));
      co_await stage.close();
    }
    loop.stop();
  }(loop));
}

TEST_CASE("x11: the window at a place is the topmost of the program's there, and none under another program's")
{
  if (!x11_available())
    return;
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_x11(loop);
    {
      held_pointer_t server;
      auto lower = placed_window(display, "lower", {200, 150}, {100, 100});
      auto upper = placed_window(display, "upper", {200, 150}, {200, 150});
      auto carried = placed_window(display, "carried", {100, 70}, {700, 500});
      (void)co_await lower.frame();
      (void)co_await upper.frame();
      (void)co_await carried.frame();
      REQUIRE(co_await until(loop, [&] { return server.origin(id_of(lower)) == vui::point_t{100, 100} && server.origin(id_of(upper)) == vui::point_t{200, 150} && server.origin(id_of(carried)) == vui::point_t{700, 500}; }));
      auto *backend = display.impl()->backend.get();
      const auto top_at = [&](vui::point_t place, vui::window_t *except = nullptr) {
        const auto found = backend->window_at(place, except ? except->impl() : nullptr);
        REQUIRE(found.has_value());
        return *found;
      };
      const vui::point_t both{250, 200};
      const vui::point_t only_lower{120, 120};
      const vui::point_t only_upper{380, 280};
      const vui::point_t neither{900, 700};
      const auto raise = [&](vui::window_t &window) -> vio::task_t<void> {
        XRaiseWindow(server.display, id_of(window));
        XSync(server.display, False);
        co_await vio::sleep(loop, 50ms);
      };

      co_await raise(upper);
      CHECK(top_at(both) == upper.impl());
      CHECK(top_at(only_lower) == lower.impl());
      CHECK(top_at(only_upper) == upper.impl());
      CHECK(top_at(neither) == nullptr);
      co_await raise(lower);
      CHECK(top_at(both) == lower.impl());
      CHECK(top_at(only_upper) == upper.impl());

      // The carried window over them: it is the top window there, and left out it is the one below.
      REQUIRE(carried.impl()->backend->move_content_to({240, 190}) == 0);
      co_await raise(carried);
      REQUIRE(co_await until(loop, [&] { return server.origin(id_of(carried)) == vui::point_t{240, 190}; }));
      CHECK(top_at(both) == carried.impl());
      CHECK(top_at(both, &carried) == lower.impl());
      co_await raise(upper);
      co_await raise(carried);
      CHECK(top_at(both, &carried) == upper.impl());
      // Where none of ours has its content, the carried window has nothing under it.
      REQUIRE(carried.impl()->backend->move_content_to({880, 680}) == 0);
      REQUIRE(co_await until(loop, [&] { return server.origin(id_of(carried)) == vui::point_t{880, 680}; }));
      CHECK(top_at(neither, &carried) == nullptr);
      CHECK(top_at(neither) == carried.impl());

      // Another program's window over both of ours: the place is not ours, with the carried window
      // above it or not. A window manager may keep a window it manages under one it does not, so
      // only without one is the carried window known to be on top.
      {
        xdnd_peer_t foreign(230, 180, true);
        CHECK(top_at(both) == nullptr);
        CHECK(top_at(only_lower) == lower.impl());
        REQUIRE(carried.impl()->backend->move_content_to({240, 190}) == 0);
        co_await raise(carried);
        REQUIRE(co_await until(loop, [&] { return server.origin(id_of(carried)) == vui::point_t{240, 190}; }));
        XWindowAttributes root{};
        XGetWindowAttributes(server.display, server.root, &root);
        if (!(root.all_event_masks & SubstructureRedirectMask))
          CHECK(top_at(both) == carried.impl());
        CHECK(top_at(both, &carried) == nullptr);
      }
      co_await vio::sleep(loop, 20ms);
      CHECK(top_at(both, &carried) == upper.impl());

      // A window that is not shown covers nothing.
      upper.hide();
      REQUIRE(co_await until(loop, [&] { return top_at(both, &carried) == lower.impl(); }));
      CHECK(top_at(only_upper) == nullptr);
    }
    loop.stop();
  }(loop));
}

// VUI_REAL_DRAG=1 moves the server's own pointer, so it is run where the desktop can be left alone
// (under Xvfb, with or without a window manager): the drag is then held by the real button, and
// what the server does with a held pointer and a window shown under it is the real thing.
TEST_CASE("x11: a real drag among the program's windows, held by the server's pointer")
{
  if (!x11_available() || !std::getenv("VUI_REAL_DRAG"))
    return;
  const xtest_t xtest;
  if (!xtest)
  {
    MESSAGE("libXtst.so.6 is not here: the real drag is not run");
    return;
  }
  vio::event_loop_t loop;
  run_gui_test(
    loop,
    [](vio::event_loop_t &loop, const xtest_t &xtest) -> vio::task_t<void> {
      auto display = open_x11(loop);
      {
        drag_stage_t stage;
        co_await stage.open(loop, display);
        auto &pointer = stage.pointer;
        const auto go = [&](vui::point_t to) -> vio::task_t<void> {
          xtest.motion(pointer.display, -1, static_cast<int>(to.x), static_cast<int>(to.y), 0);
          XSync(pointer.display, False);
          co_await vio::sleep(loop, 30ms);
        };
        const auto press = [&](bool down) {
          xtest.button(pointer.display, 1, down ? True : False, 0);
          XSync(pointer.display, False);
        };
        const auto last = [](const heard_t &heard) { return heard.said.empty() ? std::string() : heard.said.back(); };

        co_await go(stage.over_source(20, 30));
        press(true);
        REQUIRE(co_await until(loop, [&] { return last(stage.source_heard) == "press"; }));
        stage.source_heard.take();
        REQUIRE(stage.source.start_local_drag(panel_data(7), {.carry = &stage.carried, .grab = {10, 5}}));
        CHECK(co_await until(loop, [&] { return pointer.origin(stage.carried_id) == stage.over_source(10, 25); }));
        CHECK(co_await until(loop, [&] { return last(stage.source_heard) == "enter 20,30"; }));

        // Out of the source and across to the target: the button is held, so the server reports
        // the pointer to the source all the way, and the carried window is under it all the way.
        for (int step = 1; step <= 8; ++step)
          co_await go({stage.over_source(20, 30).x + (stage.over_target(50, 50).x - stage.over_source(20, 30).x) * step / 8, stage.over_source(20, 30).y + (stage.over_target(50, 50).y - stage.over_source(20, 30).y) * step / 8});
        CHECK(co_await until(loop, [&] { return last(stage.target_heard) == "enter 50,50" || last(stage.target_heard) == "over 50,50"; }));
        CHECK(co_await until(loop, [&] { return pointer.origin(stage.carried_id) == stage.over_target(40, 45); }));
        CHECK(std::find(stage.source_heard.said.begin(), stage.source_heard.said.end(), "leave") != stage.source_heard.said.end());

        // A window shown while the drag runs takes neither the pointer nor the drag, nor the
        // keyboard from whichever window has it.
        const auto focused = [&] {
          Window window = None;
          int revert = 0;
          XGetInputFocus(pointer.display, &window, &revert);
          return window;
        };
        const Window focused_before = focused();
        auto late = vui::window_t::create(display, {.title = "shown during the drag", .size = {120, 90}, .visible = false, .owner = &stage.source});
        REQUIRE(late.has_value());
        REQUIRE(late->impl()->backend->move_content_to(stage.over_target(20, 20)) == 0);
        late->show();
        (void)co_await late->frame();
        CHECK(co_await until(loop, [&] { return pointer.origin(id_of(*late)) == stage.over_target(20, 20); }));
        co_await vio::sleep(loop, 100ms);
        CHECK(focused() == focused_before);
        heard_t late_heard;
        auto late_listening = listen(*late, late_heard);
        co_await go(stage.over_target(60, 60));
        CHECK(co_await until(loop, [&] { return last(late_heard) == "enter 40,40" || last(late_heard) == "over 40,40"; }));
        late->hide();
        co_await vio::sleep(loop, 50ms);
        co_await go(stage.over_target(61, 60));
        CHECK(co_await until(loop, [&] { return last(stage.target_heard) == "enter 61,60" || last(stage.target_heard) == "over 61,60"; }));

        stage.target.accept_drop(vui::drop_action_t::move);
        co_await go(stage.over_target(62, 60));
        CHECK(co_await until(loop, [&] { return last(stage.target_heard) == "over 62,60"; }));
        press(false);
        CHECK(co_await until(loop, [&] { return last(stage.source_heard) == "release"; }));
        CHECK(last(stage.target_heard) == "drop 62,60 move");
        REQUIRE(stage.source_heard.said.size() >= 2);
        CHECK(stage.source_heard.said[stage.source_heard.said.size() - 2] == "end move");
        // Every move of the drag was the drag's.
        CHECK(std::none_of(stage.source_heard.said.begin(), stage.source_heard.said.end(), [](const std::string &line) { return line.starts_with("move"); }));
        CHECK(pointer.origin(stage.carried_id) == stage.over_target(52, 55));
        stage.source_heard.take();
        stage.target_heard.take();

        // The pointer is on the carried window now, where it held it: pressed there, the window
        // held is the one carried, back to the source.
        press(true);
        REQUIRE(co_await until(loop, [&] { return last(stage.carried_heard) == "press"; }));
        REQUIRE(stage.carried.start_local_drag(panel_data(8), {.carry = &stage.carried, .grab = {10, 5}}));
        for (int step = 1; step <= 8; ++step)
          co_await go({stage.over_target(62, 60).x + (stage.over_source(20, 30).x - stage.over_target(62, 60).x) * step / 8, stage.over_target(62, 60).y + (stage.over_source(20, 30).y - stage.over_target(62, 60).y) * step / 8});
        CHECK(co_await until(loop, [&] { return last(stage.source_heard) == "enter 20,30" || last(stage.source_heard) == "over 20,30"; }));
        CHECK(co_await until(loop, [&] { return pointer.origin(stage.carried_id) == stage.over_source(10, 25); }));
        press(false);
        CHECK(co_await until(loop, [&] { return last(stage.carried_heard) == "release"; }));
        CHECK(last(stage.source_heard) == "leave");
        CHECK(pointer.origin(stage.carried_id) == stage.over_source(10, 25));

        late->close();
        co_await std::move(late_listening);
        co_await stage.close();
      }
      loop.stop();
    }(loop, xtest),
    30s);
}

#endif
