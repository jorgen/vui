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

#if defined(_WIN32)

#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif

#include <doctest/doctest.h>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <variant>
#include <vector>

#include <vio/event_loop.h>
#include <vui/context.h>
#include <vui/ui/ui.h>
#include <vui/vui.h>
#include <vio/operation/sleep.h>
#include <vio/task.h>

#include "gui_test_helpers.h"

#include <windows.h>

#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <cwctype>

#include <d3d12.h>
#include <dxgi1_6.h>

using namespace std::chrono_literals;

namespace
{
vui::display_t open_win32(vio::event_loop_t &loop)
{
  auto display = vui::display_t::open(loop);
  REQUIRE(display.has_value());
  CHECK(std::string(display->backend_name()) == "win32");
  return std::move(*display);
}

HWND hwnd_of(vui::window_t &window)
{
  return static_cast<HWND>(window.native().handle);
}
} // namespace

TEST_CASE("win32: a shown window delivers its first frame at the size asked for")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_win32(loop);
    {
      auto window = vui::window_t::create(display, {.title = "first frame", .size = {320, 200}});
      REQUIRE(window.has_value());
      auto frame = co_await window->frame();
      REQUIRE(frame.has_value());
      CHECK(frame->framebuffer.width > 0);
      CHECK(window->native().platform == vui::platform_t::win32);
    }
    loop.stop();
  }(loop));
}

TEST_CASE("win32: a size change comes back as a resize")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_win32(loop);
    {
      auto window = vui::window_t::create(display, {.size = {200, 200}});
      co_await window->frame();
      const auto scale = window->scale();
      auto sizes = window->subscribe<vui::resize_event_t>();
      REQUIRE(window->set_size({410, 270}).has_value());
      auto resized = co_await sizes;
      REQUIRE(resized.has_value());
      CHECK(resized->size == vui::extent_t{410, 270});
      CHECK(resized->scale == scale);
    }
    loop.stop();
  }(loop));
}

TEST_CASE("win32: a see-through window is layered with its alpha, and not layered once opaque again")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_win32(loop);
    {
      auto window = vui::window_t::create(display, {.title = "opacity", .size = {200, 150}});
      REQUIRE(window.has_value());
      co_await window->frame();
      HWND hwnd = hwnd_of(*window);
      const auto layered = [&] { return (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_LAYERED) != 0; };
      CHECK_FALSE(layered());
      window->set_opacity(0.5f);
      REQUIRE(layered());
      BYTE alpha = 0;
      DWORD flags = 0;
      REQUIRE(GetLayeredWindowAttributes(hwnd, nullptr, &alpha, &flags));
      CHECK((alpha == 127 || alpha == 128));
      CHECK((flags & LWA_ALPHA) != 0);
      window->set_opacity(-1.0f);
      REQUIRE(GetLayeredWindowAttributes(hwnd, nullptr, &alpha, &flags));
      CHECK(alpha == 0);
      window->request_frame();
      CHECK((co_await window->frame()).has_value());
      window->set_opacity(1.0f);
      CHECK_FALSE(layered());
      // Hidden and shown, a window keeps what it was given.
      window->set_opacity(0.25f);
      window->hide();
      window->show();
      CHECK(layered());
      REQUIRE(GetLayeredWindowAttributes(hwnd, nullptr, &alpha, &flags));
      CHECK(alpha == 64);
      window->set_opacity(1.0f);
      CHECK_FALSE(layered());
      window->request_frame();
      CHECK((co_await window->frame()).has_value());
    }
    loop.stop();
  }(loop));
}

TEST_CASE("win32: WM_CLOSE is a close request and the window stays open")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_win32(loop);
    {
      auto window = vui::window_t::create(display);
      co_await window->frame();
      auto requests = window->subscribe<vui::close_request_t>();
      PostMessageW(hwnd_of(*window), WM_CLOSE, 0, 0);
      auto request = co_await requests;
      CHECK(request.has_value());
      CHECK(IsWindow(hwnd_of(*window)));
    }
    loop.stop();
  }(loop));
}

TEST_CASE("win32: key and character messages become key and text events")
{
  vio::event_loop_t loop;
  std::vector<vui::window_event_t> events;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::vector<vui::window_event_t> &events) -> vio::task_t<void> {
    auto display = open_win32(loop);
    {
      auto window = vui::window_t::create(display);
      co_await window->frame();
      auto keys = window->subscribe<vui::key_event_t, vui::text_event_t>();
      const HWND hwnd = hwnd_of(*window);
      PostMessageW(hwnd, WM_KEYDOWN, 'Q', 0x00100001);
      PostMessageW(hwnd, WM_CHAR, 0xd83d, 0);
      PostMessageW(hwnd, WM_CHAR, 0xde00, 0);
      PostMessageW(hwnd, WM_KEYUP, 'Q', static_cast<LPARAM>(0xc0100001u));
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
  CHECK(std::get<vui::text_event_t>(events[1]).text == "\xf0\x9f\x98\x80");
  CHECK(!std::get<vui::key_event_t>(events[2]).pressed);
}

TEST_CASE("win32: a held button has the mouse, also after Windows once took it away")
{
  vio::event_loop_t loop;
  std::vector<vui::pointer_button_event_t> events;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::vector<vui::pointer_button_event_t> &events) -> vio::task_t<void> {
    auto display = open_win32(loop);
    {
      auto window = vui::window_t::create(display);
      co_await window->frame();
      auto buttons = window->subscribe<vui::pointer_button_event_t>();
      const HWND hwnd = hwnd_of(*window);
      const auto send = [&](UINT message, WPARAM down, int x) { SendMessageW(hwnd, message, down, MAKELPARAM(x, 40)); };
      send(WM_RBUTTONDOWN, MK_RBUTTON, 50);
      CHECK(GetCapture() == hwnd);
      send(WM_LBUTTONDOWN, MK_RBUTTON | MK_LBUTTON, 50);
      send(WM_RBUTTONUP, MK_LBUTTON, -50);
      CHECK(GetCapture() == hwnd);
      send(WM_LBUTTONUP, 0, -50);
      CHECK(GetCapture() == nullptr);

      // Taken away with the button down, and given back when the pointer next moves here.
      send(WM_RBUTTONDOWN, MK_RBUTTON, 50);
      ReleaseCapture();
      send(WM_MOUSEMOVE, MK_RBUTTON, 60);
      CHECK(GetCapture() == hwnd);
      // Taken away again, and the button let go of somewhere else: the next move says that it is up.
      ReleaseCapture();
      send(WM_MOUSEMOVE, 0, 70);
      CHECK(GetCapture() == nullptr);
      // And let go of elsewhere with no move after it: the next press has the mouse all the same.
      send(WM_RBUTTONDOWN, MK_RBUTTON, 80);
      ReleaseCapture();
      send(WM_RBUTTONDOWN, MK_RBUTTON, 90);
      CHECK(GetCapture() == hwnd);
      send(WM_RBUTTONUP, 0, 90);
      CHECK(GetCapture() == nullptr);
      while (events.size() < 9)
      {
        auto event = co_await buttons;
        REQUIRE(event.has_value());
        events.push_back(*event);
      }
    }
    loop.stop();
  }(loop, events));
  REQUIRE(events.size() == 9);
  CHECK(events[4].pressed);
  CHECK(events[5].button == vui::pointer_button_t::right);
  CHECK_FALSE(events[5].pressed);
  CHECK(events[5].position.x == 70);
  CHECK_FALSE(events[8].pressed);
}

