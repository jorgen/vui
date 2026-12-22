<!-- class: gallery -->

# Examples

The programs in [`examples/`](../../examples). Each page takes one apart: what it shows, the
code that matters, and where in the reference to read more.

Build them all with `cmake --build build`. Each is an executable named `vui_<name>`.

## The toolkit

Start at the top. Each one adds an idea to the ones before.

| | |
| --- | --- |
| [![The smallest program](../img/hello.png)](hello.md) | **[The smallest program](hello.md)**<br>A window, one component, two boxes to press. Where to begin. |
| [![A list](../img/list.png)](list.md) | **[A list](list.md)**<br>Rows that are added and removed, each with its own state, and a job that can be cancelled. |
| [![Widgets](../img/widgets.png)](widgets.md) | **[Widgets](widgets.md)**<br>A settings form of buttons, checkboxes and comboboxes, and the file dialogs. |
| [![Text](../img/text.png)](text.md) | **[Text](text.md)**<br>Line edits, a text editor and a log that follows its end. |
| [![A socket feed](../img/feed.png)](feed.md) | **[A socket feed](feed.md)**<br>A button, a timer and a TCP socket read in one loop, with no thread and no lock. |
| [![Counters and plots](../img/counter.png)](counter.md) | **[Counters and plots](counter.md)**<br>Many small components, each on its own timer: line, bar and scatter charts and a heatmap. |
| [![Cells](../img/cells.png)](cells.md) | **[Cells](cells.md)**<br>A terminal's grid drawn on one canvas, with raw keys and mouse. |
| [![200,000 chips](../img/chips.png)](chips.md) | **[200,000 chips](chips.md)**<br>A scene to zoom and pan, made of lazy, scaled tiles. What a frame costs when little changes. |
| [![Dockable panels](../img/dock.png)](dock.md) | **[Dockable panels](dock.md)**<br>Panels the user drags out into windows of their own and back. |
| [![Drag and drop](../img/dragdrop.png)](dragdrop.md) | **[Drag and drop](dragdrop.md)**<br>Text and files dragged within a window, between windows and to other programs. |
| [![Your own texture](../img/texture.png)](texture.md) | **[Your own texture](texture.md)**<br>A picture drawn by the program's own Direct3D code, shown among widgets. |

## The window layer

Programs that use `<vui/vui.h>` alone and draw for themselves.

| | |
| --- | --- |
| **[A plain window](window.md)** | A GL context, keys, clicks, resize and close, each in a coroutine of its own. |
| [`input_echo.cpp`](../../examples/input_echo.cpp) | Prints every input event, changes the cursor's shape, copies and pastes. |
| [`drop_echo.cpp`](../../examples/drop_echo.cpp) | Drag and drop with no toolkit: prints every drop event with its fields. |
| [`windows_and_network.cpp`](../../examples/windows_and_network.cpp) | Two windows and a TCP server on one loop. Text sent to the server becomes the window titles. |
| [`vulkan_clear.cpp`](../../examples/vulkan_clear.cpp) | A Vulkan instance, surface and swapchain for a window. |
| [`d3d12_clear.cpp`](../../examples/d3d12_clear.cpp) | A Direct3D 12 swap chain for a window. Windows only. |
| [`metal_clear.mm`](../../examples/metal_clear.mm) | A Metal layer for a window. macOS only. |

## Two applications

Larger programs, to show the toolkit at the size of a real tool. Read their sources when the
examples above are familiar.

| | |
| --- | --- |
| [![The file explorer](../explorer.png)](../../examples/explorer) | **[File explorer](../../examples/explorer)**<br>Folders, thumbnails, previews, archives, drag and drop with the desktop, context menus and rename. |
| [![The task manager](../task_manager.png)](../../examples/task_manager) | **[Task manager](../../examples/task_manager)**<br>Live CPU, memory, disk and network charts and a sortable process table. |

## In the browser

Four of the examples are built for the web with WebGPU. Open them in a browser that has it:

- [Counters and plots](https://jorgen.github.io/vui/vui_ui_counter.html)
- [Widgets](https://jorgen.github.io/vui/vui_ui_widgets.html)
- [Cells](https://jorgen.github.io/vui/vui_ui_cells.html)
- [200,000 chips](https://jorgen.github.io/vui/vui_ui_chips.html)
