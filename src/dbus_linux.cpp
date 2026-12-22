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

#include "dbus_linux.h"

#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <cstring>

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <vio/errc.h>

namespace vui::internal::dbus
{
namespace
{
constexpr std::uint32_t max_message = 128u << 20;

std::size_t align_up(std::size_t at, std::size_t n) noexcept
{
  return (at + n - 1) / n * n;
}

// After one complete type at the start of `signature`, without reading any data.
std::string_view after_type(std::string_view signature) noexcept
{
  if (signature.empty())
    return signature;
  const char c = signature.front();
  if (c == 'a')
    return after_type(signature.substr(1));
  if (c == '(' || c == '{')
  {
    const char close = c == '(' ? ')' : '}';
    signature.remove_prefix(1);
    while (!signature.empty() && signature.front() != close)
      signature = after_type(signature);
    return signature.empty() ? signature : signature.substr(1);
  }
  return signature.substr(1);
}

std::string percent_decode(std::string_view text)
{
  std::string out;
  for (std::size_t i = 0; i < text.size(); ++i)
  {
    if (text[i] == '%' && i + 2 < text.size())
    {
      out.push_back(char(std::strtol(std::string(text.substr(i + 1, 2)).c_str(), nullptr, 16)));
      i += 2;
    }
    else
      out.push_back(text[i]);
  }
  return out;
}

// A unix socket for one entry of a bus address, "unix:path=..." or "unix:abstract=...", connected.
int connect_unix(std::string_view entry)
{
  if (!entry.starts_with("unix:"))
    return -1;
  entry.remove_prefix(5);
  std::string path;
  bool abstract = false;
  while (!entry.empty())
  {
    const auto comma = entry.find(',');
    const auto pair = entry.substr(0, comma);
    entry = comma == std::string_view::npos ? std::string_view() : entry.substr(comma + 1);
    const auto equals = pair.find('=');
    if (equals == std::string_view::npos)
      continue;
    const auto key = pair.substr(0, equals);
    if (key == "path" || key == "abstract")
    {
      path = percent_decode(pair.substr(equals + 1));
      abstract = key == "abstract";
    }
  }
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  const std::size_t offset = abstract ? 1 : 0;
  if (path.empty() || path.size() + offset >= sizeof(address.sun_path))
    return -1;
  std::memcpy(address.sun_path + offset, path.data(), path.size());
  const auto length = socklen_t(offsetof(sockaddr_un, sun_path) + offset + path.size() + (abstract ? 0 : 1));
  const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0)
    return -1;
  if (::connect(fd, reinterpret_cast<const sockaddr *>(&address), length) < 0)
  {
    ::close(fd);
    return -1;
  }
  ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
  return fd;
}

message_t disconnected(std::uint32_t serial)
{
  message_t reply;
  reply.type = message_type_t::error;
  reply.reply_serial = serial;
  reply.error_name = "org.freedesktop.DBus.Error.Disconnected";
  return reply;
}
} // namespace

message_t method_call(std::string destination, std::string path, std::string iface, std::string member)
{
  message_t m;
  m.type = message_type_t::method_call;
  m.destination = std::move(destination);
  m.path = std::move(path);
  m.iface = std::move(iface);
  m.member = std::move(member);
  return m;
}

message_t make_signal(std::string path, std::string iface, std::string member)
{
  message_t m;
  m.type = message_type_t::signal;
  m.path = std::move(path);
  m.iface = std::move(iface);
  m.member = std::move(member);
  return m;
}

message_t method_return(const message_t &call)
{
  message_t m;
  m.type = message_type_t::method_return;
  m.reply_serial = call.serial;
  m.destination = call.sender;
  m.flags = no_reply_expected;
  return m;
}

// ---- writer

void writer_t::align(std::size_t n)
{
  bytes.resize(align_up(bytes.size(), n), 0);
}

void writer_t::put32(std::uint32_t value)
{
  for (int i = 0; i < 4; ++i)
    bytes.push_back(std::uint8_t(value >> (8 * i)));
}

void writer_t::byte(std::uint8_t value)
{
  bytes.push_back(value);
}

void writer_t::boolean(bool value)
{
  u32(value ? 1 : 0);
}

void writer_t::u32(std::uint32_t value)
{
  align(4);
  put32(value);
}

void writer_t::string(std::string_view value)
{
  u32(std::uint32_t(value.size()));
  bytes.insert(bytes.end(), value.begin(), value.end());
  bytes.push_back(0);
}

void writer_t::signature(std::string_view value)
{
  bytes.push_back(std::uint8_t(value.size()));
  bytes.insert(bytes.end(), value.begin(), value.end());
  bytes.push_back(0);
}

writer_t::array_t writer_t::begin_array(std::size_t alignment)
{
  align(4);
  array_t array;
  array.length_at = bytes.size();
  put32(0);
  align(alignment);
  array.data_at = bytes.size();
  return array;
}