TEST_CASE("win32: key and text subscriptions each receive their own events from real messages")
{
  vio::event_loop_t loop;
  std::vector<vui::key_event_t> keys;
  std::vector<std::string> texts;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::vector<vui::key_event_t> &keys, std::vector<std::string> &texts) -> vio::task_t<void> {
    auto display = open_win32(loop);
    {
      auto window = vui::window_t::create(display);
      co_await window->frame();
      auto key_events = window->subscribe<vui::key_event_t>();
      auto text_events = window->subscribe<vui::text_event_t>();
      auto key_reader = [](vui::window_subscription_t<vui::key_event_t> &events, std::vector<vui::key_event_t> &keys) -> vio::task_t<void> {
        while (auto key = co_await events)
        {
          keys.push_back(*key);
          if (!key->pressed)
            co_return;
        }
      }(key_events, keys);
      auto text_reader = [](vui::window_subscription_t<vui::text_event_t> &events, std::vector<std::string> &texts) -> vio::task_t<void> {
        while (auto text = co_await events)
          texts.push_back(text->text);
      }(text_events, texts);
      const HWND hwnd = hwnd_of(*window);
      PostMessageW(hwnd, WM_KEYDOWN, 'Q', 0x00100001);
      PostMessageW(hwnd, WM_CHAR, L'q', 0);
      PostMessageW(hwnd, WM_KEYUP, 'Q', static_cast<LPARAM>(0xc0100001u));
      co_await std::move(key_reader);
      window->close();
      co_await std::move(text_reader);
    }
    loop.stop();
  }(loop, keys, texts));
  REQUIRE(keys.size() == 2);
  CHECK(keys[0].key == vui::key_t::q);
  CHECK(keys[0].pressed);
  CHECK(!keys[1].pressed);
  CHECK(texts == std::vector<std::string>{"q"});
}

TEST_CASE("win32: the loop keeps turning inside a modal size loop")
{
  vio::event_loop_t loop;
  int ticks_inside = 0;
  run_gui_test(loop, [](vio::event_loop_t &loop, int &ticks_inside) -> vio::task_t<void> {
    auto display = open_win32(loop);
    {
      auto window = vui::window_t::create(display);
      co_await window->frame();
      int ticks = 0;
      bool stop_ticking = false;
      auto ticker = [](vio::event_loop_t &loop, int &ticks, bool &stop) -> vio::task_t<void> {
        while (!stop)
        {
          co_await vio::sleep(loop, 5ms);
          ++ticks;
        }
      }(loop, ticks, stop_ticking);
      const HWND hwnd = hwnd_of(*window);
      SendMessageW(hwnd, WM_ENTERSIZEMOVE, 0, 0);
      co_await vio::sleep(loop, 30ms);
      const int before = ticks;
      const auto until = std::chrono::steady_clock::now() + 200ms;
      while (std::chrono::steady_clock::now() < until)
      {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
        {
          TranslateMessage(&message);
          DispatchMessageW(&message);
        }
        MsgWaitForMultipleObjectsEx(0, nullptr, 10, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
      }
      ticks_inside = ticks - before;
      SendMessageW(hwnd, WM_EXITSIZEMOVE, 0, 0);
      stop_ticking = true;
      co_await std::move(ticker);
    }
    loop.stop();
  }(loop, ticks_inside));
  CHECK(ticks_inside >= 5);
}

// What a frame waits for inside a modal loop is a timer: the frame clock's, a refresh away. If the
// loop only turns on WM_TIMER, which waits at least 10 ms and fires on the system tick, a frame is
// a tick late and shows the input before the last (G90).
namespace
{
struct modal_pump_t
{
  HWND window = nullptr; // the vui window the modal loop is for
  bool inside = false;
  bool done = false;
};

// Runs a modal loop as SHDoDragDrop does: from a posted message, so from the message pump and not
// from inside a turn of the event loop, around the vui window's WM_ENTERSIZEMOVE.
LRESULT CALLBACK modal_pump_procedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
  if (message != WM_APP)
    return DefWindowProcW(hwnd, message, wparam, lparam);
  auto &pump = *reinterpret_cast<modal_pump_t *>(lparam);
  SendMessageW(pump.window, WM_ENTERSIZEMOVE, 0, 0);
  pump.inside = true;
  const auto until = std::chrono::steady_clock::now() + 5s;
  while (!pump.done && std::chrono::steady_clock::now() < until)
  {
    MSG next;
    if (GetMessageW(&next, nullptr, 0, 0) <= 0)
      break;
    TranslateMessage(&next);
    DispatchMessageW(&next);
  }
  pump.inside = false;
  SendMessageW(pump.window, WM_EXITSIZEMOVE, 0, 0);
  return 0;
}
} // namespace

TEST_CASE("win32: a short timer fires on time inside a modal loop")
{
  WNDCLASSW type{};
  type.lpfnWndProc = modal_pump_procedure;
  type.hInstance = GetModuleHandleW(nullptr);
  type.lpszClassName = L"vui_test_modal_pump";
  RegisterClassW(&type);
  const HWND poster = CreateWindowExW(0, type.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, type.hInstance, nullptr);
  REQUIRE(poster);

  vio::event_loop_t loop;
  std::vector<double> late_ms;
  run_gui_test(loop, [](vio::event_loop_t &loop, HWND poster, std::vector<double> &late_ms) -> vio::task_t<void> {
    auto display = open_win32(loop);
    {
      auto window = vui::window_t::create(display);
      (void)co_await window->frame();
      modal_pump_t pump{hwnd_of(*window)};
      PostMessageW(poster, WM_APP, 0, LPARAM(&pump));
      for (int i = 0; i < 200 && !pump.inside; ++i)
        (void)co_await vio::sleep(loop, 5ms);
      REQUIRE(pump.inside);
      for (int i = 0; i < 20; ++i)
      {
        const auto asked = std::chrono::steady_clock::now();
        (void)co_await vio::sleep(loop, 4ms);
        late_ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - asked - 4ms).count());
      }
      CHECK(pump.inside);
      pump.done = true;
      // The pump only looks at `done` when it gets a message.
      PostMessageW(poster, WM_NULL, 0, 0);
      for (int i = 0; i < 200 && pump.inside; ++i)
        (void)co_await vio::sleep(loop, 5ms);
    }
    loop.stop();
  }(loop, poster, late_ms));
  DestroyWindow(poster);
  REQUIRE(late_ms.size() == 20);
  std::sort(late_ms.begin(), late_ms.end());
  MESSAGE("lateness ms, median " << late_ms[10] << ", worst " << late_ms.back());
  // A tick of the default 15.6 ms timer is far past this; a precise timer is well inside it.
  CHECK(late_ms[10] < 3.0);
}

