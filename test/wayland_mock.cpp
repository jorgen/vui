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

  wl_resource *surface = nullptr;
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

  static constexpr struct wl_region_interface region{.destroy = &destroy_resource, .add = [](wl_client *, wl_resource *, std::int32_t, std::int32_t, std::int32_t, std::int32_t) {}, .subtract = [](wl_client *, wl_resource *, std::int32_t, std::int32_t, std::int32_t, std::int32_t) {}};

  static constexpr struct wl_surface_interface surface_requests{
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

  static constexpr struct wl_compositor_interface compositor{
    .create_surface =
      [](wl_client *client, wl_resource *resource, std::uint32_t id) {
        auto *self = of(resource);
        self->surface = make(client, &wl_surface_interface, static_cast<std::uint32_t>(wl_resource_get_version(resource)), id, &surface_requests, self, [](wl_resource *gone) {
          if (of(gone)->surface == gone)
            of(gone)->surface = nullptr;
        });
      },
    .create_region = [](wl_client *client, wl_resource *resource, std::uint32_t id) { make(client, &wl_region_interface, 1, id, &region, of(resource)); }};

  static constexpr struct xdg_toplevel_interface toplevel{
    .destroy = &destroy_resource,
    .set_parent = [](wl_client *, wl_resource *, wl_resource *) {},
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

  static constexpr struct xdg_surface_interface shell_surface{
    .destroy = &destroy_resource,
    .get_toplevel =
      [](wl_client *client, wl_resource *resource, std::uint32_t id) {
        auto *self = of(resource);
        wl_resource *made = make(client, &xdg_toplevel_interface, 1, id, &toplevel, self);
        wl_array states;
        wl_array_init(&states);
        xdg_toplevel_send_configure(made, 0, 0, &states);
        wl_array_release(&states);
        xdg_surface_send_configure(resource, wl_display_next_serial(self->display));
      },
    .get_popup = [](wl_client *client, wl_resource *, std::uint32_t id, wl_resource *, wl_resource *) { wl_resource_create(client, &xdg_popup_interface, 1, id); },
    .set_window_geometry = [](wl_client *, wl_resource *, std::int32_t, std::int32_t, std::int32_t, std::int32_t) {},
    .ack_configure = [](wl_client *, wl_resource *, std::uint32_t) {}};

  static constexpr struct xdg_wm_base_interface shell{
    .destroy = &destroy_resource,
    .create_positioner = [](wl_client *client, wl_resource *, std::uint32_t id) { wl_resource_create(client, &xdg_positioner_interface, 1, id); },
    .get_xdg_surface = [](wl_client *client, wl_resource *resource, std::uint32_t id, wl_resource *) { make(client, &xdg_surface_interface, 1, id, &shell_surface, of(resource)); },
    .pong = [](wl_client *, wl_resource *, std::uint32_t) {}};

  static constexpr struct wl_pointer_interface pointer_requests{.set_cursor = [](wl_client *, wl_resource *, std::uint32_t, wl_resource *, std::int32_t, std::int32_t) {}, .release = &destroy_resource};

  static constexpr struct wl_seat_interface seat{
    .get_pointer =
      [](wl_client *client, wl_resource *resource, std::uint32_t id) {
        auto *self = of(resource);
        self->pointer = make(client, &wl_pointer_interface, 1, id, &pointer_requests, self);
      },
    .get_keyboard = [](wl_client *client, wl_resource *, std::uint32_t id) { wl_resource_create(client, &wl_keyboard_interface, 1, id); },
    .get_touch = [](wl_client *client, wl_resource *, std::uint32_t id) { wl_resource_create(client, &wl_touch_interface, 1, id); },
    .release = &destroy_resource};

  static constexpr struct wl_data_source_interface source_requests{
    .offer = [](wl_client *, wl_resource *resource, const char *name) { of(resource)->source_names.emplace_back(name); },
    .destroy = &destroy_resource,
    .set_actions = [](wl_client *, wl_resource *resource, std::uint32_t actions) { of(resource)->source_actions = actions; }};

  static constexpr struct wl_data_device_interface device_requests{
    .start_drag =
      [](wl_client *, wl_resource *resource, wl_resource *source, wl_resource *origin, wl_resource *, std::uint32_t serial) {
        auto *self = of(resource);
        self->started = started_drag_t{self->source_names, self->source_actions, serial, source == self->source && origin == self->surface};
      },
    .set_selection = [](wl_client *, wl_resource *, wl_resource *, std::uint32_t) {},
    .release = &destroy_resource};

  static constexpr struct wl_data_device_manager_interface manager{
    .create_data_source =
      [](wl_client *client, wl_resource *resource, std::uint32_t id) {
        auto *self = of(resource);
        self->source_names.clear();
        self->source_actions = 0;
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

  static constexpr struct wl_data_offer_interface offer_requests{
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

  void send_offer(std::vector<std::string> names, double x, double y)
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
    wl_data_device_send_enter(device, wl_display_next_serial(display), surface, wl_fixed_from_double(x), wl_fixed_from_double(y), offer);
  }
};

compositor_t::compositor_t()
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

std::uint32_t compositor_t::press(double x, double y)
{
  return _state->run([this, x, y] {
    auto &state = *_state;
    wl_pointer_send_enter(state.pointer, wl_display_next_serial(state.display), state.surface, wl_fixed_from_double(x), wl_fixed_from_double(y));
    const std::uint32_t serial = wl_display_next_serial(state.display);
    wl_pointer_send_button(state.pointer, serial, 0, left_button, WL_POINTER_BUTTON_STATE_PRESSED);
    return serial;
  });
}

void compositor_t::release()
{
  _state->run([this] { wl_pointer_send_button(_state->pointer, wl_display_next_serial(_state->display), 0, left_button, WL_POINTER_BUTTON_STATE_RELEASED); });
}

void compositor_t::pointer_leave()
{
  _state->run([this] { wl_pointer_send_leave(_state->pointer, wl_display_next_serial(_state->display), _state->surface); });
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
  _state->run([this] { wl_data_source_send_dnd_drop_performed(_state->source); });
}

void compositor_t::source_finished()
{
  _state->run([this] { wl_data_source_send_dnd_finished(_state->source); });
}

void compositor_t::source_cancelled()
{
  _state->run([this] { wl_data_source_send_cancelled(_state->source); });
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
