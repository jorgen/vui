/*
Copyright (c) 2026 Jørgen Lind

  Permission is hereby granted, free of charge, to any person obtaining a copy of
  this software and associated documentation files (the "Software"), to deal in
  the Software without restriction, including without limitation the rights to
  use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
  of the Software, and to permit persons to whom the Software is furnished to do
  so, subject to the following conditions:

  The above copyright notice and this permission notice shall be included in
  all copies or substantial portions of the Software.

  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
  OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
  THE SOFTWARE.
*/

// Just enough D-Bus to talk to the desktop portal (G81): the wire format, and a connection to a bus
// on the event loop. Not a general binding: no unix fd passing, no introspection, and the bus must be
// a unix socket, which a session bus always is on Linux.

#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <vio/event_loop.h>
#include <vio/operation/fd_watch.h>

namespace vui::internal::dbus
{
enum class message_type_t : std::uint8_t
{
  invalid = 0,
  method_call = 1,
  method_return = 2,
  error = 3,
  signal = 4,
};

inline constexpr std::uint8_t no_reply_expected = 1;

struct message_t
{
  message_type_t type = message_type_t::invalid;
  std::uint8_t flags = 0;
  std::uint32_t serial = 0;
  std::uint32_t reply_serial = 0;
  std::string path;
  std::string iface;
  std::string member;
  std::string error_name;
  std::string destination;
  std::string sender;
  std::string signature;
  // In little-endian order when built here; in the sender's when received, which `big_endian` says.
  std::vector<std::uint8_t> body;
  bool big_endian = false;
};

[[nodiscard]] message_t method_call(std::string destination, std::string path, std::string iface, std::string member);
[[nodiscard]] message_t make_signal(std::string path, std::string iface, std::string member);
[[nodiscard]] message_t method_return(const message_t &call);

// Marshals values, little-endian. Alignment is from the start of what is written, which is right for
// a body: a body always starts on an 8-byte boundary of its message.
class writer_t
{
public:
  void align(std::size_t n);
  void byte(std::uint8_t value);
  void boolean(bool value);
  void u32(std::uint32_t value);
  void string(std::string_view value);
  void object_path(std::string_view value)
  {
    string(value);
  }
  void signature(std::string_view value);
  // An array: begin_array returns what end_array needs. `alignment` is its elements': 8 for structs
  // and dict entries, 1 for bytes, 4 for strings.
  struct array_t
  {
    std::size_t length_at = 0;
    std::size_t data_at = 0;
  };
  [[nodiscard]] array_t begin_array(std::size_t alignment);
  void end_array(array_t array);
  void begin_struct()
  {
    align(8);
  }

  std::vector<std::uint8_t> bytes;

private:
  void put32(std::uint32_t value);
};

// Unmarshals values. Every read past the end, or of something malformed, sets `ok` false and yields
// nothing, so a reader can read on and check once.
class reader_t
{
public:
  reader_t(std::span<const std::uint8_t> bytes, bool big_endian) noexcept
    : _bytes(bytes)
    , _big(big_endian)
  {
  }

  bool align(std::size_t n) noexcept;
  std::uint8_t byte() noexcept;
  bool boolean() noexcept;
  std::uint32_t u32() noexcept;
  std::uint64_t u64() noexcept;
  std::string string();
  std::string signature();
  // An array's end: read elements while `at() < end`.
  std::size_t begin_array(std::size_t alignment) noexcept;
  // Skip one complete type, as named by the start of `signature`; returns what is left of it.
  std::string_view skip(std::string_view signature);

  [[nodiscard]] std::size_t at() const noexcept
  {
    return _at;
  }
  [[nodiscard]] bool more(std::size_t end) const noexcept
  {
    return ok && _at < end;
  }

  bool ok = true;

private:
  bool need(std::size_t n) noexcept;

  std::span<const std::uint8_t> _bytes;
  std::size_t _at = 0;
  bool _big = false;
};

// The alignment of the type `signature` starts with.
[[nodiscard]] std::size_t alignment_of(char code) noexcept;

[[nodiscard]] std::vector<std::uint8_t> encode(const message_t &message, std::uint32_t serial);
// One message from the front of `bytes`: how many bytes it took, 0 when more are needed, -1 when
// what is there is not a message.
[[nodiscard]] std::ptrdiff_t decode(std::span<const std::uint8_t> bytes, message_t &message);

// The session bus: DBUS_SESSION_BUS_ADDRESS, else $XDG_RUNTIME_DIR/bus. Empty when neither is.
[[nodiscard]] std::string session_bus_address();

// A connection to a bus, on the event loop. Messages sent before the bus has said hello wait for it.
// Every reply comes back to the callback given with its call, errors included; everything else that
// arrives -- signals, calls -- goes to on_message.
class connection_t
{
public:
  using reply_t = std::function<void(const message_t &)>;

  explicit connection_t(vio::event_loop_t &loop) noexcept
    : _loop(loop)
  {
  }
  connection_t(const connection_t &) = delete;
  connection_t &operator=(const connection_t &) = delete;
  ~connection_t();

  // Opens the socket and starts authenticating: a negative errc when even that fails. `ready` is
  // called once, with 0 when the bus has given this connection its name, else an errc.
  int connect(std::string_view address, std::function<void(int)> ready);
  void on_message(std::function<void(const message_t &)> handler)
  {
    _on_message = std::move(handler);
  }
  // The connection ended: every call still waiting has had an error reply.
  void on_closed(std::function<void()> handler)
  {
    _on_closed = std::move(handler);
  }
  std::uint32_t send(message_t message, reply_t reply = {});

  [[nodiscard]] const std::string &unique_name() const noexcept
  {
    return _name;
  }
  [[nodiscard]] bool connected() const noexcept
  {
    return _state == state_t::ready;
  }

private:
  enum class state_t : std::uint8_t
  {
    idle,
    authenticating,
    hello,
    ready,
    closed,
  };

  void on_ready(vio::fd_interest interest);
  void read();
  void flush();
  void write(std::span<const std::uint8_t> bytes);
  void dispatch(message_t &message);
  void fail(int error);
  void queue(message_t message, reply_t reply);

  vio::event_loop_t &_loop;
  int _fd = -1;
  std::optional<vio::fd_watch_t> _watch;
  state_t _state = state_t::idle;
  std::string _name;
  std::uint32_t _serial = 0;
  std::vector<std::uint8_t> _in;
  std::vector<std::uint8_t> _out;
  std::deque<std::pair<message_t, reply_t>> _waiting;
  std::map<std::uint32_t, reply_t> _replies;
  std::function<void(int)> _ready;
  std::function<void(const message_t &)> _on_message;
  std::function<void()> _on_closed;
};
} // namespace vui::internal::dbus