// Outside a modal loop the loop sleeps in the host wait. Counted in milliseconds that wait ends on
// the system tick, 15.6 ms apart, so a frame due in 4 ms was up to a tick late, and two frames
// could land between the same two refreshes (G96).
TEST_CASE("win32: a short timer fires on time in the host wait")
{
  vio::event_loop_t loop;
  std::vector<double> late_ms;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::vector<double> &late_ms) -> vio::task_t<void> {
    auto display = open_win32(loop);
    {
      auto window = vui::window_t::create(display);
      (void)co_await window->frame();
      for (int i = 0; i < 20; ++i)
      {
        const auto asked = std::chrono::steady_clock::now();
        (void)co_await vio::sleep(loop, 4ms);
        late_ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - asked - 4ms).count());
      }
    }
    loop.stop();
  }(loop, late_ms));
  REQUIRE(late_ms.size() == 20);
  std::sort(late_ms.begin(), late_ms.end());
  MESSAGE("lateness ms, median " << late_ms[10] << ", worst " << late_ms.back());
  CHECK(late_ms[10] < 3.0);
}

// Frames that keep being wanted come an interval apart. On the system tick they came 15.6 or
// 31.2 ms apart whatever the interval was, so some refreshes got two frames and some none (G96).
TEST_CASE("win32: frames come an interval apart")
{
  vio::event_loop_t loop;
  std::vector<double> off_ms;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::vector<double> &off_ms) -> vio::task_t<void> {
    auto opened = vui::display_t::open(loop, {.frame_interval_ns = std::chrono::nanoseconds(10ms).count()});
    REQUIRE(opened.has_value());
    {
      auto window = vui::window_t::create(*opened);
      (void)co_await window->frame();
      auto last = std::chrono::steady_clock::now();
      for (int i = 0; i < 40; ++i)
      {
        auto frame = co_await window->frame();
        REQUIRE(frame.has_value());
        const auto now = std::chrono::steady_clock::now();
        off_ms.push_back(std::abs(std::chrono::duration<double, std::milli>(now - last).count() - 10.0));
        last = now;
      }
    }
    loop.stop();
  }(loop, off_ms));
  REQUIRE(off_ms.size() == 40);
  std::sort(off_ms.begin(), off_ms.end());
  MESSAGE("off the interval by ms, median " << off_ms[20] << ", worst " << off_ms.back());
  CHECK(off_ms[20] < 2.0);
}

namespace
{
// A box that grows by one with every press anywhere on it.
struct pressed_t
{
  int count = 0;
  vui::input_source_t all;

  vui::node_t view() const
  {
    return vui::box_t{.size = {200, 100}, .color = {0.2f, 0.2f, 0.2f, 1}, .events = all, .children = {vui::box_t{.size = {10 + count, 10}, .color = {1, 1, 1, 1}}}};
  }

  vui::behaviour_t behave(vui::scope_t &)
  {
    auto presses = vui::subscribe<vui::press_event_t>(all);
    while (co_await presses)
      ++count;
  }
};
} // namespace

// From a click to the frame that shows it, the whole way: the message, the toolkit, the frame
// clock and the host wait, with drawing off so no GPU is in it. It was a tick of the clock's grid
// and a tick of the system timer, some 20 ms of a user's every action (G96).
TEST_CASE("win32: a change after a pause has its frame at once")
{
  vio::event_loop_t loop;
  std::vector<double> took_ms;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::vector<double> &took_ms) -> vio::task_t<void> {
    auto display = open_win32(loop);
    {
      auto window = vui::window_t::create(display, {.size = {200, 100}});
      const HWND hwnd = hwnd_of(*window);
      pressed_t root;
      int shown = 0;
      std::chrono::steady_clock::time_point shown_at;
      vui::run_config_t config;
      config.draw = false;
      config.on_stats = [&](const vui::frame_stats_t &) {
        if (root.count != shown)
        {
          shown = root.count;
          shown_at = std::chrono::steady_clock::now();
        }
      };
      auto running = vui::run(*window, root, std::move(config));
      (void)co_await vio::sleep(loop, 100ms);
      for (int i = 0; i < 12; ++i)
      {
        // Longer than a refresh, so each press comes after a pause.
        (void)co_await vio::sleep(loop, 60ms);
        const int before = shown;
        const auto asked = std::chrono::steady_clock::now();
        PostMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(50, 40));
        PostMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(50, 40));
        for (int wait = 0; wait < 500 && shown == before; ++wait)
          (void)co_await vio::sleep(loop, 1ms);
        REQUIRE(shown == before + 1);
        took_ms.push_back(std::chrono::duration<double, std::milli>(shown_at - asked).count());
      }
      window->close();
      co_await std::move(running);
    }
    loop.stop();
  }(loop, took_ms));
  REQUIRE(took_ms.size() == 12);
  std::sort(took_ms.begin(), took_ms.end());
  MESSAGE("click to frame ms, median " << took_ms[6] << ", worst " << took_ms.back());
  CHECK(took_ms[6] < 5.0);
}

namespace
{
// A drop zone that grows by one with every drag event it hears.
struct dropped_on_t
{
  int heard = 0;
  vui::input_source_t zone;

  vui::node_t view() const
  {
    return vui::box_t{.size = {320, 200}, .color = {0.2f, 0.2f, 0.2f, 1}, .events = zone, .children = {vui::box_t{.size = {10 + heard, 10}, .color = {1, 1, 1, 1}}}};
  }