void writer_t::end_array(array_t array)
{
  const auto length = std::uint32_t(bytes.size() - array.data_at);
  for (int i = 0; i < 4; ++i)
    bytes[array.length_at + std::size_t(i)] = std::uint8_t(length >> (8 * i));
}

// ---- reader

bool reader_t::need(std::size_t n) noexcept
{
  if (!ok || _at + n > _bytes.size())
  {
    ok = false;
    return false;
  }
  return true;
}

bool reader_t::align(std::size_t n) noexcept
{
  const auto to = align_up(_at, n);
  if (to > _bytes.size())
  {
    ok = false;
    return false;
  }
  _at = to;
  return ok;
}

std::uint8_t reader_t::byte() noexcept
{
  if (!need(1))
    return 0;
  return _bytes[_at++];
}

bool reader_t::boolean() noexcept
{
  return u32() != 0;
}

std::uint32_t reader_t::u32() noexcept
{
  if (!align(4) || !need(4))
    return 0;
  std::uint32_t value = 0;
  for (int i = 0; i < 4; ++i)
  {
    const auto b = std::uint32_t(_bytes[_at + std::size_t(_big ? 3 - i : i)]);
    value |= b << (8 * i);
  }
  _at += 4;
  return value;
}

std::uint64_t reader_t::u64() noexcept
{
  if (!align(8) || !need(8))
    return 0;
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i)
  {
    const auto b = std::uint64_t(_bytes[_at + std::size_t(_big ? 7 - i : i)]);
    value |= b << (8 * i);
  }
  _at += 8;
  return value;
}

std::string reader_t::string()
{
  const auto length = u32();
  if (!need(std::size_t(length) + 1))
    return {};
  std::string out(reinterpret_cast<const char *>(_bytes.data() + _at), length);
  _at += std::size_t(length) + 1;
  return out;
}

std::string reader_t::signature()
{
  const auto length = byte();
  if (!need(std::size_t(length) + 1))
    return {};
  std::string out(reinterpret_cast<const char *>(_bytes.data() + _at), length);
  _at += std::size_t(length) + 1;
  return out;
}

std::size_t reader_t::begin_array(std::size_t alignment) noexcept
{
  const auto length = u32();
  if (!align(alignment) || !need(length))
    return _at;
  return _at + length;
}

std::size_t alignment_of(char code) noexcept
{
  switch (code)
  {
  case 'n':
  case 'q':
    return 2;
  case 'b':
  case 'i':
  case 'u':
  case 'h':
  case 's':
  case 'o':
  case 'a':
    return 4;
  case 'x':
  case 't':
  case 'd':
  case '(':
  case '{':
    return 8;
  default:
    return 1;
  }
}

std::string_view reader_t::skip(std::string_view sig)
{
  if (sig.empty() || !ok)
  {
    ok = false;
    return {};
  }
  const char c = sig.front();
  sig.remove_prefix(1);
  switch (c)
  {
  case 'y':
    (void)byte();
    break;
  case 'n':
  case 'q':
    if (align(2) && need(2))
      _at += 2;
    break;
  case 'b':
  case 'i':
  case 'u':
  case 'h':
    (void)u32();
    break;
  case 'x':
  case 't':
  case 'd':
    (void)u64();
    break;
  case 's':
  case 'o':
    (void)string();
    break;
  case 'g':
    (void)signature();
    break;
  case 'v':
  {
    const auto inner = signature();
    if (!skip(inner).empty())
      ok = false;
    break;
  }
  case 'a':
  {
    if (sig.empty())
    {
      ok = false;
      break;
    }
    const auto end = begin_array(alignment_of(sig.front()));
    if (ok)
      _at = end;
    sig = after_type(sig);
    break;
  }
  case '(':
    align(8);
    while (ok && !sig.empty() && sig.front() != ')')
      sig = skip(sig);
    if (sig.empty())
      ok = false;
    else
      sig.remove_prefix(1);
    break;
  case '{':
    align(8);
    sig = skip(sig);
    sig = skip(sig);
    if (sig.empty() || sig.front() != '}')
      ok = false;
    else
      sig.remove_prefix(1);
    break;
  default:
    ok = false;
    break;
  }
  return sig;
}

// ---- messages

