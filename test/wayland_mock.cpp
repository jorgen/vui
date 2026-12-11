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


#if defined(VUI_HAVE_WAYLAND)

#include "wayland_mock.h"

#include <algorithm>
#include <cstdlib>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <thread>
#include <utility>

#include <fcntl.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <wayland-server.h>

#include "xdg-shell-server.h"
#if defined(VUI_HAVE_XDG_TOPLEVEL_DRAG)
#include "xdg-toplevel-drag-v1-server.h"
#endif
#if defined(VUI_HAVE_ALPHA_MODIFIER)
#include "alpha-modifier-v1-server.h"
#endif

namespace wayland_mock
{
namespace
{
constexpr std::uint32_t left_button = 0x110;

void write_all(int fd, const std::string &bytes)
{
  std::size_t sent = 0;
  while (sent < bytes.size())
  {
    const auto count = ::write(fd, bytes.data() + sent, bytes.size() - sent);
    if (count <= 0)
      break;
    sent += static_cast<std::size_t>(count);
  }
  ::close(fd);
}

std::string read_all(int fd)
{
  std::string out;
  char buffer[65536];
  for (;;)
  {
    const auto count = ::read(fd, buffer, sizeof(buffer));
    if (count <= 0)
      break;
    out.append(buffer, static_cast<std::size_t>(count));
  }
  ::close(fd);
  return out;
}

void destroy_resource(wl_client *, wl_resource *resource)
{
  wl_resource_destroy(resource);
}

wl_resource *make(wl_client *client, const wl_interface *interface, std::uint32_t version, std::uint32_t id, const void *implementation, void *data, wl_resource_destroy_func_t destroyed = nullptr)
{
  wl_resource *resource = wl_resource_create(client, interface, static_cast<int>(version), id);
  wl_resource_set_implementation(resource, implementation, data, destroyed);
  return resource;
}

// A surface and what was made of it. Entries stay when the surface goes, so a window keeps its
// number.
struct window_t
{
  wl_resource *surface = nullptr;
  wl_resource *shell_surface = nullptr;
  wl_resource *toplevel = nullptr;
  wl_resource *parent = nullptr;
  wl_resource *alpha_surface = nullptr;
  alpha_t alpha;
};
} // namespace

struct compositor_t::state_t
{
  wl_display *display = nullptr;
  wl_client *client = nullptr;
  wl_event_source *woken = nullptr;
  int wake = -1;
  std::thread thread;
  std::vector<std::thread> helpers;
  std::mutex mutex;
  std::deque<std::function<void()>> commands;
  std::optional<std::string> asked;

  std::vector<window_t> windows;
  toplevel_drag_t toplevel_drag;
  bool source_ended = false;

  std::optional<std::size_t> window_of(wl_resource *window_t::*member, wl_resource *resource) const
  {
    for (std::size_t i = 0; resource && i < windows.size(); ++i)
    {
      if (windows[i].*member == resource)
        return i;
    }
    return std::nullopt;
  }

  wl_resource *surface = nullptr;
  wl_resource *entered = nullptr;
  wl_resource *pointer = nullptr;
  wl_resource *device = nullptr;
  wl_resource *source = nullptr;
  wl_resource *offer = nullptr;
  std::vector<std::string> source_names;
  std::uint32_t source_actions = 0;
  std::optional<started_drag_t> started;
  std::vector<payload_t> payloads;
  std::uint32_t offered_actions = 0;
  bool own = false;
  answer_t answer;

  template <typename F>
  auto run(F &&f) -> decltype(f())
  {
    std::packaged_task<decltype(f())()> task(std::forward<F>(f));
    auto result = task.get_future();
    {
      const std::lock_guard lock(mutex);
      commands.emplace_back([&task] { task(); });
    }
    const std::uint64_t one = 1;
    (void)!::write(wake, &one, sizeof(one));
    return result.get();
  }

