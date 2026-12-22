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

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <dlfcn.h>

#include <vio/host_loop.h>
#include <vio/operation/fd_watch.h>

#include "backends.h"
#include "drag_linux.h"
#include "portal_linux.h"
#include "vui/vui.h"

#include <X11/XKBlib.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xresource.h>
#include <X11/Xutil.h>
#include <X11/cursorfont.h>
#include <X11/keysym.h>

namespace vui::internal
{
using namespace detail;

namespace
{
int ignore_x_error(Display *, XErrorEvent *)
{
  return 0;
}

key_t translate_keysym(KeySym sym)
{
  if (sym >= XK_a && sym <= XK_z)
    return static_cast<key_t>(static_cast<int>(key_t::a) + static_cast<int>(sym - XK_a));
  if (sym >= XK_A && sym <= XK_Z)
    return static_cast<key_t>(static_cast<int>(key_t::a) + static_cast<int>(sym - XK_A));
  if (sym >= XK_0 && sym <= XK_9)
    return static_cast<key_t>(static_cast<int>(key_t::digit_0) + static_cast<int>(sym - XK_0));
  if (sym >= XK_F1 && sym <= XK_F12)
    return static_cast<key_t>(static_cast<int>(key_t::f1) + static_cast<int>(sym - XK_F1));
  if (sym >= XK_KP_0 && sym <= XK_KP_9)
    return static_cast<key_t>(static_cast<int>(key_t::keypad_0) + static_cast<int>(sym - XK_KP_0));
  switch (sym)
  {
  case XK_space: return key_t::space;
  case XK_apostrophe: return key_t::apostrophe;
  case XK_comma: return key_t::comma;
  case XK_minus: return key_t::minus;
  case XK_period: return key_t::period;
  case XK_slash: return key_t::slash;
  case XK_semicolon: return key_t::semicolon;
  case XK_equal: return key_t::equal;
  case XK_bracketleft: return key_t::left_bracket;
  case XK_backslash: return key_t::backslash;
  case XK_bracketright: return key_t::right_bracket;
  case XK_grave: return key_t::grave_accent;
  case XK_Escape: return key_t::escape;
  case XK_Return: return key_t::enter;
  case XK_Tab: return key_t::tab;
  case XK_BackSpace: return key_t::backspace;
  case XK_Insert: return key_t::insert;
  case XK_Delete: return key_t::delete_key;
  case XK_Right: return key_t::right;
  case XK_Left: return key_t::left;
  case XK_Down: return key_t::down;
  case XK_Up: return key_t::up;
  case XK_Page_Up: return key_t::page_up;
  case XK_Page_Down: return key_t::page_down;
  case XK_Home: return key_t::home;
  case XK_End: return key_t::end;
  case XK_Caps_Lock: return key_t::caps_lock;
  case XK_Scroll_Lock: return key_t::scroll_lock;
  case XK_Num_Lock: return key_t::num_lock;
  case XK_Print: return key_t::print_screen;
  case XK_Pause: return key_t::pause;
  case XK_KP_Decimal: return key_t::keypad_decimal;
  case XK_KP_Divide: return key_t::keypad_divide;
  case XK_KP_Multiply: return key_t::keypad_multiply;
  case XK_KP_Subtract: return key_t::keypad_subtract;
  case XK_KP_Add: return key_t::keypad_add;
  case XK_KP_Enter: return key_t::keypad_enter;
  case XK_KP_Equal: return key_t::keypad_equal;
  case XK_Shift_L: return key_t::left_shift;
  case XK_Control_L: return key_t::left_control;
  case XK_Alt_L: return key_t::left_alt;
  case XK_Super_L: return key_t::left_super;
  case XK_Shift_R: return key_t::right_shift;
  case XK_Control_R: return key_t::right_control;
  case XK_Alt_R: return key_t::right_alt;
  case XK_Super_R: return key_t::right_super;
  case XK_Menu: return key_t::menu;
  default: return key_t::unknown;
  }
}

modifier_t translate_state(unsigned state)
{
  auto modifiers = modifier_t::none;
  if (state & ShiftMask)
    modifiers = modifiers | modifier_t::shift;
  if (state & ControlMask)
    modifiers = modifiers | modifier_t::control;
  if (state & Mod1Mask)
    modifiers = modifiers | modifier_t::alt;
  if (state & Mod4Mask)
    modifiers = modifiers | modifier_t::super;
  if (state & LockMask)
    modifiers = modifiers | modifier_t::caps_lock;
  if (state & Mod2Mask)
    modifiers = modifiers | modifier_t::num_lock;
  return modifiers;
}

void append_utf8(std::string &out, unsigned code)
{
  if (code < 0x80)
  {
    out.push_back(static_cast<char>(code));
  }
  else if (code < 0x800)
  {
    out.push_back(static_cast<char>(0xc0 | (code >> 6)));
    out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
  }
  else
  {
    out.push_back(static_cast<char>(0xe0 | (code >> 12)));
    out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | (code & 0x3f)));
  }
}

bool printable(const std::string &text)
{
  if (text.empty())
    return false;
  for (unsigned char c : text)
  {
    if (c < 0x20 || c == 0x7f)
      return false;
  }
  return true;
}

enum xdnd_atom_t : std::size_t
{
  xdnd_aware,
  xdnd_selection,
  xdnd_enter,
  xdnd_position,
  xdnd_status,
  xdnd_leave,
  xdnd_drop,
  xdnd_finished,
  xdnd_type_list,
  xdnd_action_list,
  xdnd_action_copy,
  xdnd_action_move,
  xdnd_action_link,
  xdnd_proxy,
  xdnd_delete,
  xdnd_null,
  xdnd_property,
  xdnd_atom_count = xdnd_property + 8
};

constexpr const char *xdnd_atom_names[xdnd_atom_count] = {"XdndAware", "XdndSelection", "XdndEnter", "XdndPosition", "XdndStatus", "XdndLeave", "XdndDrop", "XdndFinished", "XdndTypeList", "XdndActionList", "XdndActionCopy", "XdndActionMove", "XdndActionLink", "XdndProxy", "DELETE", "NULL", "VUI_DND_0", "VUI_DND_1", "VUI_DND_2", "VUI_DND_3", "VUI_DND_4", "VUI_DND_5", "VUI_DND_6", "VUI_DND_7"};

constexpr long xdnd_version = 5;
constexpr std::size_t incr_chunk = std::size_t(1) << 17;
constexpr auto drag_read_wait = std::chrono::milliseconds(500);
constexpr auto drag_status_wait = std::chrono::seconds(1);
constexpr auto drag_finish_wait = std::chrono::seconds(10);
constexpr int drag_answer_turns = 8;

using load_cursor_t = Cursor (*)(Display *, const char *);

load_cursor_t themed_cursor_loader()
{
  static void *const library = dlopen("libXcursor.so.1", RTLD_LAZY | RTLD_LOCAL);
  static const auto load = library ? reinterpret_cast<load_cursor_t>(dlsym(library, "XcursorLibraryLoadCursor")) : nullptr;
  return load;
}

class x11_display_t;

struct incoming_drag_t
{
  Window source = None;
  int version = 0;
  bool own = false;
  std::vector<std::string> names;
  std::shared_ptr<drag_data_t> reading;
  std::shared_ptr<const drag_data_t> data;
  std::deque<drag_read_t> reads;
  std::vector<drag_read_t> failed;
  std::string bytes;
  Atom property = None;
  bool incr = false;
  drop_action_t listed = drop_action_t::none;
  drop_action_t allowed = drop_action_t::none;
  drop_action_t proposed = drop_action_t::none;
  drop_action_t told = drop_action_t::none;
  point_t position;
  modifier_t modifiers = modifier_t::none;
  Time time = CurrentTime;
  bool have_position = false;
  bool entered = false;
  bool status_due = false;
  bool dropped = false;
  int turns = 0;
};

class x11_window_t final : public window_backend_t
{
public:
  x11_window_t(x11_display_t &display, window_impl_t &window);
  ~x11_window_t() override;

  int create(const window_config_t &config);
  void handle(XEvent &event);
  [[nodiscard]] Window id() const noexcept
  {
    return _handle;
  }

  bool start_drag(drag_data_t data, drop_action_t allowed) override;
  void drop_answer_changed() override;
  void answer_drag(bool idle);
  void drag_read_timed_out();
  void drag_source_gone(Window source);
  void drag_ended(drop_action_t action, int root_x, int root_y, unsigned state);

  void set_title(std::string_view title) override;
  int set_size(extent_t size) override;
  int set_position(point_t position) override;
  [[nodiscard]] std::expected<point_t, int> position() const override;
  [[nodiscard]] std::expected<point_t, int> content_position() const override;
  int move_content_to(point_t screen) override;
  [[nodiscard]] window_impl_t &window() const noexcept
  {
    return _window;
  }
  // The window's ancestor that is a child of the root: itself, or the frame a window manager put
  // it in. It is what the server's stacking order of the root's children names.
  [[nodiscard]] Window toplevel() const;
  // Whether the window is shown and its content is at this place on the screen.
  [[nodiscard]] bool content_has(point_t screen) const;
  void set_size_limits(extent_t min_size, extent_t max_size) override;
  void set_visible(bool visible) override;
  void set_fullscreen(bool fullscreen) override;
  void minimize() override;
  void maximize() override;
  void restore() override;
  void focus() override;
  void set_cursor(cursor_t cursor) override;
  void set_opacity(float opacity) override;
  void frame_wanted() override;
  [[nodiscard]] native_window_t native() const override;
  void open_file_dialog(std::shared_ptr<file_dialog_request_t> request) override;

private:
  static void tick(void *context);