  vui::behaviour_t behave(vui::scope_t &)
  {
    auto drops = vui::subscribe<vui::drop_event_t>(zone);
    while (auto drop = co_await drops)
    {
      ++heard;
      if (drop->phase == vui::drop_phase_t::enter || drop->phase == vui::drop_phase_t::over)
        zone.accept_drop(vui::drop_action_t::copy);
    }
  }
};

// A drag over the vui window as our own SHDoDragDrop makes it: inside a modal loop run from the
// message pump, OLE's calls made on the window's drop target, one DragOver every 60 ms.
struct drag_pump_t
{
  HWND window = nullptr;
  IDropTarget *target = nullptr;
  IDataObject *data = nullptr;
  const int *shown = nullptr; // the count of drag events the last frame showed
  const std::chrono::steady_clock::time_point *shown_at = nullptr;
  std::vector<double> took_ms;
  int sent = 0;
  std::chrono::steady_clock::time_point asked;
  bool inside = false;
  bool done = false;
};

LRESULT CALLBACK drag_pump_procedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
  if (message == WM_TIMER)
  {
    auto &pump = *reinterpret_cast<drag_pump_t *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    // The enter was the first event heard, so the frame for the last DragOver shows one more.
    if (pump.sent > 0 && *pump.shown == pump.sent + 1)
      pump.took_ms.push_back(std::chrono::duration<double, std::milli>(*pump.shown_at - pump.asked).count());
    if (pump.sent == 12)
    {
      pump.done = true;
      return 0;
    }
    POINT at{40 + pump.sent * 5, 40};
    ClientToScreen(pump.window, &at);
    DWORD effect = DROPEFFECT_COPY;
    pump.asked = std::chrono::steady_clock::now();
    pump.target->DragOver(MK_LBUTTON, POINTL{at.x, at.y}, &effect);
    ++pump.sent;
    return 0;
  }
  if (message != WM_APP)
    return DefWindowProcW(hwnd, message, wparam, lparam);
  auto &pump = *reinterpret_cast<drag_pump_t *>(lparam);
  SetWindowLongPtrW(hwnd, GWLP_USERDATA, lparam);
  SendMessageW(pump.window, WM_ENTERSIZEMOVE, 0, 0);
  pump.inside = true;
  POINT origin{40, 40};
  ClientToScreen(pump.window, &origin);
  DWORD effect = DROPEFFECT_COPY;
  pump.target->DragEnter(pump.data, MK_LBUTTON, POINTL{origin.x, origin.y}, &effect);
  SetTimer(hwnd, 1, 60, nullptr);
  const auto until = std::chrono::steady_clock::now() + 8s;
  while (!pump.done && std::chrono::steady_clock::now() < until)
  {
    MSG next;
    if (GetMessageW(&next, nullptr, 0, 0) <= 0)
      break;
    TranslateMessage(&next);
    DispatchMessageW(&next);
  }
  KillTimer(hwnd, 1);
  pump.target->DragLeave();
  pump.inside = false;
  SendMessageW(pump.window, WM_EXITSIZEMOVE, 0, 0);
  return 0;
}
} // namespace

// What a friend's drag showed: the drag event arrived on time (G89) and the timer was on time
// (G90), and the frame that showed it was still late, because it waited for the clock's grid.
// From OLE's DragOver to the frame that shows it, inside the drag's modal loop (G96).
TEST_CASE("win32: a drag event inside a modal loop has its frame at once")
{
  WNDCLASSW type{};
  type.lpfnWndProc = drag_pump_procedure;
  type.hInstance = GetModuleHandleW(nullptr);
  type.lpszClassName = L"vui_test_drag_pump";
  RegisterClassW(&type);
  const HWND poster = CreateWindowExW(0, type.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, type.hInstance, nullptr);
  REQUIRE(poster);

  vio::event_loop_t loop;
  std::vector<double> took_ms;
  run_gui_test(loop, [](vio::event_loop_t &loop, HWND poster, std::vector<double> &took_ms) -> vio::task_t<void> {
    auto display = open_win32(loop);
    {
      auto window = vui::window_t::create(display, {.title = "drag in a modal loop", .size = {320, 200}});
      REQUIRE(window.has_value());
      const HWND hwnd = hwnd_of(*window);
      auto *target = static_cast<IDropTarget *>(GetPropW(hwnd, L"OleDropTargetInterface"));
      REQUIRE(target != nullptr);
      wchar_t self[MAX_PATH] = {};
      GetModuleFileNameW(nullptr, self, MAX_PATH);
      PIDLIST_ABSOLUTE item = nullptr;
      REQUIRE(SUCCEEDED(SHParseDisplayName(self, nullptr, &item, 0, nullptr)));
      PIDLIST_ABSOLUTE parent = ILClone(item);
      ILRemoveLastID(parent);
      PCUITEMID_CHILD child = ILFindLastID(item);
      IDataObject *data = nullptr;
      REQUIRE(SUCCEEDED(SHCreateDataObject(parent, 1, &child, nullptr, IID_PPV_ARGS(&data))));

      dropped_on_t root;
      int shown = 0;
      std::chrono::steady_clock::time_point shown_at;
      vui::run_config_t config;
      config.draw = false;
      config.on_stats = [&](const vui::frame_stats_t &) {
        if (root.heard != shown)
        {
          shown = root.heard;
          shown_at = std::chrono::steady_clock::now();
        }
      };
      auto running = vui::run(*window, root, std::move(config));
      (void)co_await vio::sleep(loop, 100ms);

      drag_pump_t pump{.window = hwnd, .target = target, .data = data, .shown = &shown, .shown_at = &shown_at};
      PostMessageW(poster, WM_APP, 0, LPARAM(&pump));
      for (int i = 0; i < 400 && !(pump.done && !pump.inside); ++i)
        (void)co_await vio::sleep(loop, 5ms);
      CHECK(pump.done);
      CHECK_FALSE(pump.inside);
      took_ms = pump.took_ms;

      window->close();
      co_await std::move(running);
      data->Release();
      ILFree(parent);
      ILFree(item);
    }
    loop.stop();
  }(loop, poster, took_ms));
  DestroyWindow(poster);
  REQUIRE(took_ms.size() >= 10);
  std::sort(took_ms.begin(), took_ms.end());
  MESSAGE("DragOver to frame ms, median " << took_ms[took_ms.size() / 2] << ", worst " << took_ms.back());
  CHECK(took_ms[took_ms.size() / 2] < 5.0);
}

namespace
{
// OLE's DragEnter made from the message pump, as it arrives from another program's drag: not from
// a turn of the event loop, and not inside a modal loop of ours.
struct enter_call_t
{
  HWND window = nullptr;
  IDropTarget *target = nullptr;
  IDataObject *data = nullptr;
  DWORD effect = 0;
  bool done = false;
};

LRESULT CALLBACK enter_call_procedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
  if (message != WM_APP)
    return DefWindowProcW(hwnd, message, wparam, lparam);
  auto &call = *reinterpret_cast<enter_call_t *>(lparam);
  POINT at{40, 40};
  ClientToScreen(call.window, &at);
  call.effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
  call.target->DragEnter(call.data, MK_LBUTTON, POINTL{at.x, at.y}, &call.effect);
  call.done = true;
  return 0;
}
} // namespace

