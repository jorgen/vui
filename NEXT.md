# What to take up next, on a Linux box and on a Mac

Written at the end of a Windows session (5 and 6 December 2026) that added G92 to G101 in
`DECISIONS.md`: three renderers, the frame timing fix, the drag and drop samples and fixes. Read
`CLAUDE.md` first for how to build and test, then the entries named below for the why.

Everything here was built and run on Windows. Linux has seen it only through CI (a local Linux
ASan run covered it up to G98) and has not been looked at on a real desktop. That is the first job
there, before any new code. A Mac session (6 December 2026, G103) built and tested on an M3 and
did the macOS items below; what it left is marked.

## 1. Check what already landed

On both boxes: build, run the tests, then run the examples by hand and look at them.

```bash
cmake -G Ninja -B build -DCMAKE_BUILD_TYPE=Debug && cmake --build build
test/run_linux.sh build/vui_tests        # Linux: X11 and Wayland, tests and examples
./build/vui_tests                        # macOS
./build/vui_ui_dragdrop --carried        # every drag and drop case, carried by the toolkit
./build/vui_ui_widgets; ./build/vui_explorer
```

**The frame clock (G96) is shared by X11, macOS and the null backend.** The first frame after a
pause is now due at once and the next an interval after the last; it used to wait for a grid.
Watch a continuous animation (`vui_ui_counter`, a drag in `vui_ui_dragdrop --carried`) for
stutter or doubled frames. Two things were done for Windows only and are open questions here:

- The Vulkan swapchain asks for a mailbox present mode only under `#if defined(_WIN32)`
  (`create_swapchain` in `src/ui_vulkan.cpp`). FIFO queues frames that bunch up; decide by looking
  whether X11 wants the same. Wayland paces frames by frame callbacks (G13) and may not.
- The Windows host wait slept on a 15.6 ms tick (a 4 ms timer fired 11 ms late). Linux and macOS
  wait differently and are probably fine, but nobody measured: port the test
  `win32: a short timer fires on time in the host wait` (`test/test_win32.cpp`) and see.

**macOS only:**

- Done (G103): Metal is on a real screen and is `automatic`'s first choice on Apple. The tests read
  the window back from the window server and check text, corners and colour, and a live resize
  driven by posted events. A lent Metal device passes on the M3 too.
- **Still open: the comparison with Vulkan's image has never run**, because neither CI nor the
  Mac had Vulkan. With MoltenVK and the Vulkan loader installed (`brew install molten-vk
  vulkan-loader`), the `metal: *` tests in `test/test_ui_metal.mm` compare the two images scene by
  scene. If precision differs, look first at the `#pragma` that turns contraction off in
  `src/shaders/ui_msl.h` (`cmake/embed_msl.cmake`).
- **Still open: G97**, a friend's fix: a thread watches the loop's kqueue while the run loop waits,
  so work posted from another thread is drawn. Check a window changed 30 times a second from
  another thread really redraws.
- The frame clock items above (stutter, the timer test) were not looked at on the Mac.

## 2. Drag and drop with other programs: the main work

On Windows a drag goes through OLE, and on macOS through AppKit's dragging session (G103). On X11
and Wayland **nothing reaches other programs**: `window_t::start_drag` returns false and the
toolkit carries the drag inside its own window, and nothing can be dropped in from a file manager.
X11 has no XDND code at all; Wayland binds `wl_data_device` for the clipboard only and throws a
drag's offer away.

### The interface a backend fills in

- `window_backend_t::start_drag(drag_data_t, drop_action_t allowed)` (`src/vui/detail/core.h`):
  start a system drag, return false if it cannot. When the drag ends, report
  `drag_end_event_t{action}` through `window.on_input`.
- For a drag over the window, report `drop_event_t{phase, position, modifiers, allowed, data,
  action}` with phases `enter`, `over`, `leave`, `drop`. The program answers with
  `window.accept_drop(action)`; the answer is `window_impl_t::drop_answer`, reset to `none` on
  `leave` and `drop`, and `window_backend_t::drop_answer_changed()` is called when it changes.
- `drag_data_t` has `paths`, `text`, `object` (a `std::any` that never leaves the process, G100)
  and `formats` (bytes under names, MIME types by convention, G101).
  `window_impl_t::drop_formats` names the formats to read from another program's drag; the
  toolkit fills it from the views' `pressable_t::take_formats` (G102). Fill `drag_data_t::offered`
  with every name the drag offers, read or not, so a view can answer by name.
- A drag this program started and drops on itself should hand over the data it was started with,
  object included, not what can be read back from the window system (see `win32_thread_t::dragging`
  in `src/backend_win32.cpp`).

### What Windows taught, and each backend has to get right

