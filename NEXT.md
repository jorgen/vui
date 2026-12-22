# What to take up next, on a Linux box and on a Mac

Written at the end of a Windows session (5 and 6 December 2026) that added G92 to G102, and then
G107 and G108, in `DECISIONS.md`: three renderers, the frame timing fix, the drag and drop samples
and fixes, and a view that shows a texture of the program's own. Read `CLAUDE.md` first for how to
build and test, then the entries named below for the why.

Everything here was built and run on Windows. A Mac session (6 December 2026, G103) built and
tested on an M3 and did the macOS items below; what it left is marked. A Linux session the same
day did drag and drop on X11 and Wayland (G104, G105) in a nested KWin; the other Linux items in
section 1 have still been seen only through CI, and looking at them on a real desktop is the
first job there.

## 1. Check what already landed

On both boxes: build, run the tests, then run the examples by hand and look at them.

```bash
cmake -G Ninja -B build -DCMAKE_BUILD_TYPE=Debug && cmake --build build
test/run_linux.sh build/vui_tests        # Linux: X11 and Wayland, tests and examples
./build/vui_tests                        # macOS
./build/vui_ui_dragdrop --carried        # every drag and drop case, carried by the toolkit
./build/vui_ui_widgets; ./build/vui_explorer
```

**The GL renderer is new (G106)**: the same shader as GLSL 4.10 core, where it used to be a
scissored clear. It matched Metal to the byte on the Mac. On Linux run `VUI_RENDER_API=gl` with
the widgets and the explorer on X11 and on Wayland, and see the `gl:` tests compare it with Vulkan.
On Windows it now starts and draws the examples on a Radeon (a pixel format fix, G106). On the
Mac, look at whether macOS CI's software GL still loses a triangle that has to be clipped: the GL
shader keeps corners inside the target now, which was the fix tried from Windows without seeing
it, and `compare_with_gl` in `test/test_ui_metal.mm` prints where GL and Metal differ if they do.

**A lent GL context (G109) has run on Windows only.** A program lends its `gl_context_t`
(`run_config_t::gl_context`) and `vui::gl_texture` shows a texture made in it. The four `gl:` tests
at the end of `test/test_ui_render.cpp` make a 4.1 context on a window and lend it: see them pass
on X11, on Wayland and on the Mac, where the context is `NSOpenGLContext`'s and 4.1 is all there
is. The renderer's side is `src/ui_gl.cpp` alone and the backends were not touched, so what could
differ is a driver's view of the state the renderer now sets every frame (`pipeline_t::draw`).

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
- **A program's texture on Metal (G107) was written without a compiler.** `src/ui_metal.mm`
  (`program_texture`, the run loop in `draw`, `metal_texture` at the end) and the `metal: *texture*`
  cases at the end of `test/test_ui_metal.mm` have never been built: make them build and pass
  first. Two things in them rest on what Apple's documentation would have to confirm: the test
  that watches a texture through a `__weak` reference (if the texture's class cannot be weakly
  referenced it traps, and wants another way to see the release), and the order between the
  program's command queue and the renderer's own (the renderer makes its own queue, G98, and
  the header asks the program to commit what drew the texture before the frame; if Metal does
  not order two queues by itself and that is too little, lend the queue with the device, as
  Direct3D 12 does, G108). Then write the Metal twin of `examples/ui_texture.cpp`, which is
  Direct3D 11 only: a device of the program's own, lent, a shader that draws into an
  `MTLTexture` with `MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead`, shown by
  `vui::texture_t`.

**Linux only:**

- **A program's texture on Vulkan (G107)** was run on Windows on a Radeon, without the validation
  layers, which were not installed there. With them installed run
  `VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation ./build/vui_tests -tc="*vulkan*"` and read what
  they say about the descriptor sets written per frame slot (`texture_set` in `src/ui_vulkan.cpp`).
  The tests make their own instance and device, so lavapipe runs them in CI.

