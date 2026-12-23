# Decisions

Each entry is a choice made while building vui, and why. `PLAN.md` describes the design.

## G1. The library lives in the vio repository

It needs hooks in the loop core (G2) that change with it, and one CI run then checks both. It is
its own target, `vui`, in its own directory, so it can move to its own repository once the
core hooks settle.

## G2. A host wait, not a host loop

The loop keeps control of the turn. On macOS and Windows a *host wait* replaces only the blocking
step. The other way round, where the window system's loop runs and calls vio, would make the turn
order depend on the platform, and every vio guarantee about it would need restating per platform.

## G3. Nested turns run inside modal loops

The open question in the core `DECISIONS.md` was whether coroutines should run while Win32 or Cocoa
holds the thread in a resize or move loop. They do. Without it, a window being resized shows
stale content, and I/O stalls for as long as the user holds the mouse button. `run_nested()` skips
each stage that is already running further up the stack, so no queue is walked twice at once.

## G4. Callbacks record, a hook resumes

Window-system callbacks only queue events. A before-block hook resumes the waiters. A coroutine
that closes its window then cannot free the window while Xlib, libwayland, AppKit or a window
procedure is still running on it.

## G5. Frames are requested, not pushed

Each await of `frame()` asks for one frame. A program that is idle draws nothing and the loop
sleeps. This matches `wl_surface.frame` and `requestAnimationFrame`.

## G6. Graphics APIs are loaded at run time

EGL, GL, GLX and Vulkan are loaded with `dlopen` (or `LoadLibrary`) on first use. A program that
draws with Vulkan does not need libGL, and one that only opens windows needs neither.

## G7. Window systems are linked on Linux

libX11 and libwayland-client are linked. Both are present on any desktop that can show a window,
and loading them at run time would add a table of some two hundred function pointers for no
gain. The backend is chosen at run time: Wayland when `WAYLAND_DISPLAY` is set, X11 otherwise,
and `VUI_BACKEND=x11|wayland` overrides.

## G8. EGL for OpenGL on Linux

EGL works on X11 and Wayland alike, so one code path covers both. GLX would serve only X11.

## G9. Sizes are in the window system's own units