  void send_state(long action, Atom first, Atom second);
  void apply_size_hints();
  int place(point_t at, bool content);
  void key(XKeyEvent &event, bool pressed);
  void client_message(XClientMessageEvent &message);
  void drag_entered(const long *l);
  void drag_positioned(const long *l);
  void drag_dropped(const long *l);
  void drag_selection(XSelectionEvent &event);
  void drag_property(XPropertyEvent &event);
  void read_next();
  void read_done(std::optional<std::string> bytes);
  void reads_finished();
  void report_position();
  [[nodiscard]] drop_action_t answer_now() const;
  void send_status();
  void finish_drop();
  void end_incoming(bool leave);

  x11_display_t &_display;
  window_impl_t &_window;
  std::optional<incoming_drag_t> _in;
  unsigned _conversions = 0;
  Window _handle = 0;
  VisualID _visual = 0;
  XIC _ic = nullptr;
  frame_clock_t _clock;
  extent_t _min_size;
  extent_t _max_size;
  extent_t _size;
  bool _resizable = true;
  bool _fullscreen = false;
  bool _mapped = false;
  // Where the content is on the root, kept from the events that tell it so that a drag need not
  // ask the server on every move, and asked for once when an event left it unknown (G111).
  mutable point_t _origin;
  mutable bool _origin_known = false;
  Window _parent = None;
  mutable Window _toplevel = None;
  // A place was asked for, which a window manager only honours for a window that says so; and
  // whether the place is the content's (move_content_to) or the frame's (set_position).
  point_t _asked;
  bool _placed = false;
  bool _static_gravity = false;
  bool _quiet_map = false;
  std::unordered_set<unsigned> _keys_down;
};

class x11_display_t final : public display_backend_t
{
public:
  explicit x11_display_t(display_impl_t &display)
    : impl(display)
    , _read_timer(make_timer(*display.loop))
    , _drag_timer(make_timer(*display.loop))
  {
    vio::timer_set_keeps_loop_alive(_read_timer, false);
    vio::timer_set_keeps_loop_alive(_drag_timer, false);
    vio::timer_on_fire(_read_timer, [this] {
      if (_incoming)
        _incoming->drag_read_timed_out();
    });
    vio::timer_on_fire(_drag_timer, [this] { drag_timed_out(); });
  }

  ~x11_display_t() override
  {
    _watch.reset();
    for (auto cursor : _cursors)
    {
      if (cursor)
        XFreeCursor(display, cursor);
    }
    for (auto cursor : _drag_cursors)
    {
      if (cursor)
        XFreeCursor(display, cursor);
    }
    if (_helper)
      XDestroyWindow(display, _helper);
    if (im)
      XCloseIM(im);
    if (display)
      XCloseDisplay(display);
  }

  int open()
  {
    XInitThreads();
    XSetErrorHandler(&ignore_x_error);
    display = XOpenDisplay(nullptr);
    if (!display)
      return vio::errc::no_such_device;
    screen = DefaultScreen(display);
    root = RootWindow(display, screen);
    const char *names[] = {"WM_PROTOCOLS", "WM_DELETE_WINDOW", "_NET_WM_NAME", "UTF8_STRING", "_NET_WM_STATE", "_NET_WM_STATE_FULLSCREEN", "_NET_WM_STATE_MAXIMIZED_VERT", "_NET_WM_STATE_MAXIMIZED_HORZ", "CLIPBOARD", "TARGETS", "VIO_SELECTION", "_MOTIF_WM_HINTS", "_NET_ACTIVE_WINDOW", "INCR", "VIO_PRIMARY", "_NET_WM_STATE_SKIP_TASKBAR", "_NET_WM_STATE_SKIP_PAGER", "_NET_WM_WINDOW_TYPE", "_NET_WM_WINDOW_TYPE_NORMAL", "_NET_WM_USER_TIME", "_NET_WM_WINDOW_OPACITY"};
    std::array<Atom, std::size(names)> atoms{};
    XInternAtoms(display, const_cast<char **>(names), static_cast<int>(atoms.size()), False, atoms.data());
    wm_protocols = atoms[0];
    wm_delete = atoms[1];
    net_wm_name = atoms[2];
    utf8_string = atoms[3];
    net_wm_state = atoms[4];
    net_wm_fullscreen = atoms[5];
    net_wm_max_vert = atoms[6];
    net_wm_max_horz = atoms[7];
    clipboard = atoms[8];
    targets = atoms[9];
    selection_property = atoms[10];
    motif_hints = atoms[11];
    net_active_window = atoms[12];
    incr = atoms[13];
    primary_property = atoms[14];
    net_wm_skip_taskbar = atoms[15];
    net_wm_skip_pager = atoms[16];
    net_wm_window_type = atoms[17];
    net_wm_window_type_normal = atoms[18];
    net_wm_user_time = atoms[19];
    net_wm_window_opacity = atoms[20];
    XInternAtoms(display, const_cast<char **>(xdnd_atom_names), static_cast<int>(xdnd.size()), False, xdnd.data());

    Bool detectable = False;
    XkbSetDetectableAutoRepeat(display, True, &detectable);
    XSetLocaleModifiers("");
    im = XOpenIM(display, nullptr, nullptr, nullptr);
    scale = read_scale();

    XSetWindowAttributes attributes{};
    attributes.event_mask = PropertyChangeMask;
    _helper = XCreateWindow(display, root, -1, -1, 1, 1, 0, 0, InputOnly, CopyFromParent, CWEventMask, &attributes);

    auto watch = vio::fd_watch_create(*impl.loop, ConnectionNumber(display));
    if (!watch)
      return watch.error().code;
    _watch.emplace(std::move(*watch));
    vio::fd_watch_set_keeps_loop_alive(*_watch, false);
    vio::fd_watch_on_ready(*_watch, [this](vio::fd_interest) { _readable = true; });
    vio::fd_watch_arm(*_watch, vio::fd_interest::read);
    XFlush(display);
    return 0;
  }

  [[nodiscard]] const char *name() const noexcept override
  {
    return "x11";
  }
  [[nodiscard]] platform_t platform() const noexcept override
  {
    return platform_t::x11;
  }

  std::expected<std::unique_ptr<window_backend_t>, int> create_window(window_impl_t &window, const window_config_t &config) override
  {
    auto made = std::make_unique<x11_window_t>(*this, window);
    if (int result = made->create(config); result < 0)
      return std::unexpected(result);
    return made;
  }

  void dispatch() override
  {
    if (!std::exchange(_readable, false) && XEventsQueued(display, QueuedAlready) == 0)
    {
      vio::fd_watch_arm(*_watch, vio::fd_interest::read);
      return;
    }
    while (XPending(display) > 0)
      next_event();
    vio::fd_watch_arm(*_watch, vio::fd_interest::read);
  }

  bool dispatch_queued() override
  {
    if (XEventsQueued(display, QueuedAfterReading) == 0)
      return false;
    while (XEventsQueued(display, QueuedAlready) > 0)
      next_event();
    return true;
  }

  void flush() override
  {
    if (_incoming)
      _incoming->answer_drag(vio::loop_next_timeout(*impl.loop) != std::chrono::nanoseconds(0));
    XFlush(display);
  }

  void set_clipboard_text(std::string text) override
  {
    own(selection_t::clipboard, std::move(text));
  }

  void request_clipboard_text() override
  {
    request(selection_t::clipboard);
  }

  // PRIMARY is a selection like CLIPBOARD, owned and converted the same way (G79).
  [[nodiscard]] bool has_primary_selection() const noexcept override
  {
    return true;
  }
  void set_primary_text(std::string text) override
  {
    own(selection_t::primary, std::move(text));
  }
  void request_primary_text() override
  {
    request(selection_t::primary);
  }

  [[nodiscard]] void *native_display() const noexcept override
  {
    return display;
  }

  void close() noexcept override
  {
    _portal.reset();
    _watch.reset();
    vio::timer_disarm(_read_timer);
    vio::timer_disarm(_drag_timer);
  }

  // The desktop portal, reached the first time a file dialog is asked for (G81).
  portal_t &portal()
  {
    if (!_portal)
      _portal = std::make_unique<portal_t>(*impl.loop);
    return *_portal;
  }

  Cursor cursor(cursor_t shape)
  {
    auto &slot = _cursors[static_cast<std::size_t>(shape)];
    if (slot)
      return slot;
    if (shape == cursor_t::hidden)
    {
      char empty = 0;
      Pixmap pixmap = XCreateBitmapFromData(display, root, &empty, 1, 1);
      XColor black{};
      slot = XCreatePixmapCursor(display, pixmap, pixmap, &black, &black, 0, 0);
      XFreePixmap(display, pixmap);
      return slot;
    }
    unsigned glyph = XC_left_ptr;
    switch (shape)
    {
    case cursor_t::text: glyph = XC_xterm; break;
    case cursor_t::hand: glyph = XC_hand2; break;
    case cursor_t::crosshair: glyph = XC_crosshair; break;
    case cursor_t::resize_horizontal: glyph = XC_sb_h_double_arrow; break;
    case cursor_t::resize_vertical: glyph = XC_sb_v_double_arrow; break;
    case cursor_t::resize_all: glyph = XC_fleur; break;
    case cursor_t::not_allowed: glyph = XC_X_cursor; break;
    case cursor_t::wait: glyph = XC_watch; break;
    default: break;
    }
    slot = XCreateFontCursor(display, glyph);
    return slot;
  }

  void add(Window handle, x11_window_t *window)
  {
    _windows[handle] = window;
  }
  void remove(Window handle)
  {
    _windows.erase(handle);
  }

  [[nodiscard]] Atom atom(std::string_view name)
  {
    return XInternAtom(display, std::string(name).c_str(), False);
  }

