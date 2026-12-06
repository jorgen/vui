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
  compositor_t();
  ~compositor_t();
  compositor_t(const compositor_t &) = delete;
  compositor_t &operator=(const compositor_t &) = delete;

  [[nodiscard]] bool has_surface();

  std::uint32_t press(double x, double y);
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
  void motion(double x, double y);
  void drop();
  void leave();
  [[nodiscard]] answer_t answer();

private:
  struct state_t;
  std::unique_ptr<state_t> _state;
};
} // namespace wayland_mock
