# Display

A display is the program's connection to the window system. Open one, then open windows on it.
It also holds the clipboard.

`#include <vui/vui.h>`

## `display_t`

<!-- from: src/vui/vui.h -->
```cpp
class display_t
{
public:
  static std::expected<display_t, vio::error_t> open(vio::event_loop_t &loop, const display_config_t &config = {});

  const char *backend_name() const noexcept;
  platform_t platform() const noexcept;
  void *native_display() const noexcept;

  void set_clipboard_text(std::string text);
  clipboard_awaitable_t clipboard_text() noexcept;

  bool has_primary_selection() const noexcept;
  void set_primary_text(std::string text);
  clipboard_awaitable_t primary_text() noexcept;
};
```

A display is movable and not copyable. Keep it alive for as long as its windows are open.

### `display_t::open`

Connects to the window system and ties it to `loop`. From then on window events wake that loop.

```cpp
auto display = vui::display_t::open(loop);
if (!display)
{
  std::fprintf(stderr, "no display: %s\n", display.error().msg.c_str());
  co_return 1;
}
```

Which window system is used:

| Platform | Window system |
| --- | --- |
| Windows | Win32 |
| macOS | Cocoa |
| Linux | Wayland if there is a compositor, else X11 |
| Browser (Emscripten) | a `<canvas>` |

### `backend_name`, `platform`, `native_display`

`backend_name()` is the window system's name, such as `"wayland"` or `"win32"`. `platform()` is
the same as an enum. `native_display()` is the system's own handle, for code that talks to it
directly: the `Display *` on X11, the `wl_display *` on Wayland, the `HINSTANCE` on Windows and
`NSApp` on macOS.

<!-- from: src/vui/detail/core.h -->
```cpp
enum class platform_t : std::uint8_t
{
  x11,
  wayland,
  win32,
  cocoa,
  web
};
```

## `display_config_t`

<!-- from: src/vui/detail/core.h -->
```cpp
struct display_config_t
{
  std::string backend;
  std::int64_t frame_interval_ns = 0;
  std::size_t input_queue_limit = 4096;
};
```

| Field | Meaning |
| --- | --- |
| `backend` | Force a window system: `"x11"`, `"wayland"` or `"null"`. Empty picks the platform's own. The environment variable `VUI_BACKEND` does the same for a program that left this empty. |
| `frame_interval_ns` | The time between frames. 0 lets vui choose: the display's refresh rate where it can find it. |
| `input_queue_limit` | How many events one subscription may hold before it drops new ones. See [`window_subscription_t::dropped`](window.md#window_subscription_t). |

The `"null"` backend opens no window. Views, layout, input and behaviours all run without one,
which is how vui's own tests run.

## The clipboard

### `set_clipboard_text` and `clipboard_text`

`set_clipboard_text` puts text on the clipboard. You await `clipboard_text()`, because on X11 and
Wayland the text comes from another program:

```cpp
display.set_clipboard_text("copied");

auto text = co_await display.clipboard_text();
if (text)
  use(*text);
```

It yields `std::expected<std::string, vio::error_t>`. [`window_t`](window.md#clipboard) has the
same functions, for code that holds a window and not the display.

### The primary selection

On X11 and Wayland, selected text can be pasted with the middle button without being copied.
`set_primary_text` offers the selection and `primary_text()` reads it. `has_primary_selection()`
is false where there is none: Windows, macOS, the browser, and a Wayland compositor without the
protocol. There, setting does nothing and reading fails with `errc::not_supported`.
