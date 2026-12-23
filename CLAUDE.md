# vui

Windows, input and a declarative UI toolkit on the vio event loop (github.com/jorgen/vio). It used
to live in vio as `gui/` and moved out with its history in November 2026. `PLAN.md` is the design
and the roadmap; `DECISIONS.md` records every choice, numbered G1 onwards, with its reason. `NEXT.md`
is what is left to check and to build on Linux and macOS after the Windows work of December 2026.

## Build

```bash
cmake -G Ninja -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build
./build/vui_tests
```

Dependencies come through cmake-dep (`cmake/3rdPartyPackages.cmake`, `cmake/Build3rdParty.cmake`):
vio pinned by commit, FreeType, HarfBuzz, Vulkan-Headers, doctest, and slangc when
`VUI_FETCH_SLANG=ON`. vio builds BoringSSL, so Go must be on `PATH`, and NASM too on Windows.

To change vio and vui together, build against a vio checkout instead of the pin:
`-DCMDEP_SOURCE_DIR_VIO=/path/to/vio`. When vio changes, move the `CmDepFetchGit(vio ...)` pin to
a commit that is on GitHub, or CI cannot fetch it.

On Windows, run `vcvars64.bat` before configuring.

The browser build (WEB_PLAN.md): with emsdk active, `emcmake cmake -S . -B build-web -G Ninja
-DCMAKE_BUILD_TYPE=Release -DVUI_BUILD_TESTS=OFF`, `cmake --build build-web`, then serve `build-web/`
over HTTP (`python -m http.server`) and open `index.html` in a browser with WebGPU. Each web example
is `vui_<name>.html/.js/.wasm`; `.github/workflows/pages.yml` publishes them to GitHub Pages. The
WGSL in `src/shaders/ui_wgsl.h` comes from the same `vui_shaders` target as the SPIR-V.

`cmake --preset dist-windows` then `cmake --build --preset dist-windows` builds the redistributable
demos (static runtime, GUI subsystem) and zips them in `build-dist/`; `docs/demos.txt` is the zip's
readme.

## Documentation

`docs/` is the documentation (G121): Markdown that reads on GitHub, built into the site at
`jorgen.github.io/vui/docs/` by the Pages workflow.

```bash
pip install -r docs/requirements.txt
python docs/build.py            # into build/docs; exits 1 and names what is wrong
python -m http.server -d build/docs
```

- `docs/nav.txt` lists the pages in order: a section at the margin, its pages indented, and
  after a page's name the words the menu shows if they are not its title. A page in no section
  fails the build.