  static int on_wake(int fd, std::uint32_t, void *data)
  {
    auto *self = static_cast<state_t *>(data);
    std::uint64_t count = 0;
    (void)!::read(fd, &count, sizeof(count));
    for (;;)
    {
      std::function<void()> command;
      {
        const std::lock_guard lock(self->mutex);
        if (self->commands.empty())
          break;
        command = std::move(self->commands.front());
        self->commands.pop_front();
      }
      command();
    }
    return 0;
  }

  static state_t *of(wl_resource *resource)
  {
    return static_cast<state_t *>(wl_resource_get_user_data(resource));
  }

  static const struct wl_region_interface region;

  static const struct wl_surface_interface surface_requests;

  static const struct wl_compositor_interface compositor;

  static const struct xdg_toplevel_interface toplevel;

  static const struct xdg_surface_interface shell_surface;

  static const struct xdg_wm_base_interface shell;

  static const struct wl_pointer_interface pointer_requests;

  static const struct wl_seat_interface seat;

  static const struct wl_data_source_interface source_requests;

  static const struct wl_data_device_interface device_requests;

  static const struct wl_data_device_manager_interface manager;

  void choose_action()
  {
    const std::uint32_t common = answer.actions & offered_actions;
    std::uint32_t action = 0;
    if (common & answer.preferred)
      action = answer.preferred;
    else if (common & copy)
      action = copy;
    else if (common & move)
      action = move;
    wl_data_offer_send_action(offer, action);
    if (own && source)
      wl_data_source_send_action(source, action);
  }

  static const struct wl_data_offer_interface offer_requests;

#if defined(VUI_HAVE_XDG_TOPLEVEL_DRAG)
  static const struct xdg_toplevel_drag_v1_interface toplevel_drag_requests;

  static const struct xdg_toplevel_drag_manager_v1_interface toplevel_drag_manager;
#endif

#if defined(VUI_HAVE_ALPHA_MODIFIER)
  static const struct wp_alpha_modifier_surface_v1_interface alpha_surface_requests;

  static const struct wp_alpha_modifier_v1_interface alpha_modifier;
#endif

  template <typename Implementation>
  void global(const wl_interface *interface, int version, const Implementation *implementation, void (*bound)(state_t &, wl_resource *) = nullptr)
  {
    struct bound_t
    {
      state_t *self;
      const wl_interface *interface;
      const Implementation *implementation;
      void (*bound)(state_t &, wl_resource *);
    };
    auto *context = new bound_t{this, interface, implementation, bound};
    globals.emplace_back(context, [](void *each) { delete static_cast<bound_t *>(each); });
    wl_global_create(display, interface, version, context, [](wl_client *client, void *data, std::uint32_t asked, std::uint32_t id) {
      auto *context = static_cast<bound_t *>(data);
      wl_resource *resource = make(client, context->interface, asked, id, context->implementation, context->self);
      if (context->bound)
        context->bound(*context->self, resource);
    });
  }

  std::vector<std::unique_ptr<void, void (*)(void *)>> globals;

  void send_offer(std::vector<std::string> names, double x, double y, wl_resource *target = nullptr)
  {
    answer = {};
    offer = make(client, &wl_data_offer_interface, 3, 0, &offer_requests, this, [](wl_resource *gone) {
      auto *self = of(gone);
      if (self->offer != gone)
        return;
      self->offer = nullptr;
      self->answer.destroyed = true;
    });
    wl_data_device_send_data_offer(device, offer);
    for (const auto &name : names)
      wl_data_offer_send_offer(offer, name.c_str());
    wl_data_offer_send_source_actions(offer, offered_actions);
    wl_data_device_send_enter(device, wl_display_next_serial(display), target ? target : surface, wl_fixed_from_double(x), wl_fixed_from_double(y), offer);
  }