  [[nodiscard]] std::vector<std::string> names(std::vector<Atom> atoms)
  {
    std::vector<std::string> out;
    std::erase(atoms, Atom(None));
    if (atoms.empty())
      return out;
    std::vector<char *> raw(atoms.size(), nullptr);
    XGetAtomNames(display, atoms.data(), static_cast<int>(atoms.size()), raw.data());
    for (char *name : raw)
    {
      if (!name)
        continue;
      out.emplace_back(name);
      XFree(name);
    }
    return out;
  }

  [[nodiscard]] std::vector<unsigned long> longs(Window window, Atom property, Atom type)
  {
    std::vector<unsigned long> out;
    Atom actual = None;
    int format = 0;
    unsigned long count = 0;
    unsigned long remaining = 0;
    unsigned char *data = nullptr;
    if (XGetWindowProperty(display, window, property, 0, 0x1fffffff, False, type, &actual, &format, &count, &remaining, &data) != Success)
      return out;
    if (data && format == 32)
      out.assign(reinterpret_cast<unsigned long *>(data), reinterpret_cast<unsigned long *>(data) + count);
    if (data)
      XFree(data);
    return out;
  }

  struct property_t
  {
    Atom type = None;
    std::string bytes;
  };

  [[nodiscard]] property_t take(Window window, Atom property)
  {
    property_t out;
    int format = 0;
    unsigned long count = 0;
    unsigned long remaining = 0;
    unsigned char *data = nullptr;
    if (XGetWindowProperty(display, window, property, 0, 0x1fffffff, True, AnyPropertyType, &out.type, &format, &count, &remaining, &data) != Success)
      return out;
    if (data && format == 8)
      out.bytes.assign(reinterpret_cast<char *>(data), count);
    if (data)
      XFree(data);
    return out;
  }

  [[nodiscard]] Atom action_atom(drop_action_t action) const noexcept
  {
    switch (action)
    {
    case drop_action_t::copy: return xdnd[xdnd_action_copy];
    case drop_action_t::move: return xdnd[xdnd_action_move];
    case drop_action_t::link: return xdnd[xdnd_action_link];
    default: return None;
    }
  }

  [[nodiscard]] drop_action_t action_of(Atom atom) const noexcept
  {
    if (atom == xdnd[xdnd_action_copy])
      return drop_action_t::copy;
    if (atom == xdnd[xdnd_action_move])
      return drop_action_t::move;
    if (atom == xdnd[xdnd_action_link])
      return drop_action_t::link;
    return drop_action_t::none;
  }

  void send(Window to, Window window, Atom type, std::array<long, 5> l)
  {
    XEvent event{};
    event.xclient.type = ClientMessage;
    event.xclient.window = window;
    event.xclient.message_type = type;
    event.xclient.format = 32;
    std::copy(l.begin(), l.end(), event.xclient.data.l);
    XSendEvent(display, to, False, NoEventMask, &event);
  }

  void incoming_began(x11_window_t *window) noexcept
  {
    _incoming = window;
  }

  void incoming_ended(x11_window_t *window) noexcept
  {
    if (_incoming != window)
      return;
    _incoming = nullptr;
    vio::timer_disarm(_read_timer);
  }

  void await_drag_read()
  {
    (void)vio::timer_rearm(_read_timer, drag_read_wait);
  }

  void drag_read_arrived() noexcept
  {
    vio::timer_disarm(_read_timer);
  }

  [[nodiscard]] bool owns(Window window) const
  {
    return _windows.contains(window);
  }

  [[nodiscard]] bool dragging(const x11_window_t *origin) const noexcept
  {
    return _out && _out->origin == origin;
  }

  [[nodiscard]] std::shared_ptr<const drag_data_t> dragged_from(Window source) const
  {
    return _out && _out->owner == source ? _out->data : nullptr;
  }

  bool start_drag(x11_window_t &origin, drag_data_t data, drop_action_t allowed)
  {
    if (_out || _left_held != &origin)
      return false;
    const Window owner = origin.id();
    if (XGrabPointer(display, owner, False, drag_grab_mask, GrabModeAsync, GrabModeAsync, None, drag_cursor(drop_action_t::none), CurrentTime) != GrabSuccess)
      return false;
    XSetSelectionOwner(display, xdnd[xdnd_selection], owner, CurrentTime);
    if (XGetSelectionOwner(display, xdnd[xdnd_selection]) != owner)
    {
      XUngrabPointer(display, CurrentTime);
      return false;
    }
    XGrabKeyboard(display, owner, False, GrabModeAsync, GrabModeAsync, CurrentTime);
    _transfers.clear();
    auto &out = _out.emplace();
    out.origin = &origin;
    out.owner = owner;
    out.allowed = allowed;
    out.data = std::make_shared<const drag_data_t>(std::move(data));
    std::vector<Atom> types;
    for (auto &payload : drag_payloads(*out.data))
    {
      types.push_back(atom(payload.name));
      out.payloads.push_back({types.back(), std::move(payload.bytes)});
    }
    XChangeProperty(display, owner, xdnd[xdnd_type_list], XA_ATOM, 32, PropModeReplace, reinterpret_cast<unsigned char *>(types.data()), static_cast<int>(types.size()));
    std::vector<Atom> actions;
    for (auto action : {drop_action_t::copy, drop_action_t::move, drop_action_t::link})
    {
      if (has(allowed, action))
        actions.push_back(action_atom(action));
    }
    XChangeProperty(display, owner, xdnd[xdnd_action_list], XA_ATOM, 32, PropModeReplace, reinterpret_cast<unsigned char *>(actions.data()), static_cast<int>(actions.size()));
    return true;
  }

  void drag_input(XEvent &event)
  {
    auto &out = *_out;
    if (out.released)
      return;
    switch (event.type)
    {
    case MotionNotify:
      drag_moved(event.xmotion.x_root, event.xmotion.y_root, event.xmotion.state, event.xmotion.time);
      break;
    case ButtonRelease:
      if (event.xbutton.button != Button1)
        break;
      drag_moved(event.xbutton.x_root, event.xbutton.y_root, event.xbutton.state, event.xbutton.time);
      drag_released();
      break;
    case KeyPress:
    case KeyRelease:
    {
      if (event.type == KeyPress && XLookupKeysym(&event.xkey, 0) == XK_Escape)
      {
        drag_abandoned();
        break;
      }
      if (!out.have_position)
        break;
      Window root_seen = None;
      Window child = None;
      int root_x = 0;
      int root_y = 0;
      int x = 0;
      int y = 0;
      unsigned state = 0;
      if (XQueryPointer(display, out.owner, &root_seen, &child, &root_x, &root_y, &x, &y, &state))
        drag_moved(out.root_x, out.root_y, state, event.xkey.time);
      break;
    }
    default:
      break;
    }
  }

  void drag_status(const long *l)
  {
    if (!_out || _out->dropped || static_cast<Window>(l[0]) != _out->target)
      return;
    auto &out = *_out;
    auto accepted = drop_action_t::none;
    if (l[1] & 1)
    {
      accepted = action_of(static_cast<Atom>(l[4]));
      if (accepted == drop_action_t::none)
        accepted = drop_action_t::copy;
      accepted = accepted & out.allowed;
    }
    out.accepted = accepted;
    out.awaiting_status = false;
    show_drag_cursor();
    if (out.position_pending)
      send_position();
    else if (out.released)
      drag_decided();
  }

  void drag_finished(const long *l)
  {
    if (!_out || !_out->dropped || static_cast<Window>(l[0]) != _out->target)
      return;
    auto action = _out->accepted;
    if (_out->version >= 5)
    {
      const auto said = action_of(static_cast<Atom>(l[2]));
      if (!(l[1] & 1))
        action = drop_action_t::none;
      else if (has(_out->allowed, said))
        action = said;
    }
    end_drag(action);
  }

  void left_button(x11_window_t *window, bool pressed) noexcept
  {
    _left_held = pressed ? window : nullptr;
  }

  // Every pointer event says where the pointer is on the root. While a button is held the server
  // reports them all to the window it went down on, wherever the pointer goes, so this is the
  // pointer of a drag among the program's windows, also when the window held is the one that
  // moves under it (G111).
  void pointer_seen(int root_x, int root_y) noexcept
  {
    _pointer = point_t{static_cast<double>(root_x), static_cast<double>(root_y)};
  }

  [[nodiscard]] std::optional<point_t> pointer_position() const override
  {
    return _pointer;
  }

  // Whether the next event already read is another move of the pointer in the same window, which
  // makes this one stale. A drag that moves a window and asks the server what is under it on every
  // move must not fall behind a pointer that reports faster than that takes.
  [[nodiscard]] bool motion_follows(Window window)
  {
    if (XEventsQueued(display, QueuedAlready) == 0)
      return false;
    XEvent next;
    XPeekEvent(display, &next);
    return next.type == MotionNotify && next.xmotion.window == window;
  }