## 2. Drag and drop with other programs: what is left to check

A drag goes through OLE on Windows, AppKit's dragging session on macOS (G103), XDND on X11 (G104)
and `wl_data_device` on Wayland (G105). The web has none. What is left is checking by hand, listed
per window system below.

### The interface a backend fills in

- `window_backend_t::start_drag(drag_data_t, drop_action_t allowed)` (`src/vui/detail/core.h`):
  start a system drag, return false if it cannot. When the drag ends, report
  `drag_end_event_t{action}` through `window.on_input`.
- For a drag over the window, report `drop_event_t{phase, position, modifiers, allowed, data,
  action}` with phases `enter`, `over`, `leave`, `drop`. The program answers with
  `window.accept_drop(action)`; the answer is `window_impl_t::drop_answer`, reset to `none` on
  `leave` and `drop`, and `window_backend_t::drop_answer_changed()` is called when it changes.
- `drag_data_t` has `paths`, `text`, `object` (a `std::any` that never leaves the process, G100) and
  `formats` (bytes under names, MIME types by convention, G101). `window_impl_t::drop_formats` names
  the formats to read from another program's drag; the toolkit fills it from the views'
  `input_source_t::take_formats` (G102). Fill `drag_data_t::offered` with every name the drag
  offers, read or not, so a view can answer by name.
- A drag this program started and drops on itself should hand over the data it was started with,
  object included, not what can be read back from the window system (see `win32_thread_t::dragging`
  in `src/backend_win32.cpp`).

### What Windows taught, and each backend has to get right

1. **The answer must be the answer to this event.** OLE and Cocoa ask synchronously, so the
   Win32 drop target turns the loop inside the callback until the program has answered
   (`turn_until_idle`, G95); returned a turn late, a quick drop was refused 3 times in 4. Cocoa's
   `draggingEntered:` / `draggingUpdated:` return the operation the same way and need the same
   (`cocoa_thread_t::nested_turn` exists). XDND and Wayland are asynchronous: X11 sends
   `XdndStatus` from the display's `flush` once the loop is idle, and again from
   `drop_answer_changed()`; Wayland sends `wl_data_offer.accept` and `set_actions` from there.
2. **A drop does the one action the dragging side was told** (`drop_event_t::action`), not an
   answer looked up again after the drop.
3. **A move of files is done by the target**, and the source must not delete them (G91). Dolphin
   and Nautilus do the same, so X11 and Wayland report a move as a move (G104).
4. **Names map straight across.** `formats` are MIME types on X11 (the `XdndTypeList`) and Wayland
   (`wl_data_source.offer`), and pasteboard types on macOS. `text` is `text/plain;charset=utf-8`
   (and `UTF8_STRING` on X11); `paths` are `text/uri-list` with `file://` URIs, or file URLs on the
   macOS pasteboard.
5. **When the data is there.** Windows has it at `enter`. X11 and Wayland read it before they
   report `enter`, and report without it only when the dragging program takes more than 500 ms;
   the rest then comes with the drop.
6. **`start_drag` wants the left button held** on the window, everywhere. A test presses first.

### Per window system

- **X11** (`src/backend_x11.cpp`): done, G104. Tested with a raw Xlib client as the other program,
  and with the real pointer through XTEST in a nested KWin, under Xwayland: between two
  `vui_drop_echo`, and a file each way with Dolphin and Nautilus. **Still to check by hand:** a
  real X server with its own window manager, where the pointer grab and Escape are the program's
  (KWin takes Escape itself under Xwayland), and a GNOME session.
- **Wayland** (`src/backend_wayland.cpp`): done, G105. Tested against a compositor of the tests'
  own (`test/wayland_mock.cpp`) and with the real pointer in the same KWin, the same pairs.
  **Still to check by hand:** Mutter, and weston or a wlroots compositor with a real pointer
  (weston's headless backend takes no input). Wayland has no link action, and nothing is drawn
  under the pointer: the drag's icon surface is where a picture would go.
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
  the `drop target` cases). The `x11:` and `wayland:` drag cases play the other program instead.