  std::uint32_t press(wl_resource *on, double x, double y)
  {
    entered = on;
    wl_pointer_send_enter(pointer, wl_display_next_serial(display), on, wl_fixed_from_double(x), wl_fixed_from_double(y));
    const std::uint32_t serial = wl_display_next_serial(display);
    wl_pointer_send_button(pointer, serial, 0, left_button, WL_POINTER_BUTTON_STATE_PRESSED);
    return serial;
  }
};

const struct wl_region_interface compositor_t::state_t::region{.destroy = &destroy_resource, .add = [](wl_client *, wl_resource *, std::int32_t, std::int32_t, std::int32_t, std::int32_t) {}, .subtract = [](wl_client *, wl_resource *, std::int32_t, std::int32_t, std::int32_t, std::int32_t) {}};

const struct wl_surface_interface compositor_t::state_t::surface_requests{
  .destroy = &destroy_resource,
  .attach = [](wl_client *, wl_resource *, wl_resource *, std::int32_t, std::int32_t) {},
  .damage = [](wl_client *, wl_resource *, std::int32_t, std::int32_t, std::int32_t, std::int32_t) {},
  .frame = [](wl_client *client, wl_resource *, std::uint32_t id) { wl_resource_create(client, &wl_callback_interface, 1, id); },
  .set_opaque_region = [](wl_client *, wl_resource *, wl_resource *) {},
  .set_input_region = [](wl_client *, wl_resource *, wl_resource *) {},
  .commit = [](wl_client *, wl_resource *) {},
  .set_buffer_transform = [](wl_client *, wl_resource *, std::int32_t) {},
  .set_buffer_scale = [](wl_client *, wl_resource *, std::int32_t) {},
  .damage_buffer = [](wl_client *, wl_resource *, std::int32_t, std::int32_t, std::int32_t, std::int32_t) {},
  .offset = [](wl_client *, wl_resource *, std::int32_t, std::int32_t) {}};

const struct wl_compositor_interface compositor_t::state_t::compositor{
  .create_surface =
    [](wl_client *client, wl_resource *resource, std::uint32_t id) {
      auto *self = of(resource);
      self->surface = make(client, &wl_surface_interface, static_cast<std::uint32_t>(wl_resource_get_version(resource)), id, &surface_requests, self, [](wl_resource *gone) {
        auto *self = of(gone);
        if (self->entered == gone)
          self->entered = nullptr;
        if (const auto window = self->window_of(&window_t::surface, gone))
          self->windows[*window].surface = nullptr;
        if (self->surface != gone)
          return;
        // What goes to "the surface" goes to the one made last of those that are left.
        self->surface = nullptr;
        for (const auto &window : self->windows)
        {
          if (window.surface)
            self->surface = window.surface;
        }
      });
      self->windows.push_back({self->surface});
    },
  .create_region = [](wl_client *client, wl_resource *resource, std::uint32_t id) { make(client, &wl_region_interface, 1, id, &region, of(resource)); }};

const struct xdg_toplevel_interface compositor_t::state_t::toplevel{
  .destroy = &destroy_resource,
  .set_parent =
    [](wl_client *, wl_resource *resource, wl_resource *parent) {
      auto *self = of(resource);
      if (const auto window = self->window_of(&window_t::toplevel, resource))
        self->windows[*window].parent = parent;
    },
  .set_title = [](wl_client *, wl_resource *, const char *) {},
  .set_app_id = [](wl_client *, wl_resource *, const char *) {},
  .show_window_menu = [](wl_client *, wl_resource *, wl_resource *, std::uint32_t, std::int32_t, std::int32_t) {},
  .move = [](wl_client *, wl_resource *, wl_resource *, std::uint32_t) {},
  .resize = [](wl_client *, wl_resource *, wl_resource *, std::uint32_t, std::uint32_t) {},
  .set_max_size = [](wl_client *, wl_resource *, std::int32_t, std::int32_t) {},
  .set_min_size = [](wl_client *, wl_resource *, std::int32_t, std::int32_t) {},
  .set_maximized = [](wl_client *, wl_resource *) {},
  .unset_maximized = [](wl_client *, wl_resource *) {},
  .set_fullscreen = [](wl_client *, wl_resource *, wl_resource *) {},
  .unset_fullscreen = [](wl_client *, wl_resource *) {},
  .set_minimized = [](wl_client *, wl_resource *) {}};

const struct xdg_surface_interface compositor_t::state_t::shell_surface{
  .destroy = &destroy_resource,
  .get_toplevel =
    [](wl_client *client, wl_resource *resource, std::uint32_t id) {
      auto *self = of(resource);
      wl_resource *made = make(client, &xdg_toplevel_interface, 1, id, &toplevel, self, [](wl_resource *gone) {
        auto *self = of(gone);
        const auto window = self->window_of(&window_t::toplevel, gone);
        if (!window)
          return;
        self->windows[*window].toplevel = nullptr;
        self->windows[*window].parent = nullptr;
        // A window that is unmapped is no longer attached to the drag.
        if (self->toplevel_drag.window == window)
          self->toplevel_drag.window.reset();
      });
      if (const auto window = self->window_of(&window_t::shell_surface, resource))
        self->windows[*window].toplevel = made;
      wl_array states;
      wl_array_init(&states);
      xdg_toplevel_send_configure(made, 0, 0, &states);
      wl_array_release(&states);
      xdg_surface_send_configure(resource, wl_display_next_serial(self->display));
    },
  .get_popup = [](wl_client *client, wl_resource *, std::uint32_t id, wl_resource *, wl_resource *) { wl_resource_create(client, &xdg_popup_interface, 1, id); },
  .set_window_geometry = [](wl_client *, wl_resource *, std::int32_t, std::int32_t, std::int32_t, std::int32_t) {},
  .ack_configure = [](wl_client *, wl_resource *, std::uint32_t) {}};

const struct xdg_wm_base_interface compositor_t::state_t::shell{
  .destroy = &destroy_resource,
  .create_positioner = [](wl_client *client, wl_resource *, std::uint32_t id) { wl_resource_create(client, &xdg_positioner_interface, 1, id); },
  .get_xdg_surface =
    [](wl_client *client, wl_resource *resource, std::uint32_t id, wl_resource *surface) {
      auto *self = of(resource);
      wl_resource *made = make(client, &xdg_surface_interface, 1, id, &shell_surface, self, [](wl_resource *gone) {
        if (const auto window = of(gone)->window_of(&window_t::shell_surface, gone))
          of(gone)->windows[*window].shell_surface = nullptr;
      });
      if (const auto window = self->window_of(&window_t::surface, surface))
        self->windows[*window].shell_surface = made;
    },
  .pong = [](wl_client *, wl_resource *, std::uint32_t) {}};

const struct wl_pointer_interface compositor_t::state_t::pointer_requests{.set_cursor = [](wl_client *, wl_resource *, std::uint32_t, wl_resource *, std::int32_t, std::int32_t) {}, .release = &destroy_resource};

const struct wl_seat_interface compositor_t::state_t::seat{
  .get_pointer =
    [](wl_client *client, wl_resource *resource, std::uint32_t id) {
      auto *self = of(resource);
      self->pointer = make(client, &wl_pointer_interface, 1, id, &pointer_requests, self);
    },
  .get_keyboard = [](wl_client *client, wl_resource *, std::uint32_t id) { wl_resource_create(client, &wl_keyboard_interface, 1, id); },
  .get_touch = [](wl_client *client, wl_resource *, std::uint32_t id) { wl_resource_create(client, &wl_touch_interface, 1, id); },
  .release = &destroy_resource};

const struct wl_data_source_interface compositor_t::state_t::source_requests{
  .offer = [](wl_client *, wl_resource *resource, const char *name) { of(resource)->source_names.emplace_back(name); },
  .destroy = &destroy_resource,
  .set_actions = [](wl_client *, wl_resource *resource, std::uint32_t actions) { of(resource)->source_actions = actions; }};

const struct wl_data_device_interface compositor_t::state_t::device_requests{
  .start_drag =
    [](wl_client *, wl_resource *resource, wl_resource *source, wl_resource *origin, wl_resource *, std::uint32_t serial) {
      auto *self = of(resource);
      const auto window = self->window_of(&window_t::surface, origin);
      self->started = started_drag_t{self->source_names, self->source_actions, serial, source == self->source && window.has_value(), window.value_or(0)};
    },
  .set_selection = [](wl_client *, wl_resource *, wl_resource *, std::uint32_t) {},
  .release = &destroy_resource};

const struct wl_data_device_manager_interface compositor_t::state_t::manager{
  .create_data_source =
    [](wl_client *client, wl_resource *resource, std::uint32_t id) {
      auto *self = of(resource);
      self->source_names.clear();
      self->source_actions = 0;
      self->source_ended = false;
      self->source = make(client, &wl_data_source_interface, static_cast<std::uint32_t>(wl_resource_get_version(resource)), id, &source_requests, self, [](wl_resource *gone) {
        if (of(gone)->source == gone)
          of(gone)->source = nullptr;
      });
    },
  .get_data_device =
    [](wl_client *client, wl_resource *resource, std::uint32_t id, wl_resource *) {
      auto *self = of(resource);
      self->device = make(client, &wl_data_device_interface, static_cast<std::uint32_t>(wl_resource_get_version(resource)), id, &device_requests, self);
    }};

const struct wl_data_offer_interface compositor_t::state_t::offer_requests{
  .accept =
    [](wl_client *, wl_resource *resource, std::uint32_t, const char *name) {
      auto *self = of(resource);
      self->answer.accepted = name ? std::optional<std::string>(name) : std::nullopt;
    },
  .receive =
    [](wl_client *, wl_resource *resource, const char *name, std::int32_t fd) {
      auto *self = of(resource);
      self->answer.received.emplace_back(name);
      const auto found = std::find_if(self->payloads.begin(), self->payloads.end(), [name](const payload_t &each) { return each.name == name; });
      if (found == self->payloads.end())
      {
        ::close(fd);
        return;
      }
      self->helpers.emplace_back([fd, bytes = found->bytes] { write_all(fd, bytes); });
    },
  .destroy = &destroy_resource,
  .finish = [](wl_client *, wl_resource *resource) { of(resource)->answer.finished = true; },
  .set_actions =
    [](wl_client *, wl_resource *resource, std::uint32_t actions, std::uint32_t preferred) {
      auto *self = of(resource);
      self->answer.actions = actions;
      self->answer.preferred = preferred;
      ++self->answer.answers;
      self->choose_action();
    }};

const struct xdg_toplevel_drag_v1_interface compositor_t::state_t::toplevel_drag_requests{
  .destroy =
    [](wl_client *, wl_resource *resource) {
      auto *self = of(resource);
      self->toplevel_drag.destroyed = true;
      if (!self->source_ended)
        self->toplevel_drag.destroyed_early = true;
      wl_resource_destroy(resource);
    },
  .attach =
    [](wl_client *, wl_resource *resource, wl_resource *toplevel, std::int32_t x, std::int32_t y) {
      auto *self = of(resource);
      auto &drag = self->toplevel_drag;
      ++drag.attaches;
      if (drag.window)
        drag.attached_twice = true;
      drag.window = self->window_of(&window_t::toplevel, toplevel);
      drag.x = x;
      drag.y = y;
    }};

const struct xdg_toplevel_drag_manager_v1_interface compositor_t::state_t::toplevel_drag_manager{
  .destroy = &destroy_resource,
  .get_xdg_toplevel_drag =
    [](wl_client *client, wl_resource *resource, std::uint32_t id, wl_resource *source) {
      auto *self = of(resource);
      self->toplevel_drag = {};
      self->toplevel_drag.created = true;
      self->toplevel_drag.for_the_source = source == self->source;
      make(client, &xdg_toplevel_drag_v1_interface, 1, id, &toplevel_drag_requests, self);
    }};

const struct wp_alpha_modifier_surface_v1_interface compositor_t::state_t::alpha_surface_requests{
  .destroy = &destroy_resource,
  .set_multiplier =
    [](wl_client *, wl_resource *resource, std::uint32_t factor) {
      auto *self = of(resource);
      if (const auto window = self->window_of(&window_t::alpha_surface, resource))
        self->windows[*window].alpha.multiplier = factor;
    }};

const struct wp_alpha_modifier_v1_interface compositor_t::state_t::alpha_modifier{
  .destroy = &destroy_resource,
  .get_surface =
    [](wl_client *client, wl_resource *resource, std::uint32_t id, wl_resource *surface) {
      auto *self = of(resource);
      const auto window = self->window_of(&window_t::surface, surface);
      if (window && self->windows[*window].alpha_surface)
      {
        wl_resource_post_error(resource, WP_ALPHA_MODIFIER_V1_ERROR_ALREADY_CONSTRUCTED, "the surface has one");
        return;
      }
      wl_resource *made = make(client, &wp_alpha_modifier_surface_v1_interface, 1, id, &alpha_surface_requests, self, [](wl_resource *gone) {
        auto *self = of(gone);
        if (const auto window = self->window_of(&window_t::alpha_surface, gone))
        {
          self->windows[*window].alpha_surface = nullptr;
          self->windows[*window].alpha.alive = false;
        }
      });
      if (!window)
        return;
      auto &entry = self->windows[*window];
      entry.alpha_surface = made;
      ++entry.alpha.made;
      entry.alpha.alive = true;
    }};

compositor_t::compositor_t(options_t options)
  : _state(std::make_unique<state_t>())
{
  auto &state = *_state;
  int sockets[2];
  if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) < 0)
    std::abort();
  ::fcntl(sockets[1], F_SETFD, 0);
  ::setenv("WAYLAND_SOCKET", std::to_string(sockets[1]).c_str(), 1);
  state.display = wl_display_create();
  state.wake = ::eventfd(0, EFD_CLOEXEC);
  state.woken = wl_event_loop_add_fd(wl_display_get_event_loop(state.display), state.wake, WL_EVENT_READABLE, &state_t::on_wake, &state);
  state.global(&wl_compositor_interface, 4, &state_t::compositor);
  state.global(&xdg_wm_base_interface, 1, &state_t::shell);
  state.global(&wl_seat_interface, 1, &state_t::seat, [](state_t &, wl_resource *resource) { wl_seat_send_capabilities(resource, WL_SEAT_CAPABILITY_POINTER); });
  state.global(&wl_data_device_manager_interface, 3, &state_t::manager);
