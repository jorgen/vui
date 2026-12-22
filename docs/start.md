# Get started

Build vui, run the smallest example, then read that example from top to bottom. It takes about
ten minutes, most of them the first build.

## What you need

- **CMake 3.30** or later and **Ninja**.
- A **C++23 compiler**: MSVC 2022, GCC 14 or Clang 18.
- **Go** on `PATH`, and on Windows **NASM** too. vio builds BoringSSL, which needs them.
- On Linux, the window systems' development packages:

```bash
sudo apt-get install pkg-config libx11-dev libxkbcommon-dev libwayland-dev libwayland-bin wayland-protocols
```

CMake fetches everything else when it configures: vio, FreeType, HarfBuzz and the Vulkan headers.
You need no graphics SDK. vui loads Vulkan, GL and EGL at run time.

## Build and run

```bash
git clone https://github.com/jorgen/vui.git
cd vui
cmake -G Ninja -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build
./build/vui_ui_hello
```

A window opens with a red box, a green box and a count. Press the boxes.

## The program

The whole of it is [`examples/ui_hello.cpp`](../examples/ui_hello.cpp). It has three parts.

### The headers

<!-- from: examples/ui_hello.cpp -->
```cpp
#include <vio/run.h>
#include <vui/ui/ui.h>
#include <vui/vui.h>

namespace ui = vui::ui;
```

`<vui/vui.h>` is the window layer and `<vui/ui/ui.h>` the toolkit. `<vio/run.h>` runs the event
loop.

### The component

<!-- from: examples/ui_hello.cpp -->
```cpp
struct counter_t
{
  int count = 0;
  ui::input_source_t inc, dec;

  ui::node_t view() const
  {
    return ui::row_t{.gap = 8,
                     .align = ui::align_t::center,
                     .padding = 16,
                     .children = {
                       ui::box_t{.size = {60, 60}, .color = dec.held() ? dark_red : red, .radius = 8, .events = dec},
                       ui::box_t{.size = {60, 60}, .color = inc.held() ? dark_green : green, .radius = 8, .events = inc},
                       ui::text_t{.text = "count: " + std::to_string(count), .size = 16},
                     }};
  }

  ui::behaviour_t behave(ui::scope_t &)
  {
    auto presses = ui::subscribe<ui::press_event_t>(inc, dec);
    while (auto press = co_await presses)
      count += press->source == &inc ? 1 : -1;
  }
};
```

**State.** `count` is the number shown. `inc` and `dec` are
[input sources](reference/input.md#input_source_t): the two things that can be pressed.

**View.** `view()` returns a [row](reference/nodes.md#row_t-and-column_t) of two
[boxes](reference/nodes.md#box_t) and a [text](reference/nodes.md#text_t). `.events = dec` ties
the first box to the `dec` input source. `dec.held()` is true while the button is down on that box,
so the view makes the box darker.

**Behaviour.** `behave()` subscribes to presses on both input sources and waits. Each press changes
`count`. The coroutine woke up, so the toolkit runs `view()` again and draws the new count.
That is all of it.

### Main

<!-- from: examples/ui_hello.cpp -->
```cpp
int main()
{
  return vio::run([](vio::event_loop_t &loop) -> vio::task_t<int> {
    auto display = vui::display_t::open(loop);
    if (!display)
      co_return 1;
    auto window = vui::window_t::create(*display, {.title = "hello", .size = {480, 200}});
    if (!window)
      co_return 1;
    auto closing = [](vui::window_t &window) -> vio::task_t<void> {
      auto requests = window.subscribe<vui::close_request_t>();
      co_await requests;
      window.close();
    }(*window);
    co_await ui::run(*window, counter_t{});
    co_await std::move(closing);
    co_return 0;
  });
}
```

1. `vio::run` runs an event loop until the task it is given returns.
2. [`display_t::open`](reference/display.md#display_topen) connects to the window system, and
   [`window_t::create`](reference/window.md#window_tcreate) opens a window on it. Both return a
   `std::expected`, so a failure is a value to test and not an exception.
3. `closing` is a second task. The close button does not close a window; it asks. This task waits
   for the request and closes the window. A program that must save first does it here.
4. [`ui::run`](reference/run.md#uirun) shows the component in the window and returns when the
   window has closed.

## Use vui in your own project

Add vui with CMake's `FetchContent` and link `vui::ui`. Pin a commit: the API still changes.

```cmake
cmake_minimum_required(VERSION 3.30)
project(app LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)
set(VUI_BUILD_TESTS OFF)
set(VUI_BUILD_EXAMPLES OFF)
FetchContent_Declare(vui
    GIT_REPOSITORY https://github.com/jorgen/vui.git
    GIT_TAG <commit>)
FetchContent_MakeAvailable(vui)

add_executable(app main.cpp)
target_link_libraries(app PRIVATE vui::ui)
```

`vui::ui` is the toolkit and brings the window layer and vio with it. Link `vui::vui` instead for
windows and input alone. A project that already uses
[cmake-dep](https://github.com/jorgen/cmake-dep) declares vui there, as vui declares vio in
[`cmake/3rdPartyPackages.cmake`](../cmake/3rdPartyPackages.cmake).

## Where next

- [How vui works](model.md): the ideas behind this page.
- [Examples](examples/index.md): lists, widgets, text, sockets, drag and drop.
- [Reference](reference/index.md): the types and functions, by what you use them for.
