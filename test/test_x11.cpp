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

#include "gui_test_helpers.h"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

using namespace std::chrono_literals;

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

#endif
