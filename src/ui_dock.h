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

// Panels that leave their window (G111): what the runtime (ui.cpp) and the dock manager
// (ui_dock.cpp) ask of each other. Private to the toolkit; a test may include it to look at where
// the panels are.

#pragma once

#include <memory>
#include <optional>
#include <vector>

#include <vio/task.h>

#include "vui/ui/ui.h"

namespace vui::ui::detail
{
// One per ui::run that mounts a dockable child: it knows where every panel is, opens the windows
// panels float in and runs a runtime in each. Made by the runtime of the window the program runs,
// the first time one of its views mounts a dockable child, and shared with the runtimes of the
// floating windows, whose views may mount dockable children of their own.
class dock_manager_t;

// ---- the manager, for a runtime

std::shared_ptr<dock_manager_t> make_dock_manager(runtime_t &host);

// A dockable mount in a view that just ran: the mount of what stands for it there, the panel's
// home. The runtime puts it in the view's output in place of the mount it was given.
[[nodiscard]] mount_t dock_site(dock_manager_t &manager, const mount_t &declared);

// Whether a drag is a panel's, and so the manager's to answer rather than an input source's.
[[nodiscard]] bool dock_carries(const drag_data_t &data) noexcept;

// A panel is dragged over a runtime's window, at `position` in layout units: what the window
// answers. On `drop` the panel is put where it was aimed.
drop_action_t dock_dragged(dock_manager_t &manager, runtime_t &runtime, drop_phase_t phase, point_t position);

// A drag of a panel that began in this runtime's window is over.
void dock_drag_ended(dock_manager_t &manager, runtime_t &runtime, drop_action_t action);

// A runtime has laid its window out: where the homes with nothing in them are is known anew, and
// with it where a drag over that window shows their squares.
void dock_laid_out(dock_manager_t &manager, runtime_t &runtime);

// A home whose parent has stopped mounting it may hold panels that were declared elsewhere. Whether
// `component` is such a home, and those panels sent to their own homes: what a runtime does with
// a home it did not reach, before it unmounts anything, so that they are not unmounted with it.
[[nodiscard]] bool dock_holds_strays(const dock_manager_t &manager, const void *component);
void dock_send_strays_home(dock_manager_t &manager, const void *component);

// Close every floating window and wait until its runtime is gone. The host's runtime does it
// before it shuts down itself: the panels in those windows are components of the program's.
vio::task_t<void> dock_shutdown(std::shared_ptr<dock_manager_t> manager);

// ---- a runtime, for the manager

[[nodiscard]] window_t &runtime_window(runtime_t &runtime) noexcept;
// The manager a runtime belongs to, nullptr while none of its views has mounted a dockable child.
[[nodiscard]] dock_manager_t *runtime_dock(runtime_t &runtime) noexcept;
[[nodiscard]] const run_config_t &runtime_config(const runtime_t &runtime) noexcept;
void runtime_wake(runtime_t &runtime) noexcept;
// From layout units to the window system's, the other way from scope_t::to_logical.
[[nodiscard]] point_t runtime_to_window(const runtime_t &runtime, point_t logical) noexcept;
// The window's size in layout units, as it was last laid out.
[[nodiscard]] extent_t runtime_extent(const runtime_t &runtime) noexcept;
// Where the last layout put a mounted component, in layout units. An input source's bounds do not
// say it for a box with no size, which is what a home with nothing in it is. Nothing for a
// component the layout did not reach: not mounted, far out of sight (a tab that is not shown), or
// with its corner cut away by a clip.
[[nodiscard]] std::optional<rect_t> runtime_placed(const runtime_t &runtime, void *component, node_t (*view)(const void *));

// Move a mounted component, with everything mounted under it, from one runtime to another: slots,
// scopes and the behaviours running in them, untouched. `to` shows it once one of its views mounts
// it; `from` must stop mounting it before its next frame, or it mounts it afresh. A component
// among `ends` goes along and what it mounts does not: the homes of panels, whose views may not
// have run since what they hold changed. False if `from` does not have it mounted.
bool runtime_adopt(runtime_t &to, runtime_t &from, const mount_t &mount, const std::vector<void *> &ends);

// ui::run for a floating window: `dock` is the manager it belongs to, and `*started` is set to the
// runtime before anything else happens, and to nullptr when the runtime is about to go.
vio::task_t<void> run_root(window_t &window, mount_t root, run_config_t config, std::shared_ptr<dock_manager_t> dock, runtime_t **started);

// ---- for tests: where the panels are

struct dock_panel_info_t
{
  void *component = nullptr;
  std::string title;
  // Its own home, another panel's place in the window it was mounted in, or a floating window.
  bool home = false;
  bool floating = false;
  // The window it is shown in.
  window_t *window = nullptr;
};
[[nodiscard]] std::vector<dock_panel_info_t> dock_panels(runtime_t &runtime);
// The manager's runtime for a scope, for a test that has only a scope.
[[nodiscard]] std::vector<dock_panel_info_t> dock_panels(scope_t &scope);
} // namespace vui::ui::detail