#if defined(VUI_HAVE_XDG_TOPLEVEL_DRAG)
  if (options.toplevel_drag)
    state.global(&xdg_toplevel_drag_manager_v1_interface, 1, &state_t::toplevel_drag_manager);
#endif
#if defined(VUI_HAVE_ALPHA_MODIFIER)
  if (options.alpha_modifier)
    state.global(&wp_alpha_modifier_v1_interface, 1, &state_t::alpha_modifier);
#endif
  (void)options;
  state.client = wl_client_create(state.display, sockets[0]);
  state.thread = std::thread([&state] { wl_display_run(state.display); });
}

compositor_t::~compositor_t()
{
  auto &state = *_state;
  state.run([&state] { wl_display_terminate(state.display); });
  state.thread.join();
  wl_event_source_remove(state.woken);
  wl_display_destroy_clients(state.display);
  wl_display_destroy(state.display);
  for (auto &helper : state.helpers)
    helper.join();
  ::close(state.wake);
  ::unsetenv("WAYLAND_SOCKET");
}

bool compositor_t::has_surface()
{
  return _state->run([this] { return _state->surface != nullptr && _state->pointer != nullptr && _state->device != nullptr; });
}

std::size_t compositor_t::windows()
{
  return _state->run([this] { return static_cast<std::size_t>(std::count_if(_state->windows.begin(), _state->windows.end(), [](const auto &window) { return window.toplevel != nullptr; })); });
}