  // The topmost of this program's windows at a place on the screen (G111). The server answers for
  // the top window there in one request, which settles it unless that is the window a drag
  // carries: that one is on top wherever the pointer goes. What lies under it is then read from
  // the order the root's children are stacked in, top down from the carried window, asking the
  // server about each until one is shown there; only when one of ours has its content there at
  // all, so a drag over the desktop or another program asks nothing more.
  [[nodiscard]] std::optional<window_impl_t *> window_at(point_t screen, const window_impl_t *except) const override
  {
    const int x = static_cast<int>(screen.x);
    const int y = static_cast<int>(screen.y);
    const x11_window_t *carried = nullptr;
    for (const auto &[handle, window] : _windows)
    {
      if (&window->window() == except)
        carried = window;
    }
    const auto ours = [this](Window top) -> x11_window_t *
    {
      for (const auto &[handle, window] : _windows)
      {
        if (window->toplevel() == top)
          return window;
      }
      return nullptr;
    };
    int inside_x = 0;
    int inside_y = 0;
    Window top = None;
    if (!XTranslateCoordinates(display, root, root, x, y, &inside_x, &inside_y, &top) || top == None)
      return nullptr;
    if (!carried || top != carried->toplevel())
    {
      auto *mine = ours(top);
      return mine && mine != carried ? &mine->window() : nullptr;
    }
    const bool any = std::any_of(_windows.begin(), _windows.end(), [&](const auto &each) { return each.second != carried && each.second->content_has(screen); });
    if (!any)
      return nullptr;
    Window root_seen = None;
    Window parent = None;
    Window *children = nullptr;
    unsigned count = 0;
    if (!XQueryTree(display, root, &root_seen, &parent, &children, &count) || !children)
      return nullptr;
    window_impl_t *found = nullptr;
    bool below = false;
    for (unsigned i = count; i-- > 0;)
    {
      const Window child = children[i];
      if (!below)
      {
        below = child == top;
        continue;
      }
      // An InputOnly window shows nothing, so it covers nothing: window managers keep such windows
      // over the whole screen or along its edges.
      XWindowAttributes attributes{};
      if (!XGetWindowAttributes(display, child, &attributes) || attributes.map_state != IsViewable || attributes.c_class != InputOutput)
        continue;
      const int border = attributes.border_width;
      if (x < attributes.x || y < attributes.y || x >= attributes.x + attributes.width + 2 * border || y >= attributes.y + attributes.height + 2 * border)
        continue;
      if (auto *mine = ours(child))
        found = &mine->window();
      break;
    }
    XFree(children);
    return found;
  }

  void window_gone(x11_window_t *window)
  {
    if (_left_held == window)
      _left_held = nullptr;
    if (_incoming == window)
      incoming_ended(window);
    if (!dragging(window))
      return;
    if (_out->target && !_out->dropped)
      send(_out->proxy, _out->target, xdnd[xdnd_leave], {static_cast<long>(_out->owner), 0, 0, 0, 0});
    release_drag_grab();
    vio::timer_disarm(_drag_timer);
    _out.reset();
  }

  display_impl_t &impl;
  Display *display = nullptr;
  XIM im = nullptr;
  int screen = 0;
  Window root = 0;
  float scale = 1.0f;
  Atom wm_protocols = 0;
  Atom wm_delete = 0;
  Atom net_wm_name = 0;
  Atom utf8_string = 0;
  Atom net_wm_state = 0;
  Atom net_wm_fullscreen = 0;
  Atom net_wm_max_vert = 0;
  Atom net_wm_max_horz = 0;
  Atom clipboard = 0;
  Atom targets = 0;
  Atom selection_property = 0;
  Atom motif_hints = 0;
  Atom net_active_window = 0;
  Atom incr = 0;
  Atom primary_property = 0;
  Atom net_wm_skip_taskbar = 0;
  Atom net_wm_skip_pager = 0;
  Atom net_wm_window_type = 0;
  Atom net_wm_window_type_normal = 0;
  Atom net_wm_user_time = 0;
  Atom net_wm_window_opacity = 0;
  std::array<Atom, xdnd_atom_count> xdnd{};

private:
  static constexpr unsigned drag_grab_mask = ButtonPressMask | ButtonReleaseMask | PointerMotionMask;

  struct outgoing_t
  {
    struct payload_t
    {
      Atom type = None;
      std::shared_ptr<const std::string> bytes;
    };

    x11_window_t *origin = nullptr;
    Window owner = None;
    std::shared_ptr<const drag_data_t> data;
    std::vector<payload_t> payloads;
    drop_action_t allowed = drop_action_t::none;
    drop_action_t proposed = drop_action_t::none;
    drop_action_t accepted = drop_action_t::none;
    Window target = None;
    Window proxy = None;
    int version = 0;
    int root_x = 0;
    int root_y = 0;
    unsigned state = 0;
    Time time = CurrentTime;
    bool have_position = false;
    bool awaiting_status = false;
    bool position_pending = false;
    bool released = false;
    bool dropped = false;
  };

  struct transfer_t
  {
    Window requestor = None;
    Atom property = None;
    Atom type = None;
    std::shared_ptr<const std::string> bytes;
    std::size_t sent = 0;
  };

  struct aware_t
  {
    Window window = None;
    Window proxy = None;
    int version = 0;
  };

  [[nodiscard]] aware_t aware_at(int x, int y)
  {
    Window window = root;
    for (int depth = 0; depth < 32; ++depth)
    {
      int inside_x = 0;
      int inside_y = 0;
      Window child = None;
      if (!XTranslateCoordinates(display, root, window, x, y, &inside_x, &inside_y, &child) || child == None)
        return {};
      window = child;
      Window proxy = window;
      if (const auto named = longs(window, xdnd[xdnd_proxy], XA_WINDOW); !named.empty())
      {
        const auto echoed = longs(static_cast<Window>(named.front()), xdnd[xdnd_proxy], XA_WINDOW);
        if (!echoed.empty() && echoed.front() == named.front())
          proxy = static_cast<Window>(named.front());
      }
      const auto version = longs(proxy, xdnd[xdnd_aware], XA_ATOM);
      if (!version.empty() && version.front() >= 3)
        return {window, proxy, static_cast<int>(std::min<unsigned long>(version.front(), xdnd_version))};
    }
    return {};
  }

  [[nodiscard]] Cursor drag_cursor(drop_action_t action)
  {
    static constexpr const char *themed[4][3] = {{"dnd-no-drop", "no-drop", "not-allowed"}, {"dnd-copy", "copy", nullptr}, {"dnd-move", nullptr, nullptr}, {"dnd-link", "alias", nullptr}};
    const std::size_t which = action == drop_action_t::copy ? 1 : action == drop_action_t::move ? 2 : action == drop_action_t::link ? 3 : 0;
    auto &slot = _drag_cursors[which];
    if (slot)
      return slot;
    if (const auto load = themed_cursor_loader())
    {
      for (const char *name : themed[which])
      {
        if (name && !slot)
          slot = load(display, name);
      }
    }
    if (!slot)
      slot = XCreateFontCursor(display, which == 0 ? XC_X_cursor : XC_left_ptr);
    return slot;
  }

  void show_drag_cursor()
  {
    if (!_out->released)
      XChangeActivePointerGrab(display, drag_grab_mask, drag_cursor(_out->target ? _out->accepted : drop_action_t::none), CurrentTime);
  }

  void release_drag_grab()
  {
    if (_out->released)
      return;
    XUngrabPointer(display, CurrentTime);
    XUngrabKeyboard(display, CurrentTime);
  }

  void send_position()
  {
    auto &out = *_out;
    const long at = (static_cast<long>(out.root_x) << 16) | (out.root_y & 0xffff);
    send(out.proxy, out.target, xdnd[xdnd_position], {static_cast<long>(out.owner), 0, at, static_cast<long>(out.time), static_cast<long>(action_atom(out.proposed))});
    out.awaiting_status = true;
    out.position_pending = false;
  }

  void drag_moved(int x, int y, unsigned state, Time time)
  {
    auto &out = *_out;
    const auto proposed = proposed_by_keys(out.allowed, translate_state(state));
    const aware_t found = aware_at(x, y);
    const bool same = out.have_position && found.window == out.target && x == out.root_x && y == out.root_y && proposed == out.proposed;
    out.root_x = x;
    out.root_y = y;
    out.state = state;
    out.time = time;
    out.proposed = proposed;
    out.have_position = true;
    if (same)
      return;
    if (found.window != out.target)
    {
      if (out.target)
        send(out.proxy, out.target, xdnd[xdnd_leave], {static_cast<long>(out.owner), 0, 0, 0, 0});
      out.target = found.window;
      out.proxy = found.proxy;
      out.version = found.version;
      out.awaiting_status = false;
      out.position_pending = false;
      out.accepted = drop_action_t::none;
      if (out.target)
      {
        std::array<long, 5> l{static_cast<long>(out.owner), (static_cast<long>(out.version) << 24) | (out.payloads.size() > 3 ? 1 : 0), 0, 0, 0};
        for (std::size_t i = 0; i < out.payloads.size() && i < 3; ++i)
          l[2 + i] = static_cast<long>(out.payloads[i].type);
        send(out.proxy, out.target, xdnd[xdnd_enter], l);
      }
      show_drag_cursor();
    }
    if (!out.target)
      return;
    if (out.awaiting_status)
      out.position_pending = true;
    else
      send_position();
  }

  void drag_released()
  {
    auto &out = *_out;
    release_drag_grab();
    out.released = true;
    if (!out.target)
      end_drag(drop_action_t::none);
    else if (out.awaiting_status)
      (void)vio::timer_rearm(_drag_timer, drag_status_wait);
    else
      drag_decided();
  }

  void drag_decided()
  {
    auto &out = *_out;
    if (out.accepted == drop_action_t::none)
    {
      send(out.proxy, out.target, xdnd[xdnd_leave], {static_cast<long>(out.owner), 0, 0, 0, 0});
      end_drag(drop_action_t::none);
      return;
    }
    send(out.proxy, out.target, xdnd[xdnd_drop], {static_cast<long>(out.owner), 0, static_cast<long>(out.time), 0, 0});
    out.dropped = true;
    (void)vio::timer_rearm(_drag_timer, drag_finish_wait);
  }

  void drag_abandoned()
  {
    if (_out->target && !_out->dropped)
      send(_out->proxy, _out->target, xdnd[xdnd_leave], {static_cast<long>(_out->owner), 0, 0, 0, 0});
    end_drag(drop_action_t::none);
  }

  void drag_timed_out()
  {
    if (_out)
      drag_abandoned();
  }