`size` is pixels on X11 and Windows, and logical units on Wayland and macOS. `framebuffer` is
always pixels, and `scale` is the factor between them, or the user's UI scale where the two are the
same (X11's `Xft.dpi`). Render at `frame.framebuffer`; lay out at `frame.size`. GLFW draws the
same line, and anything else would mean inventing a unit one of the four systems does not have.

## G10. A context is released when its window closes

A GL context and its surface hold the native window. When the window closes, every attachment is
told first and drops its native objects; later calls answer `errc::canceled`. Otherwise closing a
window before its context would leave EGL holding a destroyed `wl_surface` or X window.

## G11. EGL is loaded once and never unloaded

Mesa's drivers keep thread-locals and register exit handlers. Unloading them while those are live
crashes at exit on some versions. Keeping the library also lets LeakSanitizer attribute what the
driver allocates, and with it loaded the suite reports no leaks.

## G12. Wayland swaps with interval zero

The frame callback already paces a Wayland window. An EGL swap interval of one would make
`eglSwapBuffers` wait for a second callback of its own and block the loop thread meanwhile. On X11
the interval follows `gl_config_t::vsync`, since nothing else there knows where vertical blank is.

## G13. Wayland frames need a commit

`frame()` on Wayland resolves from a `wl_surface.frame` callback asked for when the previous frame
was handed out. The compositor answers only once that frame is committed, so a program that awaits
frames must present each one (`swap_buffers`, a Vulkan present, or its own commit). A window the
compositor hides gets no callbacks and so no frames, which is the point.

## G14. A loop timer paces frames on X11, Windows and macOS

Only Wayland tells a client when to draw. Elsewhere a timer on the loop fires at the display's
refresh rate, aligned to the clock, so windows that share a rate tick together (the alignment went
with G96: the first frame after a pause is due at once). A display link
thread (`CVDisplayLink`, `DwmFlush`, the X Present extension) would be closer to vertical blank but
would add a thread per display and a post per frame. The swap interval still holds the picture to
vertical blank where the driver supports it.

## G15. One host wait per thread

Windows and macOS deliver window messages per thread, not per window, so one host wait serves
every display on a loop. A second display shares it, and a display on another loop on the same
thread is refused with `errc::busy`.

## G16. Windows: a forwarder thread puts completions back

An I/O completion port cannot be waited on together with the message queue. The forwarder thread
takes one batch of completions when the loop is about to wait, posts each straight back to the
port, and posts a message to a hidden window, which ends `MsgWaitForMultipleObjectsEx`. It takes
only one batch per wait, so it never spins while the loop is busy. Electron drives libuv the same
way. The cost is one thread and the reordering of completions within a batch, which nothing in
vio depends on.

## G17. Inside a modal loop, deadlines keep the window system's timer resolution

During a Win32 size or move loop, vio's own deadlines arrive through `WM_TIMER`, which the system
delivers at roughly 16 ms; I/O still wakes a turn at once through the forwarder. A 5 ms sleep
therefore runs at about 60 Hz while the user drags a border, and at full speed again afterwards.
On macOS the deadline timer is a `CFRunLoopTimer` in the common modes, re-armed before every wait,
since vio's timers are not kqueue events and would not otherwise end a tracking loop's sleep.
Core Foundation never fires a timer or source again while its own callout is running, and a
nested turn can itself run inside one, because AppKit spins the run loop during ordinary calls.
The deadline is therefore a fresh one-shot timer each time it changes, never one re-armed in place:
a long-interval timer moved with `CFRunLoopTimerSetNextFireDate` from the before-waiting observer
never fired during tracking on CI, while a new timer does. The observer also fires it at once when
the kqueue has events while the descriptor source is the callout on the stack.

## G18. GL and Vulkan tests run without leak detection

Mesa loads and unloads driver modules while it probes for a device. LeakSanitizer then reports
driver allocations whose frames it can no longer name, and the report changes from run to run. The
Linux script runs every other test with leak detection on, and the GL and Vulkan cases in a second
pass with it off.

## G19. Window events are subscriptions, and subscriptions broadcast

`window_t::subscribe<Ts...>()` yields only the listed event types: `optional<T>` for one,
`optional<variant<Ts...>>` for several, everything for none. A typed await on one shared queue
would have to either discard what it skips, which steals it from other readers, or leave it there
to fill the queue. So each subscription has its own queue, registered before the first await, and
the window copies every event into each subscription that names its type. Nothing is consumed
from anyone else. Subscriptions are the only way to read input: the shared queue behind the old
`input()` was removed rather than kept beside them, because it duplicated the queueing and
delivery code and stored every event for a reader that might never come. An event of a type no
subscription names is therefore not stored at all. Order holds within a
subscription and not across two, which is why one subscription can name several types. The end of
the window is the end of the stream, not an error: an await yields `nullopt`, so
`while (auto e = co_await sub)` stops exactly then. Each subscription bounds its queue at
`input_queue_limit`, merges pointer moves and counts its own drops.

Resizes and close requests went the same way, as `resize_event_t` and `close_request_t` in
`window_event_t`. `resized()` and `close_requested()` had the defect `input()` had: one waiter took
each resize or request, so a renderer and a layout coroutine awaiting the same window each missed
what the other got. Neither needs a backlog -- only the latest size and the fact of a request
matter -- so a resize or close request that arrives straight after another of its kind replaces it,
the rule pointer moves already had. Being in the same variant also orders them against input, which
is what a dialog waiting for Escape or the close button wants. A subscription made after the
window's first size does not see it; `size()` answers that without a stream.

`frame()` stays an await, because awaiting a frame is what asks for one (`frame_wanted`): a
subscription would want frames for as long as it lived, which makes on-demand rendering
continuous, and a queued frame is a stale one. It already hands the same frame to every waiter of a
turn, so it never had the splitting defect. It now yields `std::optional<frame_t>`: its only error
was `canceled` on close, which is what `nullopt` means everywhere else, so every await in the
library ends the same way.

## G20. The UI beat is the loop's deferred queue

Everything the toolkit resumes -- a behaviour woken by a press, the frame loop woken by a change --
waits on the runtime's ready list and is resumed from one posted node on the loop's deferred queue,
so nothing runs on the stack of whatever recorded the event. The deferred queue rather than a
before-block hook, because a hook that runs before the display's pump can miss work the pump makes
ready and the loop then blocks with it pending; deferring a node instead makes the next wait return
at once. Frames are destroyed there too, never inside their own `final_suspend` or inside
`cancel()`. The one resumption that destroys the runtime -- the end of `ui::run`, once every scope
has drained -- goes through a second node of its own, so the beat that triggered it has returned
before the runtime goes.

## G21. Slots are keyed by address and type

A component's identity is its address, but a component and its first member share one, so the slot
map is keyed by the address and the view thunk together. No component can contain a component of
its own type at offset zero, so the pair is unique. Unmounting and mounting the same member again
makes a fresh slot: its behaviours start over, its state stays.

## G22. Cancellation is passed, not attached

`await_transform` cannot give an operation a `cancellation_t`: vio's one-shot operations take
the token as an argument when they are created, before the wrapper sees them, and readers have a
`cancel()` method instead. So a behaviour passes `scope.token()`, binds a reader with
`scope.bind()`, and the wrapper's suspension-point check is the backstop that makes
`while (true) co_await sleep(...)` end without either. The toolkit's own subscriptions are the
exception: the wrapper registers a callback that wakes them with `nullopt`.

Some operations resume their coroutine from inside `cancel()` (sleep does; the QUIC operations
latch and resume in their own beat), so a cancelled behaviour can run on the canceller's stack. It
only ever runs to its next `co_await`, where it is refused and buried, so nothing is freed under
whoever called `cancel()`. A frame parked inside an operation that took no token is never destroyed
-- the operation holds its handle -- and delays its component's release until the operation
completes.

## G23. The first renderer clears scissor rectangles

Every box is a `glScissor` and a `glClear`: no shaders, no buffers, nothing linked, only the
`proc<>` lookups. It draws coloured rectangles and nothing else, which is all phase 6 has. Layout
produces a flat list of `draw_item_t`, which is also what `run_config_t::on_layout` hands tests,
so a real renderer replaces this one behind the same list. Without a GL context (the null backend)
nothing is drawn and everything else runs.

Known gap: a behaviour that throws terminates, as `task_t` does, rather than rethrowing out of
`ui::run`. (The other gap recorded here, an expose with no change going unpainted, is closed by
G36. This renderer is now the GL fallback of G32 and reads the display list of G24.)

## G24. The renderer reads a display list, not the hit-test list

`draw_item_t` is one entry per box because hit testing needs exactly that. A renderer needs
something else: a label is one box and dozens of glyphs, a plot is one box and thousands of
segments. Folding those into `draw_item_t` would make every pointer move walk them. So layout emits
two lists, and the component layer is unchanged by either.

## G25. Shaders are Slang, compiled offline and committed

One source gives SPIR-V, MSL and DXIL, and GLSL or WGSL if a GL or WebGPU backend is ever wanted.
Compiled at build time, never at run time: the Slang runtime is large and a UI has two or three
shaders. The outputs are committed so that building vio does not need `slangc` on `PATH`, a
requirement BoringSSL already makes of Go and NASM and which is not worth repeating for three
shaders.

## G26. Shapes are analytic distance functions, not tessellation

Rounded rects, borders, shadows, circles and arcs are one instanced quad each, with the exact
distance to the shape computed in the fragment shader and turned into coverage with `fwidth`.
Tessellation shaders were the alternative and lose on every count: D3D12, Vulkan and Metal each
model tessellation differently (Metal through compute), the output is triangles that still need
MSAA to look right, and it is a whole pipeline stage for primitives a few hundred pixels across.
These distances are exact, not sampled from a texture, so they have none of the softness of
distance-field text.

## G27. Text is FreeType and HarfBuzz into a coverage atlas

Signed distance field text was considered and rejected: at UI sizes (11-16 px) it is visibly
softer than a glyph rasterized at its size, a single-channel field rounds corners, and it has no
hinting. Its strength, one atlas entry for every size, matters for zoomable or transformed text,
which a UI rarely has. FreeType gives hinting and an outline rasterizer that also renders icons;
HarfBuzz gives shaping, without which only Latin text is right. FreeType is built with
`FT_DISABLE_HARFBUZZ=ON` so the two do not depend on each other. Both are dependencies of
`vui_ui` only, through cmake-dep with the usual `VIO_USE_SYSTEM_*` toggles; neither the vio
core nor the window layer sees them. Blending is in linear space, because without it light text on
dark is too thin and dark text on light too heavy.

## G28. Plot lines are joined segments, and large series are decimated

A polyline drawn as independent capsules looks right only when opaque: translucent lines blend twice
where neighbours overlap and bead at every point. So each segment reads its neighbours from the
point buffer and the vertex shader builds a miter join, bevelled past a limit, with no overlap.
Series are uploaded relative to an origin subtracted in `double`, because `float32` cannot hold a
timestamp axis and zooming into one jitters. Past one point per pixel column, M4 decimation keeps
the first, last, minimum and maximum of each column, which is pixel-identical for a line plot and
turns a million points into a few thousand segments.

## G29. Updates are cached per component on the CPU, rebuilt whole on the GPU

The whole window is rendered every frame, so the saving is not in drawing less. It is in not
producing what has not changed, because `view()`, layout and text shaping are the expensive part
of a frame. Each slot keeps its own commands, in its own coordinates, and a measured size with the
constraints behind it. A change marks `subtree_dirty` upward, stopping at the first ancestor
already marked, and only marked subtrees are revisited. It is a separate flag from `view_dirty`:
marking a parent view-dirty would re-run user code for every change below it.

Commands are grouped in chunks rather than kept one list per slot. Most components produce a few
primitives each, and assembling a frame from thousands of tiny copies would pay per-copy overhead
on all of them. So a subtree below a threshold flattens into its ancestor's chunk, with hysteresis
so one near the limit does not switch every frame. Flattened copies at *every* level were rejected:
memory grows with depth, a leaf change re-flattens every ancestor, and the root's copy is the whole
window anyway. With chunks every command lives in exactly one.

What the threshold does *not* bound, as built: a holder's chunk holds its own commands and those
of every descendant too small to hold one, so a parent of a thousand 100-primitive children holds
one chunk of 100,000 and flattens all of it when any child changes. And a holder that is marked
only because a nested holder below it changed flattens again although none of its own content did.
Both are bounded by what the window shows, both are cheap next to running views, and neither is
fixed: the first wants a holder that grows past a multiple of the threshold to promote its largest
inlined children; the second wants a third flag, set only by changes that land in the holder's own
chunk.

The instance buffer is concatenated afresh every frame rather than patched in place. Patching
would need an allocator over the buffer and a plan for chunks that change length, to save a copy
of tens of microseconds. Offsets are applied in the shader from each run's origin (G34), so that
copy is a plain `memcpy` and moving costs one origin. Boundaries, which hold their own GPU buffers,
are for the subtrees large enough that even the copy matters. Data that is large in itself -- the
atlas, plot series, heatmaps -- lives in its own GPU resources and is never part of any copy.

## G30. Vulkan is the renderer's first backend

It is the one backend that can be tested everywhere the window layer is: lavapipe runs it in Linux
CI under Xvfb and weston, as phase 3 already does for surfaces, and the same code runs on Windows.
D3D12 would be testable only on Windows and Metal only on macOS. It also sidesteps WGL, whose
context creation fails on the Windows machine the toolkit was first run on. D3D12 and Metal follow
once the display list, shaders and text are settled on Vulkan.

## G31. The renderer owns its Vulkan device unless the program lends one

The window layer never creates a device; a toolkit that draws has to. So by default the renderer
creates its own instance and device, picking a discrete GPU over an integrated one over anything
else (lavapipe last), and a queue family that can present to the window. A program that already
renders passes `run_config_t::vulkan_device` -- instance, physical device, device, queue, family
and its `vkGetInstanceProcAddr` -- and the renderer makes only its surface, swapchain, pipeline and
buffers on it, destroying those and nothing else. The program must have enabled the instance's
surface extensions (`vulkan::required_instance_extensions`) and the device's `VK_KHR_swapchain`,
and must not use the queue from another thread while the loop draws: Vulkan queues are externally
synchronised and the renderer submits from the loop thread. Handles cross the public header as
`void *`, so `ui.h` needs no `vulkan.h`.

## G32. The GL stopgap stays as the fallback

(Since G106 GL draws what Vulkan draws; the stopgap is gone.)

`render_api_t::automatic` tries Vulkan, then GL. GL is still G23's scissor-clear renderer, now
reading the display list: square corners, no borders, no shadows. It stays until Vulkan has run on
every platform CI covers, because until then it is the only thing that draws on a machine whose
Vulkan loader or driver is missing. `run_config_t::on_renderer` says which was chosen and why
Vulkan was not, since a silent fallback looks like a styling bug. Removing it is phase 12's call.

## G33. The committed SPIR-V is a stopgap from a GLSL transcription

`ui.slang` is the source of truth (G25), but the first `ui_spirv.h` was not compiled from it.
Downloading slangc was refused in the session that wrote the renderer, and nothing installed on the
machine compiled Slang. RenderDoc's `glslangValidator` 16.2.0 was installed, so the two entry
points were transcribed to GLSL by hand -- same attribute locations, same push-constant block, same
arithmetic -- and compiled with that; the transcription is not in the tree. The header says so in
its first lines. Regenerate it with `cmake --build <dir> --target vui_shaders` once slangc is
on `PATH`, then run `test_ui_render.cpp`: the offscreen test reads back pixels and is what proves
the Slang output matches. The renderer reads each module's entry point name out of its
`OpEntryPoint`, so slangc keeping `vertexMain` where glslang writes `main` needs no change. The
target builds for `spirv_1_0` because the renderer asks for Vulkan 1.0.

**Resolved.** `-DVUI_FETCH_SLANG=ON` fetches slangc 2026.21's release archive for the host
through cmake-dep (one package per host system and processor, since the archives are prebuilt;
off by default, so neither the lockfile nor CI fetches it), and `ui_spirv.h` is now its output.
It found one difference the transcription hid: Slang's `SV_VertexID` is zero-based as in
Direct3D, so it subtracts `BaseVertex`, which needs `DrawParameters` and silently raised the
vertex module to SPIR-V 1.3 -- invalid on a Vulkan 1.0 device. The shader uses
`SV_VulkanVertexID` instead; every draw starts at vertex 0, so the value is the same. slangc
still warns that 1.0 is "too old"; it is advisory and both modules are 1.0. The tests and the
counter example draw the same through it as through the stopgap.

## G34. A run's origin is a push constant, not an index into a buffer

G29 planned a buffer of chunk origins indexed per instance. One `vkCmdDraw` per run with the origin
pushed does the same job without a descriptor set, a second buffer or a field in every primitive,
and the number of runs is the number of chunks, roughly primitives / threshold -- dozens, not
thousands. The cost is a draw call per run. When the glyph atlas brings descriptor sets in phase 10,
or a profile shows draw calls, the buffer is the change to make; the display list already carries
everything it needs.

## G35. Layout is in logical units, on every platform

`frame.framebuffer / frame.scale` is the window's size on Wayland and macOS and its size divided by
the UI scale on Windows and X11 (G9), so one expression gives the same unit everywhere. Before
this, layout used `frame.size`, which is pixels on Windows and X11 -- a 60-unit box
was 60 pixels at any DPI. Pointer positions arrive in the window system's units and are scaled by
logical / size before hit testing. Sizes stay integers; the renderer scales by framebuffer /
logical, per axis, in floating point. Only the null backend (scale 1) is under test, so the
conversion itself has been seen working only in the counter example at 144 DPI.

## G36. An expose is an event in the window layer

The frame loop sleeps in `changed()` and a window's `damaged` flag reached nobody until something
else asked for a frame -- the G23 gap. `expose_event_t` joins `window_event_t`, emitted when the
window system reports damage and when a hidden window is shown again, so a subscriber learns that
its contents were lost. It is an event rather than a flag on `frame()` because frames are only
delivered when asked for (G5): a program waiting for a reason to draw needs to be told. The UI
subscribes to it beside `resize_event_t`; the frame that follows runs no view and reuses every
chunk, which `test_ui_render.cpp` checks.

## G37. A shadow is the Gaussian of the distance, not the exact convolution

The shadow's coverage is `0.5 - 0.5 erf(d / (sqrt(2) sigma))` of the same rounded-box distance the
box itself uses. It is exact along straight edges and an approximation at corners, where the true
convolution of a rounded rectangle is slightly darker. Evan Wallace's closed form integrates the
corners properly but is several times the code; at UI shadow sizes the difference is not visible.
The quad grows by three sigmas so the tail is not clipped.

## G38. Colours are sRGB as authored, blended in linear space

`color_t` values are what a designer types -- sRGB, straight alpha. The vertex shader converts to
linear and premultiplies; blending is `ONE, ONE_MINUS_SRC_ALPHA`; the swapchain is an `_SRGB` format
so the hardware encodes on write. Where a surface offers no sRGB format the shader encodes itself
(`encode_srgb` in the push constants). The clear colour is converted on the CPU to match. This is
what G27 asks of text, set up before text arrives.

## G39. Glyphs and icons are coverage prims into one R8 atlas, rounded at a shared anchor

A coverage prim is a rectangle of the atlas copied texel for texel: no sampler, no filtering, one
texel per pixel. That holds only if the rectangle lands on whole pixels, and layout cannot place it
there itself -- a run's origin and a non-holder's offset are logical units, which at 1.5x are half
pixels. So a glyph carries a logical anchor (its text node's position) and an integer pixel offset
from it, and the vertex shader rounds the anchor. Every glyph of a text shares the anchor and rounds
the same way, so HarfBuzz's spacing is kept exactly; rounding each glyph would shift them by
different amounts. The subpixel offset (one of four) is chosen from the pen position relative to the
anchor, which is what the rounding preserves.

FreeType renders with light hinting -- vertical only -- because HarfBuzz's advances are unhinted and
full hinting would change widths under them. Both are fetched by cmake-dep: FreeType 2.15.0 with
HarfBuzz, zlib, bzip2, PNG and Brotli off; HarfBuzz 15.1.0 compiled from its `harfbuzz.cc`
amalgamation with its own OpenType font functions, so neither sees the other. Both are private to
`vui_ui`.

The atlas is shelf-packed, starts at 512 square and doubles to 4096; full at that size it is emptied
and the frame lays everything out again once, since what was laid out before names rectangles that
are gone. A new scale empties it too, because every glyph's pixel size changes. One atlas per
runtime: FreeType faces are not thread-safe and a window's loop owns its runtime, so nothing is
locked. `font_t` itself -- the bytes and an `hb_face_t` -- is immutable and shared.

Uploads are the dirty rectangle since the previous display list, through a per-frame staging buffer,
before the render pass. The barrier after the copy waits on all commands, not only transfer, and
that is empirical: on an RX 5700 XT with a frame in flight, a copy whose rows were not 4-byte
aligned was not there when the same frame's fragments read it, so new glyphs (the clock's digits in
the counter example) did not appear. Waiting for idle after each frame, aligning the copy, or
widening the barrier's source stage each fixed it; the offscreen test, which waits between frames,
never showed it. The spec reading is that `TRANSFER -> FRAGMENT_SHADER` suffices; no validation layer
was available to say otherwise, so treat this as a driver workaround until one does. It costs
nothing measurable: it runs only on frames that upload.

## G40. A text node is one line, one font, one direction

`text_t` is shaped as a single HarfBuzz run whose direction, script and language HarfBuzz guesses
from the text. A line of Arabic, Hebrew or Devanagari is right; a line mixing directions is not,
because that needs the Unicode bidirectional algorithm to split it into runs first. Missing glyphs
draw as the font's .notdef: there is no fallback list. No wrapping, and a row aligns tops, not
baselines. Each of those is real work with a library or an algorithm behind it (SheenBidi or
fribidi, fontconfig or a fallback table, line breaking per UAX 14), and none is needed to put a
label on a UI. The default font is found by path -- Segoe UI, the macOS system font, DejaVu, Noto or
Liberation Sans -- rather than through fontconfig, which would be a third dependency loaded at run
time for one lookup; `run_config_t::font` overrides it. Colour glyphs (emoji) are not drawn: the
atlas is one channel.

## G41. Layout is one pass with padding and alignment; plots start as segments and areas

Layout stays content-sized and single-pass: a container places each child at its start position,
learns its size from doing so, and only then moves it -- across for alignment, down for a baseline
-- by shifting the entries the child produced. No constraints travel down, so nothing yet grows to
fill a row (flex); that is a second pass and waits for a layout that needs it. Positions became
`float`, because two things need fractions: a plot's bars move by fractions of a unit as they
scroll, and baselines do. A text's baseline is a whole number of pixels below its anchor, which the
shader rounds; moving the anchor by exactly the difference of two baselines in logical units --
fractional at 1.5x -- therefore lands both on the same pixel row, where rounding the move to whole
units missed by one. Hit testing rounds positions; drawing keeps them.

A box with children holds them overlapping, each aligned inside its padding, rather than as a
column: one child is the common case (a label on a button), and a column inside is one more node.
`at_t` exists for what alignment cannot say -- a bar at a time-dependent x.

Plots begin inside the existing pipeline, ahead of phase 11's point buffer (G28). `polyline_t`
emits one segment prim per segment -- the distance to the segment, so ends and joins are round --
one area prim per segment of fill, and one circle per marker. Round joins overlap, so a translucent
line darkens at every point; G28's joined segments remove that, and until then the example's lines
are opaque. A line is rebuilt with its component, which at a few thousand prims is cheap.

Areas meet edge to edge, and that edge is not the rasterizer's to decide. The first version made
each area's quad exactly x0 to x1 and relied on shared edges rasterizing once; the offscreen test
of one shared edge at 2x passed, and the running example at 1.5x showed stripes where the fill was
blended twice. SPIR-V lets the driver contract and reorder vertex arithmetic per vertex, so two
vertices computed from the same float need not land on the same position. The quad is now a pixel
wider on each side, and the fragment shader keeps a pixel only if its centre, mapped back to the
run's logical x, lies in [x0, x1) -- bounds passed through from the attributes with no arithmetic,
compared against a value computed the same way for that pixel in either prim, so exactly one of
two neighbours keeps it. A test of three hundred thin areas at 1.5x on a fractional origin failed
on 174 pixels of one row before that, and passes after.

Centring a text centres its line -- ascent plus descent -- as CSS does, and a "+" or "-" sits on
the font's maths axis, below the middle of that line: in Segoe UI the example's button labels were
5.5 px low at 1.5x. `text_t::tight` measures a text by its ink instead, moving its glyphs by whole
pixels so they stay texel-exact; it is opt-in, because a line of text must keep its line's height
or neighbouring lines of different content would not match. A centred offset is also snapped to the
nearest pixel rather than floored to a whole unit, which at 1.5x is worth up to three quarters of a
pixel. The labels are now within half a pixel of centre.

## G42. Flex is measure-then-place where space is handed out; lists own by shared pointer

Flex needs a child's natural size before the child is placed, which a one-pass layout cannot give.
Rather than a second, separate measuring function per node type -- which would have to agree with
placing forever -- measuring is placing and taking it back: the entries are truncated and the
counters restored, and the result is cached for the frame by the node's address, so nesting does
not multiply it. Only a container that hands out space (a child grows or stretches, or it was given
a size itself) measures; everything else is still placed once. A mounted component is laid out for
the size it is given and keeps its natural size from its last unconstrained layout, so a clean
child is measured for free. The root is given the window, which is what lets a page fill it.

`list_t<T>` holds its items by `shared_ptr` and its mounts share that ownership with the slot: an
erased item's behaviours still hold `this` until they reach their next await, so the item is freed
when the slot is reaped, not at `erase()`. Props are carried type-erased on `mount_t`, compared each
frame and copied into the child only when they differ, which is what rebuilds it. A child scope is
cancelled through a callback on its parent's token, and its owner must join it; that await, and
awaiting a spawned job, are exempt from the refusal a cancelled scope gives every other await,
because both are bounded by the cancellation itself and refusing them would end the owner while
what it owns still runs. `job_t<T>` keeps its result outside its frame, since the scope destroys the
frame a beat after it ends.

## G43. A merge is one waiter watching several queues

`ui::merge(scope, a, b, c)` does not put a waiter into each subscription's queue: several waiters for
one coroutine could each be readied in the same turn and resume it twice, and whichever lost would
have taken an event out of its queue for nobody. Instead each queue gets a watcher pointer. An event
that no direct awaiter takes is queued as before and readies the watcher, at most once -- a waiter
already readied is skipped -- and the merge, when it runs, stops watching every queue and takes from
the first non-empty one, starting after the one it took from last so a busy source cannot starve a
quiet one. Events are never removed from a queue until the merge consumes them, so none is lost or
seen twice. The result is a variant indexed by argument position, so two subscriptions of one event
type stay distinguishable.

`ui::every` and `ui::lines` are behaviours in the scope feeding a source the subscription reads.
They mark themselves quiet: their own wake-ups do not rebuild the component, which a ticker at
16 ms would otherwise do every period whether or not anything consumed the tick. A stream's end is
an event (`line_t::closed`), not the source going away, which would leave a waiting merge waiting.
Tested against a real loopback TCP connection with a line split across writes and a CRLF.

## G44. Plot lines are mitred segments in the one pipeline; heatmaps live in the atlas

G28 planned a point buffer read by the vertex shader, a pan-and-zoom uniform, triangle strips for
fills and an R32F texture for heatmaps. What was built keeps everything in the instanced-prim
pipeline the rest of the toolkit uses, because each of those would have been a second pipeline,
buffer or descriptor for one feature, and the prim was enough:

- **Joins.** A segment carries, at each end, the plane its neighbour shares: through the joint,
  square to the sum of the two directions, which is the mitre line. The CPU writes the same floats
  into both segments; the shader tests the pixel against it in logical units with `precise`
  arithmetic (SPIR-V `NoContraction`), so the two compute the same answer and exactly one draws the
  pixel -- the lesson of the area seams in G41, applied before the stripes showed this time. Inside
  its planes a segment is a band square to its line, which is the mitre; a zero normal is a round
  end, used at the line's ends and past a mitre limit of 4, where a mitre would spike. A test
  renders a half-transparent zigzag and finds no pixel blended twice; with the joins turned round
  it finds some.
- **Decimation** is M4 on the CPU where the line is placed: per pixel column the first, lowest,
  highest and last point. A million points become about four hundred segments, and the extremes
  survive (a one-point spike is tested for). Lines whose x goes backwards are not decimated.
- **Heatmaps** are quantized to 256 levels into a region of the R8 glyph atlas, keyed by the data's
  address and re-quantized only when its `version` or range changes, so an updating spectrogram
  uploads only its own rectangle through the dirty-rect path G39 already had. The colormap is a
  polynomial fit of viridis in the shader. 256 levels is below what a colormap can show; the cost
  is that a heatmap's region is never freed until the atlas fills, and that a heatmap is at most
  4096 cells a side.

Not built: pan and zoom as a uniform. A plot that pans rebuilds its prims, which at a few thousand
per plot after decimation is cheap; a million-point series is decimated per rebuild, which costs
the walk over a million points.

## G45. What a 200,000-chip scene needed: mount lists, culling, and zoom as a run scale

The chip stress test (PLAN.md, "Stress test") was measured first and changed after, and each change
is what a profile of that build pointed at:

- **A clean view's mounts are kept, not searched for.** Finding the mounted children of a component
  walked its whole cached node tree every frame, so a scene whose 400 tiles had not changed still
  walked 200,000 chip nodes: 8 ms a frame of panning with no view run. Each slot now records its
  mounts when its view runs. Panning everything went from 18.6 to 4.0 ms.
- **Hit testing collects only what a press can be aimed at,** and skips subtrees with none, unless
  `on_layout` asks for every box; the chips have no pressables, so their 200,000 boxes cost nothing.
- **Chunks and hit-test items wholly outside the window are skipped** (with a margin for shadows). A
  chunk skipped while it changed is flattened again when it next comes into view, and so is every
  holder below it on the changed path, since the per-frame dirty marks are cleared either way.
- **Zoom is a scale on the run, applied by the GPU.** `mount_t::scale` draws a component that many
  times its layout size without laying it out again; positions, sizes, radii, borders and line
  widths scale in the shader, glyphs keep their pixel size and move with their anchor (they are
  texel-exact), and layout and hit testing see the scaled size. A scaled mount is always a holder,
  since the scale belongs to a run. The scene lays tiles out at zoom steps a factor of the square
  root of two apart and scales between them, so a zoom gesture rebuilds nothing until it crosses a
  step: zooming with everything in view went from 81 to 6.3 ms. This is the "pan and zoom as a
  uniform" G28 planned, at the level of a mount rather than a plot.
- **`run_config_t::on_stats`** reports each frame's cost by phase, which is how all of the above
  was found.

The stress test also found a shutdown race the examples had always had: the runtime read the event
loop through the window, and a behaviour woken by its own timer after the window closed -- before
the frame loop noticed -- asked for the loop through a window that no longer had one. The runtime
now keeps the loop from construction. `vui_ui_counter`'s timed exit failed about two runs in
five before and none in twenty after; a unit test on the null backend did not reproduce it, so
there is none.

## G46. Widgets are controlled components; focus and popups are the runtime's

`vui/ui/widgets.h` has the first widgets: `button_t`, `checkbox_t` and `combobox_t`. Each is an
ordinary component built only from what `ui.h` offers any program, which keeps them honest as a
worked example and kept the toolkit changes to the two things a combobox could not do without.

- **Controlled, not self-owned.** A widget's value comes down as props and a change comes up as an
  event (`toggle_event_t`, `select_event_t`) on a public `event_source_t` member, which the parent
  applies to its own state. PLAN.md's rule that a view reads only its own component already forces
  this: a parent reading `box.checked` would not be rebuilt when it changed. It also makes setting
  a value from code nothing more than assigning the parent's member. What the widget keeps is only
  what no parent cares about: whether the menu is open, the keyboard's row. The cost is a frame of
  latency between asking and being told, so two presses in one loop turn both read the old props;
  a widget remembers what it last asked for until its next view runs, which is after the parent
  answered. The test of two arrow keys in one turn is what found this.
- **Focus is a property of a pressable**, `pressable_t{ui::focusable}`. A press focuses it; Tab and
  Shift+Tab walk the focusable boxes in hit-test order, which is drawing order and so the order a
  view lists them in. The focused pressable is also a `source_t<key_event_t>` and is sent every key,
  Tab included, before focus moves -- a combobox closes on it. Space holds and then presses it, so a
  widget that reacts to presses works from the keyboard without code of its own. `focus_visible()`
  is set by a key and cleared by a click, for a ring only keyboard users see. Focus is dropped when
  its box leaves the hit-test list, so a disabled button cannot be pressed with Space.
- **A popup is a mount flag**, `ui::mount(menu).on_top(dismiss)`. It is placed where its parent puts
  it but takes no room there, always holds its own chunk, and is drawn and hit-tested after
  everything else, moved to fit the window. With a dismiss source, a whole-window hit-test entry
  sits under it, so a press outside reaches that source and nothing under it. Being a mount means
  the popup is its own component: the combobox creates its menu when it opens and drops it when it
  closes, shared through `mount_t::keep`, so the menu's row pressables outlive the frame in which
  the runtime still has them as hovered.
- **The keyboard's row and the pointer's are kept apart** in the menu: accent for the row Enter
  picks, a tint for the one under the pointer. Letting hover move the keyboard's row made a pointer
  that happened to rest where the menu opened take over the arrow keys.
- **A combobox is as wide as its widest option**, by drawing every option and its placeholder
  invisibly under the one shown, so it does not change width with the choice. The menu does the
  same with the placeholder; its padding adds up to the field's so both are the same width.

Not yet: a theme as props or inherited (one dark `theme_t` for now), type-to-search in a combobox,
flipping a menu above its field when there is no room below (it is moved up into the window
instead), focus that follows the pointer into a menu, and text input.

## G47. A live resize draws before WM_SIZE returns; what is left is the driver's

Content trailed the border while a window was dragged larger on Windows. Traced on an RX 5700 XT,
Release, dragging `vui_ui_widgets` by its right edge:

- **Every other resize was drawn a refresh late.** `WM_SIZE` ran one nested turn, but a UI's frame
  loop waits on its own change signal, which wakes through the loop's deferred queue, and a turn
  drains that queue before the hook that hands out frames. So the frame for a new size was often
  only reached on the next turn -- the next `WM_TIMER`, about 16 ms later -- after Windows had
  already shown the window at that size. 50 of 80 frames were drawn inside `WM_SIZE`. Now
  `WM_SIZE` and `WM_PAINT` run turns until a frame has been taken or none is due, at most three:
  73 of 74, the other being the first frame.
- **A resize costs a new swapchain, and that is the driver's time:** `vkCreateSwapchainKHR` took a
  median 8.4 ms, against under 0.3 ms for everything else in a frame. Vulkan on Win32 requires the
  image size to equal the window's, so there is no reusing a larger one. Asking for the minimum
  image count made creation 5.5 ms but acquire then waited for vertical blank, 15 ms in all.
- **Present mode stays FIFO.** IMMEDIATE and MAILBOX (the latter not offered by this driver)
  showed more stretched frames mid-drag, not fewer.

What is left: a frame presented through a Vulkan swapchain reaches the screen on its own schedule,
not in the same composition as the border Windows moves, and while it is late Windows shows the
previous image stretched to the new size. `VK_EXT_swapchain_maintenance1` can ask for that image
to be shown unscaled at the top left instead, which is how a GDI window looks while it is resized;
this driver does not offer it. Drawing in step with the border needs DXGI with DirectComposition,
the D3D12 backend of phase 12. Mid-drag screen captures did not separate the builds before and
after the first fix -- a GDI capture does not sample what DWM shows at a given refresh -- so the
evidence for it is the trace above, not a picture.

## G48. The gui uses vio's public API only

The gui used to reach into `vio::detail` for six things: watching the display server's descriptor,
handing the blocking step to a Win32 or Cocoa message pump, before-block hooks, the deferred queue,
intrusive timers and the loop clock. Two of those had public equivalents (`timer_t`, `loop_now`).
The other four were capabilities vio did not expose, and are public now: `fd_watch_t` and
`host_loop.h` (core D57), `before_block_hook_t` and `deferred_call_t` (core D58). The rule matters
because the gui is moving to a repository of its own, where an internal header is one vio may
change without notice.

Display teardown is shorter for it. The gui's private fd watch was owned by the display, so the
display could not be freed until the watch's close had finished on a later turn, and every backend
reported that through a completion. A `vio::fd_watch_t` keeps its storage until vio is done with
it, and no callback arrives once the handle is dropped, so a backend's `close()` drops its watches
and returns, and the display is freed one posted turn later.

## G49. vui is its own repository

The gui left vio in November 2026 as vui, with its history, through `git subtree split`. G48 is what
made that possible. The namespace is `vui` rather than `vio::gui`, the headers are `<vui/...>`, and
the targets are `vui` and `vui_ui`. vio is pinned by commit through cmake-dep like any other
dependency, and `-DCMDEP_SOURCE_DIR_VIO` builds against a local checkout when the two change
together. The CI image stays vio's: it already carries Xvfb, weston and every package the Linux
backends need. Decisions keep their G numbers; earlier entries that say "the gui" mean vui.

## G50. Text widgets are fixed-width, and the runtime learns to clip

A label, a line edit and a text edit, the last both an input pane and a log. What each needed, and
why it is shaped as it is:

- **Fixed-width text on a grid.** `text_t::advance` places the n-th code point n advances in and
  turns ligatures off, so a column is a multiplication and a caret, a selection or the visible
  slice of a long line is exact arithmetic, never a measurement. The edits use
  `font_t::system_monospace()` and take the advance from `font_t::metrics()`. A code point is one
  cell, so wide CJK characters and combining marks are drawn one to a cell; tabs typed or pasted
  become spaces to the next stop of four, so the rule holds.
- **Clipping is a box flag.** `box_t::clip` brackets the box's children with two entries that draw
  nothing. Flattening a chunk closes a run at each, runs carry a clip rectangle in window units
  that nests by intersection, Vulkan sets a scissor per change and the GL stopgap cuts its clears.
  Hit testing cuts each box to the clips around it, so a scrolled-out row cannot be pressed. A
  clipping box stops growing to fit its children along whichever dimension its size or its parent
  decides. The cut is rectangular, so rounded corners are not clipped exactly.
- **Typed text and keys share one queue.** `ui::merge` takes turns between its subscriptions so a
  busy one cannot starve a quiet one, and that reordered a key and the text typed after it: "x"
  landed before the Enter pressed first. Rather than give up the fairness, a text input
  (`pressable_t{ui::text_input}`) is sent `typing_event_t`, keys and text in arrival order. Space
  is text to it, not a press.
- **Drag and wheel events.** A pressable is also a source of `drag_event_t` (button down on it,
  moves while held, release, with a click count for double and triple clicks) and of
  `wheel_event_t`, which goes to the topmost pressable under the pointer that has a wheel
  subscriber, so nested scrolling areas work.
- **A view sizes itself from `pressable_t::bounds()`**, its box as drawn last frame. A change
  rebuilds the owner, so a text edit learns how many lines and columns it shows one frame after a
  resize. The trap, which the first scrollbar fell into: anything placed from the bounds must not
  be able to grow the box they measure. A thumb at the right edge of the edit's padded box widened
  it by 2 units, which moved the thumb, every frame, without end. It sits in the clipping box now.
- **The line edit is controlled, the text edit is not.** A line is small and a parent that refuses
  an edit -- digits only -- is the point of controlling it. A document copied down through props
  and compared every frame costs as much as the document, so the text edit owns its lines and a
  parent reads them and changes them with `set_text`, `append` and `append_line`. Those take a
  scope because the edit's own behaviour did not wake: `ui::invalidate(scope, component)` rebuilds
  any mounted component, found by the same key a mount uses. `follow` keeps a log at its end while
  the user leaves it there, and `max_lines` drops the oldest lines.
- **The clipboard is reachable from a window**, `window_t::set_clipboard_text` and
  `clipboard_text()`, forwarding to its display: a widget has its window, not the display.

Measured on Windows at 150%: typing, Shift and Ctrl selection, the clipboard, drag selection, the
wheel and the scrollbar in `vui_ui_text`. Not yet: undo, input method composition (only committed
text arrives), word wrap, a horizontal scrollbar, a blinking caret, scrolling while a drag rests
outside the edit, and a proportional-font line edit.

## G51. The task manager: a demo with a system layer under it, and hover events

`examples/task_manager/` is the advanced example: CPU, per-core and memory charts, a heatmap of
every core, a process table sorted by any column and filtered as you type, a panel for the selected
process and a log of processes starting and exiting. What it decided:

- **A system layer of its own.** `system.h` is one probe with raw counters, never rates; each
  platform has a file and only one compiles. Windows takes every process with its threads, times and
  working set from one `NtQuerySystemInformation` call, which costs about 4 ms for 340 processes, and
  swap from the page file list rather than the commit charge, which counted 5 GB of a 5 GB page
  file as used when 540 MB was. Linux reads `/proc`. macOS uses mach, libproc and sysctl; another
  user's process answers only to root, so its row is marked partial rather than dropped, and
  `proc_taskinfo` times are converted from mach absolute time, which is nanoseconds only on Intel.
  `vui_task_manager --probe` checks a pair of snapshots without a window, and CI runs it on every
  platform, which is the only way the macOS file is exercised.
- **Sampling is off the loop.** A thread samples once a second and posts each snapshot through a
  `vio::event_pipe_t`; the behaviour that owns the pipe owns the thread too, declared after it, so the
  thread is joined before the pipe goes.
- **`hover_event_t`**: where the pointer is over a pressable, on every move while it is there and
  once when it leaves. A table needs the row under the pointer and a chart the sample under it, and a
  pressable per row would take the presses a focusable table needs for its keyboard. Only a source
  with a subscriber is sent one. The window keeps only the latest of the pointer moves queued in one
  turn, so a test must let each move through before sending the next.
- **Charts fill what they are given**: a chart's height is a minimum, and mounted in a box that hands
  out more, it draws to its bounds. At 150% a 1440 by 960 window is 960 by 640 units, and the first
  layout, with fixed heights, ran off the bottom.

Measured: layout was 12 ms per frame in a Debug build with 364 texts. Counting placements showed no
layout blow-up -- skipping the space handed out while measuring changed nothing -- and the time is
HarfBuzz shaping every text again whenever its component rebuilds. In Release it is 0.6 to 1.7 ms. A
cache of shaped runs is the lever if it ever matters.

## G52. A press nobody listens to falls through

In the task manager a press on a card's chart did not select the card. The chart has a pressable of
its own, for its bounds and its crosshair, and a press went to the topmost pressable under the
pointer whether or not anything wanted it. Now it goes to the topmost one that takes it: focusable,
or with something subscribed to its presses or drags -- the rule the wheel already followed (G50).
A pressable that only tracks the pointer, or only measures itself, is transparent to presses.

One limit, which the popup test caught at once: a press that lands in a popup stays in it. Falling
through may reach another box of the same popup but never its dismissing backdrop, or a press on a
menu's own unclaimed area would close the menu.

## G53. Context menus, and an explorer that opens a folder at once

The second advanced example, `examples/explorer/`, is a file explorer. It needed two things from
the toolkit and one rule from the user: opening a folder must be fast, and must not wait for the
folder to be read to the end.

- **`context_event_t`**: the right button, sent to the topmost pressable under the pointer that has
  a context subscriber -- the rule presses (G52) and the wheel follow -- and kept inside a popup,
  so nothing under an open menu opens another.
- **`context_menu_t`**: items, separators, headers and disabled items, shown by the parent as a
  popup at the pointer and closed on `chosen` or a press on `dismiss`. It does not take focus from
  what opened it, so the parent hands it the keys it receives while it is open; `key()` moves
  through the choosable items and Enter chooses. Taking focus would need focus to be settable from
  code, which the toolkit does not offer yet.
- **A shell layer** (`shell.h`, a file per platform): listing, the user's folders, drives, type
  names, the applications that open a file, and launching. Windows asks the shell's association
  handlers, which is the list Explorer shows, and invokes the chosen one the way Explorer does;
  Linux reads the `.desktop` entries for the file's MIME type with `mimeapps.list` for the default;
  macOS asks LaunchServices. Listing on Windows is `FindFirstFileExW` with a large fetch and basic
  info: one call per batch gives names, sizes, times and attributes, and nothing per file.
- **A folder streams.** `shell::list` hands over each batch as it is read, the first of 256 so the
  first rows show at once, later ones of 4096 because each costs a hand-over. It runs on a worker
  thread that a new navigation preempts: the queue is dropped and a generation counter makes the
  read in flight stop at its next batch. A folder seen lately is shown from memory at once and read
  again behind it, and the fresh listing replaces it whole, so the rows do not empty and refill.
  Type names, the "Open with" lists and previews come from a second worker, cached per extension
  and asked for only for the rows on screen or the file selected, so a slow registry never holds up
  a listing and the menu usually opens with its applications already known.
- **Sorting merges.** Rows that arrive are filtered, sorted among themselves and merged into the
  order, instead of the whole folder being sorted again for every batch. Names are folded to lower
  case once, on arrival, in ASCII: `std::tolower` consults the locale on every call. Measured on
  `C:\Windows\WinSxS`, 32,496 entries, in Release: sorting was 112 ms per pass and ran once per
  batch; it is now 9.6 ms for the last merge. The folder's first rows show 2.5 ms after Enter and
  the whole of it is read in 21 ms.

The first folder is asked for while the window and its renderer are still starting, so its time to
first rows measures start-up; the status bar says "opened at start-up" for it rather than a number
that blames the folder.

## G54. The explorer deletes, to the Recycle Bin or for good, and always asks

Delete moves the selection to the Recycle Bin (Windows) or Trash (Linux, macOS); Shift+Delete, or
"Delete permanently" in the menu, deletes it outright. Both ask first, in a dialog that says what
will happen -- the permanent one in red, saying it cannot be undone -- answered with its buttons,
Enter or Escape, and a press outside it is No. The work runs on the helper thread, since a big
folder takes a while, and the row goes when it succeeds, with the selection on the row that took
its place.

- Windows uses the shell's delete, `SHFileOperationW`, with undo allowed for the Recycle Bin and
  without for the permanent delete, which also clears read-only files that `remove_all` refuses.
- Linux follows the freedesktop.org Trash specification: the item is renamed into
  `~/.local/share/Trash/files` under a free name, with a `.trashinfo` holding its percent-encoded
  path and the time, which is what lets a file manager restore it. Something on another file system
  than the home trash is refused rather than copied. The first version made the trash with one
  `mkdir` per level and so failed on a home with no `~/.local`; the probe found it.
- macOS uses the File Manager's move to the Trash, deprecated but what Finder's Trash is, because
  `NSFileManager` would need Objective-C.
- The permanent delete elsewhere is `std::filesystem::remove_all`, which deletes a link itself and
  never follows it into what it points at.

`--probe` deletes a scratch folder permanently on every platform, and moves a file to the Trash
only with `VUI_PROBE_TRASH=1`, which CI sets: anywhere else it would leave a file in the user's own
Trash.

## G55. Images: a node, a second atlas, a sixth prim kind

vui could draw text, icons and heatmaps, all from one atlas of single-byte coverage, and nothing in
colour. `image_t` draws RGBA pixels at a size, with rounded corners and an opacity.

- **A second atlas** in the text engine, RGBA and four bytes a texel, packed in shelves like the
  glyph atlas and found again by the `image_data_t`'s address and version. It starts at 512 texels,
  doubles to 4096, and empties when it cannot grow, which the runtime turns into a second layout as
  it already does for glyphs. Each image gets a one-texel border copied from its own edge, so
  bilinear filtering at an edge never reads a neighbour.
- **The renderer has two textures**: the coverage atlas at binding 0, as before, and the image atlas
  at binding 1, `R8G8B8A8_SRGB` so that a sample is linear, read through a bilinear, clamping sampler
  at binding 2. The upload code became one `texture_t` used twice; both uploads share the frame's
  staging buffer at separate offsets, since both copies run after everything has been written.
- **Prim kind 5** maps each pixel's centre into the image's texels, kept half a texel inside so the
  filter stays on its border, samples, premultiplies and applies the rounded-corner mask the shapes
  use. `test_ui_render.cpp` draws a four-colour image offscreen and checks each quadrant, a cut corner
  and the opacity.
- Decoding is not vui's: an image arrives as pixels. What draws a file's picture is the platform
  (G57), which keeps parsers of untrusted files out of the toolkit.

## G56. Focus can be given from code

`ui::request_focus(scope, pressable)` focuses a pressable once a box showing it is drawn, and gives
up after a few frames if none is: a field that has just appeared is not on screen until the next
frame, and focusing it before then would be dropped as focus on something not shown. The explorer's
path bar needs it -- a double click turns the breadcrumbs into a field, which must have the keyboard
at once -- along with `line_edit_t::select_all()`, so the path is selected and typing replaces it.

## G57. Thumbnails come from the system, not from bundled decoders

An explorer feeds a decoder any file on disk. Image and video parsers are where security holes
live, bundling them costs megabytes, and they would still show neither a PDF nor a video. So the
explorer asks the platform, which already has the thumbnail handlers its own file manager uses:

- **Windows**: `IShellItemImageFactory` with thumbnails only, so a file with none falls back to the
  text preview instead of an icon. The bitmap comes premultiplied, or with no alpha at all for most
  photos, and is turned into straight alpha.
- **macOS**: QuickLook's `QLThumbnailImageCreate`, a C call that is deprecated but works, drawn into
  an sRGB bitmap.
- **Linux**: the freedesktop thumbnail cache, named by the MD5 of the file's URI and used when newer
  than the file; else a thumbnailer the desktop installed for the file's type, run for at most five
  seconds into a temporary file. The PNG that comes out is read with `stb_image`, PNG only, pinned
  through cmake-dep: what is decoded is a file the system's thumbnailer made, never the user's file.

Thumbnails are fetched on the helper thread with the text preview and win over it when there is one,
and the last 64 are kept by path and modification time. `--probe` draws a 64x32 BMP and asks for its
thumbnail, required on Windows and macOS, reported on Linux, where a bare container has no
thumbnailer.

## G58. The window frame follows the system's dark mode

On Windows a window's title bar is light unless the program asks DWM for the dark one, which
WezTerm and Explorer do and vui did not, so a dark UI sat under a light frame. `window_config_t`
has `frame_theme`: `system` (the default) reads the user's app mode, `AppsUseLightTheme`, and asks
again when Windows sends `ImmersiveColorSet`; `light` and `dark` force it. The attribute is
`DWMWA_USE_IMMERSIVE_DARK_MODE`, 20, or 19 on Windows 10 before 20H1. macOS follows the system
appearance by itself, and on Linux the frame is the window manager's.

The explorer also gained, at the user's asking: paths copy with forward slashes, which Windows
accepts and a shell or a CMake file wants, with "Copy path with backslashes" for the other; a path
bar that becomes a field on a double click, takes a typed or pasted path (quotes dropped, `~` for
home, either slash) and opens a file's folder with the file selected; and a context menu on the
path bar.

## G59. Archives through the tools the system has

The explorer extracts and compresses with whatever archive tools are installed, found once, best
first: 7-Zip, WinRAR and PeaZip on Windows (from the registry or Program Files) and the bsdtar that
Windows ships; 7-Zip, bsdtar, GNU tar and Info-ZIP on Linux, with File Roller and Ark as windows to
open in; the system's bsdtar on macOS, with Archive Utility, Keka and The Unarchiver. Their
command lines do the work; nothing is linked. The menu offers what those tools add to Explorer and
Finder: on an archive, Extract here and Extract to its own folder with the first tool that reads it,
and Open in each tool that has a window; on anything, Compress to each format some tool writes --
zip, 7z with 7-Zip, rar with WinRAR, tar.gz with tar -- each labelled with the tool.

- Extracting never overwrites (7-Zip `-aos`, WinRAR `-o-`, bsdtar `-k`, GNU tar `--skip-old-files`,
  unzip `-n`; GNU tar's `-k` keeps a file too but then exits with an error, which Linux caught), and a new folder
  or archive takes a free name, "name (2)" and on. 7-Zip's and WinRAR's exit code 1 is a warning --
  skipping a file that exists is one -- and counts as success.
- Compressed tars go to tar, not to 7-Zip or WinRAR: one pass of those unpacks only the compression
  and leaves a .tar where the folder should be, which the probe caught at once.
- The work runs on a thread of its own, so a long extraction does not stop previews, and the folder
  is read again afterwards with what was made selected.
- `--probe` packs a small folder into every format some installed tool writes, unpacks it with a
  tool that reads it, compares the contents, and extracts again over a changed file to see it kept.

Their own context-menu extensions -- 7-Zip's or WinRAR's submenus in Explorer -- are not hosted:
on Windows that means loading third-party shell extension DLLs into the process, which can take it
down with them, and flattening their nested menus. The same actions through the tools' command
lines give the user the same result without either.

## G60. The mouse's back and forward buttons

Every backend already reported them as `button_t::back` and `button_t::forward`; the UI dropped
them. They now become `navigate_event_t`, routed like the wheel: to the topmost pressable under the
pointer that has a subscriber, so a pager inside a window can take them before the window does. An
application that wants them anywhere puts a pressable on its outermost box, which costs nothing
else, since presses fall through a pressable nobody listens to (G52). The explorer does that, and
closes an open menu but leaves a delete question alone when one arrives.

## G61. PDF pages in the preview, from the system's renderer

The thumbnail (G57) gave a PDF a first page only where some application had registered a handler,
and never the others. Each platform carries a PDF renderer, so the explorer draws pages itself:

- **Windows:** Windows.Data.Pdf through C++/WinRT from the SDK (`windowsapp`, still nothing to
  ship). It runs on a short-lived thread in the multithreaded apartment, because the helper is
  single-threaded for the shell and C++/WinRT will not block on an operation there. Its destination
  size is in device-independent units that it multiplies by the display's scale, so the first page
  drawn measures that scale. **It must not stay loaded:** it keeps a Direct3D device that its own
  DLL teardown releases at process exit, where Direct3D fails fast (0xC0000409; only with a window
  up, so the probe alone never showed it). After each page the factory cache is cleared and
  `CoFreeUnusedLibrariesEx(0, 0)` unloads it, at about 65 ms a page including the reload.
- **macOS:** `CGPDFDocument`, drawn on white with the page's own transform, rotation included.
- **Linux:** poppler's `pdfinfo` and `pdftoppm` when they are on the PATH, with the thumbnailers'
  five seconds; otherwise the thumbnail, as before.

The pane shows a page at about twice its size, with arrows and "Page n of m" under it; pages share
the thumbnail cache, so turning back is immediate. The probe writes a two-page PDF (a wide red page,
a tall blue one) and checks the size and colour of both, the second asked for past the end.

## G62. Pointer shapes on boxes, and a Name column that is dragged to size

`box_t::cursor` names the pointer's shape over a box. It is read from the topmost box under the
pointer that takes events -- the same box a press would reach -- so a button over a field gets the
arrow, not the field's beam. While a press is held the shape does not change, because a drag
outruns a thin grip at once and the arrow flickering back mid-drag is what every toolkit that
forgets this looks like. `window_t::cursor()` reports the shape last set, which is how a test
sees it. Line and text edits now show the text beam.

The explorer's Name column fills the room the fixed columns leave until its right edge is dragged;
then it has a width of its own (at least 120, at most what leaves the others theirs) and the space
past Size is empty, as in Explorer and Finder. A double click on the edge lets it fill again. The
width is not remembered between runs.

Every column has an edge now: Date, Type and Size are dragged between 48 and 600 and a double
click puts each back to its own width; their cells clip, so a narrow column cuts its text rather
than spilling into the next.

## G63. Multi-select in the explorer, and a test that drives the window

The table keeps a flag per entry beside the current row (where the keyboard is) and an anchor. A
click selects one row, Ctrl+click (Command on a Mac) toggles one, Shift+click and Shift with the
movement keys select from the anchor, Ctrl+A selects all, and a click below the rows clears it.
Only rows shown count as selected, so a filter that hides a selected row keeps it out of a Delete.
A right click on a selected row keeps the selection, and the menu acts on all of it: open the
files, compress them into one archive named after the folder, copy their paths a line each, delete.
Deleting several moves each on its own, so one that fails does not keep the others, and reports
how many went. The details pane totals the selection; the preview shows only for one.

`vui_explorer --ui-test` builds a scratch folder, opens the real window on it and feeds clicks and
keys into the window's own input queue -- never the system's pointer, which would land on whatever
is on top of the screen. It checks selection by mouse and keyboard, the menu on a selection,
deleting three items, and dragging and resetting the Name column, reading state back through a
hook the explorer sets while it runs. It caught a test of its own reading the cursor before the
click was processed, and runs under X11, Wayland, macOS and Windows.

## G64. A short window shrinks the explorer's panes; laid_out() for what a clip hides

Shrinking the window pushed the status bar off the bottom: the row holding the sidebar, the list
and the details is as tall as its tallest natural child, and the sidebar's natural height is every
place and drive. The sidebar and the details pane are now clipping boxes with a small height of
their own (G50: a clip box with a size does not grow to fit its children), the list's minimum is two
rows, and the sidebar scrolls with the wheel, with a thin thumb when it has more than fits.

Scrolling needs the height of what is hidden, and `bounds()` is cut to the clip by design, so
`pressable_t::laid_out()` reports the box whole, where layout put it. `--ui-test` opens a second,
short window and checks that the list and the sidebar end above the status bar and that the wheel
scrolls the sidebar.

## G65. Folder sizes, counted in the background

Once a folder's listing is complete, each folder in it is counted on a thread of its own, one
after another: everything under it is read with the same `shell::list` the window uses, links not
followed, so nothing is counted twice and a link back up the tree is not walked forever. Folders
that cannot be read are skipped. A big folder's running total is shown faded with an ellipsis as it
grows, every quarter second; finished sizes go to the window in batches at most every 100 ms,
because a folder of a thousand small folders would otherwise rebuild the table a thousand times.
Going elsewhere stops the count (the listing's generation counter); sizes are kept for the session,
so coming back shows them at once, and reading the same folder again (F5) counts its folders again.
Sorting by size orders folders by what they hold once that is known. The details pane gives a
folder's size and file count, "so far" until it is done.

The sizes are logical: what the files hold, not what they occupy on disk, which Explorer's
Properties also reports first. A tree with millions of files takes as long as reading it does; it
runs on its own thread, so nothing waits for it.

## G66. A grid of equal cells

`grid_t` lays its children out in a fixed number of columns, all one width: the widest child, or an
equal share of the width the grid is given if that is more. Rows are as tall as their tallest
child. The task manager's per-core charts needed it. They were rows of rows, each chart set to grow
and a spacer filling each empty slot in the last row. A row hands out only the space left after each
child's natural width, and a spacer has none, so the charts in a short last row came out wider than
the ones above. A grid sizes cells from the grid, not from what else shares the row.

The grid does not hand out height: a grid given more height than its rows need leaves it below them.

## G67. The default file manager, WezTerm, and running as administrator

**Default file manager.** Windows has no setting for one, so this does what Directory Opus and
XYplorer do, for the current user only: a verb of its own under `HKCU\Software\Classes\Directory`
and `\Drive`, made the default verb, and Win+E's item
(`CLSID\{52205fd8-5dfb-447d-801a-d0b52f2e83e1}\shell\opennewwindow\command`, `DelegateExecute`
empty). Not the `Folder` class: that also holds This PC, the Recycle Bin and Control Panel, which
this explorer cannot show. A default verb that was there before is kept beside it and put back;
restoring removes only keys left empty, so anything else under them stays. The command holds the
executable's own path, so it should be registered from a copy that stays where it is. The menu on
empty space toggles it, as do `--register` and `--unregister`; `--probe` runs the round trip under
a scratch key with a value of the user's own beside it. "Show in folder" from other programs calls a
shell function that always opens Explorer, and stays as it is.

A drive arrives as `"C:\"`, which the C runtime parses as `C:` and a quote; `--at` reads the quote
as the backslash it swallowed.

**WezTerm.** Windows' own default-terminal setting takes only terminals that implement its handoff
interface, which WezTerm does not, so "Open terminal here" chooses for itself: WezTerm wherever it
is installed (PATH, Program Files, a per-user install, Scoop; the app bundle on macOS; the PATH on
Linux), with `start --cwd`, which opens the shell its configuration names; else what it used before.

**Administrator.** "Open WezTerm here as administrator" and "Run as administrator" for .exe, .com,
.bat, .cmd and .msi use the runas verb, which asks through UAC; a declined prompt is reported as
such. An elevated process starts in System32 whatever directory it is given, so the folder always
travels in the arguments. Windows only.

## G68. Submenus, and Places changed only through one

A `menu_item_t` of kind `submenu` carries rows of its own, opened beside it when the pointer rests
on it, when it is pressed, or with Right; Left goes back out. A choice from it reports the
submenu's row in `index` and its own row in `sub`, which is `menu_choice_t::top` for a row of the
menu itself. One level deep: nothing here needs more, and a second level is where menus stop being
usable. The submenu is a popup of its own, so keeping it inside the window moves only it, not the
menu it came from. Where to put it is read from the frame that showed its row, which is the frame
the pointer rested on it in.

In the explorer, moving, removing and resetting Places sit in a "Manage Places" submenu: removing a
place, or all of them, should take a deliberate step, and a context menu is where a slip of the
pointer lands. "Add to Places" is gone from every menu; a folder is added by dragging it there.

## G69. Cut, copy, paste and rename in the explorer

Ctrl+X, Ctrl+C and Ctrl+V cut, copy and paste files; F2 renames in place. The same are in the
context menus: Cut and Copy on a selection, "Paste into folder" on a folder, Paste on the empty
list, and Rename on one entry.

On Windows the files go on the system clipboard as Explorer puts them there, CF_HDROP and the
"Preferred DropEffect" that tells a cut from a copy, so files copied in Explorer paste here and the
other way round. Pasting is the shell's own copy or move (SHFileOperation, with undo): its progress,
and its own question when a name is taken, which a person answers better than a rule would. A copy
into the folder it came from gets Explorer's "name - Copy". Elsewhere the clipboard is this
program's own, because the toolkit's clipboard carries only text; a taken name gets a free one,
"name (2).txt", so nothing is overwritten, and a move across file systems copies and then removes.
A cut that has been pasted clears the clipboard, as Explorer does, so it cannot be moved twice.

Renaming puts a field over the name, with the name selected up to its extension. Enter or a click
elsewhere keeps the new name, Escape keeps the old one. A taken name is refused rather than
replaced; a change of case alone is allowed.

The probe copies, moves and renames in a folder it empties first. On Windows a name left over from
an earlier run would make the shell ask in a dialog, which a test must never wait on. It does not
touch the Windows clipboard, which is the user's.

## G70. Drag and drop

A window reports `drop_event_t` (enter, over, leave, drop) for something the window system drags
over it, with what is dragged as `drag_data_t`, paths and text, shared by every event of one drag.
The program answers with `window_t::accept_drop`. The window system wants that answer at once, in
the call that asks, and the program's code runs a turn later, so what the dragging program hears
is the answer given by the time of its next question. It asks on every move, so the lag is one
move. `window_t::start_drag` hands files to the window system to drag, while the left button is
held, and a `drag_end_event_t` says what the target did.

In the UI, a pressable subscribes to `ui::drop_event_t` to take drops, and the topmost one under
the pointer gets them, as the wheel does. It answers with `pressable_t::accept_drop`, which holds
until the next `enter`; the runtime tells the window system. `ui::start_drag`, from a drag move
on the pressable the button is held on, begins dragging paths. Inside the window the runtime
carries the drag itself, so moving something from one pane to another involves nothing of the
window system: no modal loop, nothing a test cannot drive, and the same on every platform. Only
when the pointer crosses the window's edge does it go to the window system, and if it comes back
it comes back as the window system's drop events. The pressable it began on gets no more moves;
its drag `end` comes when the drag is over, with `dropped` saying what the target did. A drag is
not a press, at either end.

On Windows the window registers an IDropTarget, and reports the shell's drag image through
IDropTargetHelper. A drag out is SHDoDragDrop with the shell's own data object for the paths, which
other programs read as CF_HDROP and Explorer as its own items. Its modal loop is started from a
posted message, from the message pump as a size loop is, and the loop turns inside it on the
modal timer (G47), so the window still draws and still answers drops on itself. OLE takes the
button's release, so the window is told the button is up once the drag has said how it ended.
OLE needs a single-threaded apartment; a thread in the multithreaded one gets no drag and drop
rather than no windows.

X11, Wayland and macOS have only the drag inside the window so far: `start_drag` returns false
there, so a drag stays the runtime's, and leaving the window goes nowhere. Drops from other
programs are not received there yet.

The Win32 test makes OLE's calls on the registered target directly, with the shell's data object
for a real file. That is everything of a drop but the mouse, which a test must never move. The drag
out is not tested; SHDoDragDrop drops wherever the real pointer is.

## G71. Drag and drop in the explorer

Rows drag the selection. A press on a row that is part of a selection of several keeps the
selection, so all of it can be dragged; let go without dragging, it selects that row alone, as a
click does. Dragged items go anywhere: a folder in the list, Places, or another program, which on
Windows gets the shell's own data object (G70).

Dropped on a folder's row, files go into that folder; anywhere else in the list, into the folder
shown, which is outlined. What a drop does follows Explorer. Ctrl copies, Shift moves, and with
neither it moves within a volume and copies across one. Nothing is dropped into a folder that is
itself dragged, or inside one, or back into the folder it all came from unless Ctrl copies it there.
A row that cannot take a drop hands it to the folder shown. The copy or move is the same
`shell::transfer` a paste uses (G69). A drag of ours that another program took as a move refreshes
the list, since the items have gone from it.

Folders dropped on Places are added where they are let go, with a line showing where. A folder
already there moves there instead, which is also how a place is put in another order: drag it. A
drive dragged into Places adds it. A dragged place offers only a link. The list never takes a
link, so dragging Documents out of Places cannot move Documents; another program may make a
shortcut of it. Files dropped on Places are refused.

The UI test drags inside its window through the window's input queue: a file onto a folder, a
file and a folder onto Places, and a place to the top. Its Places are kept in its own folder,
never the user's.

## G72. A drag goes to the window system at once

G70 kept a drag inside the window as the runtime's own until it crossed the edge. That looked like
two different drags: inside, a bare arrow; outside, Windows' cursor; and back inside, Windows' drag
image, which was a blank box because none had been given. Every native Windows program hands the
drag to OLE as soon as it starts, so vui now does too: `start_drag` is offered the drag on its
first move, and drops on the window's own panes arrive as the window system's drop events, the
path a drag that left and came back already took. The image is the first item as the shell draws
it (IShellItemImageFactory), given to IDragSourceHelper2, with drop descriptions allowed.

The runtime still carries the drag where the backend refuses one -- X11, Wayland, macOS, the null
backend -- and where `run_config_t::system_drag` is off (G91). The explorer's UI test does that:
it drives the window through its input queue, while OLE's drag follows the real pointer and the
real button, and would drop wherever the user's mouse happened to be.

Only a target that forwards to IDropTargetHelper draws the shell's image; over any other window
Windows shows its old arrow with a dotted box. So the drag source draws the picture itself there:
`drag_source_t`, our IDropSource for SHDoDragDrop, reads "IsShowingLayered" from the data object on
each GiveFeedback (the helper sets it to 1 on DragEnter and 0 on DragLeave, which an offscreen
probe confirmed), and when no target draws the image it shows the same picture and an action label
in a click-through layered window at the pointer, with the arrow as the cursor. Where the target
does draw it, our window hides, and the source writes the action as the drop description unless
the target has written its own words ("Move to Documents").

## G73. The explorer's side panels are sized by dragging their inner edges

Places (200 wide) and the details panel (270) were fixed, which cut off long names and kept an
image preview small. The 12-pixel gaps beside the list are now handles: dragged, the panel follows,
from 140 to 480 for Places and 220 to 900 for details, never leaving the list under 360; a double
click puts it back, as on the column edges. The preview is fitted to the panel's width, so it grows
with it. The widths are kept in `panels` beside `places` in the settings folder, written as the
edge is let go.

## G74. A canvas node: a terminal's cells as paint commands, on whole pixels

yat, the terminal emulator built on vui, draws its screen through the toolkit (its Y7), and no node
fitted. A `text_t` per style run is one font and one colour, is shaped again whenever its component
rebuilds, and counts code points rather than cells; a box per cell is layout per cell. `canvas_t`
takes a size and a `paint_t`, a list of commands in logical units -- filled rectangles, glyphs by
code point in a font at a size, decoration lines -- which the text engine turns into prims directly,
with nothing laid out or shaped.

- **A value, not a callback.** The alternative was a paint callback run at layout. It would run
  user code inside layout, could be neither compared nor kept, and a test could only look at pixels
  to see what was asked. A `shared_ptr<const paint_t>` is built in a behaviour or a view, read back
  in a test, and known by its address.
- **Cached by the paint.** What a paint became is kept by its address, which the pointer holds, for
  two layouts after it was last asked for and until the atlas is emptied or the scale changes. With
  the component cache (G29) that covers what a terminal does: when nothing changed, the component's
  chunk is reused and nothing runs; when its view ran again for something else -- a blinking cursor
  drawn as a canvas of its own -- and handed back the same paint, the paint is a copy. A terminal
  that keeps a paint per row and rebuilds only damaged rows converts only those.
- **A seventh prim kind, `pixels`.** A shape is antialiased half a pixel either side of its edge.
  Two cells 10.95 pixels wide (7.3 units at 1.5x) each cover part of the pixel they share, and
  blended one over the other that pixel is short of covered: a seam at every cell boundary that is
  not on a pixel. So a canvas's rectangles are placed as glyphs are (G39): an anchor the shader
  rounds, and edges a whole number of pixels from it, computed on the CPU, so neighbours carry the
  same integer for the edge they share and the rasterizer covers each pixel once. A glyph then also
  keeps its place against its cell, both being whole pixels from one anchor. Like a glyph, it keeps
  its pixel size in a scaled mount. The GL stopgap draws them as clears. The offscreen test draws
  thirty cells at 1.5x on a fractional origin and finds every pixel purely one cell's colour.
- **Cells of whole pixels.** `font_t::cell_metrics(size, scale)` rounds the advance, the line (the
  ascent and descent each rounded up, as a text's line is), the baseline and the decorations to
  pixels at a scale, and `scope_t::scale()` gives the scale, so every cell is the same number of
  pixels and every glyph sits at the same subpixel offset in its cell. The scale follows
  `resize_event_t::scale`, so a component that sizes cells from it reads it again on a resize.

Measured in a Debug build on Windows: a paint of 200 by 60 cells, a colour and a glyph each, became
24,000 prims in 15 ms the first time and was copied from the cache in 0.7 ms after. Not yet: a canvas
cut to its size (it draws where its commands say; put it in a clipping box), and damage finer than a
paint, which converts whole.

## G75. Bold and italic: the family's own faces, else FreeType's

`font_t::styled(style)` gives the family's regular, bold, italic or bold italic face. It looks in
the same collection first (Menlo.ttc holds all four), then beside the file for the names fonts ship
under: the long form (DejaVuSansMono-Bold.ttf, LiberationMono-BoldItalic.ttf, CascadiaMonoItalic.ttf)
and Windows' short one (consolab.ttf, consolai.ttf, consolaz.ttf, courbd.ttf). A candidate is taken
only if the face says it is that style, by OS/2's selection bits and weight and head's macStyle, so
a guess that names some other face is never used. No fontconfig or DirectWrite, for G40's reason; a
terminal's monospace family is the case to cover, and its files sit together.

A missing style is synthesized: a face that shares the bytes and the HarfBuzz face and carries two
flags, which FreeType applies to every outline it loads. Italic is FreeType's own oblique shear,
about 12 degrees. Bold widens by a twentieth of the size, at least two thirds of a pixel, and only
sideways, so a bold cell keeps the line's height and reaches into no other row. A bold italic is made
from the real italic, or the real bold, where only one exists. Being a face of its own, a synthetic
one has its own atlas entries. HarfBuzz is not told, so advances stay as they were, which is what a
grid wants.

Faces are looked for once per family and kept by the face first asked; the faces it made point back
to it weakly, so nothing holds itself. `text_t::style` and a paint's fonts both use them. Seen in
`vui_ui_cells`: Consolas finds its three files; Lucida Console, which has none, draws synthetic bold,
italic and bold italic. Not done: a variable font's weight axis -- Cascadia Mono is one file with a
weight axis, and its bold here is synthetic.

## G76. Decorations are pixel rectangles and a wave, laid from the canvas's edge

`paint_t::line` draws an underline, a strikethrough or an overline in five styles. Solid, double,
dotted and dashed are pixels prims, as crisp as the cells under them. Curly is a zigzag of the
mitred segments a polyline is drawn with (`append_line_segments`, which `polyline_t` now shares)
between the line's first and third thickness. Dots, dashes and the wave's peaks are placed from the
canvas's left edge rather than from the line's start: a terminal draws decorations a cell at a time,
and a pattern that started again in every cell would stutter.

Where a line goes is the font's: `metrics_t` gained the underline's offset and thickness from the
post table, which HarfBuzz hands over as the line's middle, as FreeType reads it, and the strikeout's
from OS/2, which gives the stroke's top. A font without them gets a fourteenth of the em and places
from its descent and ascent. `cell_metrics` rounds them into the cell. A `text_t` has no decorations
of its own yet.

## G77. Fallback fonts: a short list per platform, asked per code point

A code point the font has no glyph for is drawn from the first font of a list that has one. On
Windows: Segoe UI Symbol, Segoe UI Emoji (its monochrome glyphs), Segoe UI, Microsoft YaHei, Yu
Gothic, MS Gothic, Malgun Gothic, SimSun, Nirmala UI, Segoe UI Historic, Ebrima, Cambria and Arial.
On Linux: DejaVu Sans, Noto Sans with its symbols, maths and CJK faces, Droid Sans Fallback, Symbola,
FreeSerif and Unifont, in whichever of the usual folders the distribution keeps them. On macOS, not
yet run: Apple Symbols, Arial Unicode, PingFang, Hiragino, Apple SD Gothic Neo, STHeiti, STIX and
Geneva. They are paths, as G40 finds the default fonts, not a fontconfig query. Each file is loaded
when a code point first gets past the fonts before it, and kept for the life of the process, since a
`font_t` is shareable and a CJK file is tens of megabytes.

Each engine remembers per font and code point which font and glyph answered. A styled font falls
back to the fallback font in the same style (through G75, usually synthetic), so a bold cell stays
bold. A canvas glyph and a grid `text_t` use it -- a grid cell is a code point of its own, so its
glyph can be swapped; a shaped `text_t` does not, since that needs the text split into runs by font
before it is shaped. Where nothing has the code point, the font's own .notdef is drawn.

Loading is on the loop thread, so it has to be quick. The first version read each file through a
stream iterator, a character at a time, and in a Debug build a Korean cell, which gets past Microsoft
YaHei, Yu Gothic and MS Gothic to Malgun Gothic, held the window unresponsive for seconds; yat found
it. A file is now one read: seven Japanese and Korean cells, regular and bold, resolve from cold in
about 160 ms in Debug, and the regression test bounds it.

Colour glyphs are G80's.

## G78. Raw input for a terminal: Tab kept, and every mouse button

`pressable_t{ui::raw_input}` is a text input to which Tab and Shift+Tab are keys like any other: the
keyboard cannot move focus away from it, only a press elsewhere or `request_focus` can. The focused
pressable already got every key before focus moved (G46), so keeping Tab is only not moving focus
afterwards. Keys already carry what a terminal encodes -- key, scancode, modifiers and repeat, with
typed text in order through `typing_event_t` -- so nothing else changed for the keyboard.

`mouse_event_t` is every button, pressed and released, raw. The toolkit made presses and drags of
the left button, a context event of the right button's press and navigation of back and forward,
and dropped the middle button and every other release, which a terminal must report. A press now
also goes, as a mouse event, to the topmost pressable under the pointer with a mouse subscriber, and
that pressable has the pointer until its last button is up: releases, other buttons and moves go to
it wherever the pointer is, as an X11 grab does, so a press dragged out of the window still ends
where it began. With no button down, moves go to the subscriber under the pointer, which is what
xterm's any-event tracking reports. `held` gives the buttons down after the event. The wheel already
had modifiers and a position.

It comes besides the other events, not instead of them. A terminal selects with the left button's
drag when the program in it has not asked for the mouse, and reports the mouse when it has, and only
the terminal knows which, per event; a pressable that subscribes to both picks.

Not done: input method composition. Only committed text arrives (G50), so a terminal cannot show a
preedit string at its cursor yet; that needs `WM_IME_COMPOSITION`, XIM or text-input-v3 and
`NSTextInputClient` in the backends, and an event for it.

## G79. The primary selection, beside the clipboard

X11 and Wayland have a second selection: text a program owns while it is selected, pasted with the
middle button, which every terminal on them sets as the user selects. `display_t` and `window_t`
gained `set_primary_text`, `primary_text()` and `has_primary_selection()`, shaped as the clipboard's
calls are and run through the same waiters, now one list per selection. On X11 PRIMARY is owned and
converted as CLIPBOARD is, each converted into a property of its own on the helper window so that a
read of one never takes the other's reply. On Wayland it is `zwp_primary_selection_device_manager_v1`,
the clipboard's protocol again under other names, set with the serial of the latest input; a
compositor without it has no primary selection. Windows and macOS have none: setting does nothing,
and reading answers `errc::not_supported` at once, without asking the backend. The null backend
keeps one, so the plumbing is tested everywhere. The toolkit's own text widgets do not set it or
paste it yet; a terminal does both itself.

## G80. Colour emoji: COLR layers through FreeType into the image atlas

A glyph with COLR layers is blended by FreeType (`FT_LOAD_COLOR`) into a premultiplied BGRA bitmap,
turned into straight RGBA and put in the image atlas (G55) as an image of its own, kept per font,
size and glyph; it is drawn as an image prim, its top left the same whole pixels from the anchor a
coverage glyph would use, untinted, with the text's alpha as its opacity. That reuses the RGBA atlas
and prim kind 5 rather than adding a colour glyph atlas and a prim kind. An image prim is placed in
logical units and sampled bilinearly, so a colour glyph can be up to half a pixel off the grid and
slightly soft; for an emoji that does not show. A code point shown as emoji by default (U+1F000 to
U+1FAFF) looks in the colour fonts first; anything else keeps G77's order, so a check mark stays
the text glyph of Segoe UI Symbol. A colour glyph has no bold or italic. An emptied image atlas
also forgets converted paints, since they name its regions.

Only COLR v0 is drawn: FreeType renders no COLR v1 paint graph through `FT_Render_Glyph`, and is
built here without PNG, so CBDT (Noto Color Emoji) and sbix (Apple Color Emoji) are not read. In
practice colour emoji are Windows' Segoe UI Emoji for now; on Linux and macOS an emoji falls back to
a monochrome glyph where some font has one. Reading PNG strikes would need FreeType's PNG support,
libpng and zlib, and scaling the fixed-size bitmaps; recorded, not done.

## G81. File dialogs: awaited, the system's own, and one the toolkit draws

`co_await window.file_dialog({.mode = ..., .folder = ..., .name = ..., .filters = ...})` shows the
window system's file dialog for that window and yields the chosen paths, UTF-8, none when the user
cancelled. A dialog is something the program waits for and then carries on from, as a clipboard read
is, so it is an awaitable and not a callback or a blocking call; a blocking call would also stop the
loop that keeps the program's windows drawing behind the dialog. Four modes cover what programs ask:
one file, several, a name to save under, a folder. A filter is a name and globs, which every system
takes in some form.

The window layer asks the window system and does nothing else. errc::not_supported says there is no
dialog to ask for; errc::canceled, that the window closed first. A request is a window attachment
shared by the awaitable and the backend, since the backend can still be showing the dialog after the
coroutine that awaited it is gone. The first answer wins, and closing the window is an answer that
also takes the dialog down where the backend can.

- **Windows**: the common item dialog (IFileOpenDialog, IFileSaveDialog), shown from a posted message
  so its modal loop runs from the message pump as a drag's does (G70); the loop turns inside it on
  the modal timer, so windows keep drawing and timers keep firing. One dialog at a time per thread; a
  second waits for the first. A save takes the first filter's extension as its default.
- **macOS**: an NSOpenPanel or NSSavePanel as a sheet on the window, or on its own while the window
  is hidden. A panel has no list of filters to choose from, so every filter's extensions are allowed
  at once, and one pattern that is not `*.ext` allows everything.
- **X11 and Wayland**: org.freedesktop.portal.FileChooser on the session bus, which GNOME, KDE and
  the wlroots desktops each answer with their own dialog, and which is also how a sandboxed program
  must ask. It is reached through a D-Bus client of vui's own (`src/dbus_linux.cpp`): the wire
  format, EXTERNAL authentication and a connection on a vio `fd_watch`. libdbus would be one more
  library to find at build time, or to load at run time, for five calls; sd-bus is systemd's. On X11
  the portal is told the window (`x11:<id>`), so the dialog is modal to it; on Wayland that needs
  xdg-foreign, which is not done, so the dialog is not attached there. No session bus, or no portal
  on it, is errc::not_supported.
- **The browser and the null backend**: not_supported.

`ui::file_dialog(window, options)` in the toolkit tries the window system and, on not_supported,
shows `ui::file_picker_t` in a window of its own over the middle of the parent, which closes with the
parent; `native = false` goes straight to it. The picker is an ordinary component, so a program can
also put one in its own window. It lists a folder with std::filesystem, folders first, by name
without case, without dot files and, on Windows, hidden and system files; it has a path field, Up,
the filters, a name field, and selection by click, Ctrl and Shift, and the keyboard. A save that
would replace a file asks to be pressed again. It is not modal: the parent still takes input while
it is open. A folder is listed on the loop thread, as one call; a very large folder on a slow disk
stalls the dialog while it is read, which a picker of last resort can live with.

The Windows test drives the real dialog: it finds the dialog the window owns and presses OK or
Cancel on it, which also shows the loop turning inside its modal loop. The portal test runs a
dbus-daemon of its own and a fake portal built from the same connection class, and checks what is
asked and what comes back, through a portal object and through an X11 window. The macOS test ends
the sheet if one appears and otherwise closes the window. The picker is tested on the null backend.

Not done: the parent named on Wayland (xdg-foreign); a dialog cancelled from code other than by
closing its window; choices (the portal's extra checkboxes and combo boxes); the browser's file
input, which yields file contents rather than paths.

## G88. A renderer that fails is made again

A GPU's driver can take away everything a program had on it: Windows resets a GPU that stopped
answering (TDR), a driver is updated, an external GPU is unplugged. Vulkan reports it as
VK_ERROR_DEVICE_LOST, WebGPU as a lost device, GL as a context that will not be made current; from
then on every call fails and the only way back is a new device and everything made from it. Before
this, `render` returning false ended drawing for the window: it stayed open, took input and showed
its last image or nothing, and the program was not told.

Now the frame loop reports `lost: <renderer>` through `on_renderer`, destroys the renderer -- the
device last, so a new one is not made beside the dead one -- and chooses again as it did at the
start, which reports the replacement. It then draws the display list as it stands without waiting
for a change, uploading the atlases whole into the new renderer. Choosing again may pick GL where it
had Vulkan, if the device cannot be made yet. The renderer is replaced at most three times with no
frame drawn between; the fourth failure stops drawing, reported as `none: ...`, rather than making
and losing a device every frame. A renderer that draws a frame starts the count again.

A shared `vulkan_device` is the program's, so vui cannot make it again: choosing again borrows the
same device, which fails again if it was lost, and after the replacements drawing stops. The
program sees `lost:` and can run its window again with a new device.

Every failure of `render` is treated as a loss, a surface that went away included, since making the
renderer again is also what recovers from that. The test hands the frame loop fake renderers that
fail after a set number of frames (`detail::set_renderer_source`), since a real device cannot be
lost on demand.

## G89. A drop event inside our own drag asks for a turn

A drag begun in a window goes to the window system at once (G72), and on Windows `SHDoDragDrop`
runs OLE's modal loop until the drop, with the event loop turning inside it on the modal timer.
That timer is set for the loop's next timeout, at most a second away. Over the program's own
windows, the one the drag began in included, OLE calls the drop target straight from that loop, on
the same thread,
and the drop event was only recorded; the program saw it at the next timer, so whatever followed
the pointer lagged, and was smooth only while something else kept the loop busy.

`drop()` now posts the wake message to the helper window when a modal loop is running, and the
turn runs from OLE's message pump, as the timer's do. It posts rather than turning there, so the
program's code does not run inside OLE's call to the drop target. A drag from another program is
untouched: there the program's own loop is running and turns after each message anyway.

## G90. Inside a modal loop, a precise timer wakes the event loop

G89 made a drop event reach the program at once, but the frame that shows it still came late. A
frame is due on the frame clock, a vio timer a refresh away, and inside a modal loop (a drag, a size
loop, a file dialog) the event loop turned for timers only on WM_TIMER. That waits at least 10 ms,
fires on the system tick, 15.6 ms by default, and comes after every other message. A 4 ms timer
fired about 12 ms late, so a frame missed its refresh and usually showed the event before the last:
62 drag events a second drew about 32 frames, with gaps up to 154 ms.

The helper is now woken by a high-resolution waitable timer (Windows 10 1803 and later), watched
from the thread pool, whose callback posts the wake message; the modal loop runs the turn from its
message pump, as before. The same 4 ms timer is now about half a millisecond late. Sleeping in the
wake handler until the frame is due would also have drawn on time, but it holds the modal loop's
input for up to a refresh each time, and timeBeginPeriod changes the tick for the whole process and
costs power. Where the timer cannot be made, WM_TIMER is still used, and an ordinary waitable timer
where a high-resolution one cannot. With nothing due, the loop still looks every 10 ms.

The test runs a modal loop as SHDoDragDrop does, from a posted message rather than from inside a
turn: a turn nested inside another turn cannot drain the queue the outer one is draining, so a
modal loop run from a coroutine measures something else.

## G91. Drag and drop: a move of files is the target's, and the rest of a review

A review of drag and drop after G89 and G90 found these, all on the Windows side but the last few.

**A move of files is done by the target.** On Windows DROPEFFECT_MOVE returned from a drop does
not mean "moved": it asks the dragging program to delete the originals, the second half of a copy.
A target that moves files itself, as Explorer does, returns something else, usually
DROPEFFECT_NONE, and writes what it did on the data object as "Performed DropEffect" and "Logical
Performed DropEffect"; calling Explorer's own folder drop target confirmed both, for a move and for
a copy. vui did neither half:

- As a source, it reported a drag by the effect SHDoDragDrop returned, so a move into Explorer
  ended as `none`, and the explorer did not refresh the folder the files had left. It now reads
  the logical effect from the data object first, then the performed one, then the returned one.
- As a target, it returned DROPEFFECT_MOVE for a move of files, which a dragging program that does
  what it is told answers by deleting them while vui's program is still moving them. A move of files
  is now the program's to do, as Explorer's are: the target writes the move on the data object and
  returns DROPEFFECT_NONE. A move of text still returns DROPEFFECT_MOVE, so the dragging program
  deletes the text it dragged, which is what a move of text means everywhere. `drop_event_t` and
  `drag_event_t::dropped` say which side finishes a move.

**A drag ends as one action.** The window system picks one action from an answer that allows
several, move before copy before link; the runtime's own drag reported the whole answer in
`dropped`. Both now go through `one_of`, which is public for a program that needs the same pick.

**A turn inside a window's own call can close it.** `run_drag` and `turn_until_drawn` turn the
event loop from inside a call on the window, and a turn may close the window, which destroys the
backend object. Both touched it afterwards. A `destroyed_watch_t` on the stack is marked by the
destructor; after the turn the code looks at it and leaves without touching anything.

**What G72 left behind.** The handoff to the window system is tried once, when the drag starts,
not at the window's edge: the session's `refused_off` and its retry are gone, as are the comments
that still spoke of the edge. The drag image is fetched from the shell once, not twice.

**Smaller.**
- `start_drag` takes `drag_data_t`, so text can be dragged as well as files; a paths overload
  stays. On Windows text goes on the data object as CF_UNICODETEXT, on an empty shell data object
  when there are no paths.
- `window_t::allow_system_drag` was a test switch on the window. It is `run_config_t::system_drag`
  now, since only the runtime has a drag of its own to keep.
- Escape cancels a drag the runtime carries: the target hears `leave`, the source `end` with
  `none`, and the press stays held without moves until it is released, which is no press. A drag
  the window system carries it cancels itself.
- The answer to a drag goes back to `none` on `leave` and `drop` in the window layer rather than in
  the Win32 backend, and `accept_drop` calls `drop_answer_changed` on the backend when the answer
  changes. Windows asks for the answer on every move and ignores it; Wayland is told only when it
  changes, and X11 asks only while the pointer moves, so their drop targets will need it.

Not tested: a real drag, which follows the real pointer (G70), so the source's reading of the
performed effect and the closed-window guard are checked only by reading. The target's answers are
tested by calling the registered drop target with shell data objects, for files and for text.

## G92. Direct3D: the shader as DXBC, and a Direct3D 11 renderer

Windows had Vulkan and the GL stopgap. A machine with no Vulkan driver (a VM, a remote session,
CI, some laptops) fell back to GL or drew nothing.

**One shader.** slangc compiles `ui.slang` to DXBC, shader model 5.0, into `ui_dxbc.h`, beside the
SPIR-V and the WGSL from the same `vui_shaders` target; fxc does the work, so only a Windows host
regenerates it. Direct3D's clip-space y points up while its framebuffer origin, which scissors and
`SV_Position` use, stays at the top left as in Vulkan. With `-DVUI_CLIP_Y_UP` the vertex entry turns
y over around a body left exactly as Vulkan compiles it; without the define not a token changes,
so the SPIR-V and the WGSL are byte for byte what they were. Turning y over reverses the winding,
so nothing culls. Metal uses the same define (G94).

**Direct3D 11** (`ui_d3d11.cpp`, `render_api_t::d3d11`) draws what the Vulkan renderer draws with
the same constants and state: one instanced quad per prim, one draw per run choosing its prims by
start instance, the run's push block in a dynamic constant buffer rewritten before each draw, the
R8 glyph atlas read with Load, the sRGB RGBA image atlas through a bilinear clamping sampler. A
flip-model swap chain cannot have sRGB buffers, so the two buffers are B8G8R8A8_UNORM drawn through
an `_SRGB` view: blending is in linear light and the shader does not encode, as with Vulkan's sRGB
swapchain. Nothing is linked (G6, G31): d3d11.dll is opened at run time, once, and never closed,
as the Vulkan loader is, and DXGI is reached through the device's adapter. A window larger than a
texture can be (16384) is drawn at that size and stretched. The device is hardware at feature level 11_0, else WARP, which `describe()`
names. On the same GPU (an RX 5700 XT) the offscreen image is Vulkan's pixel for pixel in every
test scene; WARP is within 2 of 255.

**Presenting.** One frame of latency (`SetMaximumFrameLatency(1)`) and `Present(1, 0)`: under
0.5 ms when frames come at most once a refresh, and it blocks for the rest of the refresh when
they come faster. A resize is `ResizeBuffers`, 1 to 3 ms where `vkCreateSwapchainKHR` took 8, and
the new size is presented before `render` returns, so before WM_SIZE does (G47). A failed Present
or ResizeBuffers is a lost device (G88).

**Asked for by name.** `automatic` is still Vulkan, then GL. The renderers of G92 to G94 are new,
and a renderer every Windows or macOS program draws through should have been lived with first;
putting one ahead of Vulkan is one line in `choose_renderer`, which is now an ordered list. Until
then `run_config_t::api` names one, or `VUI_RENDER_API=d3d11|d3d12|metal|vulkan|gl` in the
environment does for a program that left the choice open, so any program can be tried on any of
them without building it again. One named is tried alone.

Not done: a translucent window, which on DXGI needs a composition swap chain and DirectComposition
(and would draw in the same composition as the window's border); a lost device was not tested on a
real one.

## G93. A Direct3D 12 renderer

`render_api_t::d3d12`, `ui_d3d12.cpp`: the same pipeline again, from the same DXBC (G92). The push
block is eight root constants at b0 and the sampler is static; the atlases are uploaded through a
staging buffer per back buffer, the texture's change of state ordering the copy after the last
frame's reads. d3d12.dll and dxgi.dll are opened at run time. The device is a hardware adapter,
the fastest first where DXGI can say, else WARP. Offscreen it is Vulkan's image pixel for pixel on
the same GPU and within 2 of 255 on WARP.

**One frame queued.** DXGI queues up to three frames by default, three refreshes of latency for a
UI. The swap chain has a frame-latency waitable object with a maximum latency of one; `render`
waits on it before drawing, for 100 ms at most so that a hidden window cannot hold the loop, and
Present itself does not block. On a resize the GPU is idled, the buffers resized, and the frame at
the new size presented before `render` returns (G47). A removed device makes `render` return false
(G88).

Not done: a translucent window, as for Direct3D 11, and a device the program shares, which G31
allows for Vulkan. Direct3D 12 has one device for an adapter, so of two windows that lose it the
first to make a renderer again finds the adapter still held by the other and draws through WARP
from then on.

## G94. A Metal renderer on Apple platforms

`render_api_t::metal`, `ui_metal.mm`. On macOS the toolkit drew through MoltenVK, which has to be
installed, or else through GL, which Apple has deprecated.

**Written unseen.** It was written on Windows, where there is no macOS SDK, and read through
twice, the second time by a reviewer who had not written it, with the selectors and enums checked
against Apple's documentation. The first macOS build in CI compiled it without a warning, and its
tests, which ask for it by name, passed there on the runner's Apple Paravirtual device: the pixel
tests offscreen and a window drawing through it. The runner has no Vulkan, so the comparison with
Vulkan's image has not run anywhere yet, and it has not been seen on a real Mac's screen.

The shader is `ui.slang` again: slangc compiles it to MSL with `-DVUI_CLIP_Y_UP` (G92),
`cmake/embed_msl.cmake` commits the text as `ui_msl.h`, and Metal compiles it at run time. The
script checks the bindings the renderer relies on (the push block at buffer 0 in both stages, the
glyph atlas at texture 0, the image atlas at texture 1, the sampler at 0) and fails when slangc
moves them. slangc drops `precise` for Metal, so the header turns contraction off and the library
is compiled with safe math: the join planes (G44) depend on that arithmetic.

It draws what Vulkan draws, the same way: sRGB targets, premultiplied blending, the same atlas
formats and sampler, one instanced draw per run with the run's constants set inline. The atlases
are private textures written by a blit at the start of each frame's command buffer, which is
committed even when no drawable comes, so a dirty rectangle is never lost. Up to three frames are
in flight, each with its own buffers. A command buffer that fails with DeviceRemoved makes
`render` return false (G88). `render_offscreen_metal` draws through the same pipeline for the
pixel tests, which compare it with Vulkan's image where MoltenVK is there too.

## G95. Drag and drop: samples, a real drag, and an answer given inside OLE's call

Two samples show what drag and drop does. `vui_ui_dragdrop` is the toolkit's: chips and zones for
copy, move and link, a zone that goes by the keys, one nested in another, one that refuses on its
right half, a list reordered by dragging, files out and in, text out and in, a scrolled tray, and
a log of every event with a marker drawn under the drag. `vui_drop_echo` is the window layer's and
prints each event. `vui_ui_dragdrop --ui-test` drives the sample through the window's input with
the runtime carrying the drag, and ctest runs it. `--real-drag-test` is not in ctest: it moves the
real pointer with SendInput between the sample's two windows, through OLE, which G91 could not
do. It found what reading had not.

**The answer was one event late.** OLE takes the answer to a drag event from the call that reports
it, and drops with the last answer it got. The window layer returned the answer as it stood and
told the program afterwards, and the program answers a turn or two after it is told: the event
wakes the pointer loop, the toolkit finds the view, the view's behaviour answers. So every answer
was the one to the event before, the cursor was an event behind, and a drop let go just after
arriving on a target was refused: 3 of 4 real drags let go 5 ms after arriving. `DragEnter` and
`DragOver` now tell the program first and turn the loop, inside OLE's call, until it has nothing
ready, eight turns at most, and return the answer to this event. The program's code so runs
inside OLE's call, as it already ran inside the drag's modal loop and inside a size loop (G47).
G89 would not have it there and posted a wake instead; a real drag showed what that cost. A drag
from another program is answered the same way, which holding our own drag's drop back, the first
fix tried, could not do. The toolkit also reports an answer when the behaviour gives it, not at
the next frame. The turns run only when OLE's call came through the message pump, as a drag's
calls do; made from inside a turn of the loop (a coroutine that pumps messages itself, or a test)
the call answers as before, an event late, since a nested turn there cannot run the program. Run
between two processes with the real pointer, text and then a file from one `vui_drop_echo` onto
another, let go 10 ms after jumping onto the target: five drops of five taken, the source told
copy each time. Should a drag from some other program arrive as an input-synchronous call, the
program could not call out of its process over COM during those turns; drawing does not.

**The cursor says what a drop would do.** In a drag of our own the cursor was an arrow, or a
barred circle where nothing took the drop, so a drag of text, which has no picture, never said
whether a drop would copy, move or link. Where the target does not draw the shell's picture and
words, the source leaves the cursor to OLE: the arrow with a plus for a copy, with a bent arrow
for a link. This is from vrakrav's `workprint` branch. The same branch drew a drag's frame inside
OLE's call by sleeping until the clock's tick, with the timer resolution raised to 1 ms for the
drag; with G96 the frame is due at once and the answer's turns draw it, so nothing sleeps and
the resolution stays as it is.

**A drop is the action the dragging side was told.** OLE's Drop is answered from the answer given
before it. The toolkit reported `over` with the drop's own keys and then looked the answer up
again, so a key let go with the button made the target move what the source had been told was a
copy. `drop_event_t` carries `action`, the one action the source was told, and the toolkit
delivers the drop to the target that answered, as that action.

**The start of a drag.** A drag of a file began 124 ms after it was asked for: 54 ms for the
shell's data object and 69 ms for the picture. The picture is now a thumbnail the shell already
has or else the icon, about 30 ms; making a thumbnail could take a second. OLE takes another 30
to 60 ms before it first asks, and the first drag in a process waits about 0.7 s for the shell to
load. A drag let go before OLE's loop begins is lost; that is still so.

**A popup.** A drag over a popup no longer reaches a drop target the popup covers, and a press
or a mouse button on a popup's plain part no longer goes through it: it used to dismiss the popup
or land on what lay under. The floor is the popup's rectangle (`popup_floor`) for every hit test;
it was set only where a pressable of the popup was under the pointer, which most of a popup is
not.

Not done, and found by the samples:
- X11, Wayland, macOS and the web have no drag and drop with other programs at all: nothing can be
  dropped in from a file manager. The runtime carries a drag inside one window there.
- `drag_data_t` is paths and text. A program's own object cannot be dragged (the sample keeps it
  to one side), there are no formats of the program's own, and no drag picture can be given: files
  get the shell's, text none.
- Nothing tells the views that a drag has begun, so possible targets cannot be marked before the
  drag is over them.
- Windows' convention for the keys (Ctrl copies, Shift moves) is left to each target; an answer of
  copy and move is a move.
- The real drag test needs the desktop to itself: a key it presses goes to whatever has the
  keyboard, and once in seven runs Ctrl did not reach the drag.

## G96. Frames on time on Windows: the host wait, the first frame after a pause, the present queue

A repaint on Windows came late, and in a run of frames an older frame could be on screen where the
new one belonged. Measured from a click to the frame that shows it, on a real window with drawing
off: 15.8 ms at the median and 31.9 ms at worst. Three things made it so, and it is 1.0 ms and
1.7 ms without them.

**The host wait slept on the system tick.** Outside a modal loop the loop waits in
`MsgWaitForMultipleObjectsEx` with its timeout in milliseconds, and Windows ends such a wait on its
timer tick, 15.6 ms apart unless the process raises the resolution. A timer due in 4 ms fired
11.4 ms late at the median. The frame clock's ticks, a refresh apart on paper, so came 15.6 or
31.2 ms apart: one refresh got two frames and the next none. The wait now ends on a
high-resolution waitable timer, as the modal loop's does (G90), and the same timer is 0.5 ms late.
Raising the process's timer resolution instead would cost power for as long as it ran.

**The first frame after a pause waited for a grid.** The clock fired on multiples of the interval
on the loop's own clock so that windows tick together (G14). That grid is not the display's, so the
wait bought nothing and cost half a refresh on average on everything the user did. A frame is now
due at once when the last one is more than an interval back, and an interval after the last
otherwise. Windows that start in the same turn still tick together; the rest of G14's alignment is
given up. This is the clock X11, macOS and the null backend share, so they gain the same.
It is also what G89 and G90 left of a drag's lateness: inside the drag's modal loop the event came
on time and the timer was on time, and the timer was set for the grid. From OLE's DragOver to the
frame that shows it was 10.4 ms at the median and 16.7 ms at worst, and is 1.3 ms.

**FIFO is a queue.** Of two frames presented between the same two refreshes the newer waits a
refresh behind the older, and every frame after it stays that refresh late until drawing pauses:
the old frame shows, then the new. Frames are paced by the window layer, so nothing needs the queue
to hold them back. The Vulkan renderer asks for a mailbox where there is one, in which the newest
frame replaces the one waiting. On Windows only so far, the one place it has been tried;
`VUI_VULKAN_PRESENT=fifo|mailbox|immediate` picks the mode, for comparing them by eye.

**The interval is the window's monitor's.** It was the primary monitor's refresh, read once. A
window on a slower monitor drew frames nobody saw and one on a faster monitor too few. It follows
the monitor the window is on, and a change of display mode.

Not measured: what is on screen. Every number here is from the loop: when a timer fired, when the
frame was laid out. What the compositor adds after the present is not in them, and no present mode
has been compared by eye. Not done: timing frames to the compositor's own clock
(`DCompositionWaitForCompositorClock`, or `DwmFlush` on a thread). A frame is still presented at
whatever phase of the refresh its first one began at, so up to a refresh of that is left. The
interval is the display mode's rate in whole hertz, so a 59.94 Hz mode is paced at 59 and about
one refresh a second gets no new frame; `QueryDisplayConfig` has the exact rate.

## G97. On macOS a thread watches the loop's kqueue while the run loop waits

From vrakrav's `workprint` branch. Work posted to vio's loop from another thread is signalled on
its kqueue, which the run loop watches through a CFFileDescriptor. While the loop waits in
`nextEventMatchingMask` that callback does not come, so the posted work, and the frame it asked
for, waited for the next input event or timer: a window changed 30 times a second from another
thread drew once in four seconds. A thread now watches the kqueue while the loop waits and posts
the loop's wake event when it becomes readable, once for each wait, as the forwarder thread does
for the completion port on Windows (G15). Not run here, where there is no Mac: it builds and the
tests pass in macOS CI, and what it fixes is as its author saw it.

## G98. A program lends its Direct3D 11 or Metal device

Workprint composites video with Direct3D 11 and Metal code of its own, and the toolkit made a
device of its own beside it, so nothing of the program's could live on the device the window is
drawn with. Only a Vulkan device could be lent (G31). `run_config_t::d3d11_device` and
`metal_device` lend the program's, and with `api` left at automatic the renderer is then that
API's.

**Direct3D 11.** The renderer makes its swap chain, from the factory of the device's own adapter,
and its pipeline and buffers on the lent device, and releases only those. It draws through the
device's immediate context from the loop thread and leaves that context's state as it last set
it: the program must not use the immediate context from another thread while the loop draws, and
sets its own state when it draws. On a resize and at its end the renderer unbinds its render
target rather than clearing the whole context, and it leaves the device's frame latency to the
program. `describe()` says the device is the program's.

**Metal.** The renderer uses the lent `id<MTLDevice>` and makes its own command queue on it.

Tested on Windows: a window draws on a device the test made, the device's reference count is
above the test's own while it draws and back when the window is gone, and the device still makes
a texture afterwards. Metal's test runs only in macOS CI.

Not done then: Direct3D 12, which lends a device and its queue (G108), and the part that makes
lending useful for video, a view that shows a texture of the program's (G107). A lent device that
is lost cannot be made again by the renderer (G88).

## G99. Direct3D 11 first on Windows, the keys' convention, and the display's exact refresh

**Direct3D 11 is what `automatic` picks on Windows**, then Vulkan, then GL. It is there on every
Windows, in software (WARP) where there is no driver, so a VM or a remote session no longer falls
to the GL stopgap; its picture is Vulkan's pixel for pixel (G92), a resize costs a third of the
time, and the program can lend it its device (G98). A program that lends a Vulkan device still
gets Vulkan. Direct3D 12 and Metal stay asked for by name: Metal has run only on CI's paravirtual
device, never on a real Mac's screen. `VUI_RENDER_API=vulkan` gives the old behaviour to compare.

**`by_keys(allowed, modifiers)`** is the answer Windows' own drop targets give: Ctrl copies, Shift
moves, Ctrl with Shift, or Alt, links, and with no key the first of move, copy and link the drag
allows. A key that asks for what the drag does not allow gets `none`. Each target wrote this
itself (G95); `accept_drop(by_keys(drop.allowed, drop.modifiers))` is now the one line.

**The frame interval is the display's exact refresh**, the ratio `QueryDisplayConfig` has for the
path that shows the window's monitor, where it was the mode's rate in whole hertz (G96): a
59.94 Hz mode was paced at 59. Where the path is not found, the whole-hertz rate as before. On the
display this was written on both give 16,666,666 ns, so the lookup was not seen to differ.

Not done of the same list: a drag's own picture (its own object came with G100), and drag and
drop with other programs on X11, Wayland and macOS (G95).

## G100. A drag carries the program's own object

`drag_data_t::object` is a `std::any`: what the program drags when it is neither a file nor text,
a row of its list, a chip, a clip. A drop target in the same program gets it back with
`std::any_cast`, from the first `enter`, so it can answer by what is dragged. It does not leave
the process: another program sees the paths and the text and nothing else, and a drag of an
object alone offers other programs nothing.

A drag the runtime carries hands the same data on, so the object was there once the field was. A
drag OLE carries is read back off the data object by the window it is dropped on, which would
lose it, so while a drag this thread started lasts its own windows are handed the data it was
started with.

Tested for a drag the runtime carries. The OLE path was run only for what it must not break: the
real drag test passes, and no test of it reads the object back yet. Not done: a picture of the
program's own for the drag.

## G101. A drag offers formats of the program's own, by name

A drag between two programs could carry files and text and nothing else, though every window
system lets a drag offer any data under a name. `drag_data_t::formats` is that: bytes under names
the program chooses, MIME types by convention, offered beside the files and the text. A program
that knows a name takes the bytes; the others never see them. Text of other kinds, HTML or rich
text, is such a format beside the plain `text`.

A window says which names it wants read from a drag another program brings
(`window_t::drop_formats`), and only those are read, from the first `enter`: a drag from the file
manager offers a dozen formats of the shell's, some large, and reading them all on every drag
would cost what nobody asked for. A drag from this program arrives with everything it was started
with (G100).

On Windows a name is a registered clipboard format and the bytes a global block, whose length is
the block's. Run between two processes with the real pointer: `vui_drop_echo` offers
`application/x-vui-drop-echo` and another `vui_drop_echo` reads back its five bytes.

Not done: the names other programs use for the common kinds (Windows calls HTML `HTML Format`
and wraps it in a header), which a program must write itself for now; and no other window system
has drag and drop with other programs yet (G95), where these names are MIME types as they stand.
What a drag offers, and a view's own say in what is read, came with G102; macOS with G103, X11
and Wayland with G104 and G105.

## G102. A view names the formats it takes, and a drag says what it offers

Different views in one window take different things: one a clip of the program's own, the next
only files, a third HTML. Two things were missing for that (G101): the names were asked for by the
window, which a view had to reach, and a view could not see what a drag offered beyond what had
been read.

**`pressable_t::take_formats(names)`.** A view says once which formats it takes. The window
reads, from a drag another program brings, the formats named by the views that are shown and
listen for drops, each name once; the runtime keeps the window's list after every layout, and no
frame looks for names until some view has given some. The window's list is then the toolkit's:
a program that also calls `window_t::drop_formats` itself is overwritten.

**`drag_data_t::offered` and `offers(name)`.** A drag from another program lists every name it
offers, read or not: a registered format's own name on Windows, and `text/plain` and
`text/uri-list` for text and files, which is what they are called where names are MIME types. A
drag of the program's own offers what it carries. A view answers by them, so it can refuse
without the bytes: `accept_drop(drop.data->offers("text/html") ? copy : none)`.

Every view still gets the whole of what was read, not only its own formats, and the bytes are
read on `enter` for the window, not when a view asks. Tested with a shell data object carrying a
registered format: the view's answer is what `DragEnter` returns, copy with the format and none
without it.

## G103. Metal first on macOS, and drag and drop with other programs through AppKit

**Metal is what `automatic` picks on macOS**, then Vulkan, then GL, as Direct3D 11 is on Windows
(G99). Vulkan on a Mac is MoltenVK, which few have installed, so the order fell to the GL stopgap,
and the explorer showed boxes and no text. Metal was first seen on a real Mac's screen here (an
M3): the picture read back from the window server is right, text, rounded corners and colour, and
a test now checks it so. A program that lends a Vulkan device still gets Vulkan. Not done: the
comparison with Vulkan's image, which needs MoltenVK and the Vulkan loader installed.

**During a live resize the drawable is presented inside the Core Animation transaction**
(`presentsWithTransaction`), once the GPU has the frame scheduled. Presented on its own it shows
up a refresh away from the window's new frame, and the picture is stretched or cut against it. A
test drives a live resize with events posted to the application's own queue and checks frames are
drawn during it and the screen shows the new size after it.

**Drag and drop with other programs on macOS.** The view is an `NSDraggingDestination` and an
`NSDraggingSource`; `start_drag` begins a dragging session from the last press or drag of the
left button. What Windows taught (NEXT.md) held:

- AppKit takes the answer to `draggingEntered:` and `draggingUpdated:` from the call, as OLE does
  (G95), and makes those calls from inside the run loop: in the loop's wait, or while `dispatch()`
  pumps events. The loop turns there until the program has answered, as the Win32 drop target
  does, and `dispatch()` pumps no events while it does, so no second drag call comes inside the
  first. Without the turns the answer to entering was none, and the drop was refused.
- A drop does the operation last answered, which AppKit has already told the dragging side.
- A move of files is the target's: the Finder moves what is dragged to it itself and reports Move,
  and does not delete what it drags into a program that answered Move. Dropped on the Trash the
  operation is Delete, reported as a move. A move allows Generic too, which is the Finder's move.
- Names map straight across, but a pasteboard type must be a UTI: `NSPasteboard` refuses any
  other string. A name with a slash is a MIME type and goes by the UTI that declares it
  (`text/html` is `public.html`) or, where none does, by the dynamic UTI that carries it and gives
  it back. A drag says it offers both a type's MIME type and its UTI; text is `text/plain` and
  files `text/uri-list`.
- AppKit delivers a drag only to a view registered for a type it offers, so the window registers
  the file URL, text and every name the views take (`window_backend_t::drop_formats_changed`).
  A drag that carries the program's object also carries a marker type every window is registered
  for, so the program's own windows get its own drags whatever else they offer.
- The data is there at `enter`, from the pasteboard; a drag of this program's own hands over what
  it was started with, object included (G100).
- The session takes the button's release, so once it has said how it ended the window is told the
  button is up, as on Windows. A file is drawn as the Finder's icon for it; text as its first line
  on a plate.

Tested by calling the view's destination methods from the main queue, which AppKit serves from
the loop's wait as it does a drag, with a pasteboard of the test's own: the answer is the
answer to entering, a format a view names is read under its UTI and one it does not is refused.
A real drag through the window server runs by hand (`VUI_REAL_DRAG=1`): begun from a posted
press, the session finds the button up and drops at once under the real pointer, on a window of
the test's own put there, with the object and the format's bytes. A drag into another process
cannot be driven that way, since the other process is told of the drag asynchronously and the
drop comes first, so `vui_drop_echo` between two processes and against the Finder is checked by
hand.

## G104. Drag and drop with other programs on X11: XDND

X11 had no drag and drop with other programs (G95). It now speaks XDND version 5 both ways, in
`src/backend_x11.cpp`; what it shares with Wayland (G105) is in `src/drag_linux.h`: the names,
`text/uri-list` to paths and back, which formats to read, and the action to propose.

**As a target.** A window sets `XdndAware`. On `XdndEnter` it reads what the program wants before
it reports anything: `text/uri-list`, the first text name offered, and each format a view asked
for (G102) that the drag offers; every name goes in `drag_data_t::offered`. So `enter` carries
the data, as on Windows. Qt serves a conversion before the drop only when its time is
`CurrentTime`, so that is what is asked; each read goes to the next of eight properties, so a
late answer to an old read cannot be taken for a new one, and INCR is read for large data. A
source that does not answer in 500 ms gets its `enter` reported without that data, and the read
is tried again at the drop with the drop's time. `allowed` is the source's `XdndActionList` when
it has one, else what it proposes and copy. Modifiers and the position come from `XQueryPointer`.

**The answer is the answer to this event**, as G95 found it must be. `XdndStatus` is not sent
from the handler: the display's `flush` sends it once the loop has nothing ready
(`vio::loop_next_timeout`), eight turns at most, so the program has answered; and
`drop_answer_changed` sends another when the answer changes later. It tells the action the source
proposed when the answer has it, else the first of copy, move, link the answer has. The drop does
the action last told (`drop_event_t::action`); a drop that was told none is a `leave`, and
`XdndFinished` says so.

**As a source.** `start_drag` wants the left button held on that window, as Wayland and OLE do;
without one it returns false and the toolkit carries the drag. It grabs the pointer and the
keyboard, owns `XdndSelection`, and sets `XdndTypeList` and `XdndActionList`. The window under the
pointer is found from the root down, by `XdndAware` or `XdndProxy`. A position is not sent while
the last waits for its `XdndStatus`; a release that comes first waits for the status up to a
second, then for `XdndFinished` up to ten, longer while data is still being served. Escape ends
the drag with none. A window of this display gets the `drag_data_t` the drag was started with,
object included (G100). When it ends the window hears `drag_end_event_t` and then a left button
up, as on Windows.

**Copy unless the keys say otherwise.** `one_of` puts move first, as Windows does. Here a drag
with no key held proposes copy, then move, then link; Shift, Control and both ask as `by_keys`
does. Qt and GTK do the
same, and KWin's bridge between X11 and Wayland programs refuses a drag whose proposal the target
has not got: with move proposed first, a drag from an X11 `vui_drop_echo` to a Wayland one that
takes copy was refused every time.

**A move of files is reported as a move.** Dolphin and Nautilus, as targets, move the files
themselves and say move; as sources they delete nothing. So the target moves, as on Windows
(G91), and nothing is hidden from the program: it must not delete files it dragged out. Data that
is not files follows GTK: after a move the target converts `DELETE`, and the source is told move.

Tested with a raw Xlib client as the other side (`test/test_x11.cpp`: a drag in, a move and a
refusal, a drag out with every message checked, 700,000 bytes between two displays through INCR,
and a drag onto its own window), and with the real pointer through XTEST in a nested KWin:
`vui_drop_echo` to `vui_drop_echo`, and a file each way with Dolphin and with Nautilus, as X11
programs and through KWin's bridge as Wayland ones. A drop let go 10 ms after jumping onto the
target was taken.

Not done: a picture under the pointer (the cursor shows the action), shaped windows (the lookup
goes by the window's box), and XDND below version 3. Under Xwayland, KWin takes Escape itself
during a drag and the X11 program never sees it, and a drag from a Wayland program reaches an X11
one with copy as its only action; both are KWin's.

## G105. Drag and drop with other programs on Wayland: wl_data_device

Wayland bound `wl_data_device` for the clipboard and destroyed a drag's offer. It now keeps it,
and starts drags, in `src/backend_wayland.cpp`, with `wl_data_device_manager` version 3; below
that there is neither.

**As a target.** On `enter` the same things are read as on X11 (G104), each through a pipe, and
`enter` is reported when they have arrived and the offer's `source_actions` is known; after 500
ms it is reported with what came, and a drop waits for the rest. `drop_answer_changed` sends
`accept` and `set_actions`, with copy before move as the preferred action. The compositor picks
the action and says so in the offer's `action` event; that is `drop_event_t::action`, and
`finish` follows the drop. Modifiers are the keyboard's, as the seat last gave them.

**Only our end of a pipe is non-blocking.** The pipe handed to the dragging program was made
non-blocking at both ends, the clipboard's too, so a program that just writes stopped at the 64 KB
a pipe holds. The test compositor writes that way, and found it.

**As a source.** `start_drag` needs the serial of a held press on that window and returns false
without one. The source offers each name; `send` is answered by a writer that waits for the pipe
without blocking the loop. `dnd_finished` ends the drag with the action last told, `cancelled`
with none, and a button release that arrives while a drag is thought to be running means the
compositor never started it. The cursor follows the source's `action` event. A window of this
display gets the original `drag_data_t` (G100) and nothing is read back.

**There is no link.** Wayland has copy, move and ask. A link is not offered to other programs and
not taken from them. Between windows of one display it still works: the compositor is told an
action the drag has, and the window is told link. A drag that carries only an object, or allows
only link, offers `application/x-vui-object` with no bytes, so there is something to accept.

Tested with a compositor of its own in the tests (`test/wayland_mock.cpp`, libwayland-server on a
thread, reached through `WAYLAND_SOCKET`), which is the other program and the pointer: a drag in
with 300,000 bytes, a drag out with 700,000, and a drag onto its own window. No real compositor
is needed, so the cases run wherever the tests are built with wayland-server. And with the real
pointer in the nested KWin of G104: between two `vui_drop_echo`, to and from X11 ones, and a file
each way with Dolphin and Nautilus. Escape and a drop on the desktop end with none.

Not done: the drag's icon surface, which is where a picture would go, and a run with a real
pointer on weston, whose headless backend takes no input.

## G106. GL draws what Vulkan draws

The GL renderer was G23's stopgap: a scissored clear per prim, so square corners, no borders, no
shadows and no text. On a Mac without MoltenVK it was what `automatic` fell to, and the explorer
showed boxes and no words. Asked to fix it or take GL out, it is fixed: `src/ui_gl.cpp` runs the
same shader as the other renderers, as GLSL 4.10 core, which every desktop driver has and macOS
has no more than.

slangc writes GLSL only for Vulkan (4.50 and 4.60: a push-constant block, separate textures and a
sampler, gl_VertexIndex less the base vertex). `cmake/embed_glsl.cmake` makes that GL 4.1, as
`embed_msl.cmake` and `embed_wgsl.cmake` do for theirs, and fails loudly where slangc stops
writing what it rewrites: the push block becomes a std140 uniform block of the same 32 bytes, the
atlases combined `sampler2D`s whose units the renderer sets, gl_FragCoord counts from the top left
(`origin_upper_left`), a varying's layout comes before `flat`, and the vertex stage's outputs take
the fragment stage's names, since macOS's GL links varyings by name and not by location.

GL 4.1 has no base instance, so each run points the attributes at its first prim. Each run's
constants are a slice of one uniform buffer. The frame is drawn into an sRGB texture with
`GL_FRAMEBUFFER_SRGB` on, so blending happens in linear space as on the other APIs, and blitted to
the window as it stands, whatever the window's own framebuffer does about encoding.

Tested on the M3: the GL image of every Metal offscreen scene (shapes and shadows, clips, glyph
coverage with a dirty rectangle, images) is Metal's to the byte, a GL window shows text and boxes
on the screen read back from the window server, and a test beside the Vulkan pipeline test
compares GL with Vulkan where both are (Linux CI) and skips where there is no GL 4.1. Not run on
Linux or Windows by hand.

**No corner outside the target.** macOS CI has no GPU and draws GL with Apple's software
renderer, and there the clip scene differed from Metal's in 1490 channels: 745 pixels, which is
to the pixel one of the two triangles of the quad inside the clip, less the diagonal. The quad
was a box filling the target, so a pixel larger than it on every side, and each triangle had all
three corners outside: the triangle the driver had to clip was gone. Read off the count, not
seen. The GL vertex stage now keeps every corner inside the target (`VUI_QUADS_IN_TARGET`, set
for the GLSL only): every quad but a segment's is an upright rectangle and nothing is
interpolated across a prim, so the pixels are the same and no driver is asked to clip one. A
segment's quad is turned and stays as it was. The other shaders are unchanged; Metal's differs
in its `#line` numbers.

**GL on Windows** did not start on a Radeon: the pixel format was asked for with
`WGL_FRAMEBUFFER_SRGB_CAPABLE` 0, which is matched exactly and so refused every format that can
encode, there every accelerated one. It is asked for only when wanted. With it GL draws the
examples on Windows, the two `gl:` tests agree with Vulkan to the channel, and the explorer's UI
test passes through GL.

## G107. A view shows a texture of the program's own

A program could lend its device (G31, G98) and still not put its picture in the UI, which is
what Workprint needs for the frame it composites. `ui::texture_t` is that view: a node, sized in
layout like an image, that shows a texture the program made on the device it lent.

**What the program hands over.** A `native_texture_t`: which renderer can read it, and the
graphics API's own object as a pointer, so the header needs none of their headers. One function
per API makes it and looks at the object once:

| | the object | made by |
|---|---|---|
| Direct3D 11 | `ID3D11ShaderResourceView *` of a 2D texture | `d3d11_texture` |
| Direct3D 12 | `ID3D12Resource *`, a 2D texture | `d3d12_texture` |
| Metal | `id<MTLTexture>` | `metal_texture` |
| Vulkan | `VkImageView` and its `VkFormat` | `vulkan_texture` |
| GL (G109) | the name of a `GL_TEXTURE_2D` and its internal format | `gl_texture` |

It is tagged with its API because a renderer can be replaced by another API's (G88, the
environment's `VUI_RENDER_API`), and a pointer read as the wrong API's object would be a crash.
A renderer draws only its own API's textures, only on the lent device where it can tell (Direct3D
and Metal ask the object for its device; Vulkan cannot, so there it is any view while the device
is lent), and nothing where it cannot. A view of the wrong kind (a texture array, a multisampled
one, one a shader may not read, one of integers or depth, which the shader's float sampler
cannot read) is refused when the `native_texture_t` is made: it is empty and shows nothing.

**How it is read.** Two things a texture does not say for itself:

- *Alpha* (`texture_alpha_t`): `opaque`, the default, ignores it, which is right for a video
  frame whose alpha holds nothing; `premultiplied` is what a compositor's own target holds;
  `straight` is what an `image_t` has.
- *Encoding* (`encoded`): whether a sample is still sRGB-encoded. The toolkit blends in linear
  light (G27), so a plain UNORM texture holding a picture for the screen, which is what nearly
  every video target is, must be decoded after sampling, while an sRGB format is decoded by the
  sampler and a float one is taken to hold linear light. The functions above set it from the
  format, so the common cases are right without the program saying anything, and it is a plain
  member the program can change. Vulkan cannot ask a view its format, which is why
  `vulkan_texture` takes it.

`source` shows a part of the texture, in texture coordinates so the program need not say how
large it is; a negative height turns it over, for a target drawn bottom up. `radius` and
`opacity` are an image's. Filtering is bilinear from the first level: a program that shows a
picture much smaller than it is draws it smaller.

**In the display list.** A texture is bound for a draw, so it cannot be one prim among others
in a run. A texture prim (kind 7) is a segment of its own in its chunk and so a run of its own,
and the run names an entry of `display_list_t::textures`. Painter's order holds: what was before
it is in the run before. A clipping box, a scaled mount and a popup over it work as for anything
else, since they are the run's. The shader samples it where the image atlas is bound (binding
1), so no renderer got a second pipeline: kind 7 is kind 5's vertex code, and a fragment branch
that reads in texture coordinates, kept half a texel inside the part shown. Each renderer swaps
that one binding for the run's draw and puts the atlas back: a slot on Direct3D 11 and Metal, a
descriptor set per distinct view on Vulkan, a two-descriptor table on Direct3D 12.

**Who keeps it alive.** `native_texture_t::keep`, a shared pointer. The functions put a counted
reference to the object there (a COM reference, a Metal retain). The node, the chunk it was
flattened into and the frame's display list hold it for as long as a frame names the texture,
and a renderer whose API does not hold what a queued frame uses (Direct3D 12, Vulkan) holds it
until that frame's fence. So a program that replaces its texture, at a resize say, lets go of
the old one at once and need not ask what is still shown. A chunk that is out of view is not
flattened again when its view changes, so it lets go of what it kept when it is passed over.
Vulkan counts nothing: the program destroys the view itself once nothing shows it, or puts an
owner in `keep` whose end does.

**When it is drawn.** The texture is read when a frame is drawn, and a frame is drawn when the
component is woken. A program draws into its texture from a behaviour, on the loop thread, and
the resume shows it: no new node is needed for a new picture in the same texture.

**From another thread.** A video program decodes and composites on threads of its own, and
Direct3D 11 has one immediate context, whose state a frame sets call by call. Direct3D's own
answer is the device's multithread lock: when the lent device is multithread-protected
(`ID3D11Multithread`), the renderer holds that lock for each frame it draws and for the
unbinding at a resize and at its end, and a program that brackets its own drawing with `Enter`
and `Leave`, setting its state each time, takes turns with it from any thread. Asked each
frame, so protection may be turned on after lending. On the other APIs the program orders its
own work: Direct3D 12 and Vulkan by submitting to the lent queue, Metal by committing first.

**At the size it is shown.** `pressable_t::laid_out()` times `scope_t::scale()` is the box's
size in pixels (`bounds()` is only the part a clipping box around it leaves, and would make the
picture shrink as it scrolls out). A behaviour could read it but not hear of a change, so a
paused picture stayed at its old size, stretched, until something else woke it. `bounds_event_t`
is sent to a pressable's subscribers when the box that shows it moved or changed size, after
the layout that placed it, and when the window's scale changed, which changes every box's size
in pixels and none in layout. The box itself must not take its size from what is in it, or it
never shrinks: a clipping box with a size of its own, however small, grown by its parent.

**Per renderer.**

- *Direct3D 11.* The view is bound at slot 1 for its draw and the atlas put back straight
  after, so the program's view is bound nowhere when the frame is done and the program can bind
  the texture as a target again without Direct3D first taking it out of a slot. The program in
  turn leaves it bound for writing nowhere, an unordered access view included: Direct3D reads a
  texture that is bound for writing as empty.
- *Metal.* `setFragmentTexture:atIndex:1` for the draw. The command buffer retains it. The
  renderer has a command queue of its own, so the program commits what drew the texture before
  the frame; whether Metal orders the two queues by itself was not checked.
- *Vulkan.* A group of descriptor sets per frame in flight, touched only while that slot is
  recorded, which is after its fence: each frame writes the sets it uses afresh, glyph atlas
  included, so they follow the atlas when it is made again. One set per distinct view in a frame;
  the pools double when a frame shows more than there are sets. The image is in
  `SHADER_READ_ONLY_OPTIMAL` and what the program drew was submitted to the lent queue first:
  the program's to see to.
- *Direct3D 12.* After the two atlas descriptors, each frame slot has a region of tables in the
  shader-visible heap, written only while that slot is recorded. The heap doubles, the GPU idled
  first, when a frame shows more textures than it has tables. The resource is in a state that
  includes `PIXEL_SHADER_RESOURCE`; the renderer adds no barrier. Typeless 8- and 10-bit formats
  are read as UNORM.
- *GL* draws one made in the context the program lent (G109), and nothing in a context of its
  own. *WebGPU* draws one made on the device the program lent (G125), and nothing otherwise.

**The example.** `vui_ui_texture` (Windows) makes a Direct3D 11 device, lends it, and draws a
moving picture with its own shader into a texture, at the size its box has in pixels, playing or
paused; widgets sit around it and a caption over it.

Tested with a device the test owns, offscreen, on Direct3D 11, Direct3D 12 and Vulkan: each
texel where it alone reaches, in a UNORM format and in an sRGB one; the three alpha modes
against values worked out in linear light; a part, turned over, rounded, faded, clipped and
scaled; in order among other runs, with the atlas back after; nothing for another API's
texture, another device's, or a device of the renderer's own. Direct3D 11 runs with the debug
layer where it is installed and the layer says nothing. On Direct3D 11 and on Vulkan a window on
a lent device shows a node through the whole path, its texture swapped part way, the same list
read back through the offscreen pipeline, and the first texture let go of a frame or two later;
on Direct3D 12 a window shows one for some frames and gives it back. With a second thread that
does nothing but bind its target, clear it and unbind, 200,000 times while 25 frames are drawn,
every frame is whole inside the lock; without the lock 22 of 25 were missing their boxes. The
toolkit's side (the run of its own, clip, scale, an inlined child, `keep`, a chunk out of view,
`bounds_event_t` for a box and for a scale) is tested with no renderer, on every platform.
Metal's code and tests were written without a compiler at hand, and read by a second pair of
eyes that found nothing that should not compile: macOS CI is their first build.

Not done: a callback that lets the program draw straight into the window's frame, which would
save the copy but hand the program the renderer's state, target and render pass to respect; a
nearest filter and mip levels; high dynamic range (a float texture's values above 1 are cut); a
texture drawn on another queue or thread with the renderer waiting for it, where the APIs give
no ordering for free; and an example for Metal and for Vulkan.

## G108. A program lends its Direct3D 12 device

Direct3D 12 was the one renderer a program's device could not be lent to (G98), and so the one
on which G107's view had nothing to show. `run_config_t::d3d12_device` lends an `ID3D12Device`
and a direct `ID3D12CommandQueue` on it, and with `api` left at automatic the renderer is then
Direct3D 12.

The queue is lent with the device because ordering in Direct3D 12 is a queue's: the renderer
makes its swap chain on the program's queue and submits its frames to it, so whatever the
program submitted before a frame, a draw into a texture the frame shows and the barrier after
it, runs before it. Work on another queue has no such order, and nothing is offered for it yet.

The renderer makes its own fence, allocators, command list, heaps and buffers and releases only
those. It waits for the queue on a resize and at its end, which waits for the program's work on
it too. A null device or queue, a queue that is not direct or is not the device's, and a device
below feature level 11_0 are refused with the reason. The debug layer is the program's to turn
on, before it makes its device: turned on afterwards it removes the device. With
`VUI_D3D12_DEBUG=1` the renderer prints what the program's layer says.

One thing Direct3D 12 does that the others do not: it hands a process the same device for the
same adapter. A program that lends nothing but makes a texture on the adapter the renderer
picked has made it on the renderer's device, and it is drawn, on the renderer's own queue and
so in no order with the program's. Lend the device.

Tested: a window draws on a device and queue the test made and gives them back, their
reference counts where they were; a null queue and a copy queue are refused.

## G109. A program lends its GL context

A program that draws with GL could not put its picture in the UI: G107's view reads a texture on
a lent device, and GL has no device. What it has is the context, and a texture's name means
something only in the context that made it. `run_config_t::gl_context` lends the program's
`gl_context_t`, made on the window that runs, and with `api` left at automatic the renderer is
then GL, on Windows and macOS too. dewfall's viewer is why: its scene is drawn by GL code, and
its controls belong in the same window.

**The context itself, not one that shares with it.** The renderer makes no context and draws
with the program's. A second context sharing objects with the first would keep the two states
apart, but each window system shares its own way (an attribute to WGL, an argument to EGL and
GLX, an `NSOpenGLContext` initialiser), a change to a shared object reaches the other context
only after a flush and a bind, and two contexts on one window is one more thing for a driver to
get wrong. One context needs nothing from the four backends. What it costs is state.

**State.** The renderer takes nothing about a context's state for granted, lent or its own.
Every frame sets what it depends on: its framebuffer, viewport, program, vertex array, buffers
and textures, blending, sRGB encoding; the depth, stencil, scissor and cull tests and rasteriser
discard off; every colour channel written; polygons filled; no sampler object over its two
units; no pixel unpack buffer, and no rows or pixels skipped in an upload. It leaves all of it
as it set it, with framebuffer 0 bound and the context current. That is a lent Direct3D 11
device's contract (G98): the program sets its own state each time it draws. An error the
program left unread is read and dropped before the pipeline is made, or it would be taken for
the pipeline's.

**Who presents.** The renderer. It draws the frame into its own texture (G106), copies that to
framebuffer 0 and swaps, at the swap interval the program gave its context. The program draws
into textures through framebuffer objects of its own and never to the window.

**The version.** The shader is GLSL 4.10 (G106), so the context is 4.1 or later; an older one
is refused with its version in the reason, which says more than the shader's own complaint. A
program whose shaders are written for 3.3 asks for 4.1 and they compile as they did.

**The texture.** `gl_texture(name, internal_format)` takes the format as `vulkan_texture` does,
since a name does not say it without a call into GL. An sRGB or a float format samples as
linear light, any other as still encoded, and integer, depth and stencil formats, which a float
sampler cannot read, give an empty `native_texture_t`. The texture is read through a sampler
object of the renderer's own, bilinear, clamped and from the first level: a texture made as a
framebuffer's colour attachment has GL's default filter, which wants mipmaps it does not have,
and through its own parameters would be incomplete and black. It is bound for its draw at the
image atlas's unit and the atlas put back, as on the other APIs. `glIsTexture` refuses a name
that is none, and a renderer in a context of its own draws nothing for a GL texture: the name
there is nothing, or something else. A texture drawn into through a framebuffer object holds
its bottom row first, which is what `source` has a negative height for: `{0, 1, 1, -1}` shows
all of it upright. GL counts no references, so `keep` is the program's to fill or leave, as with
Vulkan.

Tested on Windows, on a Radeon. Offscreen, in a context the test made and lent: each texel
where it alone reaches, in `GL_RGBA8` and in `GL_SRGB8_ALPHA8`, and turned over; nothing in a
context of the renderer's own, for a name that is no texture, or for another API's texture. A
frame is the same to the byte after the program left colour writes off, lines for triangles,
rasteriser discard, a scissor of one pixel, the depth, stencil and cull tests on, a pixel unpack
buffer with rows and pixels to skip, a sampler of its own on both units, another unit active
and an error unread; with any one of the renderer's answers taken out it is not. A window with
a lent context and `api` left open reports GL, draws a node's texture through the whole path,
and the same list read back in that context between two of its frames holds the texels. Not
built or run on Linux or macOS.

Not done: a GL twin of `vui_ui_texture`; a context of the renderer's own that shares with the
program's, for a program that wants its state left alone; and what G107 left undone.

## G110. A drawer, and a mount among a widget's props

dewfall's viewer has its controls over the left edge of its scene: a panel that a button shuts
and opens, whose edge is dragged to another width, and which scrolls when the window is too
short for it. It built that from boxes and pressables of its own, and the next program with a
picture and controls beside it would build it again. `ui::drawer_t` in `vui/ui/widgets.h` is
that panel.

**What it holds is a mount in its props.** A widget so far showed what it made itself. A drawer
shows a component of the program's, and a component is put in a view by a `mount_t`, so the
drawer's props have one: `ui::mount(drawer, {.content = ui::mount(controls, {...}), ...})`.
Props are compared, to tell whether a child is to be rebuilt, so `mount_t` has an `operator==`:
the same child, mounted the same way, and no props the child does not already have. That last
part is asked of the child and not of the other mount: a mount's props are type-erased, and
the child's are what the runtime compares them with anyway. It is what carries the content's
props through. The parent gives the content other props, the drawer's own props are then
unequal, the drawer is rebuilt, and its view hands the mount to the runtime, which applies
them. With no props on either side, or props the child has, the drawer is left alone.

**Controlled, like the rest (G46).** `open` and `width` are the parent's, and `changed` asks
for another of either: the handle for `open`, a drag of the edge for `width`, within
`min_width` and `max_width`. The parent can change both on its own, to shut the drawer from a
menu or a key.

**The slide is the view's.** A change of `open` slides the panel there in a fifth of a second,
less from part of the way, slowing into its end. Where the panel is follows from the time, and
the view works it out and invalidates its own scope while the panel is on its way. A behaviour
could not: none is woken when a parent changes a prop, only the view is called. `edge()` is
where the edge is at the moment, slide included, for what the program puts beside the panel or
keeps clear of it; dewfall moves its axis gizmo by it.

**Shut, what is in it is out of the view.** Its behaviours end and it loses the focus, and it
is mounted again when the drawer opens. What the content is to keep it keeps in its members,
as any component that leaves a view does. Only the handle is left, in the corner.

**It takes the pointer.** The panel's box subscribes to presses and to the wheel, so neither
falls through (G52) to what the panel covers, and hover stops at it. The wheel scrolls what is
taller than `height`, with a thumb at the edge.

**The height is given.** The drawer places its parts at offsets (`at_t`), and those are as
large as what they hold, not as large as what they are in. So the parent, which knows its
box's size from the box's pressable (`laid_out()`, G50), passes the height, and puts the drawer
last in a clipping box that places its children at its top left.

Tested (`test/test_ui_widgets.cpp`, null backend): the handle asks, by the pointer and by
Space, and frames are laid out with the panel part of the way without anything else waking
them; shut, the content is not laid out and the handle is in the corner; a parent changing
`open` slides it too, and turned back on its way it comes back from where it is; the edge is
dragged to a width that keeps where it was taken hold of, and stops at either limit; presses,
the wheel and hover over the panel do not reach the box under it, and do beside it; other
props for the content reach it through the drawer's; content taller than the panel scrolls by
lines and stops at its end; a drawer given nothing to hold is an empty panel. `mount_t`
equality has a case of its own. The tests have run on Windows only, and the drawer has been
seen drawn only there, in dewfall's viewer.

Not done: any edge but the left; scrolling by the keyboard or by dragging the thumb; a drawer
in `vui_ui_widgets`. A slide rebuilds every component in the panel that shows a pressable once
a frame, since a box that moved rebuilds the component showing it (G50).

## G111. Panels that leave their window

Dear ImGui lets any part of a window be pulled out into a window of its own, dropped beside
another part or among its tabs, and a floating window be docked back. vui has it now, on every
window system it runs on: a setting on a mount makes the child a panel.

```cpp
ui::mount(inspector, {.target = picked}).dockable({.title = "Inspector"})
```

**A setting on the mount, nothing in the child.** Any component can be a panel, with whatever it
mounts: the runtime finds the dockable mount in the view's output and puts the mount of a *site*
there instead, a component of the toolkit's own. The site is the panel's home. It takes the
declared mount as its props (a mount among props, G110), so what the parent gives its child
reaches the panel wherever it is shown. A parent that stops mounting the child ends the panel,
wherever it was. Panels of other homes that had been dropped in its home go to their own, and run
on: a runtime that no longer reaches a home asks the manager what it holds before it unmounts
anything, and builds its views once more to find those panels where they went.

**Places, leaves and splits.** A place is a site or a floating window, and holds a tree. A leaf
is a strip of tabs over the one panel shown; the tabs not shown stay mounted, far out of sight,
because a panel's behaviours run whether it is looked at or not. A split is two trees with a
divider that is dragged. Its panes divide the room by a ratio whatever they hold, which rows
and columns could not say: `row_t::shares` and `column_t::shares` give each growing child its
share of the whole length rather than of what is left over.

**The slots move, and the behaviours never notice.** A floating window has a `ui::run` of its
own, so a panel that changes window changes runtime. Its slot, and every slot under it, is taken
out of the one runtime and put in the other (`runtime_t::adopt`): the same component, the same
coroutines, still waiting on what they waited on. A scope finds its runtime through a
`home_t` it shares with every scope under it, so one assignment moves them all, and
`scope.window()` is the new window from then on. What the old runtime remembered of them (hover,
focus, a held press, the boxes it would hit-test) is let go. A panel inside a panel goes along
with it, and leaves it on its own. What goes along is what the manager's trees say: `adopt` stops
at each home, because a home's view is a frame behind a panel that came or went in the same turn,
and a panel sent home just before the panel around it was would be left behind and start afresh.

**One manager for one `ui::run`** (`src/ui_dock.cpp`), made when the first dockable mount is
seen and shared with the runtimes of the windows it opens. A floating window is an ordinary
decorated window that belongs to the program's (`window_config_t::owner`): over it, off the task
bar, gone with it. Closing one sends what it holds home. When the program's `ui::run` ends, the
floating windows close first.

**The drag is the window layer's: a local drag.** `window_t::start_local_drag(data, {carry,
grab})` is a drag among the program's own windows that can take a window along. It is not
`start_drag`: no other program may take a panel, and OLE, XDND and AppKit's session move no
window. The windows under the pointer hear `drop_event_t` with `allowed = move` and answer with
`accept_drop`, as for any drag; the window it began in hears `drag_end_event_t`. Everywhere but
Wayland the display carries it itself: the backend says where the pointer is on the screen
(`pointer_position`), which of the program's windows is on top there (`window_at`, by the window
system's own stacking order, the carried one left out), and moves the carried window
(`move_content_to`). Escape ends it as `none`. The window a panel is dropped on and the window
the drag began in each hear of the end in their own turn, in either order, so the manager puts
the panel where it was last aimed on whichever it hears first. A drag does not outlast the window
it carries or the one it began in: closed under the pointer, the drag is over.

**Wayland.** A client there cannot place a window, move one, or learn where the pointer is
outside its own surfaces. So a local drag is a real `wl_data_device` drag with a format only
this program knows, and the window goes with it through `xdg_toplevel_drag_v1`, which is what
that protocol is for (KWin has it; wayland-protocols 1.34 has the XML, and the build does without
when it is older). Where the compositor lacks it, `window_t::carries_window()` is false and the
toolkit does what is left: the panel stays where it is while its tab is dragged, the places in
the program's windows show where it can go, and let go over nothing it floats, in a window the
compositor places. Escape and a release over nothing cannot be told apart there, so both float
it. On KWin a decorated window hangs from its frame's corner, a title bar above where its tab
was held.

**What is dragged, and where it goes.** A tab takes its panel. The strip beside the tabs takes
all the panels of the leaf, which is how a floating window with several tabs is docked as one.
What is alone in a floating window takes that window as it is. A tab dragged along its own
strip changes places with its neighbours first, and leaves once it is out of the strip. A double
click on a tab floats the panel, or takes a floating one back to where it was last docked. Over a
leaf five squares show: the middle one joins its tabs, the others split it on that side, and a
tint shows the room the panel would get. The squares are mounted on top (G46): anything drawn inside the place would be
part of what the place is as large as, and it grew by a frame's worth each frame when they were.

**Squares everywhere, and no empty area.** A home with nothing in it used to open a strip of
room while anything was dragged, which moved everything beside it and looked nothing like the
squares over a panel. Now a home that holds nothing takes no room, dragged over or not, and a
drag over its window shows one square for it, drawn over the window where the home is: by the
edge it lies at, moved clear of the square of another home in the same spot. Aimed at, it tints
the room a panel put there would take, which is the size the home had when it last held
something. A box of no size is not among what the layout reports, so the runtime stamps every
slot with where the last layout put it (`runtime_placed`), and the manager reads the homes from
that after each layout (`dock_laid_out`). A home in a tab that is not shown has no square.

**A dock space.** `ui::mount(document).dock_space()` makes the child what panels are docked
around, as the document is in an editor. It is a site whose panel has no tab and never leaves:
no strip is drawn over it, `ui::undock` is false for it and `ui::docked` says `home`. Over it
four squares show, one for each side and none in the middle, since it shares its room with
nothing. A panel dropped on one stands on that side, as long as it was where it came from (at
most half of what the space had, at least 40), and keeps that length: the split has a `length`
for one side instead of a ratio, the space has the rest, and a window that grows adds to the
space. The divider gives the panel another length. A panel beside a dock space is `elsewhere`.
In a window that shows a dock space the homes have no squares: a home there takes no room, so
its square by the edge and the space's square on that side put a panel in nearly the same
spot, and two squares for one thing were one too many. A panel is dragged back beside the
space, and goes to its home itself by its floating window being closed or by `ui::redock`. A
window with no dock space keeps the homes' squares, which are the only way back by dragging
there.

**Back to where it was last docked.** A double click on a floating panel's tab used to send it
home, which is not where the user had put it. Now a panel that goes from a docked place into a
window remembers where it was (`dock_spot_t`): the panels it shared its tabs with and which tab
it was, and for each split it was in, from the nearest out, the panels across the divider, the
side and the size. It is told by panels and not by nodes of the tree, which come and go while it
is away: the panel goes back to the nearest of them that is still in that place, at the size it
had, or at half when the window has become too small for that. Two panels that stood beside each
other and were both taken out are beside each other again when the last one out is the first
one back; in the other order each stands beside what was left. A panel whose place is no longer
mounted, or is in the panel's own floating window, goes home. Closing a floating window and
`ui::redock` still send home.

**A tab's look is the panel's.** `dock_t::style` (`dock_style_t`) says how the panel's tab and
the strip behind it are drawn: fill for each state of the tab, text colour, size, font and
style, padding, radius, and a line under the tab that is shown. A colour with no alpha and a
size of 0 are the theme's, so a style says only what differs. The strip is drawn as the panel
it shows asks.

**The toolkit's own boxes draw nothing.** A box given no colour is opaque black, and the boxes
that only place a panel (the site, the leaf, the panes, the padding of a tab) had none: a panel
with no background of its own was black where a child mounted without the setting showed its
parent. They are all clear now, and a test looks for a black box.

**Seen through over a place.** The window that goes with the pointer hangs from it by its tab,
and covers what is under and to the right of the pointer, most of the squares among it. While
the drag is over a place it is drawn see-through: `window_t::set_opacity`, which is a layered
window on Windows, `_NET_WM_WINDOW_OPACITY` on X11 for a compositing manager to honour,
`wp_alpha_modifier_v1` on Wayland where the compositor has it (KWin does), the window's
`alphaValue` on macOS, and nothing elsewhere.

**From code:** `ui::docked(scope, child)` says `none`, `home`, `elsewhere` or `floating`;
`ui::undock` takes a panel out as the double click does, and `ui::redock` sends it home.

**One Vulkan device for every window.** A floating window that closed took the program down on
NVIDIA under Wayland: each renderer had made an instance of its own, and of two instances on one
connection the driver's survivor crashes in its next `vkAcquireNextImageKHR` once the other is
destroyed. The renderers of a process now share the first one's instance and device
(`made_device` in `src/ui_vulkan.cpp`), each borrowing it as it would the program's (G31) and
holding it, so it goes with the last of them. Opening a floating window no longer creates a
device either. A device that was lost is not shared again, so the renderer made after that makes
its own: the one case left with two instances.

**In a browser** a page has canvases where it lays them out and no windows, so nothing floats:
panels are docked beside each other and among each other's tabs inside the canvas, and a tab let
go over nothing stays where it was.

Tested. On the null backend (`test/test_ui_dock.cpp`, `test/test_local_drag.cpp`): a tab pulled
out floats and its window goes with the pointer; the same behaviour runs on, hears its new
window, and gets its parent's props there; dropped beside another panel, among its tabs, into an
empty home; a floating window closed by the user; a child its parent stops mounting, and
another's panel that was in its home; tabs changing places; a whole leaf out and back by its
strip; the divider; a panel inside a panel, and both sent home in one turn; a window closed
under a drag; a drop heard after the drag's end; `shares`; that the carried window is seen through over a place and not beside it; a
home that holds nothing taking no room and its square; two such homes in one spot; none for a
home in a hidden tab; a tab and strip drawn as a style says; a dock space's four squares and
none for a home beside it, a panel dropped beside it at its own width, the divider there, the space growing with the window
and whole again once the panel is sent home; a double click taking a floating panel back beside
the space at its width, above its neighbour, among its tabs, and home when the place is gone; and the
display's drag by itself. On Windows (`test/test_win32.cpp`): an owned window, its content's
place, which window is on top at a place, and the layered style coming and going with frames
still delivered. On X11 (`test/test_x11.cpp`, Xvfb, bare and under
openbox, metacity and twm, with a real pointer through XTEST when `VUI_REAL_DRAG=1`): owner
windows, placing, the stacking order, the drag, the opacity property. On Wayland: the mock compositor
(`test/wayland_mock.cpp`) for the requests, with and without `xdg_toplevel_drag_v1`, and a real
KWin 6.8 of the test's own (`test/run_kwin.sh`, its fake input moving the pointer) for the drag
itself and for the toolkit: a tab pulled out of a window `ui::run` draws, its window carried by
the compositor, docked back on the square of its home, and out and beside the other panel in
one pull; and the same with the protocol turned off (`VUI_WAYLAND_TOPLEVEL_DRAG=0`). `vui_ui_dock --ui-test`
floats panels and sends them home with a real renderer in each window, on Windows (Direct3D 11
and Vulkan) and in `test/run_linux.sh` on X11 and weston under ASan.

Not verified: a drag by a real pointer on Windows (the display's part is tested on the null
backend and the Win32 calls under it by themselves; `vui_ui_dock` is to be tried by hand);
anything on macOS, where the Cocoa code has not been compiled; the web past compiling and
linking; compositors other than KWin with either protocol. A see-through window has been looked
at on Windows only, with Direct3D 11: on X11 and Wayland the tests see what is asked of the
window system, not what it draws. A drop on a dock space is driven on the null backend only
(the KWin test drops on a home's square), and the squares, the tinted room and a styled tab
have been looked at as pictures Direct3D 11 drew of that test's display list and of the example
at rest.

Not done: a room too short for the panels beside a dock space does not shorten them, and they
are cut where the window ends, as everything is; a panel's length there is not given from code;
saving a layout and putting it back, and placing a panel beside another from code; a
floating window that has been split is docked one leaf at a time; a drag begun by touch; a panel
that shows a texture made in a GL context the program lent (G109) shows nothing in a floating
window, whose renderer is another; Direct3D and Metal make a device for each floating window.

## G112. A lazy mount: a child whose view runs when it comes into view

The chip scene (G45) finds out for itself which of its tiles are in the window, hands that to
each tile as a prop, and a tile out of view returns a spacer. The file picker, the text editor,
the explorer's list and the task manager's each work out which of their rows are in view too,
from where they are scrolled to and the bounds their box had in the last frame. The runtime
knows where everything is, and draws nothing that is outside the window, but it finds out in
`emit`, after every view has run and everything is laid out: all it could save was the copy of
the prims.

`ui::mount(child).lazy(size)` turns that round. The child's view is not run, and nothing of it is
laid out or drawn, before the place its parent gave it comes into view. Once that place is well
out of view again, what its view made is let go of.

**The size is stated.** A parent's layout cannot ask a child that has not run how large it is,
so the mount says: in the child's own units, so a scaled mount takes up that size scaled. The
child is that large whatever its view makes, and its view's root is given that size to fill, as
the root of a window is given the window's (G42). Whether it is in view is asked of that box,
taken 64 units larger for what draws past it, the margin `visible` already had for shadows. A
child that draws farther out than that states a larger box.

**Its view runs from `emit`.** `build` leaves a lazy slot's view alone, `lay_out` places it by
its size, and `emit`, the first to know where anything is in the window, calls `show` for each
lazy child it reaches. There the view runs if it has to and the child is laid out, in the frame
that brought it into view and not the one after. Two things make that possible. The size is
stated, so nothing that was laid out before it moves. And a lazy slot always holds its own chunk,
as a scaled one does, so the chunk it would have been flattened into, which was flattened before
it existed, has only a segment for it. A program with no lazy mount pays one test per child
segment.

**In view is through the clipping boxes too.** What a child is seen through is the window cut
to every clipping box around it. A row under the lower edge of a list 300 units tall is out of
view although the window goes on for 600 more; `visible` would have called it in.

**Kept near, let go far.** A child that leaves the view by less than half a view's worth, half
the size of what it is seen through, keeps what it has, or one at the edge would be made again
each time the view moved a little. Farther out it is dropped: its output, its entries, its
chunk. So is one that `emit` never reached, because the chunk of something around it was not
drawn at all; a sweep after `emit` finds those, by the frame each was last seen in. What is
kept is then at most what twice the view's width and twice its height hold. What a dropped
child had mounted is no longer reached, and is unmounted by the next frame, which the drop asks
for. A child that is kept out of view is still laid out when something below it changed: its
entries would otherwise go on naming boxes in an output that a view below it has replaced, and
hit testing walks entries.

**Its own behaviours run for as long as it is mounted**, in view or not: the laziness is the
view's. That is what the chips' tiles did already. What should stop out of view goes in a child
that the lazy one's view mounts.

**`in_view`, for a child that makes only part of itself.** A component with a `ui::rect_t
in_view` member (`ui::has_in_view`) is told, before its view runs, what part of it is in view
and half a view's worth around that, in its own units. Its view runs again when what is in view
is no longer inside what it was told. A long list is one such child, as tall as all its rows,
whose view makes the rows `in_view` touches; scrolling it by less than the room around moves a
chunk and runs no view. It is a member, as props are, and not a parameter, so that the
type-erased view stays `node_t (*)(const void *)`.

**A view that runs late, and the props it hands on.** By `emit` the frame's views have run. A
child that was reached then, with the props it had, and that a lazy parent's late view now gives
other props, runs again right there; it would otherwise draw the old ones until something else
asked for a frame. A lazy child among them is left to `emit`, which reaches it next. And what
the late view no longer mounts was reached by that frame's `build`, after which the frame's
unmounting is over: the next frame unmounts it, and is asked for.

**Hit testing skips a subtree with nothing a press can be aimed at** (G45) by a count taken at
layout. A lazy child is laid out after its parent, so it counts as one whatever it holds.

**The atlas.** A late layout can fill the glyph atlas and have it emptied (G39) after the rest
of the frame was laid out. Everything is then laid out and emitted once more; the views that ran
on the way do not run again.

**What a frame cost** (`on_stats`) counts the views and layout that `emit` ran as views and
layout, not as the display list.

**The chips** are the first to use it. A tile's props lose `visible`, its view loses the spacer,
and the scene loses `tile_visible` and the viewport it kept up to date for it, the resize event
included. A tile's box is the tile and half a chip all round, since a chip belongs to the tile
its middle is in: `tile_visible` allowed for that on two sides only, so a chip dragged to hang
over the left or upper edge of a tile that was just out of view lost the part that should have
shown. That is by the code: nobody saw it happen.

**What it costs and saves.** `vui_ui_chips --bench`, the build before and this one, three runs
each: Release, MSVC, Direct3D 11 on an RX 5700 XT, 3840x2160 at 150 %. Views, layout and
display list together, in ms a frame on the loop thread:

| workload | before | after |
|---|---|---|
| all 200,000 in view, panning | 1.97 | 2.00 |
| zoomed in to labels, panning | 0.95 | 1.00 |
| zooming, all in view | 14.5 | 7.1 |
| dragging a chip, all in view | 2.13 | 2.17 |
| typing into a label, zoomed in | 6.54 | 5.11 |

Layout is where it shows: 7.2 to 1.3 ms a frame while zooming, 2.9 to 1.4 while typing. A
mounted child is laid out with nothing given to it when its parent measures it (`measure`) and
again with what it is given when it is placed; a lazy child's size is known, and it is laid out
once. Whether that is all of it was not looked into. While zooming, 148 of the 180 frames of
three seconds were shown where 113 were. Zoomed in and panning comes out even. A tile that
leaves no longer runs its view to become a spacer, and one that comes in is laid out once;
against that, a tile within 64 units of the window is made now, which the scene's own test did
not do: eleven tiles in the three seconds where there were nine, going by the views run, at
most nine in a frame where there were four (117,069 prims for 52,069), and 14 % more prims in a
frame on average. Letting
go of a tile, which is destroying what its view made, is counted in the display list's time
now, where it was the next view's.

The benchmark had to change before it could be compared with. Its workloads stepped once each
time their coroutine got to run, and how often that was differed from run to run, so that one
run panned and zoomed farther than the next and had more to do: two runs of one build ran 2,577
views in the zooming workload and 4,170. A run whose frames took longer to record stepped less,
which is the likely reason and was not looked into further. They step by the clock now, a step
for every 3 ms, and three runs of a build agree to within three views run in every workload
but zooming, and to within 7 % there. The renderer's share is left out above because it varied
between 2 and 14 ms a frame from run to run with nothing changed. The table in PLAN.md from G45
was measured before both changes.

Tested (`test/test_ui_lazy.cpp`, null backend): out of view a child is its stated size and its
view has not run, and no frame shows its place without it once it is in view; well out of view
what it mounted is unmounted while its own behaviour runs on, and it is made again when it
comes back; what a child in view stops mounting is unmounted with nothing else asking for a
frame; just out of view it keeps what it has; a child in a scaled subtree that is not drawn at
all lets go too; what changed below a child kept out of view is there when it comes back; a
child is in view by its stated size and not by what its view made, and what is not drawn of it
cannot be pressed; a press reaches a box in a lazy child with nothing asking for every box; a
scaled lazy child; props changed while out of view; a lazy child's own child given new props in
the frame the lazy one runs; a lazy child inside a lazy child; a child that a clipping box cuts
away inside the window; `in_view`, by what a list is told as it is scrolled; and `mount_t`
equality. Eight of these were each seen to fail without the piece of the runtime it is there
for: the late props, the count for hit testing, the sweep, the room a child is kept in, the
clipping boxes, the layout of a kept child, the stated size, and the frame asked for when a
late view stops mounting something. The chips' picture was compared with the build before, by
screenshot at the first view and at zooms of 3.5, 6 and 14: below the bar no pixel differs by
more than 8 in 255 outside the window's two rounded lower corners, and at most 0.3 % of them
differ at all.

Not verified: anything on Linux or macOS, where none of this has been compiled; the chips on
the web; the second layout after a late one empties the atlas, which no test reaches; a
dockable mount (G111) inside a lazy child. Nobody has panned or zoomed the chips by hand since.

Not done. The file picker, the text editor and the two lists still find their rows themselves:
nothing but a test uses `in_view` yet. The zoom steps are still the chips' own (`layout_zoom`,
the `zoom` prop, `.scaled(zoom / level)`), and nothing fades one step into the next. Every
child that comes into view in a frame is made in that frame, however many: nothing spreads
them over several. What a subtree draws outside its box is still a guess of 64 units and not
known: a child cannot say that it draws nothing outside its box, which is what the 64 units
cost the chips. A widget that cuts a large area into cells, so that a program needs no tile of
its own.

## G113. A moved box runs its view again only once something has asked where it is

`update_bounds` ran the view of every pressable box that was somewhere else than a frame ago
(G50), so that a view can fit what it shows to its own box. Almost no view asks for its box,
and every one paid for those that do: scrolling or panning anything that holds pressables ran
every view under it again, each frame it moved. `examples/ui_tree.cpp`, new with this, is 400
rows of 250 cells, every cell a component with one box; with each box pressable and the tree
moved a unit a step, 97,369 of its 100,402 views ran each frame, and it showed 38 frames in
three seconds (Release, Direct3D 11, RX 5700 XT).

`pressable_t::bounds()` and `laid_out()` now note on the pressable that they were asked, and a
box that moved runs its view again only if either ever was. Where the box is, is still kept
every frame: whoever asks later is told where it is now, and from then on a move runs the view.
The note is not taken back, so a view that asked once and no longer does is run for moves it
has no use for, which is what every view was until now. Asking from anywhere counts, a
behaviour or another component's view as much as the view that shows the box: an accessor
cannot tell who is calling, and the view of the box is what was run before. `bounds_event_t`
(G107) is as it was.

The same tree now runs one view a frame while it moves, the root's: 14.4 ms a frame of views
where it was 25.8, 0.1 ms of layout where it was 26.6, and 89 frames in the three seconds. What
is left is the walk of every slot and the hit-test list of every box, which are their own
decisions.

`examples/ui_tree.cpp` is the benchmark for those too: where the chips (G45) are a great deal
drawn by few components, it is a great many components with one small thing changing, and what a
frame costs there says what follows the size of the tree and not the size of the change.
`vui_ui_tree --bench` runs five cases for three seconds each: one cell changing, a box beside
the tree changing, the tree moved, rows too small to hold a chunk of their own (G29), and
100,000 rows mounted lazy (G112).

Tested (`test/test_ui_frame.cpp`, null backend): of two pressable boxes that move together,
the one whose view asks for its bounds runs again for the place its first layout gave it and
for each move, and is told the new box; the other's view runs once; its bounds are where it is
all the same, and from the frame something asked for them a move runs its view too. Seen to
fail without the change, the second view having run for every move.

Not verified: Linux and macOS, where this has not been compiled.

## G114. Chunks are kept on the GPU, and a frame sends only the ones that changed

G29 copied every chunk into one array each frame and the renderer sent all of it: "a copy of
tens of microseconds". With the chips (G45) it is two copies of 16 MB, into the display list
and into the vertex buffer, in a frame in which nothing but a run's origin changed. Panning
all 200,000 cost 3.2 ms of the loop thread a frame, and 2.8 of it was those two.

A display list now names the chunks its runs draw from (`display_list_t::chunks`,
`prim_chunk_t`), and a run says which (`run_t::chunk`; 0 is the list's own `prims`, as
before). A chunk has an id, the next of a counter the process keeps, given each time the chunk
is flattened: the same id is the same prims, for good. A renderer that says it keeps chunks
(`renderer_t::keeps_chunks`) is given lists whose prims are left in their chunks, and nothing
is copied; any other is given what it was, every prim in `prims`. A list built by hand, as the
tests' are, is the second kind and draws as it did. `run_prims()` finds a run's prims in
either.

`prim_store_t` (`src/ui_prim_store.h`) is the renderer's side of it and knows no graphics API.
It gives each chunk a range of one buffer that outlives the frame, first fit with free
neighbours joined, and for each list makes a plan: the ranges to write (chunks it does not
hold, the list's own prims, chunks with no id), where each run's first prim is, and whether
the buffer has to be another. A chunk is never written over in place: one that changed has
another id and so another range. A range comes free when its chunk is no longer drawn and
room is needed, and is given out again only once the frames that drew from it have finished.
Direct3D 11 and GL order a write after the draws asked for before it, so for them that is the
next frame. Direct3D 12 and Vulkan write through mapped memory that the GPU may be reading:
there each frame slot remembers the plan it submitted, and the wait on the slot's fence,
which was there already, is what tells the store that plan is done. A buffer with no room is
replaced by one half as large again as what the list draws, then twice that, up to four times
what is drawn: enough for a list whose every chunk changes every frame with three frames in
flight. One that large whose room is in pieces is packed again at the same size. All the list
draws is written into the new buffer, and the old one is kept until the frames that drew from
it are done. A buffer does not shrink, as none did before.

Direct3D 11 writes a range with `UpdateSubresource`, Direct3D 12 and Vulkan with `memcpy` into
the one mapped buffer that took the place of a buffer per frame slot. GL sends new prims to a
second buffer, made afresh, and has the GPU copy them into place (`glCopyBufferSubData`):
`glBufferSubData` into a buffer being drawn from is a write some drivers wait for the GPU
before making. On the Radeon the two measured the same, as did the like of it tried for
Direct3D 11, which was dropped for being more code. Metal and WebGPU are as they were, sent
every prim each frame: neither can be run from Windows, and a renderer that says nothing is
given the list it always was.

`frame_stats_t` gains `sent`, the prims the renderer was sent for the frame, and `present`, the
part of `render` spent handing the frame to the display and waiting for the one before: with
vsync `render` was mostly that wait, 2 to 14 ms from run to run, and said nothing about the
work. Both benchmarks print render without it, and sent.

`vui_ui_chips --bench`, Release, RX 5700 XT, the build before with only `present` added and
the build after, Direct3D 11. CPU is views, layout, display list and render without the wait,
ms a frame; sent is prims a frame:

| workload | CPU before | CPU after | sent before | sent after |
|---|---|---|---|---|
| all 200,000 in view, panning | 3.18 | 0.34 | 200,068 | 68 |
| zoomed in to labels, panning | 1.32 | 0.70 | 56,976 | 859 |
| zooming, all in view | 7.89 | 6.29 | 197,646 | 20,895 |
| dragging a chip, all in view | 3.34 | 0.48 | 200,068 | 725 |
| typing into a label, zoomed in | 5.16 | 4.46 | 54,070 | 13,597 |

The other three after, in the same order: Vulkan 0.48, 0.81, 5.41, 0.64, 5.18; Direct3D 12
0.49, 0.85, 5.51, 0.67, 4.82; GL 0.95, 0.90, 6.51, 1.14, 4.99, each sending what Direct3D 11
does. Screenshots of the chips before and after, at three zooms, differ in the window's
rounded corners only, where the desktop shows. `vui_ui_tree --bench`: with one cell changing,
the display list went from 0.75 to 0.05 ms and render from 0.62 to 0.12, 501 prims sent of
100,002. Its case of rows too small for a chunk of their own still sends all 100,002 for one
cell, as it flattens all of them: a chunk has no bound yet, and typing in the chips sends
13,597 prims for a glyph for the same reason.

Tested. `test/test_ui_chunks.cpp`: the store alone (a chunk is written once and stays where
it is; the list's own prims every time; a run that names what is not there; a range reused
only once finished, and the buffer replaced when it cannot be; and 600 lists of chunks that
come, change and go, with the GPU up to three frames behind, against a buffer kept as a
renderer keeps it: every run finds its prims and no write lands under a frame not yet
finished. That last fails if a range is given back when it is let go of, and if one is taken
from a chunk a frame still draws); four frames through each of Vulkan, GL, Direct3D 11 and
Direct3D 12 offscreen, with chunks kept, moved, changed, dropped and one too large for the
buffer, each frame the same to the byte as that frame drawn alone with every prim sent; and a
window on each of the four, which sends 201 prims for its first frame and 1 for each after it.
`test/test_ui_frame.cpp`, a fake renderer on the null backend: a chunk keeps its id while it
is not flattened and through a move, a changed one has another, a frame with nothing changed
sends nothing; the prims drawn are the same with and without; a renderer that takes over from
one that failed is given the list its own way.

Not verified: Linux and macOS, where none of this has been compiled; Metal and WebGPU, edited
by one condition each and not built; GL on any driver but the Radeon's on Windows.

## G115. A frame looks at the components that changed, not at every one

`build` walked every slot from the root, each frame: to find the views that were dirty, to
give each child what its mount says (props, scale, popup, lazy), and to note which slots it
reached, so that a pass over all of them could unmount the rest. No view ran for a slot that
had not changed, but the walk was there for each: with 100,402 components and one box
changing it was 15.6 ms of a frame (`vui_ui_tree --bench`, Release), and the lazy sweep
(G112) went over every slot once more.

Now a slot knows what mounts it (`parent`: the slot whose view does, the first if more than
one does), how many mounts name it (`refs`), and the slots of its own mounts (`children`).
`invalidate` puts the slot in a list, and `build` is that list:

- A view runs when no view above it is to run: one above may give it other props, or stop
  mounting it. A view that ran is followed by what it left dirty below it, depth first, so a
  new tree is made in the order it always was. Among components that are not above one
  another the order is the one they were invalidated in.
- A view that ran takes up what it mounts now, then lets go of what it mounted before, so a
  child it still mounts is never without a mount. What a mount says is given to the child
  then, when it can have changed; it was given every frame.
- A slot whose count reaches zero goes in a second list. At the end of the build those of it
  that still have no mount leave, with everything only they mount: a child leaves when every
  mount that names it is in a slot that leaves. So a component that one view lets go of and
  another takes up in the same frame goes on as it was, whichever runs first, and one that two
  views mount is there while either does. When the first of two lets go, the other is found by
  looking through every slot: rare, and no slot keeps a list for it.
- Marks (`subtree_dirty`) go up through `parent` from a view that ran, to the first slot
  already marked.
- A view runs once in a build. One that invalidates itself as it runs, as the drawer does to
  slide (G110), has its next turn in the next frame; the walk gave it that by reaching each
  slot once.
- A slot that has left is not put in the list, though a behaviour of it that is still ending
  may ask: it is freed with no word to the list.

Docking (G111). What leaves is first worked out with nothing changed. If homes among it hold
panels declared elsewhere, the outermost send them home, the views are built again and it is
worked out again, as before. Slots that go to another window (`adopt`) arrive there with no
mount, in both lists: a view takes them up in the next build, or they leave. In the window
they left, a slot whose view mounts one of them still is noted (`remount`), and the next
build finds or makes those slots again without running the view: a mount whose slot was not
there was always given one, and the manager relies on nothing else. The count of builds a
slot's view last ran in is per window, and is cleared on the way.

Lazy mounts (G112). A lazy child's view runs from emit, and what it mounts is built there,
for this frame: only what is below it. A view asked for from there for a component elsewhere
waits for the next build, since this frame's layout is done and its marks are about to be
cleared. Lazy slots that are shown are in a list, and the sweep after emit looks at those.

`frame_stats_t::visited` is how many components the build looked at: those that had changed
and what the views that ran mount. `detail::set_walk_check` (`src/ui_renderer.h`) is for
tests: with it every frame checks the counts, parents, child slots and the three lists against
each other, by looking at everything, and says what does not hold. `test/test_main.cpp` sets
it for the whole suite, so every frame of every test is checked.

`vui_ui_tree --bench`, Release, Direct3D 11, RX 5700 XT, the commit before and this one, the
mean of two runs. Views is ms a frame; frames is how many were shown in three seconds:

| case | views before | views after | frames before | frames after |
|---|---|---|---|---|
| one cell changes | 16.2 | 0.33 | 149 | 181 |
| a box beside the tree changes | 15.6 | 0.01 | 153 | 180 |
| moved a unit, every cell pressable | 17.0 | 0.18 | 77 | 144 |
| rows of 50 in one chunk, one cell changes | 19.1 | 0.86 | 93 | 180 |
| 100,000 lazy rows, a box beside changes | 18.0 | 0.75 | 47 | 80 |

The last is 0.02 ms in a frame that runs the box's view; the mean has the one frame in which
the root's view ran again, with its 100,000 mounts. Its display list went from 20.0 to 13.4
ms, the sweep being part of that. `vui_ui_chips --bench`, the mean of three runs each, in ms
of CPU a frame for its five workloads: 0.45, 0.85, 6.43, 0.64 and 5.45 before, 0.47, 0.89,
6.23, 0.65 and 5.31 after, which is less than one run differs from the next. The chips are
few components. What is left in the tree's cases is the hit-test list (20 ms with
100,000 pressable boxes), the one chunk of the rows of 50 (8.7 ms, all 100,002 prims sent),
and the layout and display list of 100,000 rows (23 and 13 ms).

Tested, all in `test/test_ui_frame.cpp` on the null backend. Of 2,041 components the frame
that runs one leaf's view looks at 1, and the one that runs the root's at 41; a component
handed from one holder to the other, either way round, goes on with its behaviour and no
view run, hears a press where it is now, ends when neither mounts it and starts again when
one does; one mounted by two is there while either mounts it; a view that was to run does not
when its component is no longer mounted, and does in that same frame when the holder that
mounted it first is gone and another has it still; a view that was to run and is given other
props in the same frame runs once; a view that invalidates itself runs once a frame; a
behaviour that asks for its view as it ends, after its component left, is given none; a view
asked for by a lazy child as it is made, for a component beside it, runs in the next frame and
is drawn then; a component taken into a window that does not mount it ends there and is made
anew in the window whose view mounts it still, and taken as the views change hands it goes on
in the other window; and a view of 20,000 mounts runs again for less than it took to make
them. Each fails with its part taken out: a slot that left let into the list (which also
crashed), no second run barred, no other parent looked for, no build after a leave that left
a view waiting, a dirty child run under what is no longer mounted, children run before the
view above them, a child counted out while another view mounts it, a slot unmounted though
taken up again, emit's build running views that are not below the lazy child, a lazy child
that lets go of nothing, adopted slots not listed as without a mount or not made anew where
they came from, and each child looked for among all the others when a view runs again, which
was the square of them and was how this first stood. The dock and lazy tests of G111 and G112
pass unchanged; the one that takes a panel with a panel inside it to another window failed
while the count of builds went along to the other window.

Not verified: Linux and macOS, where this has not been compiled; docking by hand on X11 and
Wayland with it.

## G116. A chunk is kept in pages, and what draws on nothing in the window is passed over

A chunk (G29) was one array: the prims of its holder and of everything below it too small to
hold a chunk of its own. One prim changing anywhere below flattened all of it again under
another id, and a renderer that keeps chunks (G114) was sent all of it. The tree's rows of 50
are too small for a chunk each, so one cell changing flattened and sent all 100,002 prims, 8 to
9 ms of a frame; a glyph typed into a chip's label sent 13,597. And what was drawn went by layout
boxes: a chunk was left out when its box, grown by 64 units, was outside the window, and a
holder's own prims were drawn wherever they were. A box says neither what is drawn outside it
(a shadow, text that overflows) nor what a clipping box cuts away, and zoomed in to the labels
the chips drew 117,068 prims with a quarter of them in the window.

Now:

- **Pages.** A chunk is a list of pages (`page_t`), each the prims and segments of a stretch of
  the holder's entries in painter's order, with an id of its own (G114). Towards a page a prim
  counts one, a child that holds a chunk one, and a child that holds none all its prims; the
  entry that brings it to `run_config_t::chunk_page` (512) closes it.
- **What a page was made from** is kept beside its prims: each child, where it was, whether it
  held a chunk, how many prims and textures it added, and what its mount says of how it is
  drawn (scale, popup, the size stated for a lazy one); each clip opened and closed. When
  something below a holder has changed, `refresh` goes through the holder's entries once and
  compares, the holder's own prims byte for byte. It looks at nothing below the entries: a
  child that is not marked added what it added before. What a mount says has to be compared
  because a view that runs gives it to the child without marking the child (G115).
- A page that is still what its entries make is kept as it is. One that is not is flattened
  when it is next drawn (`flatten_page`), and not before. If flattening gives the prims it had,
  it keeps its id: a child chunk that moved changes a segment and no prim.
- **Pages are cut again** when the holder has another number of entries, when a page has grown
  past two pages and a threshold, and when there are more than twice the pages there need be.
  A page cut from the same entries as before is kept, so a row added at the end of a list
  leaves every page but the last as it was.
- **What is drawn on** (`ink_t`) is kept for each slot, found at layout from its entries, and
  for each page, found by `refresh`: a box in the subtree's own units, how far past the box it
  draws in the window's units at any scale, and the clipping box around it. From how the shader
  places each kind (`src/shaders/ui.slang`): a shape is its rectangle and three sigmas of its
  blur; a glyph is a point and a rectangle of pixels at an offset from it, the same pixels in a
  scaled run (G45), so that is reach and not box; a line segment is the box around its ends
  grown by two and a half widths and nine pixels, which is how far a mitred end reaches at the
  mitre limit; an area is the box around its points; and every edge is antialiased over a
  pixel. A child's is its own, placed and scaled.
- The clipping box is kept apart from the box (`ink_t::bound`) and cut with only where the two
  are used. Under one clip the boxes join as they are, so a page of rows that a scroll box cuts
  away is known to draw on nothing. Brought inside the clip first, each row would be a sliver
  on the clip's edge, and the page would be drawn; that is how it first stood. Under two clips
  each box is brought inside its own, which can make it larger than what is drawn and never
  smaller.
- **Emit passes over** a page whose ink, cut by the clips above it, is not in the window. It
  does not look inside. In a page that is drawn, a child chunk is emitted when its own ink is in
  the window and inside the clip there. Two things are not a matter of what is drawn, and are
  kept apart in `drawn_t`: a popup, which is drawn wherever it fits (G46), so a page or chunk
  with one mounted in it is looked into, a chunk while its box is at the window as before; and
  lazy children (G112), whose ink is not known until their view has run and which are kept
  while they are near the view, so the box around their stated sizes is what decides.
- **What changes out of view** costs the comparison and no more: nothing is flattened and
  nothing sent until it is drawn. A page passed over while something below it had changed
  tells the chunks on the way (`forget_chunks`), which are compared when next drawn; and a page
  or chunk that is no longer what its entries make lets go of the program's textures at once
  (G107), as its view may no longer show them.
- The hit-test list goes by layout boxes still (`box_in_window`); it is rebuilt every frame and
  is what is left of the tree's third case.
- `slot_t` begins with what a parent reads of a child (scale, popup, lazy, whether it holds a
  chunk, sizes, counts, what it draws on) and is aligned to 64 bytes, and the passes over a
  slot's entries ask for the child 16 entries ahead (`fetch_ahead`): the entries of a list of
  100,000 name slots in no order of memory, and layout's pass over them was 5 ms slower with
  what is drawn on added, each child a wait for memory. With these it is 0.7 ms slower.

`vui_ui_tree --bench`, Release, Direct3D 11, RX 5700 XT, the commit before and this one run in
turn, the mean of three. Layout, display list and render in ms a frame, before and after;
drawn and sent in prims a frame:

| case | layout | display list | render | drawn | sent |
|---|---|---|---|---|---|
| one cell changes | 0.09, 0.11 | 0.04, 0.07 | 0.09, 0.09 | 100,002, 100,002 | 499, 497 |
| a box beside the tree changes | 0.07, 0.09 | 0.02, 0.05 | 0.07, 0.08 | 100,002, 100,002 | 2, 2 |
| moved a unit, every cell pressable | 0.05, 0.05 | 19.2, 20.0 | 0.11, 0.11 | 100,002, 100,002 | 2, 2 |
| rows of 50 in one chunk, one cell changes | 0.27, 0.27 | 9.09, 0.10 | 0.58, 0.02 | 100,002, 29,702 | 100,002, 410 |
| 100,000 lazy rows, a box beside changes | 22.0, 22.7 | 13.1, 4.8 | 0.10, 0.08 | 1,314, 1,190 | 2, 2 |

`vui_ui_chips --bench`, the same way. CPU is views, layout, display list and render without
the wait, ms a frame:

| workload | CPU | drawn | sent |
|---|---|---|---|
| all 200,000 in view, panning | 0.43, 0.39 | 200,070, 200,070 | 68, 51 |
| zoomed in to labels, panning | 0.78, 0.83 | 117,068, 28,940 | 859, 627 |
| zooming, all in view | 5.88, 6.17 | 200,062, 200,062 | 20,614, 20,871 |
| dragging a chip, all in view | 0.53, 0.56 | 200,068, 200,068 | 725, 645 |
| typing into a label, zoomed in | 4.92, 5.08 | 54,070, 25,885 | 13,597, 8 |

What it costs. Layout finds what each slot it lays out draws on: 0.15 ms more in the chips'
zooming and typing (1.31 to 1.46 and 1.50 to 1.65), 0.02 ms in the tree's first two cases. The
display list of those two is 0.03 ms more: the root compares its 401 rows with what its pages
were made from, where a chunk whose holder was marked was flattened with no questions, and each
row's pages are asked whether they are in the window. The machine was running other work
during these runs; the two columns were run in turn and compare with each other, not with the
tables of G114 and G115.

Screenshots of the commit before and this one on Direct3D 11: `vui_ui_widgets`, `vui_ui_list`,
`vui_ui_dock` and `vui_ui_text` are the same to the pixel; `vui_ui_chips` at five zooms differs
in its line of statistics and in the window's rounded corners, where two shots of one build
differ as much; `vui_ui_tree` in the one cell it recolours.

What it does not do:

- A row put into the middle of a long list moves every entry after it, and prims are in the
  holder's coordinates: every page from there on is cut anew, flattened and sent. Pages with an
  origin of their own would keep them.
- `refresh` and layout go over every entry of a holder that something changed below. With
  100,000 lazy rows as the root's entries that is the 4.8 and 22.7 ms above, for a box beside
  them changing. A holder's entries are not yet kept by what changed among them.
- A page is one run at least, where a chunk was one: the rows of 50 went from 1 run to 54.
- The hit-test list, as above.

Tested, all in `test/test_ui_frame.cpp` on the null backend, with a renderer that keeps
chunks. A change is sent as the page it is in, a view that runs and changes nothing sends
nothing, and a row added at the end leaves the other pages their ids; a chunk that the others
move around keeps its id, and so do they. What changes out of view, as a row in the root's
chunk, as a row with a chunk of its own and as a chunk below a row that holds none, is neither
flattened nor sent until it is in view, and is drawn as it then is. A shadow whose box is
outside the window is drawn where it reaches in, text that begins left of the window or above
it where it is in it, a line beside the window by its width, and a filled area whose
stretches all begin outside it. A chunk inside the window that a clipping box cuts away is not
drawn, nor is one whose clipping box is outside the window though what the box cuts away
would be in it; rows that a clipping box cuts away are passed over a page at a time; and what
a page draws before a clipping box opens is drawn though the box is out of the window. A scene
of fifteen steps, with all of these in it and most of it outside a window of 300 by 200, draws
in that window what reaches into it when the same steps are drawn in a window of 2400 by
2400, with chunks kept and not. A popup is drawn though the page it is mounted in is not, and
one in a chunk that draws nothing while that chunk's box is at the window; a lazy child just
out of view is kept, in a page that is not drawn and below a chunk that is not; pages are cut
again when what is in them grows and when it shrinks; a texture that a page out of view no
longer shows is let go of at once; and a mount that gives a component another scale or stated
size, or makes it a popup or lazy, is seen to in a page that was not being drawn.

Each fails with its part broken, 34 ways in all: a changed or moved child, or a changed prim of
the holder's own, leaving its page as it was; a page begun with no clip open; ink not cut to
its clip, cut as one to either side of a clip's edge, or not brought inside each of two; a
mount's scale, stated size or popup not compared; what a page draws on not found again when a
chunk in it changed; a shadow with no tail, a glyph with no extent, a line with no width, an
area at its first point; a page passed over that tells no chunk below it, or only the children
that hold one; a popup or a lazy child not looked for in a page out of view, or below a chunk
that draws nothing; textures kept by a page passed over, by a chunk that was told, or by the
array pages are flattened into; a page flattened to what it was, or whose child chunk moved,
given another id; pages not cut again for another number of entries (which crashed), for a
page that grew, or for pages that shrank, and every page made anew by a cut; a page out of
view drawn, a child chunk drawn wherever it is, and a page drawn before it was flattened. The
first run of these found one that was no test's fault: only a child holding a chunk made its
page stale, so a chunk that changed below a child holding none, in a page passed over, went on
drawing what it had been.

Not verified: Linux and macOS, where this has not been compiled; any renderer but Direct3D 11
by eye, though none was changed.

## G117. A slot keeps its layout while its children come out the size they were, and no frame lists every box

Two things still went by how much was mounted, and G116 ends with both. A slot that something
changed below was laid out again from its output, and its pages were compared entry by entry:
with 100,000 lazy rows as one column's entries, a box changing beside them was 22.7 ms of
layout and 4.8 ms of display list. And every frame made the list of every box a press can be
aimed at, to say where each pressable is and what the pointer is over: 20 ms with 100,000
pressable cells, whatever had changed.

Now:

- **A slot keeps its entries.** A slot is marked because its own view ran or because something
  below it changed. In the second case (`prepare`) it knows which of its children are on the
  way to a change (`slot_t::changed`, filled by `mark_up`), lays those out, and asks each again
  for every size its own layout asked of it (`same`): a slot remembers up to four of what it
  was asked to fill and the size it came to (`slot_t::answers`). If each child comes out the
  size it was, the slot's entries, its size and all it answered stand, and it is not laid out;
  what it counts of its children (prims, boxes that take presses) and what it draws on are
  brought up to them. If one comes out otherwise the slot is laid out from its output as
  before, which goes through all its entries.
- **Pages by changed child.** A holder that kept its entries has its pages compared only where
  a changed child is (`refresh_changed`), found by the child's place among the entries
  (`slot_t::entry_at`). A holder whose view ran, or that was laid out again, is compared whole
  (`refresh_all`).
- **No list of every box.** The hit-test list is no longer made each frame. What is under a
  point is found by going down from the root (`runtime_t::at`): each slot has the box around
  what a press can be aimed at in it, cut to the clips around each (`drawn_t::press`, found
  with what it draws on), and so has each page of a holder; a child or a page that cannot hold
  the point is passed over without a look inside. A page is gone through with the clips that
  were open where it begins (`page_t::clips`). An entry knows whether its box takes presses
  (`entry_t::target`), and a page which of its holder's own prims do (`page_t::aimed`): a box
  can come to take presses with nothing of how it is drawn changed, and the box around what
  can be pressed in its page has to be found again all the same.
- **Where each pressable is** (`pressable_t::bounds`, G50) was read off that list. Now
  `update_bounds` goes through the tree, and a slot that is drawn where it was, cut as it was
  (`slot_t::placed`), with nothing changed in it or below it, is passed over with all it
  mounts. A slot that is where it was but has a changed child below goes only to the children
  it was told of (`unplace`, `slot_t::below`, `place_below`), each cut by the clips open at its
  entry, which are found from the page it is in (`clip_at`).
- **Which slot shows a pressable** was a search of the list. Now the pressable is told when its
  box is placed (`pressable_t::_lister`, `_listing`), and `lister_of` says whether that still
  holds: the slot is there, has not been gone through since without showing it, and it and
  everything that mounts it were in the window when boxes were last placed. Whether a
  pressable is shown, which slot to rebuild when its state changes, and the box of what is held
  all go by it.
- **A pressable that two slots show** has the box of the first drawn (G50), which going through
  a part of the tree cannot tell. A slot placed alone that finds its pressable shown by another
  that still shows it stops the walk, which is done again in full (`_conflict`); and while two
  slots show one pressable, or a component is mounted twice, every frame's walk is full
  (`_duplicates`). A subtree that was out of the window showed nothing while it was, so another
  slot may have been given what it shows: back in the window it is gone through with all it
  mounts, though each of them is where it was (`back`). The same for a popup that the frame
  before did not show.
- **The list of every box is made when it is asked for** (`all()`), and kept for the frame: by
  `run_config_t::on_layout`, by Tab and Shift+Tab, in every frame once a view has named what it
  takes from a drag (G102), while a lazy child has something to press outside the size it
  stated, which nothing above it knows of, and when a component leaves for another window
  (G111) with the frame's boxes still in use.
- **Where a component with nothing to press in it is** was a stamp that the list left on every
  slot each frame (`runtime_placed`, G111): the dock asks it of the homes that hold nothing,
  which have no size and so no box, while a panel is dragged over their window. The list of
  every box is still the one walk that comes to every slot the window shows, so it leaves the
  stamp (`slot_t::corner_in`), and `runtime_placed` makes the list if the frame has not. A
  frame being built has no list, and the answer is then nothing.
- `frame_stats_t::entries` counts the entries and pages gone through once the views have run:
  by layout, for the pages, by emit, for the boxes and under the pointer. `items` is now the
  boxes a frame placed.
- `set_walk_check` (G115) checks each of these against the long way round, in every frame of
  every test: a kept layout against the one a full layout gives (`check_kept`), the pages of a
  holder that looked at some against looking at all (`check_refreshed`), what was found under
  the pointer against every box that holds the point (`check_under`), and each pressable's box
  and the slot that shows it against the list of every box (`check_bounds`).
- What the walk for the boxes reads of a slot is in one cache line of its own
  (`slot_t::placed`, `refs`, `listing`, `entries`), a child is asked for in two steps, the slot
  and then its entries, and a box's edges are rounded without `std::lround`: with every box
  moving, the three took the walk from about 20 ms a frame to 15.

`vui_ui_tree --bench`, Release, Direct3D 11, RX 5700 XT, the commit before and this one run in
turn, the mean of three; the example is this commit's for both. Layout and display list in ms a
frame, before and after; entries is `frame_stats_t::entries` a frame, after:

| case | layout | display list | entries |
|---|---|---|---|
| one cell changes | 0.11, 0.13 | 0.06, 0.06 | 3,500 |
| a box beside the tree changes | 0.06, 0.00 | 0.04, 0.05 | 2,009 |
| moved a unit, every cell pressable | 0.05, 0.07 | 17.9, 15.3 | 202,810 |
| rows of 50 in one chunk, one cell changes | 0.25, 0.28 | 0.10, 0.10 | 4,427 |
| 100,000 lazy rows, a box beside changes | 22.5, 0.00 | 4.59, 0.07 | 2,689 |
| a box in one row changes | 0.10, 0.00 | 0.04, 0.05 | 2,111 |
| 100,000 lazy rows, a box in one row changes | 22.5, 0.00 | 4.56, 0.06 | 2,230 |

The two cases of a box in one row are new: a component in one row of the tree runs its view
again, so that the column of rows is on the way to the change and not beside it. The moved
case now goes 61 units before it goes back, where it went 8, so that no frame finds the tree
where the frame before left it. Some 2,000 entries are in every case: what a frame with 401
rows in view goes through whatever changed, most of it emit's look at each row's page and
run.

`vui_ui_chips --bench`, the same way. CPU is views, layout, display list and render without
the wait, ms a frame, before and after:

| workload | CPU |
|---|---|
| all 200,000 in view, panning | 0.39, 0.43 |
| zoomed in to labels, panning | 0.72, 0.76 |
| zooming, all in view | 5.83, 5.93 |
| dragging a chip, all in view | 0.49, 0.52 |
| typing into a label, zoomed in | 4.60, 4.55 |

What it costs. A mounted component's slot is 896 bytes where it was 640, and a pressable 368
where it was 344: the four answers, where its boxes were placed, and the lists of the children
that changed. In the chips the display list is 0.01 to 0.02 ms more a frame and layout 0.01,
which is the first, second and fourth rows above (the first one's render was between 0.07 and
0.19 in both builds); in the tree's first case layout is 0.02 ms more, for five views a frame
that are each asked whether they came out the size they were. The machine was running other
work during these runs; the two columns were run in turn and compare with each other. They are
from before this went over the dock space of G111, which adds nothing to a frame of a window
with no dock in it.

Screenshots of the commit before and this one on Direct3D 11: `vui_ui_list` is the same to the
pixel; `vui_ui_widgets`, `vui_ui_dock` and `vui_ui_text` differ in under twenty pixels each, all
in the window's rounded corners, where two shots of one build differ as much; `vui_ui_chips` at
five zooms differs there and in its line of statistics; `vui_ui_tree` in the cell and the box
it recolours as it runs.

What it does not do:

- **A child that comes out another size** has the slot that mounts it laid out from its
  output, its pages compared whole and its entries gone through for the boxes: every entry,
  once each. In a column of 100,000 rows that is the 22.5 ms it was. This is where a tree over
  a row's or a column's children, with the sum of their extents at each node, would come in,
  and it was not built. The layouts here are each one pass over a node's children that asks
  every child its size; a column that could be told "the child at this place is four units
  taller" and move the rest by a sum is another layout, not something kept in front of this
  one. What was measured did not need it: a lazy child's size is stated (G112), and a row
  whose content changes without changing its height is the case above.
- **When everything moves and every box takes presses**, each box is somewhere else and each
  is placed: 15.3 ms a frame for 100,000 of them. A pressable does not know its runtime, so
  where it is cannot be worked out when it is asked; that is what would make this go by what
  is read and not by what is shown.
- The list of every box is made every frame for a program that sets `on_layout`, once any
  view has named what it takes from a drag, while a lazy child can be pressed outside the
  size it stated, and while a docked panel is dragged over the window.
- A slot remembers four answers. One that is asked to fill more sizes than that in one layout
  of the slot that mounts it says so (`slot_t::lost_in`), and that slot is laid out in full
  when the child next changes.
- A slot does not keep its layout over a child that two views mount (G115): it is laid out as
  before.
- A slot that holds no chunk is gone through whole for a point that it may hold, and a holder
  with one page too; `chunk_threshold` and `chunk_page` bound both.

Tested, in `test/test_ui_frame.cpp` on the null backend, with pages of 64. With 1,800
components that the root mounts each at a place of its own, one whose view runs again for a
box the size it had costs one view, one box placed and some 500 entries, the first of them and
the last alike, where making them went through 10,882; one that comes out a unit wider moves
the one after it in its row, in what is drawn and in what its pressable is told, and that one
is pressed where it then is. A press finds each corner of them and two in between, and nothing
between two cells or below them all, and the pointer is over one cell at a time. In a clipping
box that cuts one column of the cells in two and the nine after it away, what is cut away takes
no press, the half of a cell that is left does, and its box is that half after its view alone
ran again, in the page the clipping box opens in and in a later one. A popup takes the presses
over what it covers, on its plain part too; beside it what is there is pressed, and with a
backdrop the backdrop is. A box of the root's own that comes to take presses with every prim
as it was is found by a press, and is not when it stops. A component two components down that
does the same, further right than anything else that takes presses, is found too and told
where it is; and when its view stops showing the pressable that has the keyboard, a key finds
the keyboard with no one. With forty rows of fifty that hold no chunk, the pointer goes into
the one row it is over: 122 entries. Of two shelves of thirty cells the one that moves has its
thirty boxes placed and the other none, and one cell that changes has one; out of the window
the shelf has none placed, the cell in it that had the keyboard is shown by nothing, and a
press where it was finds nothing; back somewhere else it is placed and pressed there. A
pressable that two components show has the box of the first whichever of them changes alone,
the second one's while the first is not mounted or is out of the window, and the first one's
again when that is back where it left with nothing of it changed; the same of two popups, the
first of which is not shown while the chunk that mounts it is out of the window. A pressable
in a lazy child has its box from the frame that makes the child, is under no pointer and takes
no press once the child is let go of, and has its box where the child is made again. In
`test/test_ui_dock.cpp`, a panel dragged over a window whose program is told of no boxes is
taken by the square of its home, the one by the right edge; that run is without the checks,
which make the list of every box themselves to compare with. The whole suite, 306 cases, runs
with the four checks above in every frame but those.

Each fails with its part broken, 26 ways in all: a slot's layout never kept; a child that
comes out another size taken to be the size it was, or asked again only for the size it was
placed with; a slot's count of the boxes that take presses, or what it draws on, not brought
up to a changed child; every page looked at though one child changed, and the page of a
changed child not looked at; what is under the pointer looked for among every box, in every
page, or in every child; a page gone through with no clip open; a box that comes to take
presses not seen in its page, and a holder's own boxes that take presses not noted; every box
placed every frame, or all of a slot's for one changed child; a child placed alone cut by no
clip from a page before its own, or from its own; a slot passed over though it changed; a
pressable another slot shows taken by the one placed alone; a subtree, or a popup, that is
back passed over where it was; what is out of the window shown still, by its own slot or by
one that mounts it; a slot told nothing of a changed child; a pressable shown by a slot that
shows it no more; and the check of a kept layout leaving the slot as if laid out again. The
dock's fails when `runtime_placed` does not make the list. One
condition has no test that fails without it: that a slot does not keep its layout over a
child two views mount. With the checks on, a kept layout is laid out to be compared, which
leaves such a child as the full layout would, so no test can tell the two apart.

Two things the tests found that were no test's fault. The check of a kept layout laid the slot
out to compare, and left it marked as laid out again: with the checks on, which is every test,
no slot had its boxes placed by changed child, and only the benchmark had run that path. And a
subtree that left the window and came back where it had been was passed over, nothing in it
having changed, though another slot had been given its pressable while it was away.

Not verified: Linux and macOS, where this has not been compiled; any renderer but Direct3D 11
by eye, though none was changed; and input by hand, in the examples. The tests press, point
and type through the window's own input, on the null backend, and the examples were looked at
as drawn, not used.

## G118. A frame that shows what the last one drawn shows is not drawn again

A wake was a frame, and every frame was rendered and handed to the display. So whatever woke
the loop cost a render and a present, whether or not it changed anything: a timer, a pointer's
move, a behaviour that came back from an await. `vui_ui_chips` left alone drew four frames a
second, which were its own line of statistics asking four times a second what the rate was,
and sixty a second while the pointer crossed its window with no button held, since the scene
listened to every move of the pointer to follow a drag. The loop was event driven and the
window was not: what it showed of that was a frame rate with nothing going on.

Now:

- **What a frame shows** is the runs of its display list, each as the page it draws from, the
  range of prims in it, where it is drawn, its scale and its clip (`runtime_t::shown_t`, which
  `emit` fills beside the runs). A page's id stands for its prims: a page that is flattened to
  other prims gets another id, which is what a renderer that keeps chunks goes by too (G114).
  Two frames with the same runs, in a window of the same size and scale (`drawn_with_t`), show
  the same.
- **A frame that shows what the last one drawn shows is not drawn** (`runtime_t::same_picture`,
  asked by `run_root`). Its views ran, it was laid out and its list was made, and
  `run_config_t::on_display_list` and `on_stats` are called for it as for any frame. The
  renderer is not called, and nothing is handed to the display.
- **Three things a list does not say**, for which a frame is drawn whatever it shows. The
  window may no longer show what was drawn: it was uncovered, resized or shown again. The
  frame says so (`frame_t::damaged`), and so does the event (`expose_event_t`,
  `resize_event_t`, heard by `repaint_loop`, which calls `runtime_t::redraw`), for a program
  that takes frames of its own and was given that one. A renderer has just taken over
  (`keep_chunks`): the first one, or the one chosen when the last was lost. And a `texture_t`
  is shown: what is in a program's texture is the program's to change with nothing said to the
  toolkit (G107), so a frame that shows one is drawn whenever something wakes, as every frame
  was.
- **What is new in an atlas** is in the list of the frame that put it there and in no other
  (`atlas_view_t::dirty`): the glyphs of text laid out in a chunk that is out of the window,
  the pixels of an image changed where they were. A frame with either is drawn though it shows
  what the last one did. Left for later, the frame that does show them would draw from an
  atlas the renderer was never sent.
- **A frame that is not drawn is still a frame.** It was taken from the window, which paces by
  the frames it gives, so the next comes a refresh later. On Wayland the window asks the
  compositor for a callback as it gives a frame, and the callback comes once the surface is
  committed, which drawing the frame would have done. `window_t::drop_frame` says the frame
  taken is not drawn (`window_backend_t::frame_dropped`); the Wayland backend lets go of the
  callback, and the next frame is the clock's to give. No other backend waits for the display
  to have shown a frame, and they do nothing.
- `frame_stats_t::presented` says whether a frame was drawn. `render`, `present` and `sent` are
  zero for one that was not.

The example was two of the reasons, and is changed with it:

- **The line of statistics** counts the frames drawn in the last second and reads "idle" when
  there were none. A frame that only its own change of text caused is not counted. What a
  frame cost is said of the frames that came, and stands while none do. It still wakes four
  times a second, and each wake is a frame that is worked out and found to show nothing new.
- **The scene** hears the pointer's moves from a press to its release, through a subscription
  it makes at the press, and nothing of the pointer in between.

`vui_ui_chips`, Release, Direct3D 11, RX 5700 XT, its window driven by posted messages, five
seconds a part and the first second of each left out. Frames worked out and frames drawn, a
second: the example as it was on a toolkit that draws every frame, and this commit:

| | before | after |
|---|---|---|
| left alone | 4.0, 4.0 | 4.0, 0.0 |
| the pointer crossing, no button held | 60.1, 60.1 | 4.0, 0.0 |
| dragging a chip | 60.0, 60.0 | 59.9, 59.9 |
| panning | 60.1, 60.1 | 60.0, 60.0 |
| left alone after that | 4.0, 4.0 | 4.0, 0.2 |

The 0.2 is one frame: the line going to "idle" as the last second empties.

`vui_ui_chips --bench`, the commit before and this one run in turn, the mean of two, each
window moved off the screen. CPU is views, layout, display list and render without the wait,
ms a frame, before and after:

| workload | CPU |
|---|---|
| all 200,000 in view, panning | 0.70, 0.60 |
| zoomed in to labels, panning | 1.16, 1.10 |
| zooming, all in view | 7.09, 7.18 |
| dragging a chip, all in view | 0.80, 0.89 |
| typing into a label, zoomed in | 6.07, 5.60 |

The machine was running other work, and the second round was slower than the first for both,
so these say no more than that nothing got dearer by an amount they can show. The display
list is 0.02 to 0.03 ms more a frame while a chip is dragged, in both rounds, with all 400
tiles in view and a run for each. The last row changed in kind. A label shows the last eight
characters typed and the benchmark types one character over and over, so from the ninth on a
tile is made again to the prims it had: of the 180 frames of its three seconds 8 were drawn,
and render went from 0.03 ms a frame to 0.00. The benchmark records every frame worked out,
drawn or not.

What it costs: a run is kept as 48 bytes for the frame and 48 for the last one drawn, and the
two are compared once a frame.

What it does not do:

- **A wake still works a frame out.** The view of what woke runs, and the frame's layout and
  list are gone through for it, which G115 to G117 made small, and a frame is taken from the
  window. A behaviour that comes back from an await marks its component whatever it then does:
  only the toolkit's own adapters can wait without that (`detail::quiet_t`, G43), and a
  program has no way to say that it changed nothing.
- **A program that shows a `texture_t`** is drawn at every wake, as before.
- **The same picture by other pages** is taken for another: a page made again with the prims it
  had, under a new id, as when a box starts to clip. What is compared is the list, not the
  pixels.
- A window that is wholly covered by another is drawn when it changes, as before: no backend
  says that it is covered.

Tested, in `test/test_ui_frame.cpp` on the null backend, with a renderer that counts what it is
given. A press that changes nothing is a frame that is worked out and not drawn, with no
render, no present and nothing sent in what it says it cost; one that makes a box wider is
drawn, the next, which leaves it so, is not, and one that moves six prims, each as it was under
the id it had, is. An expose event alone is a frame drawn, a frame the window marks as damaged
is drawn with nothing changed, and so is one asked for with `request_frame`. The same prims at
the same place are drawn again when the box around them starts to cut them, and when they are
scaled. Boxes placed by the root in a window that comes to another size are drawn again with
every prim as it was. A frame that shows a texture of the program's is drawn at each wake. An
image whose pixels change where they are, and text that changes in a chunk far below the
window, are each a frame drawn that shows what the one before did, and the renderer is given
the new glyphs and the new pixels by it. A renderer that takes over from one that failed is
given the frame, though it shows what the other had drawn. And what a lazy child comes to show
is drawn: its view runs as the list is made (G112), after the views, and the frame is compared
after that.

Each fails with its part broken, 16 ways: every frame drawn; the window's word that its picture
is lost not heard, by the event or by the frame; a renderer that takes over not counted as
one; a texture not looked for; the runs not compared, or compared without the page, without
the place, or without the scale; what is unsent in the glyph atlas, or in the image atlas, not
looked for; the window's size not compared; the last frame's runs, its sizes, or that it was
drawn, not kept; and `presented` saying what it should not. Two parts of the comparison have no
test that fails without them, a run's clip and its range of prims: each changed alone would
need a page that is cut otherwise or drawn in part with its id as it was, and every way found
to change one makes the page again under another id. `window_t::drop_frame` has no test
either: the null backend and Windows pace by a clock.

The whole suite, 313 cases, runs as before, with frames that are not drawn among those
its tests wait for.

Not verified: Linux and macOS, where this has not been compiled, `frame_dropped` in the
Wayland backend least of all; any renderer but Direct3D 11, though none was changed; whether a
WebGPU canvas keeps its picture through frames that draw nothing; and the examples by hand.
The figures above are from messages posted to the window, not from a hand on the mouse.

## G119. Every box is listed for drag formats only while a pressable names some

G112 to G118 were pushed from Windows and did not pass on the two systems they had not been
built on. On Linux `src/ui.cpp` did not compile: `std::memcmp` with no `<cstring>`, which
MSVC's headers bring in by another way. On macOS four tests of what a frame goes through
failed, each counting every box where it expected the one that changed, and the same four fail
on Windows when a test that names drag formats is run before them (`-ob=name`).

That was G102's latch. "No frame looks for names until some view has given some" was a flag of
the process, which the first `take_formats` set and nothing cleared, and with it set every
frame lists every box (`all()`, G117) to find the pressables that are shown and name formats.
On macOS `test/test_cocoa.mm` names one and comes before `test/test_ui_frame.cpp`; on Windows
the tests that name some come after it. The tests were right about the frames they measured
and wrong to depend on what had run before them. A program was no better off: one drop zone,
shown once and long gone, left every frame of every window listing every box.

Now:

- **The flag is a count** of the pressables that name formats (`detail::formats_named`).
  `take_formats` counts one in when it is given names and out when it is given none, and a
  pressable that still names some is counted out when it is destroyed. A move leaves the names
  with the pressable that had them, as before, so that is where they are counted.
- **A frame lists every box for formats while the count is not zero**, whether or not the
  pressable is shown: without the list the runtime cannot tell that it is not in its window.
  And once more after the count is zero, if the window was last told some names, to take them
  back (`_reported_formats`).
- The count is atomic. The flag was written by whichever thread a view named formats on.

What it does not do: while one pressable names formats anywhere in the process, every frame of
every window still lists every box. Knowing which runtime shows it, and looking again only
when a box that names some is placed or let go, is not done.

Tested, in `test/test_ui_frame.cpp` on the null backend. With a view that names a format, a
frame in which one cell changes lists all 32 boxes. When the view takes its names back, the
next frame lists them once more and the window's list is empty, and the frame after places the
two boxes that changed. Named again and shown no more, the window's list is empty and the 31
boxes that are left are still listed. With the view destroyed a frame places the two boxes
that changed. Each part fails without its line, 4 ways: names taken back not counted out, a
pressable destroyed not counted out, names given twice counted twice, and the window not told
once more. The four tests that failed on macOS pass on Windows in the order that failed them,
and the whole suite passes in the order of its files and in the order of its names.

## G120. A frame the renderer had nothing to draw into is not taken for drawn

A renderer that cannot draw a frame is not always a renderer that is lost. Metal passes a frame
over when no drawable comes in time, or one of another size does. Vulkan does when its swap
chain is out of date, cannot be made, or is none for a window that is minimized. Direct3D does
when the window is minimized, and its frame is not shown when nothing shows the window
(`DXGI_STATUS_OCCLUDED`). WebGPU does when the canvas gives no texture, and all of them when
the framebuffer has no size. Each returns true from `render`, as it must: false is a lost
device, and makes a new renderer (G88). "The frame is skipped, and the next one draws", as
`src/ui_metal.mm` has it, and until G118 the next one did, since every wake was a frame drawn.

Since G118 a frame that shows what the last one drawn shows is not drawn, and the frame loop
took every `render` that returned true for a frame drawn. A frame that was passed over was
then the last one drawn, as far as the loop knew, and the window went on showing the one
before it for as long as nothing in it changed. Found by reading the renderers after G118
failed a test on macOS, not by a window seen to do it.

Now:

- **`renderer_t::presented()`** says whether the last `render` gave the display the frame. It
  is true unless a renderer says otherwise, and each of the six says so on the paths above.
- **A frame that was given and not presented is not noted as drawn** (`runtime_t::drawn`), so
  the next frame is drawn whatever it shows, as every frame was before G118.
  `frame_stats_t::presented` is false for it, and the window is told that nothing came of the
  frame it gave (`window_t::drop_frame`): on Wayland nothing was committed, so the frame
  callback would not come.
- Its `render`, `sent` and `present` are the renderer's, as they were: it was called.

Tested, in `test/test_ui_frame.cpp` on the null backend, with a renderer that passes over the
second frame it is given, keeping chunks and not. That frame is worked out and not presented;
the next shows what it showed and is drawn; and the one after that, which shows the same, is
not. It fails with the loop taking every frame given for drawn.

Not verified: the paths themselves. Each renderer was changed by a flag set where it returns,
and none of the conditions was made to happen: no test takes a drawable away from Metal, puts
a swap chain out of date, or covers a Direct3D window.

## G121. The documentation is Markdown in `docs/`, built into a site by a script that checks it

vui had a README, this file and the comments in its headers. Nothing took a reader from "what
is this" to a program of their own, and nothing listed what the toolkit has by what it is for.

Now there are three kinds of page under `docs/`, 28 in all: a start (an overview, a first
program, and the model on one page), an example page for each of twelve programs in
`examples/`, and a reference of eleven pages grouped by task, not by header. They are published
at `jorgen.github.io/vui/docs/` by the Pages workflow, beside the web demos, and the README
links to them.

- **The pages are written by hand.** A reference generated from the headers lists what is
  there in the order it is declared, which is what the headers already do. These say what a
  thing is for, show its declaration, and then how it is used.
- **What a page quotes is checked.** A code block that follows `<!-- from: path -->` is a
  quote: every line of it has to be in that file, in that order, or the build fails.
  Whitespace, `[[nodiscard]]`, `noexcept`, a leading `inline` and a trailing `;` or `{` are
  not compared, and a line of `...` stands for what is left out. So a declaration in the
  reference and the code on an example page are the source's own lines, and a change to a
  header that a page quotes fails the build until the page follows.
- **`docs/build.py` is the generator**, 300 lines on Python-Markdown and Pygments, both pinned
  in `docs/requirements.txt`. It also fails when `docs/nav.txt` names a page that is missing,
  when a page is in no section of it, and when a link goes to a page or a heading that is not
  there. MkDocs or Sphinx would have brought a theme to fight and no check of the quotes;
  pandoc is 2.9 here and 3.1 on the runner.
- **The sources read on GitHub as they are.** Links between pages are relative links to `.md`
  files, which the build turns into `.html`; a link that leaves `docs/` becomes one to the
  file on GitHub.
- **`examples/ui_hello.cpp`** is new: the smallest program with a component in it, which the
  start pages quote whole. It takes no frame limit, so it is built everywhere and run by no
  test.
- **CI builds the pages too** (the `docs` job), so a quote that has gone stale fails the
  commit that made it so, and not only the site.

Checked. The build reports no problem on the 28 pages. With one quoted line altered it names
the page, the line and the file; with a link to a heading that does not exist it names both.
`vui_ui_hello` builds and runs on Windows. The CMake in "Get started" was configured and built
as a project of its own against the repository. Every type that the five public headers
declare outside `detail`, and every free function, is named in the reference, but for types
private to a class and for `prim_kind_t` and `run_prims` of the display list: measured once
with a script, which is not part of the build.

Not verified: that the prose is right. Each statement was written from the headers and the
examples, and nothing checks it but a reader. Member functions were not counted. The
screenshots in `docs/img/` were taken by hand on Windows and will age. `examples/hello_window`
has no picture: a window presented through GL came out white in every capture tried on this
machine, and whether that is the capture or the window was not found out.

## G122. `pressable_t` is `input_source_t`

The name said one of the things it does. A box names it in `events`, and through it a behaviour
hears presses, drags, hovering, the wheel, keys, typed text, drops and where the box is. It also
holds what a view draws by: hovered, held, focused. A text field had a "pressable" that nothing
presses, and so had a drop zone and a box that only wants its size.

Now it is `input_source_t`. Every event already called it that (`press->source == &inc`), and
it stands beside `event_source_t<T>`, where a component's own events come from. In comments and
in the documentation it is "an input source". The box's field is still `events`, and the tags
`focusable`, `text_input` and `raw_input` are as they were.

The decisions before this one keep the old name, as they keep everything else they said. The
case of `examples/ui_tree.cpp` that their tables call "moved a unit, every cell pressable" is
now "moved a unit, every cell with an input source".

Tested: nothing new, since nothing does anything new. The suite passes on Windows as it did, and
the documentation builds, which checks every line it quotes against the sources. Not verified:
Linux and macOS, which this was not built on; `test/test_wayland.cpp` and `test/test_cocoa.mm`
had the name replaced like the rest.

## G123. One public namespace: `vui::ui`, `vulkan`, `metal` and `d3d12` are gone

The toolkit was in `vui::ui` and the graphics entry points in `vui::vulkan`, `vui::metal` and
`vui::d3d12`. Every example began with `namespace ui = vui::ui;` and then had two prefixes to
keep apart: `vui::key_event_t` but `ui::press_event_t`. Everything a program names is now in
`vui`.

Three names stood in the way, because both layers had them:

- **`button_t`** was the pointer's buttons and the button widget. The enum is
  `pointer_button_t`, beside the `pointer_button_event_t` that carries it. The widget keeps the
  name.
- **`subscription_t`** was a window's subscription to a pack of event types and the toolkit's to
  one type on some sources. They cannot be one: `subscription_t<key_event_t>` already meant
  both, and they differ in what they wait on, in when they end (the window closing, the scope
  being cancelled) and in what they offer (`dropped()` is only the window's). The window's is
  `window_subscription_t`. A program hardly writes its name: it writes
  `auto keys = window.subscribe<...>()`.
- **`drop_event_t`** was two structs with the same fields, but that the toolkit's also had
  `source` and `from_here`. They are one, in `vui/events.h`, with those two last: null and false
  from a window, set by the toolkit. `events.h` declares `class input_source_t;` for it. The
  fields keep the window's order, so the backends build it as they did; a program that built
  the toolkit's by position, `source` first, must change, and none here did.

The graphics functions carry their namespace as a prefix, as `vulkan_texture`, `d3d11_device_t`
and the others in the toolkit already did:

| Was | Is |
| --- | --- |
| `vulkan::get_instance_proc_addr_t` | `vulkan_get_instance_proc_addr_t` |
| `vulkan::required_instance_extensions` | `vulkan_required_instance_extensions` |
| `vulkan::create_surface` | `vulkan_create_surface` |
| `vulkan::device_uuid` | `vulkan_device_uuid` |
| `metal::create_layer` | `metal_create_layer` |
| `d3d12::swap_chain_config_t` | `d3d12_swap_chain_config_t` |
| `d3d12::create_swap_chain` | `d3d12_create_swap_chain` |
| `d3d12::resize_swap_chain` | `d3d12_resize_swap_chain` |

`vui::ui::detail` is `vui::detail`, where the window layer's `detail` already was; the one
name both had, `subscription_awaitable_t`, is `window_subscription_awaitable_t` for the
window's.

What did not change: the headers are still `<vui/vui.h>` and `<vui/ui/ui.h>`, the libraries
still `vui` and `vui_ui`, and the CMake targets still `vui::vui` and `vui::ui`, which is CMake's
notation and no namespace. The decisions before this one keep the names they were written
with.

Tested: nothing new. On Windows the whole tree builds and the suite passes as before; the web
build compiles and links; the documentation builds, which checks every line it quotes. On
Linux every source but the two backends was compiled without linking by g++ 16, which is as far
as a machine without the X11 and Wayland headers goes. Not verified: `src/backend_x11.cpp`,
`src/backend_wayland.cpp`, and everything of macOS (`src/backend_cocoa.mm`, `src/ui_metal.mm`,
`test/test_cocoa.mm`, `test/test_ui_metal.mm`, `examples/metal_clear.mm`), where the names
were replaced by the same rules and nothing compiled them.

## G124. `vui::internal` is the library's own; `vui::detail` is what a public header must show

Everything that was not public was in `detail`: the classes behind `window_t` that `vui.h`
defines, and with them the X11 backend, the Vulkan renderer and the text engine, which no
header a program includes ever mentions. A reader of a header could not tell the part of the
library it leans on from the part it has no business with. (`private` would have been the name,
but it is a keyword.)

Now there are three namespaces, and what a name is in says who may see it:

- **`vui`**: what a program names.
- **`vui::detail`**: what a public header (`src/vui/`) has to define or declare, and a program
  should not name. The bodies of templates (`source_t<E>`, `subscription_core_t<E>`), the
  classes behind the handles (`window_impl_t`, `display_impl_t`, `gl_impl_t`), and the
  functions a template calls into the library by (`scope_runtime`, `ready`, `run_root`).
- **`vui::internal`**: what the sources under `src/` declare for themselves. The backends, the
  renderers, the text engine, the dock manager, D-Bus (`internal::dbus`), the portal, the
  shaders (`internal::shaders`).

A public header names an internal type only to point at it. There are three: `runtime_t`,
`slot_t` and `font_data_t`, declared in `ui.h` and defined in the sources. They could have
stayed in `detail` on the ground that the header declares them, and then `ui.cpp` would have
been cut into pieces, a `detail` block for each of them between the `internal` blocks of what
they are made of. As it is `ui.cpp` is one `internal` block, with the twelve functions `ui.h`
declares in a `detail` block at its end.

How the sources say it:

- A source that uses many `detail` names has `using namespace detail;` at the top of its
  `internal` block: the five backends, `display.cpp` and `ui.cpp`. One that uses a few writes
  `detail::`, and so does every private header.
- What a public header declares in `detail` and a source defines is in a `namespace detail`
  block of that source, and says `internal::` for what it uses: the members of
  `window_impl_t` and `display_impl_t` in `display.cpp`, of `text_editor_t` and `menu_t` in
  `ui_widgets.cpp`, `make_gl_context` in `context.cpp`, `docked`, `undock` and `redock` at the
  end of `ui_dock.cpp`.
- `vui/backends.h`, which declares the backends' factories and which only sources included, is
  `src/backends.h`. A header in `src/vui/` is one a program may include.
- The generators in `cmake/` write the shaders into `vui::internal::shaders`, as the committed
  headers have it.

The tests reach in as they did, now by the right name: `vui::internal::render_offscreen_vulkan`,
`vui::internal::text_engine_t`, `vui::internal::set_walk_check`. The decisions before this one
say `detail::` for all of it, and are left as they were written.

Tested: nothing new. On Windows the whole tree builds and the suite passes; the web build
compiles and links; on Linux every source but the two backends compiles without linking under
g++ 16 and clang 23. One test, "ui frame: a popup takes the presses over what it covers", fails
when the machine is busy: 7 runs of 8 with ten compilers running beside it, and 6 of 8 with the
tests of the commit before these three. It waits 40 ms for a frame; with the machine quiet both
pass (`NEXT.md`, section 3).
Not verified: `src/backend_x11.cpp` and `src/backend_wayland.cpp`, which need headers this
machine has not got, and everything of macOS. In those the whole file is one `internal` block
with the using-directive, and every `detail::` left in them was checked by script to be a name
a public header declares; no compiler has read them.

## G125. A program lends its WebGPU device, and a finger is a pointer

WebGPU was the one renderer left that made its own device and no other, so a program that draws
with its own GPU code could show its picture everywhere but in a browser.
`run_config_t::webgpu_device` lends the instance, the adapter and the device, and
`vui::webgpu_texture(view, format)` is what a `texture_t` shows (G107). The three are lent
together because each is asked for something: the instance makes the canvas's surface, the
adapter says what the surface offers, and the device draws. The renderer takes a reference to
each. A missing one is refused with its name.

A device has one queue in WebGPU, so there is none to lend and nothing to say about order: what
the program submitted before a frame runs before it, and WebGPU itself sees to the barriers.

The view is bound where the image atlas is for its one draw, as everywhere else. In WebGPU that
is a bind group, which also names the glyph atlas and the constants, so the renderer makes one
for each texture in a frame and lets go of it once the frame is submitted. Keeping them would
mean making them again whenever an atlas or the constants' buffer is replaced, to save one small
object a frame. A view cannot be asked for its format, so it is given, as Vulkan's is.
`native_texture_t::keep` holds a reference to the view, and the submitted frame holds what it
draws, so the program may let go of its texture at any time.

**A lost device.** The callback that hears of it is given when the device is made, so it is the
program's. The renderer asks instead, before each frame, whether the device's future for it has
come (`wgpuInstanceWaitAny` with no time to wait, which a browser allows). It then reports
`"lost: ..."` like any other, does not get a second renderer on the same device, and stops.

**Touch.** The web backend listened to the mouse, and a browser makes mouse events of a tap but
not of a finger that moves, so nothing could be dragged or scrolled on a phone. The first finger
now is the pointer with its left button held, and its touches are kept from the browser, which
would send the tap again as a mouse. There is no pointer once the finger is up, so the
pointer leaves the window then and nothing stays hovered. A second finger ends the press where the
first one is and nothing more is reported until every finger is up: a pinch is not a pointer's
to describe, and an event for it is left until a second platform has one to report. A page can
listen to touches itself meanwhile.

Tested: the web build compiles and links with the examples, and a map renderer that lends its device
shows its picture through this in Chrome, dragged and its buttons pressed by injected touches. With
the device destroyed under it, the program heard of the loss and made another. There is no
automated test in a browser, as there is none for the rest of the web build. The native suite
passes on Windows; nothing native changed but the headers.

## G126. A held button has the mouse again after Windows took it away

The Win32 backend counted the buttons that were down and called `SetCapture` when the count left 0.
Windows takes the capture away when it pleases, and the release is then never told: the count stayed
above 0, and no press in that window had the mouse again, so a drag ended at its edge. The buttons are
a set now, a press takes the capture whenever the window does not have it, and a move, which says what
is down, is asked about a button whose capture is gone. If it is down the window has the mouse again;
if not, its release is reported there. `WM_CAPTURECHANGED` is not taken for a release: the button may
still be down, and a release that nobody made could press what is under it. OLE's own drag is left out,
as `run_drag` says when its button is up.
