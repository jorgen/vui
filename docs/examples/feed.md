# A socket feed

Lines arrive over a TCP connection and are listed as they come. A clock counts seconds, and a
button clears the list. One loop reads all three.

![Lines from a socket, a count of seconds and a clear button](../img/feed.png)

| | |
| --- | --- |
| Source | [`examples/ui_feed.cpp`](../../examples/ui_feed.cpp) |
| Run | `./build/vui_ui_feed` |

This is the example that shows why vui sits on an event loop. In most toolkits the socket would
need a thread, a queue and a way to wake the UI. Here it is one more thing to await.

## One behaviour, three sources

<!-- from: examples/ui_feed.cpp -->
```cpp
vui::behaviour_t behave(vui::scope_t &scope)
{
  auto presses = vui::subscribe<vui::press_event_t>(clear);
  auto clock = vui::every(scope, 1s);
  auto lines = vui::lines(scope, *reader);
  auto events = vui::merge(scope, presses, clock, lines);
  while (auto event = co_await events)
  {
    if (event->index() == 0)
      log.clear();
    else if (event->index() == 1)
      seconds = std::get<1>(*event).count;
    else
    {
      auto &line = std::get<2>(*event);
      closed = line.closed;
      if (line.text.empty())
        continue;
      ++received;
      log.push_back(std::move(line.text));
      while (log.size() > 20)
        log.pop_front();
    }
  }
}
```

- `vui::subscribe` gives the button's presses.
- `vui::every` gives a tick each second.
- `vui::lines` turns a vio TCP reader into a stream of lines.
- `vui::merge` waits for whichever comes first. The index of the result says which it was.

The state is ordinary: a `std::deque<std::string>`, two counters and a flag. No lock guards
them, because nothing else can run while this loop does.

## The view

<!-- from: examples/ui_feed.cpp -->
```cpp
std::vector<vui::node_t> entries;
for (const auto &line : log)
  entries.push_back(vui::text_t{.text = line, .size = 14, .color = ink});
```

A view is a function, so a list of lines is a `for` loop. Each line that arrives wakes the
behaviour, and the view runs again with one more entry.

## The other end

The example is its own server, so that it runs with nothing else set up. A second task writes a
line every few hundred milliseconds to the other end of a loopback connection:

<!-- from: examples/ui_feed.cpp -->
```cpp
vio::task_t<void> serve(vio::event_loop_t &loop, vio::tcp_t &peer, const bool &stop)
{
  const char *words[] = {"temperature nominal", "pressure rising", "valve 3 open", "pump 2 at 80%", "flow steady", "alarm cleared"};
  for (int n = 1; !stop; ++n)
  {
    const std::string line = "#" + std::to_string(n) + "  " + words[n % 6] + "\n";
    if (!co_await vio::write_tcp(peer, reinterpret_cast<const uint8_t *>(line.data()), line.size()))
      break;
    (void)co_await vio::sleep(loop, std::chrono::milliseconds(150 + (n * 97) % 400));
  }
}
```

The server, the socket reader, the clock and the window all run on the one thread that
`vio::run` started.

## Read more

- [`vui::merge`](../reference/input.md#vuimerge), [`vui::every`](../reference/input.md#vuievery)
  and [`vui::lines`](../reference/input.md#vuilines).
- [How vui works](../model.md#one-loop-one-thread): one loop, one thread.
- [vio](https://github.com/jorgen/vio): the event loop, sockets, TLS and HTTP.
