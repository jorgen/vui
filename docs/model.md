# How vui works

vui is built from a few ideas. This page states each one once; the examples and the reference
assume them.

## One loop, one thread

Most toolkits own the program's main loop, and the network, the disk and the timers have to be
pushed through it from other threads. vui owns no loop. It runs on a
[`vio::event_loop_t`](https://github.com/jorgen/vio), and a window event wakes that loop the same
way data on a socket does.

So a program has one thread and no locks. It awaits whatever takes time:

```cpp
while (auto frame = co_await window.frame())
  draw(*frame);
```

## The window layer

A [display](reference/display.md) is the connection to the window system. A
[window](reference/window.md) opens on it. A window gives two things, and you await both:

- **Frames.** `co_await window.frame()` returns when it is time to draw.
- **Events.** `window.subscribe<key_event_t>()` makes a subscription with a queue of its own.
  Awaiting it yields the next event.

Both yield `std::nullopt` once the window has closed, so a `while` loop over either ends by itself.
This layer draws nothing. You bring GL, Vulkan, Metal or Direct3D, or you use the toolkit.

## A component is a struct

The toolkit shows components. A component has three parts:

```cpp
struct counter_t
{
  int count = 0;                       // state: plain members
  vui::input_source_t inc;

  vui::node_t view() const;             // what it shows, from the state
  vui::behaviour_t behave(vui::scope_t &); // waits for events and changes the state
};
```

`view()` is `const`. It reads the state and returns a description: a tree of
[nodes](reference/nodes.md) such as boxes, rows and text. It changes nothing.

`behave()` is a coroutine. It subscribes to events, awaits them and changes members. When a
behaviour wakes from a `co_await`, the toolkit takes the component as changed and runs its view
again before the next frame. You never tell the toolkit what changed.

## Data goes down, events come up

A parent shows a child with [`vui::mount`](reference/components.md#vuimount). The child is a member
of the parent, and its address is its identity: the toolkit knows it is the same child in every
frame, so the child keeps its state.

- **Down:** `vui::mount(child, props)` hands the child a `props_t`. The child's view runs again
  only when the props differ from the ones it has.
- **Up:** the child has an `vui::event_source_t<E>` member. The parent subscribes to it, and the
  child's behaviour sends events with `vui::emit`.

The [widgets](reference/widgets.md) work this way. A checkbox does not hold its own value. The
parent holds it, passes it down, and applies the change the checkbox asks for.

## Input sources

A [`input_source_t`](reference/input.md#input_source_t) is a member that a box names in its `events`
field. It is where input arrives: presses, keys, drags, the wheel, hover. It also says what the
pointer is doing to it now, `hovered()` and `held()`, so the view can draw that.

## Layout

Sizes are in layout units. A unit is `scale` framebuffer pixels, and the scale is the window
system's: 1 on a plain display, 1.5 or 2 on a dense one. A row places its children side by side and
a column stacks them. Each child takes the size it needs, and children with `grow` share what is
left. See [Nodes](reference/nodes.md).

## Lifetimes

A mounted component has a [scope](reference/components.md#scope_t). All its behaviours run in it.
When the component is unmounted the scope is cancelled: every `co_await` in those behaviours ends,
and the component's storage is freed only after the last behaviour has stopped. Pass
`scope.token()` to a vio operation and unmounting cancels that too.

## What a frame costs

A frame does as much work as what changed, not as much as what is mounted:

- Only the views of changed components run, and only what they changed is laid out again.
- On Direct3D, Vulkan and GL the drawing commands are kept on the GPU in pages. A change sends
  its page, not the whole frame.
- A frame that would show what the last one showed is not drawn. A program left alone draws
  nothing.

[DECISIONS.md](../DECISIONS.md) has the measurements, from G112 to G118.
