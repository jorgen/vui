# vui

A window library on the vio event loop. Windows, input and frames are awaited from coroutines on
the same loop that runs sockets, timers and files. `DECISIONS.md` in this directory records each
choice and its reason.

## Goals

1. One loop. Window-system events wake the same `event_loop_t` as I/O; there is no second thread
   and no second loop to hand work across.
2. Everything is awaited: a frame to draw, input, a resize, a close request.
3. One interface for what every window system does: create, title, size, position, visibility,
   fullscreen, minimise and maximise, cursor, clipboard and the primary selection where there is one
   (G79), content scale.
4. Rendering contexts for OpenGL, Vulkan, Metal and Direct3D 12, set up from a window, and the
   handles OpenCL and CUDA need to share with them.
5. macOS (Cocoa), Windows (Win32), Linux on X11 and on Wayland.
6. No hard link to a graphics API. GL, EGL and Vulkan are loaded at run time, so a program that
   never asks for one does not need it installed.

## Example

```cpp
vio::event_loop_t loop;
auto display = vui::display_t::open(loop);
auto window = vui::window_t::create(*display, {.title = "hello", .size = {800, 600}});

auto draw = [](vui::window_t &window) -> vio::task_t<void> {
  auto gl = vui::gl_context_t::create(window, {});
  while (auto frame = co_await window.frame())
  {
    gl->make_current();
    render(frame->size);
    gl->swap_buffers();
  }
}(*window);

auto read_keys = [](vui::window_t &window) -> vio::task_t<void> {
  auto keys = window.subscribe<vui::key_event_t, vui::text_event_t>();
  while (auto event = co_await keys)
    handle(*event);
}(*window);

auto wait_close = [](vio::event_loop_t &loop, vui::window_t &window) -> vio::task_t<void> {
  auto requests = window.subscribe<vui::close_request_t>();
  co_await requests;
  window.close();
  loop.stop();
}(loop, *window);

loop.run();
```

`frame()` works like `requestAnimationFrame`: each await asks for one frame, and it resolves at
the next point the display can show one. Awaiting it in a loop renders continuously; awaiting it
only after a change renders on demand. A window that was exposed or resized resolves the next
await at once.

Everything else a window reports is read through subscriptions: input, `resize_event_t` and
`close_request_t`, the alternatives of `window_event_t`. `subscribe<Ts...>()` names the types it
wants and yields `std::optional<T>` for one type, `std::optional<std::variant<Ts...>>` for several,
and every window event for `subscribe<>()`. Each subscription has its own queue: every one sees
every matching event that arrives after it was made, independently of the others, in order. An
event of a type nobody subscribed to is not kept. A pointer move, resize or close request that
arrives straight after another of its kind replaces it, so a burst of sizes reaches a reader as
the latest one. A close request leaves the window open until the program closes it.

Every await, a frame or a subscription, yields `std::nullopt` once the window has closed, so
`while (auto event = co_await keys)` and `while (auto frame = co_await window.frame())` end
exactly then.

## Examples

`examples/`, each built as `vui_<name>`. Each takes an optional limit (frames or
milliseconds) and quits after it, which is how CI runs them.

| example | shows |
|---------|-------|
| `hello_window` | a GL context, keys, clicks, resize and close in five coroutines |
| `input_echo` | every input event through three typed subscriptions, cursor shapes, clipboard copy and awaited paste |
| `windows_and_network` | two windows and a TCP server on one loop; text that arrives over TCP becomes the window titles |
| `vulkan_clear` | an instance from `required_instance_extensions`, a surface, a swapchain rebuilt on resize, and the device UUID CUDA matches |
| `metal_clear` | a `CAMetalLayer` from `metal_create_layer`, cleared every frame (macOS) |
| `d3d12_clear` | a swap chain from `d3d12_create_swap_chain`, resized with the window, and the adapter LUID CUDA matches (Windows) |

## The loop

The window system joins the loop in one of two ways.

**Linux.** The X11 or Wayland connection is a socket. It is added to the backend like any other
socket. A before-block hook flushes requests and dispatches what was read. Nothing else changes.

**macOS and Windows.** The window system wants its own wait: `nextEventMatchingMask` on macOS,
`MsgWaitForMultipleObjectsEx` on Windows. The loop gets a *host wait*: when one is set, the loop
blocks in the host wait instead of in the backend, then polls the backend without blocking.

- macOS: the kqueue descriptor is a `CFFileDescriptor` on the main run loop. When it fires, it
  posts an empty application event, which ends the wait.
- Windows: an I/O completion port cannot be waited on together with the message queue. A
  forwarder thread waits on the port, puts each packet it takes straight back, and posts a message
  to a hidden window, which ends the wait. Electron drives libuv the same way.

### Modal loops

Resizing a window by its border runs a loop inside the window system on both macOS and Windows,
and the program's own loop does not run until it ends. Animations stop and a resized window shows
stale content.

vio runs turns from inside those loops. On macOS the descriptor source and a deadline timer are
registered in the common run-loop modes, so they also fire during live resize. On Windows the
forwarder's message reaches the hidden window inside the modal loop too, and a `SetTimer` started
on `WM_ENTERSIZEMOVE` covers deadlines. Each runs `vio::loop_run_nested()`, one turn that never
blocks and skips any stage already on the stack.

### Resuming coroutines

The window system's callbacks only record events. A before-block hook resumes the waiters, after
the dispatch hook in the same turn. A coroutine may therefore close its window, or drop the last
handle, without pulling storage out from under a callback that is still running. The QUIC
coroutine layer works the same way.

## Frame pacing