- `vui_ui_dragdrop --real-drag-test` moves the real pointer and is Windows only. XTEST does the
  same on X11, and in KWin on Wayland too, through Xwayland with `XwaylandEisNoPrompt=true` in
  `kwinrc`; nothing in the repository does it yet.

## 3. Smaller things left open

- A drag's own picture (`drag_data_t` has none; on Windows the shell's picture of the first file,
  on X11 and Wayland nothing).
- **`XOpenDisplay` fails now and then under Xvfb in the CI image**, and the X11 test that asked
  aborts: 6 of 150 runs of `vui_tests -tc="x11:*"` with ASan on epoll, measured on the commit
  before the Linux drag work (eaefe82) with a second ASan loop running beside it. Cause unknown.
- `portal: a bus with no portal on it, or no bus at all, is not_supported` fails on a desktop that
  has `xdg-desktop-portal` installed: the test's private bus starts the real portal by D-Bus
  activation. CI has none, so it passes there.
- The names other programs use for common kinds: on Windows HTML is `HTML Format` with a header
  and rich text `Rich Text Format`; vui passes names through as given.
- **What a program's texture cannot do yet (G107):** no example for Metal or Vulkan
  (`examples/ui_texture.cpp` is Direct3D 11); no nearest filter and no mip levels; a float
  texture's values above 1 are cut, so no high dynamic range; and a texture drawn on another
  thread or queue is the program's to order against the frame that reads it.
- The exact refresh rate is read on Windows only (G99); X11 (RandR) and macOS use what they had.
- Frames are not timed to the compositor's own clock anywhere (G96).
- **`ui frame: a popup takes the presses over what it covers` fails on a busy machine.** It
  opens the popup, waits 40 ms (`settle` in `test/test_ui_frame.cpp`) and presses it. The first
  check then fails alone: the popup's cell has had no press, and neither has a cell under it.
  Measured on Windows on 22 December 2026 with ten compilers running beside it: 7 runs of 8
  failed, and 6 of 8 with the tests of 11b4d52, the commit before the namespaces changed (G122
  to G124). With the machine quiet both pass, and so does a `settle` of 400 ms. The other tests
  of that file wait the same way and passed; this one's view mounts 1,800 cells. Not traced: it
  looks like a press that comes before the frame that would have taken it, and if so the test
  should wait for the frame and not for a time.

## 4. Panels that leave their window (G111): what is left to check

Added on 7 December 2026 from Windows, with the Linux side built and run on a KDE box over ssh,
in a KWin of the tests' own. Nobody has yet dragged a panel by hand on any system.

- **Everywhere, by hand:** `./build/vui_ui_dock`. Pull a tab out and see the window go with the
  pointer; drop it on each of the five squares of another panel and on each of the four over the
  document; pull the strip beside two tabs; drag
  a tab along its strip; double click a tab, and again in its window, which takes it back to
  where it was last docked; close a floating window; drag the divider, between
  two panels and between a panel and the document. The console's lines should keep coming
  through all of it.
- **Windows:** the display carries the drag from `GetCursorPos` and the stacking order, which no
  test can drive without moving the real pointer. Try it over other programs' windows too: a
  window of another program on top of ours should not let the panel be dropped through it.
- **macOS:** `src/backend_cocoa.mm` (owner windows, `content_position`, `pointer_position`,
  `window_at`, `set_opacity`) and its test in `test/test_cocoa.mm` were written and never compiled. Owned
  windows float and hide while the application is inactive, which CI will meet.
- **Wayland:** only KWin 6.8 has run `xdg_toplevel_drag_v1`. weston has no way to inject input,
  so the path without the protocol ran on the mock and on KWin with the global left unbound.
  A compositor that refuses the drag leaves its source until the display closes.