// OLE drops with the last answer it was given, so the answer to a drag event has to be the one
// returned from the call that reports it. It was the answer to the event before: the view's
// behaviour hears of the drag a turn or two later. A drop let go just after arriving was refused
// (G95).
TEST_CASE("win32: a drop target answers the event it is asked about")
{
  WNDCLASSW type{};
  type.lpfnWndProc = enter_call_procedure;
  type.hInstance = GetModuleHandleW(nullptr);
  type.lpszClassName = L"vui_test_enter_call";
  RegisterClassW(&type);
  const HWND poster = CreateWindowExW(0, type.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, type.hInstance, nullptr);
  REQUIRE(poster);

  vio::event_loop_t loop;
  DWORD answered = 0;
  int heard = 0;
  run_gui_test(loop, [](vio::event_loop_t &loop, HWND poster, DWORD &answered, int &heard) -> vio::task_t<void> {
    auto display = open_win32(loop);
    {
      auto window = vui::window_t::create(display, {.title = "drop answer", .size = {320, 200}});
      REQUIRE(window.has_value());
      const HWND hwnd = hwnd_of(*window);
      auto *target = static_cast<IDropTarget *>(GetPropW(hwnd, L"OleDropTargetInterface"));
      REQUIRE(target != nullptr);
      wchar_t self[MAX_PATH] = {};
      GetModuleFileNameW(nullptr, self, MAX_PATH);
      PIDLIST_ABSOLUTE item = nullptr;
      REQUIRE(SUCCEEDED(SHParseDisplayName(self, nullptr, &item, 0, nullptr)));
      PIDLIST_ABSOLUTE parent = ILClone(item);
      ILRemoveLastID(parent);
      PCUITEMID_CHILD child = ILFindLastID(item);
      IDataObject *data = nullptr;
      REQUIRE(SUCCEEDED(SHCreateDataObject(parent, 1, &child, nullptr, IID_PPV_ARGS(&data))));

      dropped_on_t root;
      vui::run_config_t config;
      config.draw = false;
      auto running = vui::run(*window, root, std::move(config));
      (void)co_await vio::sleep(loop, 100ms);

      enter_call_t call{.window = hwnd, .target = target, .data = data};
      PostMessageW(poster, WM_APP, 0, LPARAM(&call));
      for (int i = 0; i < 400 && !call.done; ++i)
        (void)co_await vio::sleep(loop, 5ms);
      REQUIRE(call.done);
      answered = call.effect;
      heard = root.heard;
      target->DragLeave();

      window->close();
      co_await std::move(running);
      data->Release();
      ILFree(parent);
      ILFree(item);
    }
    loop.stop();
  }(loop, poster, answered, heard));
  DestroyWindow(poster);
  // The zone takes copies, and said so before DragEnter returned.
  CHECK(heard >= 1);
  CHECK(answered == DROPEFFECT_COPY);
}

namespace
{
// A view that takes one format of its own, and answers a drag by whether it offers that name.
struct format_taker_t
{
  vui::input_source_t zone;
  std::vector<std::byte> got;
  bool offers_ours = false;
  bool offers_text = false;
  bool offers_html = true;

  vui::node_t view() const
  {
    return vui::box_t{.size = {320, 200}, .color = {0.2f, 0.2f, 0.2f, 1}, .events = zone};
  }

  vui::behaviour_t behave(vui::scope_t &)
  {
    zone.take_formats({"application/x-vui-test"});
    auto drops = vui::subscribe<vui::drop_event_t>(zone);
    while (auto drop = co_await drops)
    {
      if (drop->phase != vui::drop_phase_t::enter || !drop->data)
        continue;
      got.clear();
      if (const auto *bytes = drop->data->format("application/x-vui-test"))
        got = *bytes;
      offers_ours = drop->data->offers("application/x-vui-test");
      offers_text = drop->data->offers("text/plain");
      offers_html = drop->data->offers("text/html");
      zone.accept_drop(offers_ours ? vui::drop_action_t::copy : vui::drop_action_t::none);
    }
  }
};

// A block of memory OLE takes over, holding `bytes`.
bool set_bytes(IDataObject *data, CLIPFORMAT format, const void *bytes, std::size_t size)
{
  HGLOBAL block = GlobalAlloc(GMEM_MOVEABLE, size);
  if (!block)
    return false;
  std::memcpy(GlobalLock(block), bytes, size);
  GlobalUnlock(block);
  FORMATETC f{format, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
  STGMEDIUM medium{};
  medium.tymed = TYMED_HGLOBAL;
  medium.hGlobal = block;
  if (SUCCEEDED(data->SetData(&f, &medium, TRUE)))
    return true;
  GlobalFree(block);
  return false;
}
} // namespace

// A view names the format it takes (G102). A drag from another program that offers it is read,
// the view finds its bytes and the names the drag offers, and answers by them; a drag without it
// is refused. Different views in one window so take and refuse different kinds.
TEST_CASE("win32: a view takes a drag that offers the format it names, and refuses one that does not")
{
  WNDCLASSW type{};
  type.lpfnWndProc = enter_call_procedure;
  type.hInstance = GetModuleHandleW(nullptr);
  type.lpszClassName = L"vui_test_enter_call";
  RegisterClassW(&type);
  const HWND poster = CreateWindowExW(0, type.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, type.hInstance, nullptr);
  REQUIRE(poster);

  vio::event_loop_t loop;
  format_taker_t root;
  DWORD with = 0xff;
  DWORD without = 0xff;
  std::vector<std::string> read_by_window;
  run_gui_test(loop, [](vio::event_loop_t &loop, HWND poster, format_taker_t &root, DWORD &with, DWORD &without, std::vector<std::string> &read_by_window) -> vio::task_t<void> {
    auto display = open_win32(loop);
    {
      auto window = vui::window_t::create(display, {.title = "drop formats", .size = {320, 200}});
      REQUIRE(window.has_value());
      const HWND hwnd = hwnd_of(*window);
      auto *target = static_cast<IDropTarget *>(GetPropW(hwnd, L"OleDropTargetInterface"));
      REQUIRE(target != nullptr);
      const auto ours = CLIPFORMAT(RegisterClipboardFormatW(L"application/x-vui-test"));
      IDataObject *carrying = nullptr;
      REQUIRE(SUCCEEDED(SHCreateDataObject(nullptr, 0, nullptr, nullptr, IID_PPV_ARGS(&carrying))));
      REQUIRE(set_bytes(carrying, ours, "abc", 3));
      REQUIRE(set_bytes(carrying, CF_UNICODETEXT, L"hi", 3 * sizeof(wchar_t)));
      IDataObject *plain = nullptr;
      REQUIRE(SUCCEEDED(SHCreateDataObject(nullptr, 0, nullptr, nullptr, IID_PPV_ARGS(&plain))));
      REQUIRE(set_bytes(plain, CF_UNICODETEXT, L"hi", 3 * sizeof(wchar_t)));

      vui::run_config_t config;
      config.draw = false;
      auto running = vui::run(*window, root, std::move(config));
      (void)co_await vio::sleep(loop, 100ms);
      read_by_window = window->impl()->drop_formats;

      enter_call_t first{.window = hwnd, .target = target, .data = carrying};
      PostMessageW(poster, WM_APP, 0, LPARAM(&first));
      for (int i = 0; i < 400 && !first.done; ++i)
        (void)co_await vio::sleep(loop, 5ms);
      REQUIRE(first.done);
      with = first.effect;
      CHECK(root.got.size() == 3);
      CHECK(root.offers_ours);
      CHECK(root.offers_text);
      CHECK_FALSE(root.offers_html);
      target->DragLeave();

      enter_call_t second{.window = hwnd, .target = target, .data = plain};
      PostMessageW(poster, WM_APP, 0, LPARAM(&second));
      for (int i = 0; i < 400 && !second.done; ++i)
        (void)co_await vio::sleep(loop, 5ms);
      REQUIRE(second.done);
      without = second.effect;
      CHECK(root.got.empty());
      CHECK_FALSE(root.offers_ours);
      target->DragLeave();

      window->close();
      co_await std::move(running);
      carrying->Release();
      plain->Release();
    }
    loop.stop();
  }(loop, poster, root, with, without, read_by_window));
  DestroyWindow(poster);
  // The window reads what its view named, and no more.
  CHECK(read_by_window == std::vector<std::string>{"application/x-vui-test"});
  CHECK(with == DROPEFFECT_COPY);
  CHECK(without == DROPEFFECT_NONE);
}

TEST_CASE("win32: there is no primary selection, and asking for it says so")
{
  vio::event_loop_t loop;
  bool refused = false;
  run_gui_test(loop, [](vio::event_loop_t &loop, bool &refused) -> vio::task_t<void> {
    auto display = open_win32(loop);
    CHECK_FALSE(display.has_primary_selection());
    display.set_primary_text("nowhere");
    auto got = co_await display.primary_text();
    refused = !got.has_value() && got.error().code == vio::errc::not_supported;
    loop.stop();
  }(loop, refused));
  CHECK(refused);
}

TEST_CASE("win32: clipboard text round-trips through the system clipboard")
{
  vio::event_loop_t loop;
  std::string text;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::string &text) -> vio::task_t<void> {
    auto display = open_win32(loop);
    display.set_clipboard_text("vio \xc3\xa6\xc3\xb8\xc3\xa5");
    auto got = co_await display.clipboard_text();
    REQUIRE(got.has_value());
    text = *got;
    loop.stop();
  }(loop, text));
  CHECK(text == "vio \xc3\xa6\xc3\xb8\xc3\xa5");
}