| platform | source of frames |
|----------|------------------|
| Wayland  | `wl_surface.frame` callbacks |
| macOS    | a loop timer at the screen's refresh rate (`NSScreen.maximumFramesPerSecond`) |
| X11      | a loop timer at the monitor's refresh rate (XRandR) |
| Windows  | a loop timer at the monitor's refresh rate (DWM) |

A frame is never delivered to a window that is minimised or hidden.

## Rendering contexts

| API | Linux | macOS | Windows |
|-----|-------|-------|---------|
| OpenGL | EGL | NSOpenGLContext | WGL |
| Vulkan | `VK_KHR_xlib_surface`, `VK_KHR_wayland_surface` | `VK_EXT_metal_surface` | `VK_KHR_win32_surface` |
| Metal | | `CAMetalLayer` | |
| Direct3D 12 | | | DXGI flip-model swap chain |

For Vulkan, the library reports the instance extensions a window needs and creates the surface
from the program's instance. It never creates the instance or device; those choices belong to the
program. Direct3D 12 is the same: the program gives the command queue and gets a swap chain.

## OpenCL and CUDA

Sharing is set up on the window-system side only:

- OpenCL: the `cl_context_properties` for `cl_khr_gl_sharing` (`CL_GL_CONTEXT_KHR` with
  `CL_EGL_DISPLAY_KHR`, `CL_WGL_HDC_KHR` or `CL_CGL_SHAREGROUP_KHR`) from a GL context.
- CUDA: the device that drives a window is found by matching identifiers: the LUID of a DXGI
  adapter on Windows, the UUID from `VkPhysicalDeviceIDProperties` for Vulkan.

Neither OpenCL nor CUDA is linked or loaded by the library.

## UI toolkit

A declarative toolkit on top of the window layer, in `vui/ui/ui.h` and `src/ui.cpp` as its own
target, `vui_ui`, so the window layer stays free of any toolkit. Phase 6 is in;
`examples/ui_counter.cpp` and `test/test_ui.cpp` show it. It is not immediate mode. A UI is described with
struct literals, and its behaviour is coroutines awaiting events.

### Components

A component is one struct that holds its state, a `view()` that describes it, and an optional
`behave()` that reacts to events. There is no separate model or controller.

```cpp
struct counter_t
{
  int count = 0;
  vui::input_source_t inc, dec;

  vui::node_t view() const
  {
    return vui::row_t{.gap = 8, .children = {
      vui::box_t{.size = {60, 60}, .color = dec.held() ? dark_red : red, .events = dec},
      vui::box_t{.size = {60, 60}, .color = green, .events = inc},
      vui::box_t{.size = {20.f * count, 60}, .color = grey},
    }};
  }

  vui::behaviour_t behave(vui::scope_t &scope)
  {
    auto presses = vui::subscribe<vui::press_event_t>(inc, dec);
    while (auto press = co_await presses)
      count += press->source == &inc ? 1 : -1;
  }
};

co_await vui::run(*window, counter_t{});
```

`view()` is `const`: it describes and never mutates. `behave()` runs once, for the life of the
component, and keeps its state in ordinary members. React's hooks, stale closures and effect
dependencies all exist because a function component re-runs. Here only the stateless half
re-runs. A one-line handler can sit in the literal as a plain callback in `on_press`. Since the
view is const, its `this` is too, so for now such a handler has to `const_cast` to mutate its
component; a better spelling is open. Logic that spans several events, such as a drag, a
press-and-hold, or a press that waits for a reply, belongs in `behave()`.

The node types are plain aggregates, so a tree is written with designated initializers. The
recursion is legal because `std::vector` accepts an incomplete type:

```cpp
struct node_t;
struct box_t    { extent_t size; color_t color; event_ref_t events; ...; edges_t padding;
                  align_t align_x, align_y; std::vector<node_t> children; };
struct row_t    { int gap = 0; align_t align; edges_t padding; std::vector<node_t> children; };
struct column_t { int gap = 0; align_t align; edges_t padding; std::vector<node_t> children; };
struct node_t : std::variant<box_t, row_t, column_t, mount_t, text_t, icon_t, at_t, polyline_t> { ... };
```

**Layout** (G41) is content-sized and one pass, children first: nothing hands a child a size to
fill. A row or column lays its children along it with `gap`, inside `padding`, and places each
across by `align` -- start, center, end, or for a row baseline, which lines up the first text
baseline of each child to the pixel. A box with children holds them inside its padding, aligned by
`align_x` and `align_y`, overlapping; its `size` is then a minimum, which is how a label sits centred
on a button. `at_t` places its children at an offset that may be fractional, which is what lets a
plot's bars scroll smoothly. Positions are `float` throughout; hit testing rounds them.

**Flex** (G42): a node may be given a size by its parent. A row or column shares what is left along
it between children with `grow` (boxes, rows, columns, and `spacer_t`), and `align_t::stretch`
gives each child its whole breadth; a box stretches its children with `align_x`/`align_y`. The root
is given the window. Only a container that hands out space measures its children first -- placed
and taken back, cached per frame -- so the rest stays one pass. A mounted child is laid out for
what it was given, and laid out again only when that changes. Not yet: shrinking below the natural
size, or wrapping.

Field order is API, since designated initializers must follow it.

### Widgets

`vui/ui/widgets.h` (G46) holds `button_t`, `checkbox_t` and `combobox_t`, written as ordinary
components. They are controlled: the parent holds the value, mounts the widget with it as props, and
applies the change the widget asks for through an event.

```cpp
vui::mount(quality_box, {.options = {"Low", "High"}, .selected = quality})
...
auto picks = vui::subscribe<vui::select_event_t>(quality_box.changed);
while (auto pick = co_await picks)
  quality = int(pick->index);
```