- **X11:** KWin and Mutter as the window manager were not tried (openbox, metacity and twm were).
- **The see-through window** (`set_opacity`) has been seen only on Windows with Direct3D 11. Look
  at it on X11 under a compositing manager and on Wayland, and on Windows with Direct3D 12,
  Vulkan and GL, whose swap chains have not met a layered window.
- **The web:** nothing was run in a browser. Nothing floats there by design.
- Not done is listed at the end of G111.

## 5. Lazy mounts (G112): what is left to check

Added on 21 December 2026 from Windows. The runtime's side is `src/ui.cpp` alone, with no
platform code, and its tests run on the null backend.

- **Linux and macOS** build it and pass its tests in CI, with GCC 14 and with Apple Clang.
  Nobody has looked at it there.
- **The chips**, by hand: `./build/vui_ui_chips`, and `--zoom 12` to start far in. Pan and zoom,
  resize the window, and drag a chip across the edge of its tile at the edge of the window: no
  tile should come into view late, and no part of a chip should be missing.
- **The web:** the Pages workflow builds and publishes `vui_ui_chips`, and it has been looked
  at in Chrome on Windows only.
- Not done is listed at the end of G112.

## 6. What a frame costs (G113 to G120): what is left to check

Added on 21 December 2026 from Windows. CI has since built all of it with GCC 14 and with Apple
Clang, and its tests pass on Linux (X11, and Wayland on a headless weston) and on macOS. What
follows is what CI does not show.

- **The order of the tests (G119).** CI runs them in the order of their files, which is another
  order on each platform; in the order of their names, `./build/vui_tests -ob=name`, they have
  run on Windows only.
- **Vulkan and GL on Linux**, by hand: `VUI_RENDER_API=vulkan` and `=gl` with `./build/vui_ui_chips`
  and `./build/vui_ui_widgets`. Pan, zoom, type and resize: a chunk drawn from the wrong range
  shows as boxes and glyphs of another part of the window. `./build/vui_ui_chips --bench` prints
  what a frame was sent; panning with everything in view it is some 70 prims of 200,000.
- **GL's writes.** New prims go to a second buffer and are copied into place by the GPU, for
  drivers that wait before writing into a buffer being drawn from. Only a Radeon on Windows has
  run it, where writing straight in cost the same. If the `render` column of the benchmark is
  large on Mesa or on the Mac, `pipeline_t::write_prims` in `src/ui_gl.cpp` is where to look.
- **Metal and WebGPU keep no chunks**: they are sent every prim each frame, as before. Both were
  edited by one condition (a run that names a chunk is skipped): Metal's tests pass in CI, and
  the WebGPU build draws the chips in Chrome. Moving them to
  `prim_store_t` is what Direct3D 12 does (`pipeline_t::write_prims` in `src/ui_d3d12.cpp`): one
  buffer for all frames, a plan a frame, and telling the store when a frame's plan has finished.
  `frame_stats_t::present` is zero for both, so `render` still includes their wait.
- **The build without a walk (G115)** is all in `src/ui.cpp`. Every frame of every test
  checks what the runtime keeps of which component mounts which (`test/test_main.cpp`), and a
  fault is reported as "the toolkit's record of what is mounted": none in CI. Left is by hand,
  `./build/vui_ui_dock` on X11 and on Wayland: drag a tab out to a window of its own, drop it
  beside and onto another panel, close a floating window that holds a panel from elsewhere. A
  panel keeps what was typed or scrolled in it through each; one that starts afresh was
  unmounted on the way.
