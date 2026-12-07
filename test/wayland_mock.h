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

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace wayland_mock
{
inline constexpr std::uint32_t copy = 1;
inline constexpr std::uint32_t move = 2;

struct payload_t
{
  std::string name;
  std::string bytes;
};

struct started_drag_t
{
  std::vector<std::string> names;
  std::uint32_t actions = 0;
  std::uint32_t serial = 0;
  bool from_the_surface = false;
  // The window it was started on: windows are numbered in the order they were made.
  std::size_t origin = 0;
};

struct options_t
{
  // Whether the compositor has xdg_toplevel_drag_manager_v1, which moves a window with a drag.
  bool toplevel_drag = false;
  // Whether it has wp_alpha_modifier_v1, which draws a surface see-through.
  bool alpha_modifier = false;
};

// What the client did with a window's wp_alpha_modifier_surface_v1.
struct alpha_t
{
  int made = 0;
  bool alive = false;
  // The multiplier last set, UINT32_MAX opaque.
  std::optional<std::uint32_t> multiplier;
};

// What the client did with xdg_toplevel_drag_v1.
struct toplevel_drag_t
{
  bool created = false;
  bool for_the_source = false;
  // The window attached now and where the pointer holds it. A window that is unmapped is let go.
  std::optional<std::size_t> window;
  int x = 0;
  int y = 0;
  int attaches = 0;
  bool destroyed = false;
  // What a compositor answers with a protocol error: destroyed before the source was told
  // dnd_drop_performed or cancelled, and a window attached while one was.
  bool destroyed_early = false;
  bool attached_twice = false;
};

struct answer_t
{
  std::optional<std::string> accepted;
  std::vector<std::string> received;
  std::uint32_t actions = 0;
  std::uint32_t preferred = 0;
  int answers = 0;
  bool finished = false;
  bool destroyed = false;
};

class compositor_t
{
public:
  explicit compositor_t(options_t options = {});
  ~compositor_t();
  compositor_t(const compositor_t &) = delete;
  compositor_t &operator=(const compositor_t &) = delete;

  [[nodiscard]] bool has_surface();
  // How many windows are shown: surfaces with a toplevel.
  [[nodiscard]] std::size_t windows();
  // The window `window`'s toplevel was given as its parent.
  [[nodiscard]] std::optional<std::size_t> parent_of(std::size_t window);

  // The pointer enters the window made last, or `window`, and the left button goes down.
  std::uint32_t press(double x, double y);
  std::uint32_t press_on(std::size_t window, double x, double y);
  void release();
  void pointer_leave();

  [[nodiscard]] std::optional<started_drag_t> started_drag();
  [[nodiscard]] bool source_alive();
  void ask(const std::string &name);
  [[nodiscard]] std::optional<std::string> asked();
  void source_action(std::uint32_t action);
  void source_dropped();
  void source_finished();
  void source_cancelled();

  void offer(std::vector<payload_t> payloads, std::uint32_t source_actions, double x, double y);
  void offer_the_drag(double x, double y);
  void offer_the_drag_on(std::size_t window, double x, double y);
  [[nodiscard]] toplevel_drag_t toplevel_drag();
  [[nodiscard]] alpha_t alpha(std::size_t window);
  void motion(double x, double y);
  void drop();
  void leave();
  [[nodiscard]] answer_t answer();

private:
  struct state_t;
  std::unique_ptr<state_t> _state;
};
} // namespace wayland_mock