Two things in the runtime exist for them. **Focus**: a `input_source_t{vui::focusable}` is focused
by a press or by Tab, is sent every key as a source of `key_event_t`, and is pressed by Space.
**Popups**: `vui::mount(menu).on_top(dismiss)` is placed by its parent but takes no room, is drawn
and hit-tested over everything, is kept inside the window, and sends a press anywhere outside it to
`dismiss`. `examples/ui_widgets.cpp` is a settings form using all three.

`drawer_t` (G110) is a widget that holds a component of the program's: a panel over the left edge
of the box it is put in, with the controls beside a picture in it. Its content is a mount among
its props (`.content = vui::mount(controls, {...})`), a handle shuts and opens it with a slide, its
edge is dragged to another width, and it scrolls what is taller than it. `open` and `width` are
the parent's, as with the rest.

Panels that leave their window (G111): `vui::mount(child).dockable({.title = "Inspector"})` shows
the child under a tab, and the tab is dragged to take the child, with everything it mounts, into
a window of its own, or onto another panel to share its place, beside it or among its tabs. Its
behaviours run through all of it: the slots move from the one window's runtime to the other's.
Where the parent mounts it is its home, where it returns when its floating window is closed; a
double click on its tab takes it out, and back to where it was last docked. A
home that holds nothing takes no room. `vui::mount(document).dock_space()` makes a child what
panels are docked around: one dropped on a side of it stands there at its own size, and the
child has the rest. A drag over a window shows where the panel can go in squares: five over a
panel, four over a dock space, and one for each home that holds nothing where the window shows
no dock space. `dock_t::style` says how a
panel's tab and strip are drawn where the theme is not wanted.
`vui::docked`, `vui::undock` and `vui::redock` ask and move from code. The drag is the window
layer's `start_local_drag`, which takes the floating window along with the pointer: by the
display's own doing on Windows, X11 and macOS, through `xdg_toplevel_drag_v1` on Wayland.
`examples/ui_dock.cpp` shows four panels around a document.

Lazy mounts (G112): `vui::mount(child).lazy(size)` is a child whose view runs only while the place
its parent gave it is in view, in the frame that brings it there, and whose output is let go of
once it is well out of view. The mount states its size, since the parent's layout cannot ask a
child that has not run. A component with a `vui::rect_t in_view` member is told what part of it
is in view, and makes that part: a list of any length is one such child. `examples/ui_chips.cpp`
mounts its tiles this way.

File dialogs (G81): `co_await window.file_dialog(options)` asks the window system (the common item
dialog, an NSOpenPanel sheet, the desktop portal), and `vui::file_dialog` falls back to
`vui::file_picker_t`, a dialog drawn by the toolkit, where there is none.

Text came next (G50): `vui::label`, `line_edit_t` and `text_edit_t`, the last two in the
fixed-width font so that a column is an advance and caret, selection and slicing are arithmetic.
The line edit is controlled like the rest. The text edit holds its own lines, because a document
copied through props costs as much as the document, and a parent changes it through methods that
take a scope. What the runtime gained for them: `box_t::clip`, a grid mode on `text_t`, drag,
wheel and ordered `typing_event_t` input on input sources, `input_source_t::bounds()`, and
`vui::invalidate(scope, component)`. `examples/ui_text.cpp` shows them together.

### Cells

A terminal's screen, for yat (G74-G77): too many pieces for a node each, and no shaping wanted.
`canvas_t` draws a `paint_t`, a value-type list of commands in logical units: filled rectangles,
glyphs by code point in a font at a size, and decoration lines. Every edge and baseline lands on a
whole pixel from one anchor, so cells meet with no seam, and a paint is converted once and copied
while it is unchanged, so a view that runs again for a blinking cursor costs the grid nothing.

```cpp
auto paint = std::make_shared<vui::paint_t>();
const auto cell = font.cell_metrics(15, scope.scale());
const auto bold = paint->font(font.styled(vui::font_style_t::bold), 15);
paint->rect(x, y, cell.width, cell.height, background);
paint->glyph(bold, x, y + cell.baseline, U'A', foreground);
paint->line(vui::line_style_t::curly, x, y + cell.underline, cell.width, cell.underline_thickness, red);
// in view(): vui::canvas_t{size, paint}
```

`font_t::styled` finds a family's bold and italic files, or synthesizes them (G75); `cell_metrics`
gives a cell of whole pixels with the font's own decoration places (G74, G76); a code point the font
lacks comes from a short list of system fonts (G77). For its input a terminal takes
`input_source_t{vui::raw_input}`, which keeps Tab, and `mouse_event_t`, every button pressed and
released on the input source that took it (G78). `examples/ui_cells.cpp` draws a styled grid with
all of it.

### Two trees

- The **component tree** is retained. `vui::run` owns the root, children are members of their
  parent, and `vui::list_t<T>` holds dynamic children at stable addresses. Identity is that stable
  ownership, so there are no reconciliation keys and no diffing. Interaction state (hovered, held,
  focused) lives in the event source, for example `input_source_t`, which a view may read.
- The **node tree** is disposable. Each component caches its last `view()` output. A
  `vui::mount(child)` in that output is a reference to the child component, not the child's nodes.

At a frame, only dirty components re-run `view()`. A parent that re-runs mounts the same child
again and does not rebuild it. Layout and drawing walk the stitched result and are whole-window
to begin with.

**A `view()` reads only its own component's state.** A parent that reads `left.count` is not
rebuilt when `left` changes, and nothing reports the stale frame. Data flows down as props,
`vui::mount(left, {.highlight = selected == 0})`: those props are part of the parent's output, and
the child is rebuilt when they compare unequal. Data flows up as events: the child exposes a
source and the parent's behaviour subscribes to it.

### Invalidation