TEST_CASE("win32: a WARP device presents through a swap chain made for the window")
{
  HMODULE d3d12 = LoadLibraryW(L"d3d12.dll");
  if (!d3d12)
    return;
  using create_device_t = HRESULT(WINAPI *)(IUnknown *, D3D_FEATURE_LEVEL, REFIID, void **);
  auto create_device = reinterpret_cast<create_device_t>(reinterpret_cast<void *>(GetProcAddress(d3d12, "D3D12CreateDevice")));
  HMODULE dxgi = LoadLibraryW(L"dxgi.dll");
  using create_factory_t = HRESULT(WINAPI *)(REFIID, void **);
  auto create_factory = reinterpret_cast<create_factory_t>(reinterpret_cast<void *>(GetProcAddress(dxgi, "CreateDXGIFactory1")));
  REQUIRE(create_device);
  REQUIRE(create_factory);
  IDXGIFactory4 *factory = nullptr;
  REQUIRE(SUCCEEDED(create_factory(__uuidof(IDXGIFactory4), reinterpret_cast<void **>(&factory))));
  IDXGIAdapter *warp = nullptr;
  REQUIRE(SUCCEEDED(factory->EnumWarpAdapter(__uuidof(IDXGIAdapter), reinterpret_cast<void **>(&warp))));
  ID3D12Device *device = nullptr;
  if (FAILED(create_device(warp, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), reinterpret_cast<void **>(&device))))
  {
    warp->Release();
    factory->Release();
    return;
  }
  D3D12_COMMAND_QUEUE_DESC queue_description{};
  queue_description.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  ID3D12CommandQueue *queue = nullptr;
  REQUIRE(SUCCEEDED(device->CreateCommandQueue(&queue_description, __uuidof(ID3D12CommandQueue), reinterpret_cast<void **>(&queue))));

  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop, ID3D12CommandQueue *queue) -> vio::task_t<void> {
    auto display = open_win32(loop);
    {
      auto window = vui::window_t::create(display, {.size = {128, 96}});
      auto frame = co_await window->frame();
      REQUIRE(frame.has_value());
      auto chain = vui::d3d12_create_swap_chain(*window, queue);
      if (!chain)
        FAIL("swap chain: " << chain.error().msg);
      auto *swap_chain = static_cast<IDXGISwapChain3 *>(*chain);
      for (int i = 0; i < 3; ++i)
      {
        CHECK(SUCCEEDED(swap_chain->Present(1, 0)));
        co_await window->frame();
      }
      auto sizes = window->subscribe<vui::resize_event_t>();
      REQUIRE(window->set_size({200, 150}).has_value());
      auto resized = co_await sizes;
      CHECK(vui::d3d12_resize_swap_chain(swap_chain, resized->framebuffer).has_value());
      CHECK(SUCCEEDED(swap_chain->Present(1, 0)));
      swap_chain->Release();
      auto luid = vui::adapter_luid(*window);
      CHECK(luid.has_value());
    }
    loop.stop();
  }(loop, queue));

  queue->Release();
  device->Release();
  warp->Release();
  factory->Release();
}

TEST_CASE("win32: a GL context draws or reports that GL is not available")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_win32(loop);
    {
      auto window = vui::window_t::create(display, {.size = {64, 48}});
      co_await window->frame();
      auto context = vui::gl_context_t::create(*window, {.major = 2, .minor = 1, .core_profile = false});
      if (!context)
      {
        CHECK(context.error().code == vio::errc::not_supported);
      }
      else
      {
        auto clear_color = context->proc<void (*)(float, float, float, float)>("glClearColor");
        auto clear = context->proc<void (*)(unsigned)>("glClear");
        REQUIRE(clear_color);
        clear_color(0, 1, 0, 1);
        clear(0x4000);
        CHECK(context->swap_buffers().has_value());
        auto properties = context->opencl_properties();
        CHECK(properties.size() == 5);
      }
    }
    loop.stop();
  }(loop));
}

#endif