std::optional<std::size_t> compositor_t::parent_of(std::size_t window)
{
  return _state->run([this, window] { return window < _state->windows.size() ? _state->window_of(&window_t::toplevel, _state->windows[window].parent) : std::nullopt; });
}

std::uint32_t compositor_t::press(double x, double y)
{
  return _state->run([this, x, y] { return _state->press(_state->surface, x, y); });
}

std::uint32_t compositor_t::press_on(std::size_t window, double x, double y)
{
  return _state->run([this, window, x, y] { return _state->press(_state->windows.at(window).surface, x, y); });
}

void compositor_t::release()
{
  _state->run([this] { wl_pointer_send_button(_state->pointer, wl_display_next_serial(_state->display), 0, left_button, WL_POINTER_BUTTON_STATE_RELEASED); });
}

void compositor_t::pointer_leave()
{
  _state->run([this] { wl_pointer_send_leave(_state->pointer, wl_display_next_serial(_state->display), _state->entered ? _state->entered : _state->surface); });
}

std::optional<started_drag_t> compositor_t::started_drag()
{
  return _state->run([this] { return std::exchange(_state->started, std::nullopt); });
}

bool compositor_t::source_alive()
{
  return _state->run([this] { return _state->source != nullptr; });
}

void compositor_t::ask(const std::string &name)
{
  _state->run([this, &name] {
    auto &state = *_state;
    int fds[2];
    if (::pipe2(fds, O_CLOEXEC) < 0)
      std::abort();
    wl_data_source_send_send(state.source, name.c_str(), fds[1]);
    wl_display_flush_clients(state.display);
    ::close(fds[1]);
    state.helpers.emplace_back([&state, fd = fds[0]] {
      auto bytes = read_all(fd);
      const std::lock_guard lock(state.mutex);
      state.asked = std::move(bytes);
    });
  });
}