`behave()` returns `vui::behaviour_t`, whose promise has an `await_transform`. Every `co_await`
in a behaviour, whether a UI event, `vio::sleep`, a socket read or a QUIC stream, is wrapped, and
the wrapper marks the component dirty when the coroutine resumes. The rule is: **a behaviour that
woke up rebuilds its view.** Being dirty only calls `request_frame()`, so ten wake-ups in one
turn cost one rebuild, done at the frame.

The gap: a nested `vio::task_t` that mutates the component mid-way is not seen until it returns
to the behaviour. `scope.invalidate()` covers that, and changes made from outside a behaviour.

### Behaviours and scopes

A scope is the lifetime of a component. `behave()` is the first behaviour started in it, and
`scope.spawn(b)` starts more. All of them run on the loop thread, so they share the component's
members without locks.

- The promise constructor takes the coroutine's arguments, so it finds `*this` and the
  `scope_t &` there before the body runs. A behaviour without a scope parameter does not compile.
- `behaviour_t` is lazy, unlike `task_t`. `spawn` takes the handle, records it and resumes it at
  once. The child runs to its first suspension before `spawn` returns.
- The scope owns the frames. A finished behaviour moves itself to the scope's finished list at
  `final_suspend`, and the scope destroys it in the beat, never from inside its own stack.
- A spawned behaviour belongs to the scope, not to its spawner, so it outlives a `behave()` that
  returns. A `scope_t` constructed from a parent is a child scope for shorter lifetimes, with
  `cancel()` and `co_await join()`, and the parent's cancellation reaches it.
- `spawn` returns `spawned_t<T>`, which can be awaited for the result. Dropping it does not
  detach the behaviour.
- An exception in a behaviour terminates, as it does in `task_t`. Keeping it in the promise and
  rethrowing it out of `vui::run`, the way a throwing callback leaves `run()` (D52), is still to do.

### Unmount and cancellation

`vio::cancellation_t` (`src/vio/cancellation.h`) shapes this part, in four ways:

- **A token reaches an operation only when the operation is created.** Sleep, DNS, file work,
  TCP connect/write/listen, TLS connect/handshake/write, UDP send, the QUIC operations and
  `http_client` fetch all take a `cancellation_t *` argument. Readers (`tcp_reader_t`,
  `stream_reader_t`, the UDP and QUIC stream readers) take none and have a `cancel()` method
  instead. The window's `frame()` and subscriptions take neither; they end when the window
  closes. So `await_transform` cannot attach cancellation to an operation that already exists.
  A behaviour passes `scope.token()` to what it starts, and binds a reader with
  `scope.bind(reader)`, which registers a callback calling `reader.cancel()`. The
  `registration_t` is RAII and deregisters when the frame is destroyed.
- **Some operations resume inside `cancel()`.** Sleep's callback calls `continuation.resume()`
  directly, while the QUIC operations latch and resume in the beat. So `scope.cancel()` can run
  behaviours on its own stack. It is called only from the beat, never while the framework walks
  the component tree or a scope's lists, and no frame is destroyed until it has returned.
- **A frame parked inside an operation is never destroyed,** because the operation holds its
  handle. Only a frame stopped at the wrapper's refusal (below) is destroyed. A parked operation
  that took no token therefore delays the unmount until it completes. That is correct, only late,
  like the TCP linger (D49).
- `cancellation_t` cannot be moved, so `scope_t` cannot either. It lives in the slot the
  framework holds for the component. A child scope registers a callback on its parent's token.

The unmount itself:

1. The component leaves the tree, because a parent stopped mounting it or a `list_t` erased it.
   It moves to a dying list and is not freed.
2. In the beat, the scope's token is cancelled. Operations holding it resolve as cancelled, bound
   readers are cancelled, and subscriptions on the component's sources yield `std::nullopt`.
3. Each behaviour resumes and runs to its next `co_await`. There, the wrapper's `await_suspend`
   sees the cancelled scope and does not arm the operation. The coroutine stays suspended with no
   one else holding its handle, and the scope destroys the frame after `cancel()` returns. Locals
   are destroyed with the frame, so a socket held in one closes. A `while (true)` loop around a
   sleep therefore ends without checking anything.
4. The component's storage is freed once its scope has no running behaviours, because every
   behaviour holds `this`.

Open question for vio: giving readers a `cancellation_t *` as well would make the token the only
mechanism and retire `scope.bind`.

### Several events at once

- **Several sources of one kind:** `vui::subscribe<press_event_t>(inc, dec)` reports which one
  fired, as `window.subscribe<A, B>()` reports which type arrived.
- **Independent concerns:** `scope.spawn` one straight-line loop per concern. This should be the
  common case.
- **First of several:** `vui::merge(a, b, c)` yields a variant from whichever source has
  something. It is over *sources*, things that queue the way subscriptions do, never over one-shot
  operations: a one-shot operation that loses the race must either be cancelled, which can drop
  what it already read, or carried into the next iteration and armed twice. Timers and sockets
  join through adapters (`vui::every`, `vui::lines`) that keep one operation armed and hold its
  result until it is taken.

### Input and drawing

Layout produces a flat list of `draw_item_t`, one per box. Hit testing walks that list backwards on
the window's pointer events, which arrive in the window system's units and are converted to layout
units first. A press is a down and an up on the same source, with the pointer captured between
them. Hit testing also sets hovered and held. Drawing reads a separate display list, below.

Layout is fixed sizes and row/column stacking. Flex-style grow and shrink comes next. Text is phase
10.

### Rendering

The renderer reads the display list and never reaches into the component layer. Phases 9 and 10,
and the first slice of 11, built what this section describes except where it says otherwise; G24-G41
hold the reasons.