std::vector<std::uint8_t> encode(const message_t &message, std::uint32_t serial)
{
  writer_t w;
  w.byte('l');
  w.byte(std::uint8_t(message.type));
  w.byte(message.flags);
  w.byte(1);
  w.u32(std::uint32_t(message.body.size()));
  w.u32(serial);
  const auto fields = w.begin_array(8);
  const auto field = [&w](std::uint8_t code, const char *type, const std::string &value) {
    if (value.empty())
      return;
    w.begin_struct();
    w.byte(code);
    w.signature(type);
    if (type[0] == 'g')
      w.signature(value);
    else
      w.string(value);
  };
  field(1, "o", message.path);
  field(2, "s", message.iface);
  field(3, "s", message.member);
  field(4, "s", message.error_name);
  if (message.reply_serial)
  {
    w.begin_struct();
    w.byte(5);
    w.signature("u");
    w.u32(message.reply_serial);
  }
  field(6, "s", message.destination);
  field(7, "s", message.sender);
  field(8, "g", message.signature);
  w.end_array(fields);
  w.align(8);
  w.bytes.insert(w.bytes.end(), message.body.begin(), message.body.end());
  return std::move(w.bytes);
}

std::ptrdiff_t decode(std::span<const std::uint8_t> bytes, message_t &message)
{
  if (bytes.size() < 16)
    return 0;
  if (bytes[0] != 'l' && bytes[0] != 'B')
    return -1;
  const bool big = bytes[0] == 'B';
  reader_t fixed(bytes.first(16), big);
  (void)fixed.byte();
  const auto type = fixed.byte();
  const auto flags = fixed.byte();
  const auto version = fixed.byte();
  const auto body_length = fixed.u32();
  const auto serial = fixed.u32();
  const auto fields_length = fixed.u32();
  if (version != 1 || body_length > max_message || fields_length > max_message)
    return -1;
  const std::size_t header_end = 16 + fields_length;
  const std::size_t body_at = align_up(header_end, 8);
  const std::size_t total = body_at + body_length;
  if (bytes.size() < total)
    return 0;

  message = {};
  message.type = message_type_t(type);
  message.flags = flags;
  message.serial = serial;
  message.big_endian = big;
  reader_t header(bytes.first(header_end), big);
  for (int i = 0; i < 12; ++i)
    (void)header.byte();
  const auto end = header.begin_array(8);
  while (header.more(end))
  {
    header.align(8);
    const auto code = header.byte();
    const auto type_of = header.signature();
    if (type_of == "s" || type_of == "o")
    {
      auto value = header.string();
      switch (code)
      {
      case 1:
        message.path = std::move(value);
        break;
      case 2:
        message.iface = std::move(value);
        break;
      case 3:
        message.member = std::move(value);
        break;
      case 4:
        message.error_name = std::move(value);
        break;
      case 6:
        message.destination = std::move(value);
        break;
      case 7:
        message.sender = std::move(value);
        break;
      default:
        break;
      }
    }
    else if (type_of == "u" && code == 5)
      message.reply_serial = header.u32();
    else if (type_of == "g" && code == 8)
      message.signature = header.signature();
    else
      (void)header.skip(type_of);
  }
  if (!header.ok)
    return -1;
  message.body.assign(bytes.begin() + std::ptrdiff_t(body_at), bytes.begin() + std::ptrdiff_t(total));
  return std::ptrdiff_t(total);
}

std::string session_bus_address()
{
  if (const char *address = std::getenv("DBUS_SESSION_BUS_ADDRESS"); address && *address)
    return address;
  if (const char *runtime = std::getenv("XDG_RUNTIME_DIR"); runtime && *runtime)
  {
    const std::string path = std::string(runtime) + "/bus";
    if (::access(path.c_str(), F_OK) == 0)
      return "unix:path=" + path;
  }
  return {};
}

// ---- connection

connection_t::~connection_t()
{
  _watch.reset();
  if (_fd >= 0)
    ::close(_fd);
}

int connection_t::connect(std::string_view address, std::function<void(int)> ready)
{
  while (!address.empty() && _fd < 0)
  {
    const auto semicolon = address.find(';');
    _fd = connect_unix(address.substr(0, semicolon));
    address = semicolon == std::string_view::npos ? std::string_view() : address.substr(semicolon + 1);
  }
  if (_fd < 0)
    return vio::errc::no_such_device;
  auto watch = vio::fd_watch_create(_loop, _fd);
  if (!watch)
    return watch.error().code;
  _watch.emplace(std::move(*watch));
  vio::fd_watch_set_keeps_loop_alive(*_watch, false);
  vio::fd_watch_on_ready(*_watch, [this](vio::fd_interest interest) { on_ready(interest); });
  vio::fd_watch_arm(*_watch, vio::fd_interest::read);
  _ready = std::move(ready);
  _state = state_t::authenticating;

  // EXTERNAL: the bus knows who we are from the socket; we say so with our uid, in hex digits.
  static constexpr char hex[] = "0123456789abcdef";
  std::string auth("\0AUTH EXTERNAL ", 15);
  for (char c : std::to_string(::getuid()))
  {
    auth.push_back(hex[(unsigned char)c >> 4]);
    auth.push_back(hex[(unsigned char)c & 15]);
  }
  auth += "\r\n";
  write({reinterpret_cast<const std::uint8_t *>(auth.data()), auth.size()});
  return 0;
}