  void end_drag(drop_action_t action)
  {
    release_drag_grab();
    const outgoing_t out = std::move(*_out);
    _out.reset();
    _left_held = nullptr;
    vio::timer_disarm(_drag_timer);
    XDeleteProperty(display, out.owner, xdnd[xdnd_type_list]);
    XDeleteProperty(display, out.owner, xdnd[xdnd_action_list]);
    XSetSelectionOwner(display, xdnd[xdnd_selection], None, CurrentTime);
    out.origin->drag_ended(action, out.root_x, out.root_y, out.state);
  }

  void serve_drag(XSelectionRequestEvent &request)
  {
    XSelectionEvent reply{};
    reply.type = SelectionNotify;
    reply.requestor = request.requestor;
    reply.selection = request.selection;
    reply.target = request.target;
    reply.time = request.time;
    reply.property = None;
    const Atom property = request.property == None ? request.target : request.property;
    if (_out && request.owner == _out->owner)
    {
      if (request.target == targets)
      {
        std::vector<Atom> offered{targets};
        for (const auto &payload : _out->payloads)
          offered.push_back(payload.type);
        XChangeProperty(display, request.requestor, property, XA_ATOM, 32, PropModeReplace, reinterpret_cast<unsigned char *>(offered.data()), static_cast<int>(offered.size()));
        reply.property = property;
      }
      else if (request.target == xdnd[xdnd_delete])
      {
        XChangeProperty(display, request.requestor, property, xdnd[xdnd_null], 32, PropModeReplace, nullptr, 0);
        reply.property = property;
      }
      for (const auto &payload : _out->payloads)
      {
        if (payload.type != request.target)
          continue;
        if (payload.bytes->size() > incr_chunk)
        {
          if (!owns(request.requestor))
            XSelectInput(display, request.requestor, PropertyChangeMask);
          long size = static_cast<long>(payload.bytes->size());
          XChangeProperty(display, request.requestor, property, incr, 32, PropModeReplace, reinterpret_cast<unsigned char *>(&size), 1);
          _transfers.push_back({request.requestor, property, request.target, payload.bytes, 0});
        }
        else
          XChangeProperty(display, request.requestor, property, request.target, 8, PropModeReplace, reinterpret_cast<const unsigned char *>(payload.bytes->data()), static_cast<int>(payload.bytes->size()));
        reply.property = property;
        break;
      }
      if (_out->dropped)
        (void)vio::timer_rearm(_drag_timer, drag_finish_wait);
    }
    XSendEvent(display, request.requestor, False, 0, reinterpret_cast<XEvent *>(&reply));
  }

  bool continue_transfer(const XPropertyEvent &event)
  {
    const auto found = std::find_if(_transfers.begin(), _transfers.end(), [&event](const transfer_t &each) { return each.requestor == event.window && each.property == event.atom; });
    if (found == _transfers.end())
      return false;
    const std::size_t count = std::min(incr_chunk, found->bytes->size() - found->sent);
    XChangeProperty(display, found->requestor, found->property, found->type, 8, PropModeReplace, reinterpret_cast<const unsigned char *>(found->bytes->data() + found->sent), static_cast<int>(count));
    found->sent += count;
    if (_out && _out->dropped)
      (void)vio::timer_rearm(_drag_timer, drag_finish_wait);
    if (count == 0)
    {
      if (!owns(found->requestor))
        XSelectInput(display, found->requestor, NoEventMask);
      _transfers.erase(found);
    }
    return true;
  }

  [[nodiscard]] Atom atom_of(selection_t which) const noexcept
  {
    return which == selection_t::primary ? XA_PRIMARY : clipboard;
  }
  // Each selection is converted into a property of its own, so a read of one never takes the
  // other's reply.
  [[nodiscard]] Atom property_of(selection_t which) const noexcept
  {
    return which == selection_t::primary ? primary_property : selection_property;
  }
  std::string &text_of(selection_t which) noexcept
  {
    return which == selection_t::primary ? _primary_text : _clipboard_text;
  }

  void own(selection_t which, std::string text)
  {
    text_of(which) = std::move(text);
    XSetSelectionOwner(display, atom_of(which), _helper, CurrentTime);
  }

  void request(selection_t which)
  {
    const Window owner = XGetSelectionOwner(display, atom_of(which));
    if (owner == _helper)
    {
      impl.clipboard_arrived(text_of(which), which);
      return;
    }
    if (owner == None)
    {
      impl.clipboard_arrived(std::string(), which);
      return;
    }
    XConvertSelection(display, atom_of(which), utf8_string, property_of(which), _helper, CurrentTime);
  }

  float read_scale()
  {
    const char *resources = XResourceManagerString(display);
    if (!resources)
      return 1.0f;
    XrmInitialize();
    XrmDatabase database = XrmGetStringDatabase(resources);
    if (!database)
      return 1.0f;
    float result = 1.0f;
    char *type = nullptr;
    XrmValue value{};
    if (XrmGetResource(database, "Xft.dpi", "Xft.Dpi", &type, &value) && type && std::strcmp(type, "String") == 0)
    {
      const float dpi = std::strtof(value.addr, nullptr);
      if (dpi > 0)
        result = dpi / 96.0f;
    }
    XrmDestroyDatabase(database);
    return result;
  }

  void next_event()
  {
    XEvent event;
    XNextEvent(display, &event);
    if (XFilterEvent(&event, None))
      return;
    if (event.xany.window == _helper)
    {
      selection(event);
      return;
    }
    if (event.type == SelectionRequest)
    {
      if (event.xselectionrequest.selection == xdnd[xdnd_selection])
        serve_drag(event.xselectionrequest);
      else
        selection(event);
      return;
    }
    if (event.type == PropertyNotify && event.xproperty.state == PropertyDelete && continue_transfer(event.xproperty))
      return;
    if (event.type == DestroyNotify && _incoming && !owns(event.xdestroywindow.window))
    {
      _incoming->drag_source_gone(event.xdestroywindow.window);
      return;
    }
    auto found = _windows.find(event.xany.window);
    if (found != _windows.end())
      found->second->handle(event);
  }

  void selection(XEvent &event)
  {
    if (event.type == SelectionClear)
    {
      text_of(event.xselectionclear.selection == XA_PRIMARY ? selection_t::primary : selection_t::clipboard).clear();
    }
    else if (event.type == SelectionRequest)
    {
      auto &request = event.xselectionrequest;
      XSelectionEvent reply{};
      reply.type = SelectionNotify;
      reply.requestor = request.requestor;
      reply.selection = request.selection;
      reply.target = request.target;
      reply.time = request.time;
      reply.property = None;
      const Atom property = request.property == None ? request.target : request.property;
      if (request.target == targets)
      {
        Atom offered[] = {targets, utf8_string, XA_STRING};
        XChangeProperty(display, request.requestor, property, XA_ATOM, 32, PropModeReplace, reinterpret_cast<unsigned char *>(offered), 3);
        reply.property = property;
      }
      else if (request.target == utf8_string || request.target == XA_STRING)
      {
        const auto &text = text_of(request.selection == XA_PRIMARY ? selection_t::primary : selection_t::clipboard);
        XChangeProperty(display, request.requestor, property, request.target, 8, PropModeReplace, reinterpret_cast<const unsigned char *>(text.data()), static_cast<int>(text.size()));
        reply.property = property;
      }
      XSendEvent(display, request.requestor, False, 0, reinterpret_cast<XEvent *>(&reply));
    }
    else if (event.type == SelectionNotify)
    {
      const auto which = event.xselection.selection == XA_PRIMARY ? selection_t::primary : selection_t::clipboard;
      if (event.xselection.property == None)
      {
        impl.clipboard_arrived(std::string(), which);
        return;
      }
      Atom type = None;
      int format = 0;
      unsigned long count = 0;
      unsigned long remaining = 0;
      unsigned char *data = nullptr;
      XGetWindowProperty(display, _helper, property_of(which), 0, 0x1fffffff, True, AnyPropertyType, &type, &format, &count, &remaining, &data);
      if (type == incr)
      {
        if (data)
          XFree(data);
        impl.clipboard_arrived(std::unexpected(vio::errc::not_supported), which);
        return;
      }
      std::string text;
      if (data && format == 8)
        text.assign(reinterpret_cast<char *>(data), count);
      if (data)
        XFree(data);
      impl.clipboard_arrived(std::move(text), which);
    }
  }

  std::optional<vio::fd_watch_t> _watch;
  bool _readable = false;
  std::unordered_map<Window, x11_window_t *> _windows;
  std::array<Cursor, static_cast<std::size_t>(cursor_t::hidden) + 1> _cursors{};
  std::string _clipboard_text;
  std::string _primary_text;
  Window _helper = 0;
  std::unique_ptr<portal_t> _portal;
  std::array<Cursor, 4> _drag_cursors{};
  std::optional<outgoing_t> _out;
  std::optional<point_t> _pointer;
  x11_window_t *_left_held = nullptr;
  std::vector<transfer_t> _transfers;
  x11_window_t *_incoming = nullptr;
  vio::timer_t _read_timer;
  vio::timer_t _drag_timer;
};

x11_window_t::x11_window_t(x11_display_t &display, window_impl_t &window)
  : _display(display)
  , _window(window)
  , _clock(*window.display.loop, window.display.config.frame_interval_ns, &x11_window_t::tick, this)
{
}

x11_window_t::~x11_window_t()
{
  if (_in)
    end_incoming(false);
  _display.window_gone(this);
  if (_ic)
    XDestroyIC(_ic);
  if (_handle)
  {
    // A window that belonged to this one stays open, and is no longer transient for a window that
    // is gone (G111).
    for (auto *other : _window.display.open_windows)
    {
      if (other->owner == &_window && other->open())
        XDeleteProperty(_display.display, static_cast<x11_window_t *>(other->backend.get())->id(), XA_WM_TRANSIENT_FOR);
    }
    _display.remove(_handle);
    XDestroyWindow(_display.display, _handle);
    XFlush(_display.display);
  }
}