std::optional<std::string> compositor_t::asked()
{
  const std::lock_guard lock(_state->mutex);
  return std::exchange(_state->asked, std::nullopt);
}

void compositor_t::source_action(std::uint32_t action)
{
  _state->run([this, action] { wl_data_source_send_action(_state->source, action); });
}

void compositor_t::source_dropped()
{
  _state->run([this] {
    _state->source_ended = true;
    wl_data_source_send_dnd_drop_performed(_state->source);
  });
}

void compositor_t::source_finished()
{
  _state->run([this] { wl_data_source_send_dnd_finished(_state->source); });
}

void compositor_t::source_cancelled()
{
  _state->run([this] {
    _state->source_ended = true;
    wl_data_source_send_cancelled(_state->source);
  });
}

void compositor_t::offer(std::vector<payload_t> payloads, std::uint32_t source_actions, double x, double y)
{
  _state->run([this, &payloads, source_actions, x, y] {
    auto &state = *_state;
    std::vector<std::string> names;
    for (const auto &payload : payloads)
      names.push_back(payload.name);
    state.payloads = std::move(payloads);
    state.offered_actions = source_actions;
    state.own = false;
    state.send_offer(std::move(names), x, y);
  });
}

void compositor_t::offer_the_drag(double x, double y)
{
  _state->run([this, x, y] {
    auto &state = *_state;
    state.payloads.clear();
    state.offered_actions = state.source_actions;
    state.own = true;
    state.send_offer(state.source_names, x, y);
  });
}

void compositor_t::offer_the_drag_on(std::size_t window, double x, double y)
{
  _state->run([this, window, x, y] {
    auto &state = *_state;
    state.payloads.clear();
    state.offered_actions = state.source_actions;
    state.own = true;
    state.send_offer(state.source_names, x, y, state.windows.at(window).surface);
  });
}

toplevel_drag_t compositor_t::toplevel_drag()
{
  return _state->run([this] { return _state->toplevel_drag; });
}

alpha_t compositor_t::alpha(std::size_t window)
{
  return _state->run([this, window] { return window < _state->windows.size() ? _state->windows[window].alpha : alpha_t{}; });
}

void compositor_t::motion(double x, double y)
{
  _state->run([this, x, y] { wl_data_device_send_motion(_state->device, 0, wl_fixed_from_double(x), wl_fixed_from_double(y)); });
}

void compositor_t::drop()
{
  _state->run([this] { wl_data_device_send_drop(_state->device); });
}

void compositor_t::leave()
{
  _state->run([this] { wl_data_device_send_leave(_state->device); });
}

answer_t compositor_t::answer()
{
  return _state->run([this] { return _state->answer; });
}
} // namespace wayland_mock

#endif