void connection_t::on_ready(vio::fd_interest interest)
{
  if (_state == state_t::closed)
    return;
  if (interest == vio::fd_interest::write)
    flush();
  else
    read();
  if (_state != state_t::closed)
    vio::fd_watch_arm(*_watch, vio::fd_interest::read);
}

void connection_t::write(std::span<const std::uint8_t> bytes)
{
  _out.insert(_out.end(), bytes.begin(), bytes.end());
  flush();
}

void connection_t::flush()
{
  while (!_out.empty() && _state != state_t::closed)
  {
    const auto sent = ::send(_fd, _out.data(), _out.size(), MSG_NOSIGNAL);
    if (sent > 0)
    {
      _out.erase(_out.begin(), _out.begin() + sent);
      continue;
    }
    if (sent < 0 && errno == EINTR)
      continue;
    if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
    {
      vio::fd_watch_arm(*_watch, vio::fd_interest::write);
      return;
    }
    fail(vio::errc::io_error);
    return;
  }
}

void connection_t::queue(message_t message, reply_t reply)
{
  const auto serial = ++_serial;
  if (reply)
    _replies.emplace(serial, std::move(reply));
  const auto bytes = encode(message, serial);
  write(bytes);
}

std::uint32_t connection_t::send(message_t message, reply_t reply)
{
  if (_state == state_t::closed)
  {
    if (reply)
      reply(disconnected(0));
    return 0;
  }
  if (_state != state_t::ready)
  {
    _waiting.emplace_back(std::move(message), std::move(reply));
    return 0;
  }
  queue(std::move(message), std::move(reply));
  return _serial;
}

void connection_t::read()
{
  std::uint8_t chunk[4096];
  for (;;)
  {
    const auto got = ::recv(_fd, chunk, sizeof chunk, 0);
    if (got > 0)
    {
      _in.insert(_in.end(), chunk, chunk + got);
      continue;
    }
    if (got < 0 && errno == EINTR)
      continue;
    if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
      break;
    // The bus hung up, or the socket failed.
    fail(vio::errc::connection_reset);
    return;
  }

  if (_state == state_t::authenticating)
  {
    const std::string_view text(reinterpret_cast<const char *>(_in.data()), _in.size());
    const auto end = text.find("\r\n");
    if (end == std::string_view::npos)
      return;
    const bool accepted = text.starts_with("OK ");
    _in.erase(_in.begin(), _in.begin() + std::ptrdiff_t(end + 2));
    if (!accepted)
    {
      fail(vio::errc::permission_denied);
      return;
    }
    static constexpr std::string_view begin = "BEGIN\r\n";
    write({reinterpret_cast<const std::uint8_t *>(begin.data()), begin.size()});
    _state = state_t::hello;
    queue(method_call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "Hello"), [this](const message_t &reply) {
      if (reply.type != message_type_t::method_return)
      {
        fail(vio::errc::protocol_error);
        return;
      }
      reader_t r(reply.body, reply.big_endian);
      _name = r.string();
      _state = state_t::ready;
      auto waiting = std::exchange(_waiting, {});
      for (auto &[message, callback] : waiting)
        queue(std::move(message), std::move(callback));
      if (auto ready = std::exchange(_ready, {}))
        ready(0);
    });
  }

  while (_state == state_t::hello || _state == state_t::ready)
  {
    message_t message;
    const auto used = decode(_in, message);
    if (used == 0)
      break;
    if (used < 0)
    {
      fail(vio::errc::protocol_error);
      return;
    }
    _in.erase(_in.begin(), _in.begin() + used);
    dispatch(message);
  }
}

void connection_t::dispatch(message_t &message)
{
  if ((message.type == message_type_t::method_return || message.type == message_type_t::error) && message.reply_serial)
  {
    if (auto it = _replies.find(message.reply_serial); it != _replies.end())
    {
      auto reply = std::move(it->second);
      _replies.erase(it);
      reply(message);
    }
    return;
  }
  if (_on_message)
    _on_message(message);
}

void connection_t::fail(int error)
{
  if (_state == state_t::closed)
    return;
  _state = state_t::closed;
  // The watch is only disarmed here: this may run inside its own callback.
  vio::fd_watch_disarm(*_watch, vio::fd_interest::read);
  vio::fd_watch_disarm(*_watch, vio::fd_interest::write);
  if (auto ready = std::exchange(_ready, {}))
    ready(error);
  auto replies = std::exchange(_replies, {});
  for (auto &[serial, reply] : replies)
    reply(disconnected(serial));
  auto waiting = std::exchange(_waiting, {});
  for (auto &[message, reply] : waiting)
  {
    if (reply)
      reply(disconnected(0));
  }
  if (_on_closed)
    _on_closed();
}
} // namespace vui::internal::dbus