int x11_window_t::create(const window_config_t &config)
{
  auto *dpy = _display.display;
  Visual *visual = DefaultVisual(dpy, _display.screen);
  int depth = DefaultDepth(dpy, _display.screen);
  XSetWindowAttributes attributes{};
  unsigned long mask = CWEventMask | CWBorderPixel;
  if (config.transparent)
  {
    XVisualInfo info{};
    if (XMatchVisualInfo(dpy, _display.screen, 32, TrueColor, &info))
    {
      visual = info.visual;
      depth = info.depth;
      attributes.colormap = XCreateColormap(dpy, _display.root, visual, AllocNone);
      attributes.background_pixel = 0;
      mask |= CWColormap | CWBackPixel;
    }
  }
  attributes.event_mask = KeyPressMask | KeyReleaseMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | EnterWindowMask | LeaveWindowMask | StructureNotifyMask | ExposureMask | FocusChangeMask | VisibilityChangeMask | PropertyChangeMask;
  _size = config.size;
  _visual = XVisualIDFromVisual(visual);
  _handle = XCreateWindow(dpy, _display.root, 0, 0, static_cast<unsigned>(std::max(1, config.size.width)), static_cast<unsigned>(std::max(1, config.size.height)), 0, depth, InputOutput, visual, mask, &attributes);
  if (!_handle)
    return vio::errc::out_of_memory;
  _parent = _display.root;
  _display.add(_handle, this);

  Atom protocols[] = {_display.wm_delete};
  XSetWMProtocols(dpy, _handle, protocols, 1);
  long aware = xdnd_version;
  XChangeProperty(dpy, _handle, _display.xdnd[xdnd_aware], XA_ATOM, 32, PropModeReplace, reinterpret_cast<unsigned char *>(&aware), 1);
  XClassHint *hint = XAllocClassHint();
  if (hint)
  {
    hint->res_name = const_cast<char *>("vio");
    hint->res_class = const_cast<char *>("vio");
    XSetClassHint(dpy, _handle, hint);
    XFree(hint);
  }
  set_title(config.title);
  _resizable = config.resizable;
  _min_size = config.min_size;
  _max_size = config.max_size;
  apply_size_hints();

  if (!config.decorated)
  {
    long hints[5] = {2, 0, 0, 0, 0};
    XChangeProperty(dpy, _handle, _display.motif_hints, _display.motif_hints, 32, PropModeReplace, reinterpret_cast<unsigned char *>(hints), 5);
  }
  std::vector<Atom> state;
  if (config.fullscreen)
  {
    _fullscreen = true;
    state.push_back(_display.net_wm_fullscreen);
  }
  // A window that belongs to another (G111) is transient for it: the window manager keeps it above
  // its owner and takes it along when the owner is minimized or moves to another desktop. A
  // transient window with no type is taken for a dialog, which some window managers frame
  // differently, so it says it is a normal one, and asks to be left out of the task bar and the
  // pager itself.
  if (_window.owner && _window.owner->open())
  {
    XSetTransientForHint(dpy, _handle, static_cast<x11_window_t *>(_window.owner->backend.get())->id());
    Atom type[] = {_display.net_wm_window_type_normal};
    XChangeProperty(dpy, _handle, _display.net_wm_window_type, XA_ATOM, 32, PropModeReplace, reinterpret_cast<unsigned char *>(type), 1);
    state.push_back(_display.net_wm_skip_taskbar);
    state.push_back(_display.net_wm_skip_pager);
  }
  if (!state.empty())
    XChangeProperty(dpy, _handle, _display.net_wm_state, XA_ATOM, 32, PropModeReplace, reinterpret_cast<unsigned char *>(state.data()), static_cast<int>(state.size()));
  if (_display.im)
  {
    _ic = XCreateIC(_display.im, XNInputStyle, XIMPreeditNothing | XIMStatusNothing, XNClientWindow, _handle, XNFocusWindow, _handle, nullptr);
    if (_ic)
    {
      unsigned long filter = 0;
      if (!XGetICValues(_ic, XNFilterEvents, &filter, nullptr))
        XSelectInput(dpy, _handle, attributes.event_mask | static_cast<long>(filter));
    }
  }
  const extent_t pixels = config.size;
  _window.on_resize(pixels, pixels, _display.scale);
  if (config.visible)
    XMapWindow(dpy, _handle);
  XFlush(dpy);
  return 0;
}

void x11_window_t::apply_size_hints()
{
  XSizeHints *hints = XAllocSizeHints();
  if (!hints)
    return;
  if (!_resizable)
  {
    hints->flags |= PMinSize | PMaxSize;
    hints->min_width = hints->max_width = _size.width;
    hints->min_height = hints->max_height = _size.height;
  }
  else
  {
    if (_min_size.width > 0 && _min_size.height > 0)
    {
      hints->flags |= PMinSize;
      hints->min_width = _min_size.width;
      hints->min_height = _min_size.height;
    }
    if (_max_size.width > 0 && _max_size.height > 0)
    {
      hints->flags |= PMaxSize;
      hints->max_width = _max_size.width;
      hints->max_height = _max_size.height;
    }
  }
  // A window manager places a window itself when it is shown, unless the window says its place
  // was chosen; and it takes a place asked of it for the frame's corner, unless the window's
  // gravity is static, which makes it the content's (ICCCM 4.1.2.3, G111).
  if (_placed)
  {
    hints->flags |= USPosition | PPosition;
    hints->x = static_cast<int>(_asked.x);
    hints->y = static_cast<int>(_asked.y);
  }
  if (_static_gravity)
  {
    hints->flags |= PWinGravity;
    hints->win_gravity = StaticGravity;
  }
  XSetWMNormalHints(_display.display, _handle, hints);
  XFree(hints);
}

void x11_window_t::handle(XEvent &event)
{
  if (_display.dragging(this))
  {
    switch (event.type)
    {
    case KeyRelease:
      _keys_down.erase(event.xkey.keycode);
      [[fallthrough]];
    case KeyPress:
    case MotionNotify:
    case ButtonPress:
    case ButtonRelease:
      _display.drag_input(event);
      return;
    case EnterNotify:
    case LeaveNotify:
      return;
    default:
      break;
    }
  }
  switch (event.type)
  {
  case ConfigureNotify:
  {
    // The server tells where the window is in its parent, which is the screen only while no window
    // manager has put it in a frame; a window manager that moves the frame tells where the window
    // then is on the screen in an event of its own (ICCCM 4.1.5). What neither says is asked for
    // when it is next wanted.
    _origin_known = event.xconfigure.send_event || _parent == _display.root;
    if (_origin_known)
      _origin = {static_cast<double>(event.xconfigure.x), static_cast<double>(event.xconfigure.y)};
    const extent_t size{event.xconfigure.width, event.xconfigure.height};
    _size = size;
    _window.on_resize(size, size, _display.scale);
    break;
  }
  case ReparentNotify:
    _parent = event.xreparent.parent;
    _toplevel = None;
    _origin_known = false;
    break;
  case Expose:
    if (event.xexpose.count == 0)
      _window.on_damage();
    break;
  case MapNotify:
    _mapped = true;
    _origin_known = false;
    _window.on_visible(true);
    break;
  case UnmapNotify:
    _mapped = false;
    _window.on_visible(false);
    break;
  case ClientMessage:
    client_message(event.xclient);
    break;
  case SelectionNotify:
    drag_selection(event.xselection);
    break;
  case PropertyNotify:
    drag_property(event.xproperty);
    break;
  case KeyPress:
    key(event.xkey, true);
    break;
  case KeyRelease:
    key(event.xkey, false);
    break;
  case ButtonPress:
  case ButtonRelease:
  {
    const bool pressed = event.type == ButtonPress;
    _display.pointer_seen(event.xbutton.x_root, event.xbutton.y_root);
    const point_t at{static_cast<double>(event.xbutton.x), static_cast<double>(event.xbutton.y)};
    const auto modifiers = translate_state(event.xbutton.state);
    const unsigned number = event.xbutton.button;
    if (number >= 4 && number <= 7)
    {
      if (pressed)
      {
        const double dx = number == 6 ? -1.0 : number == 7 ? 1.0 : 0.0;
        const double dy = number == 4 ? 1.0 : number == 5 ? -1.0 : 0.0;
        _window.on_input(scroll_event_t{dx, dy, at, modifiers});
      }
      break;
    }
    pointer_button_t button = pointer_button_t::other;
    if (number == 1)
    {
      button = pointer_button_t::left;
      _display.left_button(this, pressed);
    }
    else if (number == 2)
      button = pointer_button_t::middle;
    else if (number == 3)
      button = pointer_button_t::right;
    else if (number == 8)
      button = pointer_button_t::back;
    else if (number == 9)
      button = pointer_button_t::forward;
    _window.on_input(pointer_button_event_t{button, pressed, at, modifiers});
    break;
  }
  case MotionNotify:
    if (_window.display.local_drag_active() && _display.motion_follows(_handle))
      break;
    _display.pointer_seen(event.xmotion.x_root, event.xmotion.y_root);
    _window.on_input(pointer_move_event_t{{static_cast<double>(event.xmotion.x), static_cast<double>(event.xmotion.y)}, translate_state(event.xmotion.state)});
    break;
  case EnterNotify:
  case LeaveNotify:
    _display.pointer_seen(event.xcrossing.x_root, event.xcrossing.y_root);
    _window.on_input(pointer_enter_event_t{event.type == EnterNotify, {static_cast<double>(event.xcrossing.x), static_cast<double>(event.xcrossing.y)}});
    break;
  case FocusIn:
  case FocusOut:
    if (event.xfocus.mode == NotifyGrab || event.xfocus.mode == NotifyUngrab)
      break;
    if (_ic)
    {
      if (event.type == FocusIn)
        XSetICFocus(_ic);
      else
        XUnsetICFocus(_ic);
    }
    if (event.type == FocusOut)
      _keys_down.clear();
    _window.on_input(focus_event_t{event.type == FocusIn});
    break;
  default:
    break;
  }
}