- A code block after `<!-- from: src/vui/ui/ui.h -->` is a quote, and every line of it has to be
  in that file, in that order. So changing a declaration or an example that a page quotes fails
  the build (and CI's `docs` job) until the page is changed too. Quote; do not retype.
- `<!-- class: name -->` in a page gives its `<body>` a class (`hero` for the overview, `gallery`
  for the list of examples). The look is `docs/_site/template.html` and `docs/_site/style.css`.
- `examples/ui_hello.cpp` is the program the start pages quote whole. Keep it to what they show.
- The screenshots are in `docs/img/`; the ones at the top of `docs/` are the README's.

## Tests

- Windows and macOS: `./build/vui_tests`. On Windows, `ctest` also runs the examples with frame
  limits.
- Linux: `test/run_linux.sh build/vui_tests` starts Xvfb and a headless weston and runs the tests
  and examples on X11 and on Wayland. Set `VIO_BACKEND=io_uring` to run on io_uring instead of
  epoll.
- Linux ASan locally: the image `ghcr.io/jorgen/vio-ci:latest` (from vio's `Dockerfile`) has every
  package the Linux backends need. Run it with `--security-opt seccomp=unconfined` so io_uring
  works, and mount vio as well if you build against a local checkout.
- `.gitattributes` keeps `*.sh` and `*.supp` LF. A CRLF `run_linux.sh` fails with "pipefail:
  invalid option", and a CRLF `lsan.supp` silently matches nothing.
- MSVC's ASan has no LeakSanitizer, so leaks only show up on Linux.

## Architecture

- `src/vui/` holds the public headers: `vui.h` (display, window, events), `context.h` (GL, Vulkan,
  Metal, D3D12, OpenCL and CUDA interop) and `ui/ui.h` (the toolkit). The targets are `vui`
  (`vui::vui`) for the window layer and `vui_ui` (`vui::ui`) for the toolkit.
- Backends: `src/backend_x11.cpp`, `backend_wayland.cpp`, `backend_win32.cpp` and
  `backend_cocoa.mm`. At run time `VUI_BACKEND=x11|wayland` picks a Linux backend.
- `frame()` is awaited. Everything else a window reports (input, `resize_event_t`,
  `close_request_t`) arrives through typed subscriptions, `window.subscribe<key_event_t,
  text_event_t>()`, each with its own queue, so every subscriber sees every event of its types
  (G19). Every await yields `std::nullopt` once the window closes.
- Window-system callbacks only record events, and a `vio::before_block_hook_t` resumes the waiters.
  On macOS and Windows the loop blocks in a host wait (`vio::loop_set_host_wait`) and runs
  `vio::loop_run_nested()` turns inside modal resize loops. On Wayland a frame is only delivered
  after the previous one was committed (G13).
- **Only vio's public API** (G48). Nothing under `vio/loop/` and nothing in `vio::detail`. vio
  exposes what vui needs: `fd_watch.h` for the display connection, `host_loop.h`, `loop_hooks.h`
  and `handle_wait.h`. If vui needs more, add it to vio properly rather than reaching in.
- vui code lives in `namespace vui`, so vio names are always written `vio::`.
- Three namespaces and no more (G123, G124). **`vui`** is everything a program names, the
  toolkit included; do not add a public namespace inside it. **`vui::detail`** is what a public
  header (`src/vui/`) has to define or declare that a program should not name: the bodies of
  templates, the classes behind `window_t` and `display_t`, the functions the templates call
  into the library by. **`vui::internal`** is everything the sources under `src/` declare for
  themselves: backends, renderers, text, docking, D-Bus, the portal, the shaders. A public header
  names an internal type only to point at it (`internal::runtime_t`, `slot_t`, `font_data_t`,
  declared and never defined there). A source that uses many `detail` names says
  `using namespace detail;` once at the top of its `internal` block; a private header writes
  `detail::` out. What a public header declares in `detail` and a source defines is defined in a
  `namespace detail` block of that source.
- Text widgets (G50) are fixed-width: `text_t::advance` puts text on a grid, so caret and selection
  are column arithmetic. A text input reads `typing_event_t`, never a merge of keys and text,
  which reorders them. A box that moves runs its view again only once something has called
  `bounds()` or `laid_out()` on its input source (G113). A view that sizes itself from
  `input_source_t::bounds()` must not place anything that can grow the box being measured, or it
  grows every frame; put it in a `box_t{.clip = true}` that has a size of its own or is given
  one, which then does not grow to fit its children (a clipping box with neither is as large as
  its content).
- `examples/explorer/` has a shell layer the same way (`shell.h`, one file per platform), and
  `vui_explorer --probe` checks it in CI. A folder streams in batches from a worker thread; keep
  anything per file out of `shell::list`.
- `examples/task_manager/` has its own system layer (`system.h`, one file per platform). The macOS
  file only compiles in CI; `vui_task_manager --probe` checks the layer there and on Linux.
- The window keeps only the latest pointer move queued in one turn: a test that sends several must
  let each through (settle) before the next.
- Drag and drop (G72, G91, G95, G103 to G105) is OLE on Windows, AppKit's dragging session on
  macOS, XDND on X11 and `wl_data_device` on Wayland; on the web the runtime carries it inside one
  window. OLE and AppKit want the answer to a drag event from the call that reports it, so the
  Win32 drop target turns the loop inside `DragEnter`/`DragOver`, and the Cocoa view inside
  `draggingEntered:`/`draggingUpdated:`, which AppKit calls from inside the loop's wait, until the
  program has answered; X11 sends `XdndStatus` from the display's `flush` once the loop is idle,
  for the same reason. On the pasteboard a
  MIME name is the UTI that declares it, or the dynamic UTI that carries it; a name that is neither
  is refused by `NSPasteboard`. `VUI_REAL_DRAG=1 ./build/vui_tests -tc="cocoa: a real drag*"`
  runs a drag through the window server from a posted press, so it drops at once under the real
  pointer; a drag into another process cannot be driven that way and is checked by hand.
  `examples/ui_dragdrop.cpp` shows every case; `vui_ui_dragdrop --ui-test` is in ctest, and
  `--real-drag-test` moves the real pointer between its two windows and is run by hand, with the
  desktop left alone while it runs. `vui_drop_echo` prints the window layer's drop events. A drag
  carries the program's object (in the process only) and named formats (G100, G101); a view names
  the formats it takes with `take_formats` and answers by `drop.data->offers(name)` (G102).
- The Linux backends share `src/drag_linux.h`. Their drag tests need no pointer: `test/test_x11.cpp`
  plays the other program with a raw Xlib client, and `test/wayland_mock.cpp` is a small compositor
  on a thread (libwayland-server), built into `vui_tests` when wayland-server is found.
  `start_drag` is false without a left press held on the window, so a test presses first. Wayland
  has no link action; a drag with no key held proposes copy first on Linux.
- Panels that leave their window (G111, `src/ui_dock.cpp`): `vui::mount(child).dockable({...})`
  shows the child under a tab. The runtime puts a site of the toolkit's where the mount was, and
  one manager per `vui::run` keeps the places (sites and floating windows), each a tree of leaves
  (tabs) and splits. A panel that changes window changes runtime, and its slots are moved, not
  rebuilt (`runtime_t::adopt`): a scope finds its runtime through the `home_t` it shares, so
  never keep a `runtime_t &` taken from a scope across an await. What a home's view last mounted
  is a frame behind the manager's trees, so `adopt` stops at each home and the manager says which
  panels go along (`carry`), and a home the views no longer reach has the panels of other homes
  sent to their own before anything is unmounted (`keep_strays`). Nothing that should not size a
  place may be drawn inside it: the drop squares are a component mounted `on_top()`. A home
  that holds nothing has no size, so the layout reports no box for it: the manager reads where
  it is from `runtime_placed`, after each layout (`dock_laid_out`), and its square is drawn over
  the window from there, unless the window shows a dock space, whose squares stand in for the
  homes'. `vui::mount(child).dock_space()` is a site whose panel has no tab and never leaves; a
  split made beside it keeps a `length` for the panel's side instead of a ratio. A panel that
  floats remembers where it was docked by the panels around it (`dock_spot_t`), never by nodes
  of the tree; a double click on its tab goes there (`go_back`). The dock's own boxes are given
  `clear`: a box with no colour is opaque black.
  `dock_t::style` draws a panel's tab and strip.
  `vui::docked`, `vui::undock`, `vui::redock` are the program's side. `examples/ui_dock.cpp` is the
  sample; `vui_ui_dock --ui-test` is in ctest and in `run_linux.sh`.
- The drag under it is `window_t::start_local_drag` (G111): among the program's own windows,
  carrying one. The display carries it (`display_impl_t` in `src/display.cpp`, with the backend's
  `pointer_position`, `window_at` and `move_content_to`) everywhere but Wayland, where it is a
  `wl_data_device` drag and `xdg_toplevel_drag_v1` moves the window; where
  `window_t::carries_window()` is false (weston, the web) nothing goes with the pointer. Real
  backends read the real pointer, so a drag sent with `on_input` drives only the null backend:
  that is where `test/test_ui_dock.cpp` and `test/test_local_drag.cpp` run. `test/run_kwin.sh
  build/vui_tests` runs the real-pointer Wayland tests in a KWin of its own, never in a desktop
  session; `VUI_WAYLAND_TOPLEVEL_DRAG=0` takes the protocol away, and an ASan binary there
  wants `ASAN_OPTIONS=detect_leaks=0` (the host's GPU driver leaks in libdbus). `VUI_REAL_DRAG=1
  ./build/vui_tests -tc="x11: a real drag*"` moves the server's pointer through XTEST (libXtst).
  The carried window is drawn see-through over a place (`window_t::set_opacity`).
- The Vulkan renderers of a process share one instance and device (`made_device` in
  `src/ui_vulkan.cpp`, G111): of two instances on one Wayland connection, NVIDIA's driver
  crashes the survivor when the other is destroyed.
- Lazy mounts (G112): `vui::mount(child).lazy(size)` is a child whose view runs only while its
  place is in view. Its view and layout run from `emit` (`runtime_t::show`), not from `build`
  and `lay_out`, which give it its stated size and nothing else: a step added to the frame
  before `emit` sees a lazy slot's `output`, `entries` and `mounts` as they were, or empty. The
  frame's unmounting is over by then, so whatever lets go of a mount there asks for another
  frame (`wake_frame`). `test/test_ui_lazy.cpp` runs on the null backend; `vui_ui_chips` mounts
  its tiles this way.
- File dialogs (G81): `window.file_dialog()` is the system's own, errc::not_supported where there
  is none; `vui::file_dialog` (`src/ui_file_dialog.cpp`) then shows `vui::file_picker_t` in a window
  of its own. On Linux it is the desktop portal, over the D-Bus client in `src/dbus_linux.cpp`;
  `test/test_portal.cpp` needs `dbus-daemon`, which the CI image has, and skips without it.
- Images (G55) live in a second, RGBA atlas next to the glyph atlas; the shader's prim kind 5
  samples it. A change to `src/shaders/ui.slang` needs every generated header regenerated
  (`ui_spirv.h`, `ui_wgsl.h`, `ui_msl.h`, `ui_glsl.h`, and `ui_dxbc.h`, which only a Windows host can make):
  `-DVUI_FETCH_SLANG=ON` then `cmake --build build --target vui_shaders`.
- No graphics library is linked. GL, EGL, Vulkan and Direct3D are loaded at run time (G6, G31). The
  UI renderer prefers Vulkan and falls back to GL (G32); on Windows Direct3D 11 comes first (G99),
  and on macOS Metal (G103). Its SPIR-V is committed in `src/shaders/ui_spirv.h`, and only the
  `vui_shaders` target (slangc) regenerates it.
- The GL renderer (G106, `src/ui_gl.cpp`) runs the same shader as GLSL 4.10 core
  (`src/shaders/ui_glsl.h`), which `cmake/embed_glsl.cmake` makes from slangc's Vulkan GLSL: a
  uniform block for the push block, combined samplers, gl_VertexID, the varyings renamed to match,
  since GL links them by name. GL 4.1 has no base instance, so each run points the attributes at
  its first prim. It draws into an sRGB texture and blits that to the window. Its vertex stage
  keeps every quad's corners inside the target (`VUI_QUADS_IN_TARGET`), so no driver has to clip
  one: macOS CI's software GL lost a triangle it had to. It sets all the state a frame depends on
  every frame and takes none for granted, because the context may be a program's (G109).
- Direct3D 11, Direct3D 12 and Metal renderers (G92 to G94: `src/ui_d3d11.cpp`, `ui_d3d12.cpp`,
  `ui_metal.mm`). Direct3D 11 is `automatic`'s first choice on Windows and Metal on macOS;
  Direct3D 12 is asked for by name: `run_config_t::api`, or `VUI_RENDER_API=d3d11|d3d12|metal`
  in the environment for a program that left it at `automatic`. The Metal tests read the window
  back from the window server, which a process may do for its own windows without the screen
  recording permission. `VUI_D3D11_WARP=1` / `VUI_D3D12_WARP=1` force the software device.
- A program can lend the renderer its own device (`run_config_t::vulkan_device`, `d3d11_device`,
  `metal_device`, `d3d12_device` with its queue, `webgpu_device` in a browser: G31, G98, G108,
  G125), or for GL its context (`gl_context`, G109: 4.1 or later, on the window that runs; the
  renderer draws with it, leaves its state changed and presents), which selects that API, and then
  show textures it made on it: `vui::texture_t` with a `native_texture_t` from `vui::d3d11_texture`,
  `d3d12_texture`, `metal_texture`, `vulkan_texture`, `gl_texture` or `webgpu_texture` (G107). In
  the display list a texture is a run of one prim (kind 7) whose `run_t::texture` names an entry of
  `display_list_t::textures`; each renderer binds it where the image atlas is for that one draw. A
  renderer draws nothing for a texture that is not its own. `native_texture_t::keep` holds the
  object while it is shown. `examples/ui_texture.cpp` (Windows, Direct3D 11) is the sample, and
  `test/test_ui_texture.cpp` covers the toolkit's side with no renderer. `vui::bounds_event_t` tells
  a behaviour its box or the scale changed, to draw a texture at the size it is shown: `laid_out()`
  times `scope_t::scale()`. On Direct3D 11 a program may draw its texture from another thread inside
  the device's multithread lock, which the renderer holds for each frame.
- Chunks are kept on the GPU (G114). A display list for a renderer that keeps them
  (`renderer_t::keeps_chunks`: Direct3D 11 and 12, Vulkan, GL) leaves its prims in their chunks:
  `display_list_t::chunks` names them, each with an id that stands for those prims for good, and
  `run_t::chunk` says which a run draws from. `display_list_t::prims` is then empty, so read a
  run's prims with `vui::run_prims()`. `prim_store_t` (`src/ui_prim_store.h`) is what a renderer
  asks where each chunk is in its one buffer and what has to be written; a renderer that writes
  through mapped memory must tell it which frames the GPU has finished. Metal, WebGPU and a list
  built by hand have every prim in `prims`. `frame_stats_t::sent` is what a frame sent, and
  `present` the part of `render` that was waiting for the display.
- A frame's build looks only at what changed (G115). There is no walk of the tree: `invalidate`
  puts a slot in `runtime_t::_dirty`, and anything else that sets `slot_t::dirty` has to call
  `queue()` too, or the view never runs. A slot counts the mounts that name it (`refs`), knows
  the slot that mounts it (`parent`) and the slots of its own mounts (`children`); only
  `take()` and `release()` change those, and a slot left with no mount is unmounted by
  `leave()` at the end of the build. A view runs once in a build. `internal::set_walk_check`
  makes every frame check all of it against itself, and `test/test_main.cpp` sets it for the
  whole suite: a test that fails with "the toolkit's record of what is mounted" has found that
  bookkeeping wrong. `frame_stats_t::visited` is how many components a build looked at.
- A chunk is kept in pages (G116) of about `run_config_t::chunk_page` prims, and a page is what a
  renderer that keeps chunks is sent. `refresh` compares a marked holder's pages with its
  entries; `flatten_page` flattens one that differs, when it is next drawn. A page remembers
  what it was flattened from (`page_t::part_t`): whatever a view can change of how a child is
  drawn without marking the child, as `take()` does with scale, popup and lazy, has to be kept
  there and compared, or the page goes on drawing what it was. `slot_t::drawn` and
  `page_t::drawn` say what a subtree draws on (`ink_t`: a box, a reach in pixels, the clipping
  box), and emit passes over whatever is not in the window by them. A new kind of prim, or a
  change to where the shader puts one, has to be in `add_drawn`: too small a box there is a
  prim that goes missing at the window's edge, and no test of the widget will show it. Popups
  and lazy children are not a matter of what is drawn and have fields of their own in
  `drawn_t`. `slot_t` begins with the fields a parent reads of a child; keep them there.
- A frame that shows what the last one drawn shows is not drawn (G118): the renderer is not
  called and nothing is handed to the display, though the views ran and `on_display_list` and
  `on_stats` are called. What a frame shows is its runs (`runtime_t::shown_t`: the page's id,
  the range, the origin, the scale, the clip) and the window's size and scale, and
  `same_picture()` compares them with those of the last frame drawn. Whatever changes what a
  renderer draws without changing a run has to be said there, as an atlas with something unsent
  and a `texture_t` are, or the window goes on showing the old picture until something else
  changes, and only a test that counts renders will show it (`counting_t` in
  `test/test_ui_frame.cpp`). `frame_stats_t::presented` says whether a frame was drawn. A
  backend whose next frame waits for the display to have shown the last has to implement
  `window_backend_t::frame_dropped`, as Wayland does. A renderer that returns true from
  `render` without having given the display the frame, for want of something to draw into, has
  to say so in `renderer_t::presented()` (G120): a frame taken for drawn that was not is a
  window that shows the one before it until something changes.
- A slot keeps its layout while the children on the way to a change come out the size they were,
  and no frame lists every box (G117). What has to be kept in step: `entry_t::target` says a
  box takes presses, and `add_drawn` puts it in `drawn_t::press`, the box that hit testing goes
  down by (`runtime_t::at`), so anything new that takes presses has to be in both or a press
  misses it; `page_t::aimed` is what lets a box start to take presses with its prims as they
  were. An input source's box is placed by `update_bounds`, which passes over a slot that is drawn
  where it was unless `mark()` reached it (`unplace`): whatever moves or cuts a box without
  marking its slot, and without moving where the slot is drawn, leaves `bounds()` as it was.
  `all()` is the list of every box and is made only when called: use `at()` for what is at a
  point and `owner_of()` for the slot that shows an input source. Every frame calls it while any
  input source in the process names drag formats (`take_formats`, counted in
  `internal::formats_named`, G119), so a test that measures what a frame goes through must not
  leave one alive, nor keep anything else of the process's that changes what a frame does:
  the suite runs in the order of its files' names, which is another order on each system, and
  has to pass in any (`./build/vui_tests -ob=name`). It is also the only walk that
  comes to a slot with nothing to press in it, so it is what `runtime_placed` asks
  (`slot_t::corner_in`): nothing else says where such a slot is. `internal::set_walk_check` checks
  each of these against the long way round in every frame of every test (`check_kept`,
  `check_refreshed`, `check_under`, `check_bounds`), under the same "record of what is
  mounted" report. Those say a shortcut was right, not that it was taken: for that a test
  measures `frame_stats_t::entries`, as `test/test_ui_frame.cpp` does.
- Frames (G96): the first frame after a pause is due at once and the next an interval later. On
  Windows the host wait ends on a high-resolution timer; a wait in whole milliseconds is up to
  15.6 ms late, which is what made frames late. `VUI_VULKAN_PRESENT=fifo|mailbox|immediate`
  picks the Vulkan present mode there.

## Gotchas

- Windows headers define `small` as a macro, so a variable named `small` builds everywhere except
  MSVC.
- glibc declares `error_t`, so write `vio::error_t` rather than relying on a `using`.