- **Pages and what is drawn on (G116)** are all in `src/ui.cpp` too. The two things there that
  are per compiler built and passed in CI, under ASan too: `fetch_ahead` is `__builtin_prefetch`
  for both, and `slot_t` is `alignas(64)`, so it is made with the aligned `new`.
  Left is by hand, `./build/vui_ui_chips`: zoom in until the
  labels show and pan slowly. A chip half in the window, a label that begins left of it and a
  shadow whose box is outside must be drawn up to the window's edge; one that comes in late, or
  all at once, was passed over on a box too small for what it draws on (`add_drawn` in
  `src/ui.cpp`). `./build/vui_ui_widgets`: open each combobox with the window made so small
  that the box it hangs from is partly out of it; the list of choices is a popup and is drawn
  whatever else is passed over.
- **Kept layouts, and boxes without a list of them (G117)** are all in `src/ui.cpp` too. Every
  frame of every test checks each kept layout, each page left alone, what is under the pointer
  and where each input source is against the long way round, and a fault is reported as "the
  toolkit's record of what is mounted" followed by which of them it was: none in CI. Left is by
  hand, since input is what changed.
  `./build/vui_ui_widgets`: point at and press every control, open a combobox and press beside
  its list, Tab through the fields, drag the splitter. `./build/vui_ui_list`: scroll to the
  end and press a row there. `./build/vui_ui_dock` on X11 and on Wayland: press a panel's
  controls after it has been dragged to a window of its own and back, and drag one over a
  window with a home that holds nothing, which shows its square. `./build/vui_ui_chips`:
  zoom, then drag a chip. A press that lands on nothing, or on what was there before something
  moved, is a slot that was passed over (`place_boxes` in `src/ui.cpp`) or a box around what
  can be pressed that is too small (`add_drawn`).
- **A frame that is not drawn (G118).** `frame_dropped` in `src/backend_wayland.cpp` lets go
  of the frame callback that was asked for when a frame was given, since a frame that is not
  drawn commits nothing and the callback would not come. CI builds it, and the examples it
  runs on a headless weston go through the frame loop that calls it, but no test says that a
  frame was dropped there, and no compositor that shows a window has run it. By hand on
  Wayland, `./build/vui_ui_chips`: leave it until the line of
  statistics reads "idle", then drag a chip and pan. A window that follows late, or not until
  the pointer leaves and comes back, is waiting for a callback; one that reads a frame rate
  while left alone is drawing frames that show nothing new. Then on each of Wayland, X11 and
  macOS: cover the window and uncover it, resize it, minimize and restore it, move it to a
  display with another scale. It must never show what was under it or an empty window: a frame
  is drawn for each of these because the window says so (`frame_t::damaged`,
  `expose_event_t`, `resize_event_t`), and a backend that does not say so shows nothing new
  until something in the window changes. In a browser, the same example on WebGPU: Chrome on
  Windows keeps the canvas's picture through frames that draw nothing, and the line reads
  "idle" there. No other browser has been looked at.
- **A frame the renderer passed over (G120).** Each renderer says so by a flag set where it
  returns. All six build, and none of those returns has been made to happen: the test is a
  renderer of its own on the null backend.
- **Metal's live resize.** "metal: frames are drawn through a live resize, and the window ends
  at its new size" timed out once in macOS CI, at d182ac0, the commit of G118. It passed twice
  at 5039b7f, every frame drawn both times, so neither run met a frame that Metal passed over:
  G120 is a way it could have stopped, and was not seen to be the way it did. If it stops
  again, the failure now says at which stage and after how many frames.
- Not done is listed at the end of G114, of G116, of G117, of G118, of G119 and of G120.

## 7. Switches

`VUI_RENDER_API=vulkan|gl|d3d11|d3d12|metal|webgpu` picks the renderer for a program that left the
choice open. `VUI_BACKEND=x11|wayland` picks the Linux backend. `VUI_WAYLAND_TOPLEVEL_DRAG=0`
leaves `xdg_toplevel_drag_v1` unbound, as on a compositor without it. `VUI_VULKAN_PRESENT`,
`VUI_D3D11_WARP`, `VUI_D3D12_WARP`, `VUI_D3D11_DEBUG` and `VUI_D3D12_DEBUG` are Windows only.