void x11_window_t::client_message(XClientMessageEvent &message)
{
  const auto &xdnd = _display.xdnd;
  const long *l = message.data.l;
  if (message.message_type == _display.wm_protocols)
  {
    if (static_cast<Atom>(l[0]) == _display.wm_delete)
      _window.on_close_request();
    return;
  }
  if (message.format != 32)
    return;
  if (message.message_type == xdnd[xdnd_enter])
    drag_entered(l);
  else if (message.message_type == xdnd[xdnd_position])
    drag_positioned(l);
  else if (message.message_type == xdnd[xdnd_drop])
    drag_dropped(l);
  else if (message.message_type == xdnd[xdnd_leave])
  {
    if (_in && static_cast<Window>(l[0]) == _in->source)
      end_incoming(true);
  }
  else if (message.message_type == xdnd[xdnd_status])
    _display.drag_status(l);
  else if (message.message_type == xdnd[xdnd_finished])
    _display.drag_finished(l);
}

void x11_window_t::drag_entered(const long *l)
{
  const auto &xdnd = _display.xdnd;
  const auto source = static_cast<Window>(l[0]);
  const int version = static_cast<int>(static_cast<unsigned long>(l[1]) >> 24);
  if (version < 3 || version > xdnd_version)
    return;
  if (_in)
    end_incoming(true);
  auto &in = _in.emplace();
  in.source = source;
  in.version = version;
  std::vector<Atom> types;
  if (l[1] & 1)
  {
    for (const auto type : _display.longs(source, xdnd[xdnd_type_list], XA_ATOM))
      types.push_back(static_cast<Atom>(type));
  }
  else
    types.assign({static_cast<Atom>(l[2]), static_cast<Atom>(l[3]), static_cast<Atom>(l[4])});
  in.names = _display.names(std::move(types));
  for (const auto action : _display.longs(source, xdnd[xdnd_action_list], XA_ATOM))
    in.listed = in.listed | _display.action_of(static_cast<Atom>(action));
  _display.incoming_began(this);
  if (auto own = _display.dragged_from(source))
  {
    in.own = true;
    in.data = std::move(own);
    return;
  }
  if (!_display.owns(source))
    XSelectInput(_display.display, source, StructureNotifyMask);
  in.reading = std::make_shared<drag_data_t>();
  in.reading->offered = offered_names(in.names);
  for (auto &read : drag_reads(in.names, _window.drop_formats))
    in.reads.push_back(std::move(read));
  read_next();
}

void x11_window_t::drag_positioned(const long *l)
{
  if (!_in || static_cast<Window>(l[0]) != _in->source)
    return;
  auto &in = *_in;
  in.proposed = _display.action_of(static_cast<Atom>(l[4]));
  in.allowed = in.listed != drop_action_t::none ? in.listed | in.proposed : in.proposed | drop_action_t::copy;
  const int root_x = static_cast<std::int16_t>((l[2] >> 16) & 0xffff);
  const int root_y = static_cast<std::int16_t>(l[2] & 0xffff);
  Window root = None;
  Window child = None;
  int pointer_root_x = 0;
  int pointer_root_y = 0;
  int pointer_x = 0;
  int pointer_y = 0;
  unsigned state = 0;
  if (XQueryPointer(_display.display, _handle, &root, &child, &pointer_root_x, &pointer_root_y, &pointer_x, &pointer_y, &state))
  {
    in.position = {static_cast<double>(root_x - (pointer_root_x - pointer_x)), static_cast<double>(root_y - (pointer_root_y - pointer_y))};
    in.modifiers = translate_state(state);
  }
  in.have_position = true;
  if (in.data && !in.dropped)
    report_position();
}

void x11_window_t::report_position()
{
  auto &in = *_in;
  const auto phase = in.entered ? drop_phase_t::over : drop_phase_t::enter;
  in.entered = true;
  in.status_due = true;
  in.turns = 0;
  _window.on_input(drop_event_t{phase, in.position, in.modifiers, in.allowed, in.data, drop_action_t::none});
}

drop_action_t x11_window_t::answer_now() const
{
  const auto answer = _window.drop_answer & _in->allowed;
  return has(answer, _in->proposed) ? _in->proposed : first_of(answer);
}

void x11_window_t::send_status()
{
  auto &in = *_in;
  in.told = answer_now();
  in.status_due = false;
  _display.send(in.source, in.source, _display.xdnd[xdnd_status], {static_cast<long>(_handle), (in.told != drop_action_t::none ? 1 : 0) | 2, 0, 0, static_cast<long>(_display.action_atom(in.told))});
}

void x11_window_t::answer_drag(bool idle)
{
  if (_in && _in->status_due && (idle || ++_in->turns >= drag_answer_turns))
    send_status();
}

void x11_window_t::drop_answer_changed()
{
  if (_in && _in->entered && !_in->status_due && !_in->dropped && answer_now() != _in->told)
    send_status();
}

void x11_window_t::drag_dropped(const long *l)
{
  if (!_in || static_cast<Window>(l[0]) != _in->source)
    return;
  auto &in = *_in;
  in.time = static_cast<Time>(l[2]);
  if (!in.entered || in.told == drop_action_t::none)
  {
    _display.send(in.source, in.source, _display.xdnd[xdnd_finished], {static_cast<long>(_handle), 0, 0, 0, 0});
    end_incoming(true);
    return;
  }
  in.dropped = true;
  in.status_due = false;
  if (in.failed.empty())
  {
    finish_drop();
    return;
  }
  in.reading = std::make_shared<drag_data_t>(*in.data);
  for (auto &read : std::exchange(in.failed, {}))
    in.reads.push_back(std::move(read));
  read_next();
}

void x11_window_t::finish_drop()
{
  const auto &xdnd = _display.xdnd;
  const incoming_drag_t in = *_in;
  if (in.told == drop_action_t::move && in.data->paths.empty() && !in.own)
    XConvertSelection(_display.display, xdnd[xdnd_selection], xdnd[xdnd_delete], xdnd[xdnd_property + _conversions++ % 8], _handle, in.time);
  _display.send(in.source, in.source, xdnd[xdnd_finished], {static_cast<long>(_handle), 1, static_cast<long>(_display.action_atom(in.told)), 0, 0});
  end_incoming(false);
  _window.on_input(drop_event_t{drop_phase_t::drop, in.position, in.modifiers, in.allowed, in.data, in.told});
}

void x11_window_t::end_incoming(bool leave)
{
  const incoming_drag_t in = std::move(*_in);
  _in.reset();
  _display.incoming_ended(this);
  if (!in.own && !_display.owns(in.source))
    XSelectInput(_display.display, in.source, NoEventMask);
  if (leave && in.entered)
    _window.on_input(drop_event_t{drop_phase_t::leave, in.position, in.modifiers, in.allowed, in.data, drop_action_t::none});
}

void x11_window_t::drag_source_gone(Window source)
{
  if (_in && _in->source == source)
    end_incoming(true);
}

void x11_window_t::read_next()
{
  auto &in = *_in;
  if (in.reads.empty())
  {
    reads_finished();
    return;
  }
  in.incr = false;
  in.bytes.clear();
  in.property = _display.xdnd[xdnd_property + _conversions++ % 8];
  XConvertSelection(_display.display, _display.xdnd[xdnd_selection], _display.atom(in.reads.front().name), in.property, _handle, in.dropped ? in.time : CurrentTime);
  _display.await_drag_read();
}

void x11_window_t::read_done(std::optional<std::string> bytes)
{
  auto &in = *_in;
  auto read = std::move(in.reads.front());
  in.reads.pop_front();
  if (bytes)
    store_drag_read(*in.reading, read, std::move(*bytes));
  else
    in.failed.push_back(std::move(read));
  read_next();
}

void x11_window_t::reads_finished()
{
  auto &in = *_in;
  _display.drag_read_arrived();
  in.data = std::move(in.reading);
  if (in.dropped)
    finish_drop();
  else if (in.have_position)
    report_position();
}

void x11_window_t::drag_read_timed_out()
{
  if (!_in || _in->reads.empty())
    return;
  auto &in = *_in;
  for (auto &read : std::exchange(in.reads, {}))
    in.failed.push_back(std::move(read));
  in.incr = false;
  reads_finished();
}

void x11_window_t::drag_selection(XSelectionEvent &event)
{
  const auto &xdnd = _display.xdnd;
  if (event.selection != xdnd[xdnd_selection])
    return;
  const bool awaited = _in && !_in->reads.empty() && !_in->incr && event.target == _display.atom(_in->reads.front().name) && (event.property == None || event.property == _in->property);
  if (!awaited)
  {
    if (event.property != None && !(_in && _in->incr && event.property == _in->property))
      XDeleteProperty(_display.display, _handle, event.property);
    return;
  }
  if (event.property == None)
  {
    read_done(std::nullopt);
    return;
  }
  auto got = _display.take(_handle, _in->property);
  if (got.type == _display.incr)
  {
    _in->incr = true;
    _display.await_drag_read();
    return;
  }
  read_done(std::move(got.bytes));
}

void x11_window_t::drag_property(XPropertyEvent &event)
{
  if (!_in || !_in->incr || event.atom != _in->property || event.state != PropertyNewValue)
    return;
  auto got = _display.take(_handle, _in->property);
  if (got.bytes.empty())
  {
    read_done(std::move(_in->bytes));
    return;
  }
  _in->bytes += got.bytes;
  _display.await_drag_read();
}