1. **The answer must be the answer to this event.** OLE and Cocoa ask synchronously, so the
   Win32 drop target turns the loop inside the callback until the program has answered
   (`turn_until_idle`, G95); returned a turn late, a quick drop was refused 3 times in 4. Cocoa's
   `draggingEntered:` / `draggingUpdated:` return the operation the same way and need the same
   (`cocoa_thread_t::nested_turn` exists). XDND and Wayland are asynchronous: send `XdndStatus`,
   or `wl_data_offer.accept` and `set_actions`, from `drop_answer_changed()`, and check what the
   source does with a drop that comes before the first answer.
2. **A drop does the one action the dragging side was told** (`drop_event_t::action`), not an
   answer looked up again after the drop.
3. **A move of files is done by the target**, and the source must not delete them (G91). Find out
   what the file managers on each system expect before choosing what to report.
4. **Names map straight across.** `formats` are MIME types on X11 (the `XdndTypeList`) and Wayland
   (`wl_data_source.offer`), and pasteboard types on macOS. `text` is `text/plain;charset=utf-8`
   (and `UTF8_STRING` on X11); `paths` are `text/uri-list` with `file://` URIs, or file URLs on the
   macOS pasteboard.
5. **When the data is there.** Windows has it at `enter`. Where the window system gives it only
   later (an X11 selection conversion, a Wayland pipe), `drop_event_t::data` may be empty until
   the drop; the header already says so.

### Per window system

- **X11** (`src/backend_x11.cpp`). Target: set `XdndAware` on the window, handle the `XdndEnter`,
  `XdndPosition`, `XdndLeave` and `XdndDrop` client messages, answer with `XdndStatus` and
  `XdndFinished`, fetch the data with `XConvertSelection` on `XdndSelection` (INCR for large
  data). Source: own `XdndSelection`, grab the pointer, find the `XdndAware` window under it
  (mind `XdndProxy`), send the messages, serve `SelectionRequest`, set the cursor by action. The
  clipboard code in the same file already owns and converts selections.
- **Wayland** (`src/backend_wayland.cpp`). Target: keep the offer from `wl_data_device.enter`
  instead of destroying it, `accept` a MIME type and `set_actions` (version 3), `receive` through
  a pipe, `finish` after the drop. Source: `wl_data_device.start_drag` with a `wl_data_source`
  that offers each name, answer its `send` by writing to the fd, and take the result from
  `dnd_finished`, `cancelled` and `action`. The drag's icon surface is where a picture of the
  program's own would go.
- **macOS** (`src/backend_cocoa.mm`): done, G103. Tested in process, and with a real drag through
  the window server onto a window of the test's own (`VUI_REAL_DRAG=1`). **Still to check by
  hand:** a drag between two `vui_drop_echo` processes, from and to the Finder (copy, move with
  and without Cmd, a move to the Trash), and text into TextEdit. A drag into another process cannot
  be driven from a posted press: the session finds the button up and drops before the other
  process has answered.

### How to test it

- `vui_ui_dragdrop --ui-test` drives carried drags and already runs everywhere.
- `vui_drop_echo` is the manual tool: `--accept=copy|move|link|any|none|keys` prints every drop
  event it hears, `--drag=text|file` starts a drag on a press and offers a format of its own,
  `application/x-vui-drop-echo`. Two of them prove a drag between two processes; one against the
  file manager proves the rest.
- Unit tests in the Windows style call the protocol's handlers directly (`test/test_win32.cpp`,
  the `drop target` cases). `test/test_x11.cpp` and `test/test_wayland.cpp` are where theirs go.
- `vui_ui_dragdrop --real-drag-test` moves the real pointer and is Windows only. On X11 under
  Xvfb `xdotool` can do the same; for Wayland an input-injecting protocol is needed and none is
  set up.

## 3. Smaller things left open

- A drag's own picture (`drag_data_t` has none; on Windows the shell's picture of the first file).
- The names other programs use for common kinds: on Windows HTML is `HTML Format` with a header
  and rich text `Rich Text Format`; vui passes names through as given.
- **A view that shows a texture of the program's own.** A program can now lend its Direct3D 11,
  Metal or Vulkan device (G98, G31) but cannot yet put its picture in the UI, which is what a video
  program needs. Direct3D 12 cannot be lent yet.
- The exact refresh rate is read on Windows only (G99); X11 (RandR) and macOS use what they had.
- Frames are not timed to the compositor's own clock anywhere (G96).

## 4. Switches

`VUI_RENDER_API=vulkan|gl|d3d11|d3d12|metal|webgpu` picks the renderer for a program that left the
choice open. `VUI_BACKEND=x11|wayland` picks the Linux backend. `VUI_VULKAN_PRESENT`,
`VUI_D3D11_WARP`, `VUI_D3D12_WARP`, `VUI_D3D11_DEBUG` and `VUI_D3D12_DEBUG` are Windows only.