#if defined(_WIN32)
namespace
{
// A DWORD a data object holds under a registered format, as a drop target writes the effect it
// performed: -1 when it holds none.
int data_dword(IDataObject *data, const wchar_t *format)
{
  FORMATETC f{CLIPFORMAT(RegisterClipboardFormatW(format)), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
  STGMEDIUM medium{};
  if (FAILED(data->GetData(&f, &medium)))
    return -1;
  int value = -1;
  if (const auto *p = static_cast<const DWORD *>(GlobalLock(medium.hGlobal)))
  {
    value = int(*p);
    GlobalUnlock(medium.hGlobal);
  }
  ReleaseStgMedium(&medium);
  return value;
}
} // namespace

TEST_CASE("win32: the window's drop target reports a drag and answers with what accept_drop said")
{
  // OLE's calls made straight on the target RegisterDragDrop put on the window, with the shell's
  // own data object for a file: everything of a drop but the mouse, which a test must not move.
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_win32(loop);
    {
      auto window = vui::window_t::create(display, {.title = "drop target", .size = {320, 200}, .visible = false});
      REQUIRE(window.has_value());
      auto drops = window->subscribe<vui::drop_event_t>();
      const HWND hwnd = hwnd_of(*window);
      auto *target = static_cast<IDropTarget *>(GetPropW(hwnd, L"OleDropTargetInterface"));
      REQUIRE(target != nullptr);

      wchar_t self[MAX_PATH] = {};
      GetModuleFileNameW(nullptr, self, MAX_PATH);
      PIDLIST_ABSOLUTE item = nullptr;
      REQUIRE(SUCCEEDED(SHParseDisplayName(self, nullptr, &item, 0, nullptr)));
      PIDLIST_ABSOLUTE parent = ILClone(item);
      ILRemoveLastID(parent);
      PCUITEMID_CHILD child = ILFindLastID(item);
      IDataObject *data = nullptr;
      REQUIRE(SUCCEEDED(SHCreateDataObject(parent, 1, &child, nullptr, IID_PPV_ARGS(&data))));
      // What other programs read from a drag of files, and what start_drag hands out.
      FORMATETC files{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
      CHECK(data->QueryGetData(&files) == S_OK);

      POINT origin{12, 20};
      ClientToScreen(hwnd, &origin);
      const POINTL at{origin.x, origin.y};
      DWORD effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
      target->DragEnter(data, MK_LBUTTON, at, &effect);
      CHECK(effect == DROPEFFECT_NONE);
      auto entered = co_await drops;
      REQUIRE(entered.has_value());
      CHECK(entered->phase == vui::drop_phase_t::enter);
      CHECK(entered->position == vui::point_t{12, 20});
      CHECK(entered->allowed == (vui::drop_action_t::copy | vui::drop_action_t::move));
      REQUIRE(entered->data);
      REQUIRE(entered->data->paths.size() == 1);
      std::string name = entered->data->paths.front();
      std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
      CHECK(name.ends_with("vui_tests.exe"));

      window->accept_drop(vui::drop_action_t::copy);
      effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
      target->DragOver(MK_LBUTTON | MK_CONTROL, at, &effect);
      CHECK(effect == DROPEFFECT_COPY);
      auto over = co_await drops;
      REQUIRE(over.has_value());
      CHECK(over->phase == vui::drop_phase_t::over);
      CHECK(vui::has(over->modifiers, vui::modifier_t::control));
      CHECK(over->data == entered->data);

      // An answer the drag does not allow is no answer.
      window->accept_drop(vui::drop_action_t::link);
      effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
      target->DragOver(MK_LBUTTON, at, &effect);
      CHECK(effect == DROPEFFECT_NONE);
      (void)co_await drops;

      window->accept_drop(vui::drop_action_t::move);
      effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
      target->Drop(data, 0, at, &effect);
      // Files moved are the program's to move: the dragging side is told, as Explorer tells it,
      // that the move is done and it must not delete them (G91).
      CHECK(effect == DROPEFFECT_NONE);
      CHECK(data_dword(data, L"Performed DropEffect") == int(DROPEFFECT_MOVE));
      CHECK(data_dword(data, L"Logical Performed DropEffect") == int(DROPEFFECT_MOVE));
      auto dropped = co_await drops;
      REQUIRE(dropped.has_value());
      CHECK(dropped->phase == vui::drop_phase_t::drop);
      // The program hears the move it is to do, though the dragging side was told none (G95).
      CHECK(dropped->action == vui::drop_action_t::move);
      CHECK(over->action == vui::drop_action_t::none);
      REQUIRE(dropped->data);
      CHECK(dropped->data->paths.size() == 1);
      // The next drag starts unanswered.
      CHECK(window->impl()->drop_answer == vui::drop_action_t::none);

      data->Release();
      ILFree(parent);
      ILFree(item);
    }
    loop.stop();
  }(loop));
}

TEST_CASE("win32: text dropped as a move is the dragging side's to delete, and a copy of files is a copy")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_win32(loop);
    {
      auto window = vui::window_t::create(display, {.title = "drop target", .size = {320, 200}, .visible = false});
      REQUIRE(window.has_value());
      auto drops = window->subscribe<vui::drop_event_t>();
      const HWND hwnd = hwnd_of(*window);
      auto *target = static_cast<IDropTarget *>(GetPropW(hwnd, L"OleDropTargetInterface"));
      REQUIRE(target != nullptr);
      POINT origin{12, 20};
      ClientToScreen(hwnd, &origin);
      const POINTL at{origin.x, origin.y};

      // Text alone, on an empty shell data object, as start_drag makes one for text.
      IDataObject *text = nullptr;
      REQUIRE(SUCCEEDED(SHCreateDataObject(nullptr, 0, nullptr, nullptr, IID_PPV_ARGS(&text))));
      const wchar_t words[] = L"dragged words";
      HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, sizeof(words));
      std::memcpy(GlobalLock(memory), words, sizeof(words));
      GlobalUnlock(memory);
      FORMATETC unicode{CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
      STGMEDIUM medium{};
      medium.tymed = TYMED_HGLOBAL;
      medium.hGlobal = memory;
      REQUIRE(SUCCEEDED(text->SetData(&unicode, &medium, TRUE)));

      DWORD effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
      target->DragEnter(text, MK_LBUTTON, at, &effect);
      auto entered = co_await drops;
      REQUIRE(entered.has_value());
      REQUIRE(entered->data);
      CHECK(entered->data->text == "dragged words");
      CHECK(entered->data->paths.empty());
      window->accept_drop(vui::drop_action_t::move);
      effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
      target->Drop(text, 0, at, &effect);
      CHECK(effect == DROPEFFECT_MOVE);
      CHECK(data_dword(text, L"Performed DropEffect") == int(DROPEFFECT_MOVE));
      auto moved = co_await drops;
      REQUIRE(moved.has_value());
      CHECK(moved->action == vui::drop_action_t::move);
      text->Release();

      // Files copied: a copy, said both ways.
      wchar_t self[MAX_PATH] = {};
      GetModuleFileNameW(nullptr, self, MAX_PATH);
      PIDLIST_ABSOLUTE item = nullptr;
      REQUIRE(SUCCEEDED(SHParseDisplayName(self, nullptr, &item, 0, nullptr)));
      PIDLIST_ABSOLUTE parent = ILClone(item);
      ILRemoveLastID(parent);
      PCUITEMID_CHILD child = ILFindLastID(item);
      IDataObject *files = nullptr;
      REQUIRE(SUCCEEDED(SHCreateDataObject(parent, 1, &child, nullptr, IID_PPV_ARGS(&files))));
      effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
      target->DragEnter(files, MK_LBUTTON, at, &effect);
      (void)co_await drops;
      window->accept_drop(vui::drop_action_t::copy | vui::drop_action_t::move);
      effect = DROPEFFECT_COPY;
      target->Drop(files, MK_CONTROL, at, &effect);
      CHECK(effect == DROPEFFECT_COPY);
      CHECK(data_dword(files, L"Logical Performed DropEffect") == int(DROPEFFECT_COPY));
      // One action of the answer's two: the one the dragging side was told (G95).
      auto copied = co_await drops;
      REQUIRE(copied.has_value());
      CHECK(copied->action == vui::drop_action_t::copy);
      files->Release();
      ILFree(parent);
      ILFree(item);
    }
    loop.stop();
  }(loop));
}