void x11_window_t::drag_ended(drop_action_t action, int root_x, int root_y, unsigned state)
{
  int x = 0;
  int y = 0;
  Window child = None;
  XTranslateCoordinates(_display.display, _display.root, _handle, root_x, root_y, &x, &y, &child);
  _window.on_input(drag_end_event_t{action});
  _window.on_input(pointer_button_event_t{pointer_button_t::left, false, {static_cast<double>(x), static_cast<double>(y)}, translate_state(state)});
}

bool x11_window_t::start_drag(drag_data_t data, drop_action_t allowed)
{
  return _display.start_drag(*this, std::move(data), allowed);
}

void x11_window_t::key(XKeyEvent &event, bool pressed)
{
  const KeySym sym = XLookupKeysym(&event, 0);
  key_event_t out;
  out.key = translate_keysym(sym);
  out.scancode = event.keycode;
  out.modifiers = translate_state(event.state);
  out.pressed = pressed;
  if (pressed)
    out.repeat = !_keys_down.insert(event.keycode).second;
  else
    _keys_down.erase(event.keycode);
  _window.on_input(out);
  if (!pressed)
    return;
  std::string text;
  if (_ic)
  {
    char buffer[64];
    KeySym ignored = 0;
    Status status = 0;
    int count = Xutf8LookupString(_ic, &event, buffer, sizeof(buffer), &ignored, &status);
    if (status == XBufferOverflow)
    {
      std::vector<char> large(static_cast<std::size_t>(count) + 1);
      count = Xutf8LookupString(_ic, &event, large.data(), count, &ignored, &status);
      text.assign(large.data(), static_cast<std::size_t>(std::max(0, count)));
    }
    else if (status == XLookupChars || status == XLookupBoth)
    {
      text.assign(buffer, static_cast<std::size_t>(std::max(0, count)));
    }
  }
  else
  {
    char buffer[16];
    const int count = XLookupString(&event, buffer, sizeof(buffer), nullptr, nullptr);
    for (int i = 0; i < count; ++i)
      append_utf8(text, static_cast<unsigned char>(buffer[i]));
  }
  if (printable(text))
    _window.on_input(text_event_t{std::move(text)});
}

void x11_window_t::set_title(std::string_view title)
{
  const std::string copy(title);
  XStoreName(_display.display, _handle, copy.c_str());
  XChangeProperty(_display.display, _handle, _display.net_wm_name, _display.utf8_string, 8, PropModeReplace, reinterpret_cast<const unsigned char *>(copy.data()), static_cast<int>(copy.size()));
}

int x11_window_t::set_size(extent_t size)
{
  _size = size;
  if (!_resizable)
    apply_size_hints();
  XResizeWindow(_display.display, _handle, static_cast<unsigned>(size.width), static_cast<unsigned>(size.height));
  return 0;
}

// A window manager reads the hints when the window is shown, so until then they follow every place
// asked for; afterwards only a change of what the place means is news to it.
int x11_window_t::place(point_t at, bool content)
{
  const bool changed = !_placed || _static_gravity != content;
  _placed = true;
  _static_gravity = content;
  if (changed || !_mapped)
  {
    _asked = at;
    apply_size_hints();
  }
  XMoveWindow(_display.display, _handle, static_cast<int>(at.x), static_cast<int>(at.y));
  _origin_known = false;
  return 0;
}

int x11_window_t::set_position(point_t position)
{
  return place(position, false);
}

// The place is the content's, which is what static gravity makes of a place asked of the window
// manager: with it no frame has to be known, before the window is shown or after (G111).
int x11_window_t::move_content_to(point_t screen)
{
  return place(screen, true);
}

std::expected<point_t, int> x11_window_t::position() const
{
  int x = 0;
  int y = 0;
  Window child = 0;
  if (!XTranslateCoordinates(_display.display, _handle, _display.root, 0, 0, &x, &y, &child))
    return std::unexpected(vio::errc::io_error);
  return point_t{static_cast<double>(x), static_cast<double>(y)};
}

std::expected<point_t, int> x11_window_t::content_position() const
{
  if (!_origin_known)
  {
    const auto asked = position();
    if (!asked)
      return asked;
    _origin = *asked;
    _origin_known = true;
  }
  return _origin;
}

Window x11_window_t::toplevel() const
{
  if (_toplevel != None)
    return _toplevel;
  if (_parent == _display.root)
    return _toplevel = _handle;
  // A window manager may put the window in a frame within a frame.
  Window window = _parent;
  for (int depth = 0; depth < 32; ++depth)
  {
    Window root = None;
    Window parent = None;
    Window *children = nullptr;
    unsigned count = 0;
    if (!XQueryTree(_display.display, window, &root, &parent, &children, &count))
      break;
    if (children)
      XFree(children);
    if (parent == None || parent == root)
      return _toplevel = window;
    window = parent;
  }
  return _handle;
}

bool x11_window_t::content_has(point_t screen) const
{
  if (!_mapped)
    return false;
  const auto origin = content_position();
  if (!origin)
    return false;
  const double x = screen.x - origin->x;
  const double y = screen.y - origin->y;
  return x >= 0 && y >= 0 && x < _size.width && y < _size.height;
}

void x11_window_t::set_size_limits(extent_t min_size, extent_t max_size)
{
  _min_size = min_size;
  _max_size = max_size;
  apply_size_hints();
}

void x11_window_t::set_visible(bool visible)
{
  if (!visible)
  {
    XUnmapWindow(_display.display, _handle);
    return;
  }
  // A window shown while a drag among the program's windows runs comes up under the pointer, and
  // is not to take the keyboard from the window the drag is held on: a user time of zero asks the
  // window manager to show it without giving it the focus (G111).
  const bool quiet = _window.display.local_drag_active();
  if (quiet)
  {
    long never = 0;
    XChangeProperty(_display.display, _handle, _display.net_wm_user_time, XA_CARDINAL, 32, PropModeReplace, reinterpret_cast<unsigned char *>(&never), 1);
  }
  else if (_quiet_map)
  {
    XDeleteProperty(_display.display, _handle, _display.net_wm_user_time);
  }
  _quiet_map = quiet;
  XMapWindow(_display.display, _handle);
}

void x11_window_t::send_state(long action, Atom first, Atom second)
{
  XEvent event{};
  event.xclient.type = ClientMessage;
  event.xclient.window = _handle;
  event.xclient.message_type = _display.net_wm_state;
  event.xclient.format = 32;
  event.xclient.data.l[0] = action;
  event.xclient.data.l[1] = static_cast<long>(first);
  event.xclient.data.l[2] = static_cast<long>(second);
  event.xclient.data.l[3] = 1;
  XSendEvent(_display.display, _display.root, False, SubstructureNotifyMask | SubstructureRedirectMask, &event);
}

void x11_window_t::set_fullscreen(bool fullscreen)
{
  _fullscreen = fullscreen;
  send_state(fullscreen ? 1 : 0, _display.net_wm_fullscreen, 0);
}

// A compositing manager reads _NET_WM_WINDOW_OPACITY from the client window, 0xffffffff opaque;
// without one nothing reads it.
void x11_window_t::set_opacity(float opacity)
{
  if (opacity >= 1.0f)
  {
    XDeleteProperty(_display.display, _handle, _display.net_wm_window_opacity);
    return;
  }
  unsigned long value = static_cast<unsigned long>(std::llround(static_cast<double>(opacity) * 0xffffffffu));
  XChangeProperty(_display.display, _handle, _display.net_wm_window_opacity, XA_CARDINAL, 32, PropModeReplace, reinterpret_cast<unsigned char *>(&value), 1);
}

void x11_window_t::minimize()
{
  XIconifyWindow(_display.display, _handle, _display.screen);
}

void x11_window_t::maximize()
{
  send_state(1, _display.net_wm_max_vert, _display.net_wm_max_horz);
}

void x11_window_t::restore()
{
  if (!_mapped)
    XMapWindow(_display.display, _handle);
  send_state(0, _display.net_wm_max_vert, _display.net_wm_max_horz);
}

void x11_window_t::focus()
{
  XEvent event{};
  event.xclient.type = ClientMessage;
  event.xclient.window = _handle;
  event.xclient.message_type = _display.net_active_window;
  event.xclient.format = 32;
  event.xclient.data.l[0] = 1;
  event.xclient.data.l[1] = CurrentTime;
  XSendEvent(_display.display, _display.root, False, SubstructureNotifyMask | SubstructureRedirectMask, &event);
  XRaiseWindow(_display.display, _handle);
}

void x11_window_t::set_cursor(cursor_t cursor)
{
  XDefineCursor(_display.display, _handle, _display.cursor(cursor));
}

void x11_window_t::frame_wanted()
{
  _clock.request();
}

void x11_window_t::tick(void *context)
{
  auto *self = static_cast<x11_window_t *>(context);
  self->_window.on_frame(now_ns(self->_window));
}

native_window_t x11_window_t::native() const
{
  return {platform_t::x11, _display.display, nullptr, static_cast<std::uintptr_t>(_handle), nullptr, static_cast<std::uint32_t>(_visual)};
}

void x11_window_t::open_file_dialog(std::shared_ptr<file_dialog_request_t> request)
{
  char parent[32];
  std::snprintf(parent, sizeof parent, "x11:%lx", static_cast<unsigned long>(_handle));
  _display.portal().open_file_dialog(std::move(request), parent);
}
} // namespace

std::expected<std::unique_ptr<display_backend_t>, int> make_x11_backend(display_impl_t &display)
{
  auto made = std::make_unique<x11_display_t>(display);
  if (int result = made->open(); result < 0)
    return std::unexpected(result);
  return made;
}
} // namespace vui::internal
