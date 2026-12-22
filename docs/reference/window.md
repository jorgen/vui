# Window

A window on a [display](display.md). It gives frames to draw and events to read, and both are
awaited.

`#include <vui/vui.h>`

## Opening a window

### `window_t::create`

<!-- from: src/vui/vui.h -->
```cpp
static std::expected<window_t, vio::error_t> create(display_t &display, const window_config_t &config = {});
```

Opens a window. It appears at once unless `config.visible` is false.

```cpp
auto window = vui::window_t::create(*display, {.title = "notes", .size = {900, 640}});
if (!window)
  co_return 1;
```

A window is movable and not copyable. It closes when it is destroyed or when you call
[`close()`](#closing).

### `window_config_t`

<!-- from: src/vui/detail/core.h -->
```cpp
struct window_config_t
{
  std::string title = "vio";
  extent_t size = {640, 480};
  extent_t min_size;
  extent_t max_size;
  bool resizable = true;
  bool visible = true;
  bool decorated = true;
  bool transparent = false;
  bool fullscreen = false;
  frame_theme_t frame_theme = frame_theme_t::system;
  const window_t *owner = nullptr;
};
```

| Field | Meaning |
| --- | --- |
| `title` | The text in the title bar. |
| `size` | The size of the content, in layout units. |
| `min_size`, `max_size` | Limits on resizing. A zero extent is no limit. |
| `resizable` | Whether the user can resize it. |
| `visible` | False opens it hidden; call `show()` later. |
| `decorated` | False removes the title bar and border. |
| `transparent` | Ask for a framebuffer with alpha, so the desktop shows through what you leave clear. |
| `fullscreen` | Open it fullscreen. |
| `frame_theme` | Windows only: `system`, `light` or `dark` title bar. `system` follows the user's setting. |
| `owner` | Makes this a tool window of another: it stays above its owner and has no task bar entry. The owner must stay open for as long as this window does. |

## Frames

### `frame`

<!-- from: src/vui/vui.h -->
```cpp
frame_awaitable_t frame() noexcept;
```

Awaiting it returns when the window should be drawn: `std::optional<frame_t>`, and `std::nullopt`
once the window has closed. vui paces the frames to the display, so this loop draws once per
refresh and no faster:

```cpp
while (auto frame = co_await window.frame())
  draw(*frame);
```

A program using the toolkit does not call this. [`vui::run`](run.md#vuirun) does.

### `frame_t`

<!-- from: src/vui/events.h -->
```cpp
struct frame_t
{
  extent_t size;
  extent_t framebuffer;
  float scale = 1.0f;
  std::uint64_t number = 0;
  std::int64_t time_ns = 0;
  bool damaged = false;
};
```

| Field | Meaning |
| --- | --- |
| `size` | The window's size in layout units. |
| `framebuffer` | The same in pixels: what to give `glViewport` or a swap chain. |
| `scale` | Pixels per layout unit. |
| `number` | Counts frames from 1. |
| `time_ns` | When the frame is due, on the loop's clock. Use it to animate. |
| `damaged` | The window lost what it showed, by an expose or a resize. Draw even if nothing of yours changed. |

### `request_frame` and `drop_frame`

<!-- from: src/vui/vui.h -->
```cpp
void request_frame();
void drop_frame();
```

`request_frame()` asks for a frame when the program would otherwise not get one. `drop_frame()`
says that the frame just taken will not be drawn. Call it when you take a frame and present
nothing: on Wayland the next frame otherwise waits for a picture that never comes.

## Events

### `subscribe`

<!-- from: src/vui/vui.h -->
```cpp
template <typename... Ts>
window_subscription_t<Ts...> subscribe();
```

Makes a subscription to the [event types](events.md) named. This is the only way to read a
window's events. What awaiting it yields depends on how many types you name:

| Call | Yields |
| --- | --- |
| `subscribe<key_event_t>()` | `std::optional<key_event_t>` |
| `subscribe<key_event_t, text_event_t>()` | `std::optional<std::variant<key_event_t, text_event_t>>` |
| `subscribe<>()` | `std::optional<window_event_t>`: every event |

```cpp
auto keys = window.subscribe<vui::key_event_t>();
while (auto key = co_await keys)
{
  if (key->pressed && key->key == vui::key_t::escape)
    window.close();
}
```

The rules:

- Each subscription has its own queue. Two subscriptions to the same type both see every event.
- A subscription sees events that arrive after it was made. An event nobody subscribed to is not
  kept.
- Order is kept within one subscription, not across two. Subscribe to keys and text together
  when their order matters.
- A pointer move, resize or close request that follows another of its kind replaces it. Only the
  latest is worth having.
- One coroutine at a time should await a subscription.

### `window_subscription_t`

<!-- from: src/vui/vui.h -->
```cpp
template <typename... Ts>
class window_subscription_t
{
public:
  awaitable_t next() noexcept;
  awaitable_t operator co_await() noexcept;
  explicit operator bool() const noexcept;
  std::size_t dropped() const noexcept;
};
```

`co_await subscription` and `co_await subscription.next()` are the same. The subscription
converts to `false` once the window has closed. `dropped()` counts events lost because the queue
reached [`input_queue_limit`](display.md#display_config_t) before anyone took them.

## Closing

<!-- from: src/vui/vui.h -->
```cpp
explicit operator bool() const noexcept;
void close() noexcept;
```

The close button does not close a window. It sends a
[`close_request_t`](events.md#close_request_t), and the window stays open until the program calls
`close()`:

```cpp
auto requests = window.subscribe<vui::close_request_t>();
co_await requests;
window.close();
```

After `close()` the window converts to `false`, and every frame and subscription of it yields
`std::nullopt`.

## Size, position and state

<!-- from: src/vui/vui.h -->
```cpp
void set_title(std::string_view title);
std::expected<void, vio::error_t> set_size(extent_t size);
std::expected<void, vio::error_t> set_position(point_t position);
std::expected<point_t, vio::error_t> position() const;
void set_size_limits(extent_t min_size, extent_t max_size);
void show();
void hide();
void set_fullscreen(bool fullscreen);
void minimize();
void maximize();
void restore();
void focus();
```

These ask the window system, which may refuse or adjust. Wayland lets no program place a window
or learn where it is, so there `set_position` and `position` return an error.

<!-- from: src/vui/vui.h -->
```cpp
extent_t size() const noexcept;
extent_t framebuffer_size() const noexcept;
float scale() const noexcept;
bool visible() const noexcept;
```

What the window is now. `size()` is in layout units and `framebuffer_size()` in pixels; `scale()`
is the ratio. A [`resize_event_t`](events.md#resize_event_t) reports each change.

### `set_opacity`

<!-- from: src/vui/vui.h -->
```cpp
void set_opacity(float opacity);
```

Has the window system draw the whole window see-through: 0 is clear, 1 opaque. It does nothing
where the system cannot: Wayland without `wp_alpha_modifier_v1`, X11 without a compositing
manager, and the browser.

## Cursor

<!-- from: src/vui/vui.h -->
```cpp
void set_cursor(cursor_t cursor);
cursor_t cursor() const noexcept;
```

<!-- from: src/vui/events.h -->
```cpp
enum class cursor_t : std::uint8_t
{
  arrow,
  text,
  hand,
  crosshair,
  resize_horizontal,
  resize_vertical,
  resize_all,
  not_allowed,
  wait,
  hidden
};
```

The pointer's shape over the window. In the toolkit, set
[`box_t::cursor`](nodes.md#box_t) instead and the shape follows the box under the pointer.

## Clipboard

<!-- from: src/vui/vui.h -->
```cpp
void set_clipboard_text(std::string text);
clipboard_awaitable_t clipboard_text() noexcept;
bool has_primary_selection() const noexcept;
void set_primary_text(std::string text);
clipboard_awaitable_t primary_text() noexcept;
```

The [display's clipboard](display.md#the-clipboard), for code that holds the window. A closed
window sets nothing and reads an error.

## File dialogs

### `file_dialog`

<!-- from: src/vui/vui.h -->
```cpp
file_dialog_awaitable_t file_dialog(file_dialog_t options) noexcept;
```

Shows the window system's own file dialog over this window and yields what the user chose:
`std::expected<std::vector<std::string>, vio::error_t>`. The paths are UTF-8. An empty vector
means the user cancelled.

```cpp
auto paths = co_await window.file_dialog({.mode = vui::file_dialog_mode_t::save, .name = "untitled.txt"});
if (paths && !paths->empty())
  save_to(paths->front());
```

It is Windows' common item dialog, an `NSOpenPanel` or `NSSavePanel` on macOS, and the desktop
portal on Linux. Where there is none the error is `errc::not_supported`. The toolkit's
[`vui::file_dialog`](widgets.md#vuifile_dialog) then draws one itself, so prefer that in a toolkit
program.

### `file_dialog_t`

<!-- from: src/vui/detail/core.h -->
```cpp
enum class file_dialog_mode_t : std::uint8_t
{
  open,
  open_multiple,
  save,
  folder,
};

struct file_filter_t
{
  std::string name;
  std::vector<std::string> patterns;
};

struct file_dialog_t
{
  file_dialog_mode_t mode = file_dialog_mode_t::open;
  std::string title;
  std::string folder;
  std::string name;
  std::vector<file_filter_t> filters;
};
```

| Field | Meaning |
| --- | --- |
| `mode` | One file to open, several, a name to save under, or a folder. |
| `title` | Empty uses the dialog's own: "Open" or "Save". |
| `folder` | The folder it opens in. Empty leaves that to the system. |
| `name` | The file name it starts with: what a save suggests. |
| `filters` | Named sets of patterns, such as `{"Images", {"*.png", "*.jpg"}}`. The first is in force when the dialog opens. Empty lists every file. |

A pattern is a glob on the file's name, with `*` and `?`, matched without regard to case.

## Drag and drop

`start_drag`, `accept_drop`, `drop_formats`, `start_local_drag` and `carries_window` are on the
[Drag and drop](drag-and-drop.md#the-window-layer) page.

## Native handles

<!-- from: src/vui/vui.h -->
```cpp
native_window_t native() const;
```

<!-- from: src/vui/detail/core.h -->
```cpp
struct native_window_t
{
  platform_t platform = platform_t::x11;
  void *display = nullptr;
  void *handle = nullptr;
  std::uintptr_t id = 0;
  void *view = nullptr;
  std::uint32_t visual = 0;
};
```

The window system's own handles, for code that needs them. Which fields are set depends on the
platform:

| Platform | `display` | `handle` | `id` | `view` |
| --- | --- | --- | --- | --- |
| Win32 | | the `HWND` | | |
| X11 | the `Display *` | | the `Window` | |
| Wayland | the `wl_display *` | the `wl_surface *` | | |
| Cocoa | | the `NSWindow *` | | the `NSView *` |

To draw, you rarely need these. The [Graphics](graphics.md) functions take the window itself.
