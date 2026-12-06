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

// Drag and drop at the window layer, with no toolkit: the smallest program that shows what
// drop_event_t and drag_end_event_t carry. Every event is printed with its fields.
//
//   vui_drop_echo [milliseconds] [--accept=copy|move|link|any|none|keys] [--drag=text|file]
//
// --accept is the answer given to every enter and over: `any` offers all three and lets the window
// system pick one; `keys` picks as Windows programs do, Ctrl for copy, Shift for move, both for link.
// --drag starts a drag of some text, or of a small file this program writes to the temp directory,
// on each left press in the window. On entering, the names the drag offers are printed.

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <print>
#include <string>
#include <variant>

#include <vui/context.h>
#include <vui/vui.h>
#include <vio/operation/sleep.h>
#include <vio/run.h>

using namespace std::chrono_literals;

namespace
{
std::string actions(vui::drop_action_t set)
{
  if (set == vui::drop_action_t::none)
    return "none";
  std::string out;
  for (auto [action, name] : {std::pair{vui::drop_action_t::copy, "copy"}, std::pair{vui::drop_action_t::move, "move"}, std::pair{vui::drop_action_t::link, "link"}})
  {
    if (vui::has(set, action))
      out += (out.empty() ? "" : "|") + std::string(name);
  }
  return out;
}

std::string modifiers(vui::modifier_t m)
{
  std::string out;
  if (vui::has(m, vui::modifier_t::control))
    out += "ctrl ";
  if (vui::has(m, vui::modifier_t::shift))
    out += "shift ";
  if (vui::has(m, vui::modifier_t::alt))
    out += "alt ";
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

enum class accept_t
{
  none,
  copy,
  move,
  link,
  any,
  keys
};

struct options_t
{
  int limit_ms = 0;
  accept_t accept = accept_t::any;
  std::string drag; // "", "text" or "file"
};

vui::drop_action_t answer(accept_t accept, vui::modifier_t m)
{
  switch (accept)
  {
  case accept_t::none: return vui::drop_action_t::none;
  case accept_t::copy: return vui::drop_action_t::copy;
  case accept_t::move: return vui::drop_action_t::move;
  case accept_t::link: return vui::drop_action_t::link;
  case accept_t::any: return vui::drop_action_t::copy | vui::drop_action_t::move | vui::drop_action_t::link;
  default:
  {
    const bool control = vui::has(m, vui::modifier_t::control);
    const bool shift = vui::has(m, vui::modifier_t::shift);
    if (control && shift)
      return vui::drop_action_t::link;
    if (control)
      return vui::drop_action_t::copy;
    return vui::drop_action_t::move;
  }
  }
}

double seconds(std::chrono::steady_clock::time_point start)
{
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

// Drops and the ends of our own drags share a queue, so their order is the window system's.
vio::task_t<void> drops(vui::window_t &window, const options_t &options, std::chrono::steady_clock::time_point start)
{
  auto events = window.subscribe<vui::drop_event_t, vui::drag_end_event_t>();
  while (auto event = co_await events)
  {
    if (auto *ended = std::get_if<vui::drag_end_event_t>(&*event))
    {
      std::println("{:8.3f} drag_end action={}", seconds(start), actions(ended->action));
      continue;
    }
    const auto &drop = std::get<vui::drop_event_t>(*event);
    std::string data = "(none)";
    if (drop.data)
    {
      data = std::to_string(drop.data->paths.size()) + " paths";
      for (const auto &path : drop.data->paths)
        data += " \"" + path + "\"";
      if (!drop.data->text.empty())
        data += ", text \"" + drop.data->text.substr(0, 60) + "\"";
    }
    vui::drop_action_t given = vui::drop_action_t::none;
    if (drop.phase == vui::drop_phase_t::enter || drop.phase == vui::drop_phase_t::over)
    {
      given = answer(options.accept, drop.modifiers);
      window.accept_drop(given);
    }
    std::println("{:8.3f} drop {:5} at {:.0f},{:.0f} mods={} allowed={} answer={} data={}", seconds(start), phase_name(drop.phase), drop.position.x, drop.position.y, modifiers(drop.modifiers), actions(drop.allowed),
                 drop.phase == vui::drop_phase_t::enter || drop.phase == vui::drop_phase_t::over ? actions(given) : drop.phase == vui::drop_phase_t::drop ? "dropped as " + actions(drop.action) : "-", data);
    if (drop.data && drop.phase == vui::drop_phase_t::enter && !drop.data->offered.empty())
    {
      std::string names;
      for (const auto &name : drop.data->offered)
        names += (names.empty() ? "" : " ") + name;
      std::println("         offers {}", names);
    }
    if (drop.data)
    {
      for (const auto &format : drop.data->formats)
        std::println("         format {} = \"{}\" ({} bytes)", format.name, std::string(reinterpret_cast<const char *>(format.bytes.data()), format.bytes.size()), format.bytes.size());
    }
    std::fflush(stdout);
  }
}

// A left press starts a drag, if asked to. The window layer hands it to the window system at once.
vio::task_t<void> presses(vui::window_t &window, const options_t &options, const std::string &file, std::chrono::steady_clock::time_point start)
{
  auto events = window.subscribe<vui::pointer_button_event_t>();
  while (auto event = co_await events)
  {
    if (!event->pressed || event->button != vui::button_t::left || options.drag.empty())
      continue;
    vui::drag_data_t data;
    if (options.drag == "file")
      data.paths.push_back(file);
    else
      data.text = "Dragged from vui_drop_echo";
    // And a format of our own, which only a program that asks for it by name reads.
    const std::string_view own = "five!";
    data.formats.push_back({"application/x-vui-drop-echo", std::vector<std::byte>(reinterpret_cast<const std::byte *>(own.data()), reinterpret_cast<const std::byte *>(own.data()) + own.size())});
    const auto allowed = vui::drop_action_t::copy | vui::drop_action_t::move | vui::drop_action_t::link;
    const bool started = window.start_drag(data, allowed);
    std::println("{:8.3f} start_drag {} allowed={} -> {}", seconds(start), options.drag, actions(allowed), started ? "started" : "refused (no system drag here)");
    std::fflush(stdout);
  }
}

vio::task_t<void> draw(vui::window_t &window)
{
  auto context = vui::gl_context_t::create(window);
  if (!context)
  {
    std::println(stderr, "no OpenGL: {}", context.error().msg);
    co_return;
  }
  auto clear_color = context->proc<void (*)(float, float, float, float)>("glClearColor");
  auto clear = context->proc<void (*)(unsigned)>("glClear");
  while (auto frame = co_await window.frame())
  {
    (void)context->make_current();
    clear_color(0.15f, 0.18f, 0.2f, 1);
    clear(0x4000);
    (void)context->swap_buffers();
  }
}
} // namespace

int main(int argc, char **argv)
{
  options_t options;
  for (int i = 1; i < argc; ++i)
  {
    const std::string arg = argv[i];
    if (arg.rfind("--accept=", 0) == 0)
    {
      const auto value = arg.substr(9);
      options.accept = value == "none" ? accept_t::none : value == "copy" ? accept_t::copy : value == "move" ? accept_t::move : value == "link" ? accept_t::link : value == "keys" ? accept_t::keys : accept_t::any;
    }
    else if (arg.rfind("--drag=", 0) == 0)
      options.drag = arg.substr(7);
    else
      options.limit_ms = std::atoi(argv[i]);
  }
  // The file a --drag=file drag offers: our own, in the temp directory, so a move cannot lose anything.
  std::error_code error;
  const auto folder = std::filesystem::temp_directory_path(error) / "vui_drop_echo";
  std::filesystem::create_directories(folder, error);
  const auto file = folder / "dragged from vui_drop_echo.txt";
  if (options.drag == "file")
    std::ofstream(file, std::ios::binary) << "A file vui_drop_echo offered to drag.\n";
  const auto file_utf8 = file.u8string();
  const std::string file_path(file_utf8.begin(), file_utf8.end());

  const int code = vio::run([&options, &file_path](vio::event_loop_t &loop) -> vio::task_t<int> {
    auto display = vui::display_t::open(loop);
    if (!display)
    {
      std::println(stderr, "no display: {}", display.error().msg);
      co_return 1;
    }
    std::println("Drag something onto the window{}. Close it to quit.", options.drag.empty() ? "" : ", or press in it to drag from it");
    auto window = vui::window_t::create(*display, {.title = "drop echo", .size = {480, 320}});
    if (!window)
      co_return 1;
    window->drop_formats({"application/x-vui-drop-echo"});
    const auto start = std::chrono::steady_clock::now();
    bool done = false;
    auto drawing = draw(*window);
    auto dropping = drops(*window, options, start);
    auto pressing = presses(*window, options, file_path, start);
    auto closing = [](vui::window_t &window, bool &done) -> vio::task_t<void> {
      auto requests = window.subscribe<vui::close_request_t>();
      (void)co_await requests;
      done = true;
    }(*window, done);
    while (!done && (options.limit_ms == 0 || std::chrono::steady_clock::now() - start < std::chrono::milliseconds(options.limit_ms)))
      (void)co_await vio::sleep(loop, 20ms);
    window->close();
    co_await std::move(drawing);
    co_await std::move(dropping);
    co_await std::move(pressing);
    co_await std::move(closing);
    co_return 0;
  });
  std::filesystem::remove_all(folder, error);
  return code;
}