**Two lists, not one.** `draw_item_t` stays what it is: one entry per hit-testable box, walked
backwards for input; since G117 that list is made only when something asks for every box, and
input goes by the entries. Layout also emits a `display_list_t` in painter's order, which is what the
renderer consumes. They differ because one text item will be many glyphs and one plot thousands of
segments, none of which hit testing should walk (G24). Not yet: a clip rect per command, which
scrolling regions and plot areas will need.

**What a frame does** (G29), in `runtime_t::step`:

1. `build` runs the views that are dirty, from a list `invalidate` fills (G115): those nearest the
   root first, each followed by what it left dirty below it. A view that ran takes up what it
   mounts now and lets go of what it mounted before; a slot counts the mounts that name it, and
   one that is left with none leaves at the end of the build, with all that only it mounts.
   `subtree_dirty` is marked from the view that ran up through what mounts it, so an ancestor is
   marked without its view running. Nothing is looked at that did not change.
2. `lay_out` revisits only marked slots. One whose view ran lays out its marked children, then
   places its own output around them in one pass, producing its *entries*: primitives in its own
   coordinates and children at offsets. One that is marked only for what changed below it lays
   out the children on the way to the change, and if each comes out the size it was, for every
   size this layout asked of it, keeps its entries and its size (G117). A clean slot keeps its
   size and entries. There are no constraints yet --
   sizes are fixed -- so a slot's size depends on its output and its children only; flex will add
   the constraints to what the cache depends on.
3. Chunks. The root always holds one; any other subtree holds one from `chunk_threshold` primitives
   (128 by default) and gives it back below half of that. A holder's chunk is its own entries and
   those of every non-holding descendant flattened, cut into segments wherever a holding
   descendant sits in painter's order, and kept in pages of about `chunk_page` primitives (512,
   G116), each a stretch of the holder's entries. A marked holder compares its pages with its
   entries, every page if it was laid out again and otherwise the ones a changed child is in
   (G117), and only a page that is no longer what they make is flattened again, when it is next
   drawn; a clean holder is not looked at. Layout also leaves each slot with what it draws on:
   the box around its prims with shadows, glyphs and antialiasing counted, and the clipping box
   around that; and with the box around what a press can be aimed at in it. Every primitive
   lives in one page, so memory is at most twice the primitives.
4. Assembly records a `run_t` per segment of each page that draws on something in the window: a
   range and the origin it is drawn at. A page, or a chunk below it, that draws on nothing there
   is passed over without a look inside, unless a popup is mounted in it or a lazy child in it is
   near the view. Moving a chunk
   changes its origin and nothing in it. For a renderer that keeps chunks (G114: Direct3D 11 and
   12, Vulkan, GL) the prims stay where they are and the list names the pages; for any other they
   are copied into one array. A lazy child
   (G112) is the exception to the order above: steps 1 and 2 skip its view and give it its stated
   size, and it is here, where its place in the window is first known, that its view runs and it
   is laid out, if it is in view; one that is far out of view lets go of what it had.
5. Each input source is told where its box is and which slot shows it (G117). The slots that moved
   or changed are gone through; one that is drawn where it was, cut as it was, with nothing
   changed in it or below it, is passed over with all it mounts. No view runs for it. There is
   no list of every box unless something asks for one (`on_layout`, Tab, views that name what
   they take from a drag): what is under the pointer is found by going down from the root,
   through the pages and the children that can hold the point.
6. The frame is drawn if it shows something else than the last one drawn (G118): other runs, or
   the same in a window of another size or scale. One that shows the same is not given to the
   renderer and nothing is handed to the display, unless the window says its picture is lost
   (uncovered, resized, shown again), a renderer has just taken over, an atlas has something
   the renderer was not sent, or a `texture_t` is shown, whose pixels are the program's to
   change. So a wake that changes nothing costs the view that woke and a comparison of runs.

So per frame the work that scales with the whole window is a run per page in view; `view()`,
the search for the views to run, layout, flattening, what is sent to the GPU and the boxes
that are placed scale with what changed, a page at a time (G116, G117). A slot one of whose
children comes out another size is laid out again and goes through its own entries once,
however many they are, and when everything in the window moves, every box that takes presses
is placed again. A renderer that keeps chunks (G114) has each page in a range of one
buffer, by the id it was flattened under, and is sent only the pages it does not hold
(`src/ui_prim_store.h`); Metal and WebGPU are still sent every primitive each frame.

**Units** (G35). Layout is in logical units: `frame.framebuffer / frame.scale`, which is the
window's size on Wayland and macOS and its size divided by the UI scale on Windows and X11. The
renderer scales by framebuffer / logical. On a 144 DPI Windows display a 60-unit box is 90 pixels.

**One pipeline so far** (G26). One instanced quad per primitive, of four kinds (`prim_kind_t`). A
shape is computed per pixel: a rounded rectangle with per-corner radii and a border, or a blurred
one, which is a shadow (G37); a circle is a shape whose radii are half its size. Antialiasing is
half a pixel either side of the exact distance; no MSAA. Coverage -- a glyph or an icon -- is a
rectangle of the atlas copied texel for texel and tinted (G39). A segment is a line with round ends,
by its distance; an area is the region under one (G41). A pixels prim is a solid rectangle placed as
a glyph is, whole pixels from a rounded anchor, for a canvas's cells (G74). Colours are authored in
sRGB and blended in linear space (G38). Still to come: arcs in the same pipeline, and phase 11's point-buffer line
pipeline with joins that do not overlap (G28).

