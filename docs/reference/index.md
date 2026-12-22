# Reference

The types and functions of vui, grouped by what you use them for. Each entry shows the declaration
as it stands in the header, then says what it does.

## The window layer

`<vui/vui.h>`, `<vui/events.h>` and `<vui/context.h>`, in namespace `vui`. Link `vui::vui`.

| Page | What is on it |
| --- | --- |
| [Display](display.md) | The connection to the window system, and the clipboard. |
| [Window](window.md) | Opening a window, frames, subscriptions, size, cursor, file dialogs. |
| [Window events](events.md) | Keys, text, the pointer, resize, close: what a subscription yields. |
| [Graphics](graphics.md) | A GL context, a Vulkan surface, a Metal layer or a Direct3D 12 swap chain for a window. |

## The toolkit

`<vui/ui/ui.h>` and `<vui/ui/widgets.h>`, in namespace `vui` as well. Link `vui::ui`.

| Page | What is on it |
| --- | --- |
| [Components](components.md) | Views, behaviours, scopes, mounting children, props, lists. |
| [Nodes](nodes.md) | What a view returns: boxes, rows, columns, text, images, plots, a canvas. |
| [Input](input.md) | Input sources, the toolkit's events, subscribing, merging, timers. |
| [Mounts](mounts.md) | Scaled, popup, lazy and dockable children. |
| [Widgets](widgets.md) | Label, button, checkbox, combobox, line edit, text edit, menu, drawer, file dialog. |
| [Drag and drop](drag-and-drop.md) | Dragging out of a program, into it and inside it. |
| [Running and rendering](run.md) | `vui::run`, its settings, the renderers, lending a GPU device, frame statistics. |

## Conventions

- **Errors are values.** A function that can fail returns `std::expected<T, vio::error_t>`. Test
  it, then use `*result`; `result.error().msg` says what went wrong. vui throws nothing.
- **Awaits end with the window.** Every awaitable of a window yields `std::nullopt` once the
  window has closed, so `while (auto event = co_await events)` needs no flag.
- **Names end in `_t`** for types.
- **One namespace.** Everything you name is in `vui`. What is in `vui::detail` or
  `vui::internal` is vui's own and may change.
- **Sizes are in layout units**, not pixels, unless a name says `framebuffer`. A unit is
  `scale` pixels.
- **UTF-8 everywhere.** Titles, text, paths and typed input are UTF-8 `std::string`s.