namespace
{
// The dialog `owner` has open on this thread: the common item dialog is a #32770 it owns.
HWND owned_dialog(HWND owner)
{
  struct find_t
  {
    HWND owner;
    HWND found;
  } find{owner, nullptr};
  EnumThreadWindows(
    GetCurrentThreadId(),
    [](HWND hwnd, LPARAM context) -> BOOL {
      auto &find = *reinterpret_cast<find_t *>(context);
      wchar_t name[16] = {};
      GetClassNameW(hwnd, name, 16);
      if (GetWindow(hwnd, GW_OWNER) == find.owner && wcscmp(name, L"#32770") == 0 && IsWindowVisible(hwnd))
      {
        find.found = hwnd;
        return FALSE;
      }
      return TRUE;
    },
    LPARAM(&find));
  return find.found;
}

// Waits, on the loop, for the window's file dialog to show and then presses `command` on it. The
// loop only turns while the dialog is up because the backend turns it inside the dialog's modal
// loop, so finding the dialog at all is part of what is tested.
vio::task_t<bool> answer_dialog(vio::event_loop_t &loop, HWND owner, int command, vui::window_t *close_instead = nullptr)
{
  for (int i = 0; i < 250; ++i)
  {
    (void)co_await vio::sleep(loop, 20ms);
    if (HWND dialog = owned_dialog(owner))
    {
      // Give it a moment to finish filling itself in from the options.
      (void)co_await vio::sleep(loop, 100ms);
      if (close_instead)
        close_instead->close();
      else
        PostMessageW(dialog, WM_COMMAND, MAKEWPARAM(command, BN_CLICKED), 0);
      co_return true;
    }
  }
  co_return false;
}

std::filesystem::path fresh_folder(const char *name)
{
  auto folder = std::filesystem::temp_directory_path() / name;
  std::filesystem::remove_all(folder);
  std::filesystem::create_directories(folder);
  return folder;
}

using dialog_answer_t = std::expected<std::vector<std::string>, vio::error_t>;

// A UTF-8 path as a dialog answers with one, as a path: std::filesystem::u8path without its
// deprecation.
std::filesystem::path to_path(std::string_view text)
{
  return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

// Runs one dialog on a fresh window and answers it with `command`.
dialog_answer_t run_dialog(vui::file_dialog_t options, int command, bool close_window = false)
{
  vio::event_loop_t loop;
  dialog_answer_t answer = std::unexpected(vio::make_error(vio::errc::invalid_argument));
  bool found = false;
  run_gui_test(
    loop,
    [](vio::event_loop_t &loop, vui::file_dialog_t options, int command, bool close_window, dialog_answer_t &answer, bool &found) -> vio::task_t<void> {
      auto display = open_win32(loop);
      {
        auto window = vui::window_t::create(display);
        co_await window->frame();
        auto answering = answer_dialog(loop, hwnd_of(*window), command, close_window ? &*window : nullptr);
        answer = co_await window->file_dialog(std::move(options));
        found = co_await std::move(answering);
      }
      loop.stop();
    }(loop, std::move(options), command, close_window, answer, found),
    10s);
  CHECK(found);
  return answer;
}
} // namespace

TEST_CASE("win32: a save dialog answers with the name it was given, in the folder it opened in")
{
  const auto folder = fresh_folder("vui_file_dialog_save");
  auto answer = run_dialog({.mode = vui::file_dialog_mode_t::save, .title = "Save the test file", .folder = folder.string(), .name = "chosen", .filters = {{"Text", {"*.txt"}}}}, IDOK);
  REQUIRE(answer.has_value());
  REQUIRE(answer->size() == 1);
  const std::filesystem::path path = to_path(answer->front());
  // The filter's extension is the default one.
  CHECK(path.filename() == "chosen.txt");
  CHECK(std::filesystem::equivalent(path.parent_path(), folder));
  std::filesystem::remove_all(folder);
}

TEST_CASE("win32: an open dialog answers with the existing file it was pointed at")
{
  const auto folder = fresh_folder("vui_file_dialog_open");
  std::ofstream(folder / "existing.txt") << "here";
  auto answer = run_dialog({.mode = vui::file_dialog_mode_t::open, .folder = folder.string(), .name = "existing.txt"}, IDOK);
  REQUIRE(answer.has_value());
  REQUIRE(answer->size() == 1);
  CHECK(std::filesystem::equivalent(to_path(answer->front()), folder / "existing.txt"));
  std::filesystem::remove_all(folder);
}

TEST_CASE("win32: a cancelled file dialog answers with no paths")
{
  auto answer = run_dialog({.mode = vui::file_dialog_mode_t::open_multiple}, IDCANCEL);
  REQUIRE(answer.has_value());
  CHECK(answer->empty());
}

TEST_CASE("win32: closing the window takes its file dialog down, and the await says it was cancelled")
{
  auto answer = run_dialog({.mode = vui::file_dialog_mode_t::folder}, 0, true);
  REQUIRE_FALSE(answer.has_value());
  CHECK(answer.error().code == vio::errc::canceled);
}

TEST_CASE("win32: a window that belongs to another is over it, and the display finds the window at a place")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_win32(loop);
    {
      auto main = vui::window_t::create(display, {.title = "owner", .size = {360, 240}});
      REQUIRE(main.has_value());
      auto floating = vui::window_t::create(display, {.title = "owned", .size = {200, 120}, .visible = false, .owner = &*main});
      REQUIRE(floating.has_value());
      (void)co_await main->frame();
      CHECK(GetWindow(hwnd_of(*floating), GW_OWNER) == hwnd_of(*main));
      // The content's place is the client area's, on the screen.
      const auto content = main->impl()->backend->content_position();
      REQUIRE(content.has_value());
      POINT origin{0, 0};
      ClientToScreen(hwnd_of(*main), &origin);
      CHECK(content->x == origin.x);
      CHECK(content->y == origin.y);
      // Moved by its content, before it is shown, the owned window's is where it was asked for.
      floating->impl()->backend->move_content_to({content->x + 40, content->y + 30});
      floating->show();
      (void)co_await vio::sleep(loop, 100ms);
      POINT at{0, 0};
      ClientToScreen(hwnd_of(*floating), &at);
      CHECK(at.x == static_cast<LONG>(content->x + 40));
      CHECK(at.y == static_cast<LONG>(content->y + 30));
      // A place both cover is the owned window's, which is above its owner, and the owner's once
      // that one is left out. A window of another program on top there answers neither, and then
      // the test has nothing to say.
      auto &backend = *main->impl()->display.backend;
      const vui::point_t both{content->x + 60, content->y + 50};
      const auto top = backend.window_at(both, nullptr);
      REQUIRE(top.has_value());
      if (*top == nullptr)
        MESSAGE("another program's window is over the test's, skipped");
      else
      {
        CHECK(*top == floating->impl());
        const auto under = backend.window_at(both, floating->impl());
        REQUIRE(under.has_value());
        CHECK(*under == main->impl());
        const auto beside = backend.window_at({content->x + 300, content->y + 200}, nullptr);
        REQUIRE(beside.has_value());
        CHECK(*beside == main->impl());
      }
      CHECK(backend.pointer_position().has_value());
    }
    loop.stop();
  }(loop));
}
#endif