**Text** (G27, G39, G40). `text_t` is one line in one `font_t` at a size in logical units; a
`font_t` is a file's bytes and HarfBuzz's face over them, shared freely. Layout shapes it with
HarfBuzz and gets back its size and one coverage prim per inked glyph; FreeType rasterizes each at
size x scale pixels, light hinting, at one of four horizontal subpixel offsets, into an R8 atlas
keyed by font, pixel size, glyph and offset. All of a text's glyphs share one anchor, which the
shader rounds to a whole pixel, so the spacing HarfBuzz gave them survives any scale and any chunk
origin. A new scale empties the atlas and lays everything out again; so does an atlas that fills at
4096 square. `icon_t` is a `path_t` in a unit square, rasterized by FreeType's outline renderer
into the same atlas, so general paths are not needed on the GPU. Shaping runs where layout does,
so only for changed subtrees. Text with no font named uses `run_config_t::font`, else
`font_t::system_default()`. `src/ui_text.cpp` is all of it; nothing in `ui.h` names FreeType or
HarfBuzz. A text reports its baseline, a whole number of pixels below its anchor, which is what a
row aligned on baselines lines up. `tight` measures a text by its ink rather than its line, for a
symbol centred on a button (G41). Not yet: bidirectional text, font fallback, wrapping, colour
glyphs -- G40. A grid `text_t` and a canvas do fall back, per code point (G77), and draw COLR colour
emoji from the image atlas (G80).

**Plots** (G28, G41, G44): `polyline_t` is a line through points in a box of a given size, mitred at
its joints (round past a mitre limit of 4, and at its ends), with an optional fill down to the box's
bottom and optional round markers -- one segment prim per segment, one area prim per segment of
fill, one shape per marker, all through the one pipeline. A segment carries the join plane at each
end, shared bit for bit with its neighbour, so a translucent line is drawn once at every joint.
Past four points a pixel column a line is M4-decimated where it is placed. `heatmap_t` is a grid
of values quantized to 256 levels into a region of the glyph atlas and coloured through viridis in
the shader, re-uploaded when its data's version changes. With rules, bars as boxes under `at_t`, and
text for the labels, that makes the scrolling line, bar, scatter and spectrogram plots in
`vui_ui_counter`. A plot rebuilds its prims whenever its data changes. Departures from G28, and
why, are in G44: no point buffer or pan uniform, no triangle-strip fills, no float texture.

**Shaders** (G25, G33): `src/shaders/ui.slang` is the source. `src/shaders/ui_spirv.h` is the
compiled SPIR-V, committed, so building vio needs no shader compiler; `cmake --build <dir> --target
vui_shaders` regenerates it. `-DVUI_FETCH_SLANG=ON` has cmake-dep fetch a prebuilt slangc
2026.21 for the host and the target uses that; otherwise it looks for `slangc` on `PATH`. The
header in the tree is slangc output (G33).

**Vulkan** (G30, G31, G34). `src/ui_vulkan.cpp`: the loader is opened at run time, Vulkan 1.0, a
classic render pass, an sRGB swapchain with FIFO present, two frames in flight, one host-visible
vertex buffer per frame. One `vkCmdDraw` per run, the run's origin pushed as a constant. The
renderer creates its own instance and device unless `run_config_t::vulkan_device` hands it the
program's. `run_config_t::api` picks Vulkan, GL or automatic (Vulkan, then GL), and `on_renderer`
reports which was chosen and why the others were not.

**GL** stays as the fallback (G32), and since G106 draws what Vulkan draws, with the same shader as
GLSL 4.10 core.
Corners are square; shadows, text and icons are skipped.

**Damage** (G36). An expose -- `expose_event_t`, new in the window layer -- wakes the frame loop,
and the frame that follows reuses every chunk and runs no view.

**The atlas on the GPU** (G39). The display list carries an `atlas_view_t`: the pixels, a
generation, and the rectangle changed since the previous list. Vulkan keeps one `R8_UNORM` image,
read with `OpImageFetch` (no sampler), and copies only the dirty rectangle through a per-frame
staging buffer before the render pass; a new generation, a grown atlas, or a frame that was skipped
is a whole upload.

**Backend seam.** Per graphics API the renderer needs about five operations: upload a buffer,
upload a texture region, set a scissor, draw instanced, present. It is not a general rendering
hardware interface and must not grow into one. APIs are loaded at run time as G6 has it.

**Verified so far.** Windows, MSVC, AMD Radeon RX 5700 XT: `test/test_ui_render.cpp` (display list,
chunks, hysteresis, expose, and an offscreen Vulkan render read back pixel by pixel), and
`vui_ui_counter` drawn through the swapchain at 144 DPI and checked by a screen capture. The
chunk-hysteresis and expose tests were each confirmed to fail with their fix reverted. Phase 10:
`test/test_ui_text.cpp` -- Devanagari reordering and Arabic joining from HarfBuzz's own test fonts,
a label and an icon at 1x and 2x, an atlas filling and emptying, and two offscreen renders, one of
which draws a glyph that reaches the GPU only through a dirty rectangle (confirmed to fail with
partial uploads switched off). `vui_ui_counter` now shows labels, a star icon and a line of
Arabic, captured at 144 DPI; that capture is what found the barrier problem in G39, which no test
reproduces. **Not run:** Linux (lavapipe, X11, Wayland) and macOS (MoltenVK) -- Docker was down;
clang-cl `-fsyntax-only` over the phase 9 sources is the only check beyond MSVC. No validation
layer is installed on the machine that ran this, so `VIO_VULKAN_VALIDATION=1` checked nothing.
Layout and the first plots: `test/test_ui_layout.cpp` -- padding, alignment and growth of a box
around its children, rows and columns aligned across, a press on a label reaching its button,
`at_t`'s fractional offset, a polyline's prims and their order, and two offscreen renders: a line
over its fill, and three hundred areas a pixel wide at 1.5x on a fractional origin, every pixel
drawn once. The baseline test in `test_ui_text.cpp` runs at 1.5x and was confirmed to fail with the
shift rounded to whole units; the seam test was confirmed to fail with the areas overlapping by
0.6 px, and the thin-area test is what found the problem G41 describes, after the capture showed
stripes.

Open:

- Telling the compositor which region changed (`Present1` dirty rects,
  `VK_KHR_incremental_present`, Wayland damage) saves power, not frame time, and flip-model swap
  chains do not keep the previous frame. Deferred.
- A chunk is bounded per descendant, not in total: a parent of many small children holds one big
  chunk and flattens all of it on any change, and a holder flattens again when only a nested holder
  below it changed. G29 records both and the fix for each.
- The atlas never evicts: glyphs no longer shown stay until it fills at 4096 square and is emptied
  whole, which relays out everything once. Fine for UI text; a plot labelling at many sizes may want
  per-size eviction.
- A translucent line still darkens where it overlaps itself away from a joint, and at a joint past
  the mitre limit, which is round (G44).
- A heatmap's region of the atlas is never freed until the atlas fills and is emptied (G44).

## Phases

| phase | work | verified by |
|-------|------|-------------|
| 1 | host wait and nested turns in the vio core | core unit tests |
| 2 | display, window and awaited channels; X11 and Wayland | tests under Xvfb and headless weston |
| 3 | EGL, GL and Vulkan surfaces on Linux; interop properties | tests under Xvfb and weston, llvmpipe and lavapipe |
| 4 | Win32 backend, WGL and Direct3D 12 | Windows CI |
| 5 | Cocoa backend, NSOpenGL and Metal | macOS CI |
| 6 | UI: components, `behaviour_t` with dirty marking, scopes with `spawn` and unmount cancellation, `box`/`row`/`column`, mount, hit testing, scissor-clear drawing | a counter and a sleep-driven clock example; unit tests for scope teardown |
| 7 | UI: `list_t`, props, child scopes, `spawned_t<T>`; flex. **In on Windows** (G42) | a dynamic list example; unmount tests |
| 8 | UI: `merge` and the source adapters. **In on Windows** (G43): `vui::merge`, `vui::every`, `vui::lines` | a component mixing presses, a timer and a socket |
| 9 | Renderer: display list with per-slot commands, dirty propagation and chunks, cached layout, logical-unit layout, Slang shaders, the primitive pipeline on Vulkan, damage repaint. **In on Windows**; Linux and macOS not yet run | rounded rects, borders and shadows on screen; an expose with no change repaints |
| 10 | Text: FreeType and HarfBuzz through cmake-dep, glyph atlas, label component, icons. **In on Windows**; Linux and macOS not yet run | labels at 1x and 2x scale; a shaping test with a non-Latin script |
| 11 | Plots: polylines with joins, mesh pipeline, markers, heatmaps, M4 decimation. **In on Windows** (G41, G44); no mesh pipeline | thick translucent zigzag lines; a million-point series panned at frame rate |
| 12 | D3D11, D3D12 and Metal renderers. **In on Windows** (G92, G93), asked for by name; **Metal in on macOS CI** (G94). `automatic` is still Vulkan, then GL | `test/test_ui_d3d11.cpp`, `test/test_ui_d3d12.cpp` against Vulkan's pixels; `test/test_ui_metal.mm` in macOS CI |
| -- | A program's own GPU picture in a view: it lends its device (G31, G98, G108), or its GL context (G109), and `texture_t` shows a texture made on it (G107). **In on Windows** for Direct3D 11, Direct3D 12, Vulkan and GL; **Metal written, not yet built**; Vulkan's tests also run on Linux CI | `test/test_ui_texture.cpp`, the texture cases of `test_ui_d3d11.cpp`, `test_ui_d3d12.cpp`, `test_ui_render.cpp`, `test_ui_metal.mm`; `vui_ui_texture` |
| -- | Drag and drop: OLE on Windows, AppKit on macOS (G103), XDND on X11 (G104), `wl_data_device` on Wayland (G105), the runtime's own inside a window elsewhere (G72, G91, G95). **The web has none with other programs** | `vui_ui_dragdrop --ui-test`; the `x11:`, `wayland:` and `cocoa:` drag cases; `--real-drag-test` by hand on Windows |
| -- | Widgets: `button_t`, `checkbox_t`, `combobox_t`; keyboard focus; popups (G46); `drawer_t`, a panel that holds a component of the program's (G110). **In on Windows** | `vui_ui_widgets`; `test/test_ui_widgets.cpp` |
| -- | Panels that leave their window: `mount_t::dockable`, `mount_t::dock_space`, `dock_style_t`, floating windows, tabs and splits, a drag among the program's windows that carries one (G111). **In on Windows, X11 and Wayland; macOS written, not compiled** | `vui_ui_dock`; `test/test_ui_dock.cpp`, `test/test_local_drag.cpp`, `test/run_kwin.sh` |
| -- | File dialogs: the system's, awaited, and `file_picker_t` where there is none. **In on Windows and Linux; macOS compiled in CI** (G81) | `test/test_win32.cpp`, `test/test_portal.cpp`, `test/test_ui_file_dialog.cpp` |
| -- | Cells for yat: `canvas_t` and the `pixels` prim, bold and italic faces, decorations, font fallback, raw keys and mouse. **In on Windows** (G74-G78) | `vui_ui_cells`; `test/test_ui_canvas.cpp`, `test/test_ui_widgets.cpp` |
| -- | Stress test: Qt's chip demo five times over, 200,000 movable, editable chips (`vui_ui_chips`). **Holds at 60 fps on Windows** (G45) | `vui_ui_chips --bench` |
| -- | Lazy mounts: a child whose view runs when it comes into view, and `in_view` for one that makes only the part of itself that is (G112). **In on Windows**, on the null backend and in the chips | `vui_ui_chips`; `test/test_ui_lazy.cpp` |
| -- | What a frame costs: a moved box runs no view (G113), chunks are kept on the GPU, a frame sending only those that changed (G114), a frame looks at the components that changed, not at every one (G115), a chunk is kept in pages, with what draws on nothing in the window passed over (G116), a slot keeps its layout while its children come out the size they were, with no list of every box made (G117), and a frame that shows what the last one drawn shows is not drawn again (G118). **In on Windows**: Direct3D 11 and 12, Vulkan, GL | `vui_ui_chips --bench`, `vui_ui_tree --bench`; `test/test_ui_frame.cpp`, `test/test_ui_chunks.cpp` |

## Stress test

`examples/ui_chips.cpp` is Qt's 40,000-chip graphics view demo five times over: 200,000 chips in a
500 x 400 grid, each movable by dragging and editable by typing, with pan, zoom about the pointer and
more detail as it zooms in. The chips are data in 400 tiles of 500; a tile is a component, mounted
lazy (G112), whose props are a zoom step and a version its chips bump. `--bench` drives five workloads
for three seconds each and prints a table. Release, MSVC, Windows 11, RX 5700 XT, 3840x2160 at
150 %, a 60 Hz display; CPU is the loop thread's time per frame (views + layout + display list +
recording), averaged:

| workload | fps | CPU ms | prims |
|---|---|---|---|
| all 200,000 in view, panning | 63 | 4.0 | 200,070 |
| zoomed in to labels, panning | 62 | 1.1 | 22,918 |
| zooming, all in view | 64 | 6.3 | 200,068 |
| dragging a chip, all in view | 64 | 4.2 | 200,068 |
| typing into a label, zoomed in | 63 | 4.6 | 26,083 |

Every workload holds the display's rate. The first run did not: panning everything cost 18.6 ms
and zooming 81 ms, and G45 records what changed. The p95 frame interval is two refreshes in every
workload, the light ones included, which points at the benchmark's pacing (a 1 ms sleep racing the
frame) rather than load; GPU time is not measured. What remains proportional to what is in view: a
frame with all 200,000 chips copies 16 MB of prims into the display list and again into the frame's
vertex buffer (about 1.7 and 1.9 ms) -- uploading only the chunks that changed would remove both.

With the tiles lazy (G112), on the same machine on 21 December 2026 with Direct3D 11, three runs
each of the build before and the build after. Views, layout and display list only, in ms a frame:
the renderer's share varied between 2 and 14 ms from run to run with nothing changed.

| workload | before | after |
|---|---|---|
| all 200,000 in view, panning | 1.97 | 2.00 |
| zoomed in to labels, panning | 0.95 | 1.00 |
| zooming, all in view | 14.5 | 7.1 |
| dragging a chip, all in view | 2.13 | 2.17 |
| typing into a label, zoomed in | 6.54 | 5.11 |

What is saved is layout, since a child whose size is stated is not laid out to be measured first.
The workloads step by the clock since G112, where they stepped as often as the benchmark got to
run, so neither column compares with the table above.

With chunks kept on the GPU (G114), the same day and machine. CPU is now views, layout, display
list and the renderer's share without its wait for the display (`frame_stats_t::present`), which
is what varied; sent is the prims the renderer was sent a frame:

| workload | CPU before | CPU after | sent before | sent after |
|---|---|---|---|---|
| all 200,000 in view, panning | 3.18 | 0.34 | 200,068 | 68 |
| zoomed in to labels, panning | 1.32 | 0.70 | 56,976 | 859 |
| zooming, all in view | 7.89 | 6.29 | 197,646 | 20,895 |
| dragging a chip, all in view | 3.34 | 0.48 | 200,068 | 725 |
| typing into a label, zoomed in | 5.16 | 4.46 | 54,070 | 13,597 |

With chunks in pages and what draws on nothing in the window passed over (G116), the commit
before and that one run in turn on another day, with other work running on the machine. Drawn
is the prims a frame's display list draws:

| workload | CPU before | CPU after | drawn before | drawn after | sent before | sent after |
|---|---|---|---|---|---|---|
| all 200,000 in view, panning | 0.43 | 0.39 | 200,070 | 200,070 | 68 | 51 |
| zoomed in to labels, panning | 0.78 | 0.83 | 117,068 | 28,940 | 859 | 627 |
| zooming, all in view | 5.88 | 6.17 | 200,062 | 200,062 | 20,614 | 20,871 |
| dragging a chip, all in view | 0.53 | 0.56 | 200,068 | 200,068 | 725 | 645 |
| typing into a label, zoomed in | 4.92 | 5.08 | 54,070 | 25,885 | 13,597 | 8 |

With a slot's layout kept and no list of every box made (G117), the commit before and that one
run in turn, again with other work on the machine:

| workload | CPU before | CPU after |
|---|---|---|
| all 200,000 in view, panning | 0.39 | 0.43 |
| zoomed in to labels, panning | 0.72 | 0.76 |
| zooming, all in view | 5.83 | 5.93 |
| dragging a chip, all in view | 0.49 | 0.52 |
| typing into a label, zoomed in | 4.60 | 4.55 |

The chips have few input sources and no long column whose rows change, so this is what the change
costs them: 0.01 to 0.02 ms of display list and 0.01 of layout. What it is for shows in
`vui_ui_tree --bench`: with 100,000 rows in one column and a box in one of them changing,
22.5 ms of layout and 4.6 of display list before, 0.00 and 0.06 after.
