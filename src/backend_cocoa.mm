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

#define GL_SILENCE_DEPRECATION

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <dlfcn.h>
#include <poll.h>
#include <unistd.h>

#include "backends.h"
#include "vui/context.h"
#include "vui/vui.h"
#include "vio/host_loop.h"

#import <Cocoa/Cocoa.h>
#import <OpenGL/OpenGL.h>
#import <QuartzCore/CAMetalLayer.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

namespace vui::internal
{
class cocoa_window_t;
class cocoa_thread_t;
}

@interface VioView : NSView <NSDraggingSource>
{
@public
  vui::internal::cocoa_window_t *owner;
  NSTrackingArea *tracking;
}
@end

@interface VioWindowDelegate : NSObject <NSWindowDelegate>
{
@public
  vui::internal::cocoa_window_t *owner;
}
@end

@interface VioWindow : NSWindow
@end

@implementation VioWindow
- (BOOL)canBecomeKeyWindow
{
  return YES;
}
- (BOOL)canBecomeMainWindow
{
  return YES;
}
@end

namespace vui::internal
{
using namespace detail;

namespace
{
constexpr short wake_subtype = 0x7669;

key_t translate_key(unsigned short code)
{
  switch (code)
  {
  case 0x00: return key_t::a;
  case 0x0B: return key_t::b;
  case 0x08: return key_t::c;
  case 0x02: return key_t::d;
  case 0x0E: return key_t::e;
  case 0x03: return key_t::f;
  case 0x05: return key_t::g;
  case 0x04: return key_t::h;
  case 0x22: return key_t::i;
  case 0x26: return key_t::j;
  case 0x28: return key_t::k;
  case 0x25: return key_t::l;
  case 0x2E: return key_t::m;
  case 0x2D: return key_t::n;
  case 0x1F: return key_t::o;
  case 0x23: return key_t::p;
  case 0x0C: return key_t::q;
  case 0x0F: return key_t::r;
  case 0x01: return key_t::s;
  case 0x11: return key_t::t;
  case 0x20: return key_t::u;
  case 0x09: return key_t::v;
  case 0x0D: return key_t::w;
  case 0x07: return key_t::x;
  case 0x10: return key_t::y;
  case 0x06: return key_t::z;
  case 0x1D: return key_t::digit_0;
  case 0x12: return key_t::digit_1;
  case 0x13: return key_t::digit_2;
  case 0x14: return key_t::digit_3;
  case 0x15: return key_t::digit_4;
  case 0x17: return key_t::digit_5;
  case 0x16: return key_t::digit_6;
  case 0x1A: return key_t::digit_7;
  case 0x1C: return key_t::digit_8;
  case 0x19: return key_t::digit_9;
  case 0x31: return key_t::space;
  case 0x27: return key_t::apostrophe;
  case 0x2B: return key_t::comma;
  case 0x1B: return key_t::minus;
  case 0x2F: return key_t::period;
  case 0x2C: return key_t::slash;
  case 0x29: return key_t::semicolon;
  case 0x18: return key_t::equal;
  case 0x21: return key_t::left_bracket;
  case 0x2A: return key_t::backslash;
  case 0x1E: return key_t::right_bracket;
  case 0x32: return key_t::grave_accent;
  case 0x35: return key_t::escape;
  case 0x24: return key_t::enter;
  case 0x30: return key_t::tab;
  case 0x33: return key_t::backspace;
  case 0x72: return key_t::insert;
  case 0x75: return key_t::delete_key;
  case 0x7C: return key_t::right;
  case 0x7B: return key_t::left;
  case 0x7D: return key_t::down;
  case 0x7E: return key_t::up;
  case 0x74: return key_t::page_up;
  case 0x79: return key_t::page_down;
  case 0x73: return key_t::home;
  case 0x77: return key_t::end;
  case 0x39: return key_t::caps_lock;
  case 0x47: return key_t::num_lock;
  case 0x7A: return key_t::f1;
  case 0x78: return key_t::f2;
  case 0x63: return key_t::f3;
  case 0x76: return key_t::f4;
  case 0x60: return key_t::f5;
  case 0x61: return key_t::f6;
  case 0x62: return key_t::f7;
  case 0x64: return key_t::f8;
  case 0x65: return key_t::f9;
  case 0x6D: return key_t::f10;
  case 0x67: return key_t::f11;
  case 0x6F: return key_t::f12;
  case 0x52: return key_t::keypad_0;
  case 0x53: return key_t::keypad_1;
  case 0x54: return key_t::keypad_2;
  case 0x55: return key_t::keypad_3;
  case 0x56: return key_t::keypad_4;
  case 0x57: return key_t::keypad_5;
  case 0x58: return key_t::keypad_6;
  case 0x59: return key_t::keypad_7;
  case 0x5B: return key_t::keypad_8;
  case 0x5C: return key_t::keypad_9;
  case 0x41: return key_t::keypad_decimal;
  case 0x4B: return key_t::keypad_divide;
  case 0x43: return key_t::keypad_multiply;
  case 0x4E: return key_t::keypad_subtract;
  case 0x45: return key_t::keypad_add;
  case 0x4C: return key_t::keypad_enter;
  case 0x51: return key_t::keypad_equal;
  case 0x38: return key_t::left_shift;
  case 0x3B: return key_t::left_control;
  case 0x3A: return key_t::left_alt;
  case 0x37: return key_t::left_super;
  case 0x3C: return key_t::right_shift;
  case 0x3E: return key_t::right_control;
  case 0x3D: return key_t::right_alt;
  case 0x36: return key_t::right_super;
  case 0x6E: return key_t::menu;
  default: return key_t::unknown;
  }
}

modifier_t translate_flags(NSEventModifierFlags flags)
{
  auto modifiers = modifier_t::none;
  if (flags & NSEventModifierFlagShift)
    modifiers = modifiers | modifier_t::shift;
  if (flags & NSEventModifierFlagControl)
    modifiers = modifiers | modifier_t::control;
  if (flags & NSEventModifierFlagOption)
    modifiers = modifiers | modifier_t::alt;
  if (flags & NSEventModifierFlagCommand)
    modifiers = modifiers | modifier_t::super;
  if (flags & NSEventModifierFlagCapsLock)
    modifiers = modifiers | modifier_t::caps_lock;
  return modifiers;
}

NSEventModifierFlags flag_for(key_t key)
{
  switch (key)
  {
  case key_t::left_shift:
  case key_t::right_shift: return NSEventModifierFlagShift;
  case key_t::left_control:
  case key_t::right_control: return NSEventModifierFlagControl;
  case key_t::left_alt:
  case key_t::right_alt: return NSEventModifierFlagOption;
  case key_t::left_super:
  case key_t::right_super: return NSEventModifierFlagCommand;
  case key_t::caps_lock: return NSEventModifierFlagCapsLock;
  default: return 0;
  }
}

NSCursor *cursor_for(cursor_t cursor)
{
  switch (cursor)
  {
  case cursor_t::text: return [NSCursor IBeamCursor];
  case cursor_t::hand: return [NSCursor pointingHandCursor];
  case cursor_t::crosshair: return [NSCursor crosshairCursor];
  case cursor_t::resize_horizontal: return [NSCursor resizeLeftRightCursor];
  case cursor_t::resize_vertical: return [NSCursor resizeUpDownCursor];
  case cursor_t::resize_all: return [NSCursor closedHandCursor];
  case cursor_t::not_allowed: return [NSCursor operationNotAllowedCursor];
  default: return [NSCursor arrowCursor];
  }
}

std::int64_t refresh_interval(std::int64_t configured)
{
  if (configured > 0)
    return configured;
  NSScreen *screen = [NSScreen mainScreen];
  if (@available(macOS 12.0, *))
  {
    const NSInteger rate = screen ? screen.maximumFramesPerSecond : 0;
    if (rate > 0)
      return 1'000'000'000 / rate;
  }
  return 16'666'667;
}

// ---- drag and drop (G103). Names map straight across (G101): a pasteboard type is a UTI, and a
// name with a slash in it is a MIME type, which is the UTI that declares it (text/html is
// public.html) or, for one no UTI declares, the dynamic UTI that carries it and gives it back.
// Text is public.utf8-plain-text and files are one public.file-url each, which other programs know
// as text/plain and text/uri-list.

// Marks a drag that carries the program's own object, which other programs do not see (G100): a
// drag of the object alone needs some type to be a drag at all, and every window of the program
// is registered for it.
NSString *const object_type = @"com.github.jorgen.vui.object";

NSString *utf8(const std::string &text)
{
  return [[NSString alloc] initWithBytes:text.data() length:text.size() encoding:NSUTF8StringEncoding];
}

std::string text_of(NSString *text)
{
  const char *bytes = text ? [text UTF8String] : nullptr;
  return bytes ? std::string(bytes) : std::string();
}

// The pasteboard type a name of the program's goes by, or nil for a MIME type that is not one.
NSString *pasteboard_type(const std::string &name)
{
  NSString *given = utf8(name);
  if (!given || name.empty())
    return nil;
  if (name.find('/') == std::string::npos)
    return given;
  UTType *type = [UTType typeWithMIMEType:given];
  return type ? type.identifier : nil;
}

// The names a pasteboard type is offered under: its MIME type where it has one, and the UTI itself
// unless it is only a dynamic one carrying a MIME type.
void add_names(NSString *type, std::vector<std::string> &names)
{
  const auto add = [&names](std::string name) {
    if (!name.empty() && std::find(names.begin(), names.end(), name) == names.end())
      names.push_back(std::move(name));
  };
  if ([type isEqualToString:object_type])
    return;
  if ([type isEqualToString:NSPasteboardTypeString])
  {
    add("text/plain");
    return;
  }
  if ([type isEqualToString:NSPasteboardTypeFileURL])
  {
    add("text/uri-list");
    return;
  }
  UTType *uti = [UTType typeWithIdentifier:type];
  if (uti.preferredMIMEType)
    add(text_of(uti.preferredMIMEType));
  if (!uti || !uti.dynamic)
    add(text_of(type));
}

NSArray<NSPasteboardType> *drop_types(const std::vector<std::string> &wanted)
{
  NSMutableArray<NSPasteboardType> *types = [NSMutableArray arrayWithObjects:NSPasteboardTypeFileURL, NSPasteboardTypeString, object_type, nil];
  for (const auto &name : wanted)
  {
    if (NSString *type = pasteboard_type(name); type && ![types containsObject:type])
      [types addObject:type];
  }
  return types;
}

// What a drag from another program carries: the files, the text, of the program's own formats
// those `wanted` names, and every name it offers (G102).
std::shared_ptr<const drag_data_t> read_drag_data(NSPasteboard *board, const std::vector<std::string> &wanted)
{
  auto out = std::make_shared<drag_data_t>();
  NSArray *urls = [board readObjectsForClasses:@[ [NSURL class] ] options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
  for (NSURL *url in urls)
  {
    if (const char *path = [url fileSystemRepresentation])
      out->paths.emplace_back(path);
  }
  out->text = text_of([board stringForType:NSPasteboardTypeString]);
  for (NSPasteboardItem *item in [board pasteboardItems])
  {
    for (NSPasteboardType type in [item types])
      add_names(type, out->offered);
  }
  for (const auto &name : wanted)
  {
    NSString *type = pasteboard_type(name);
    NSData *bytes = type ? [board dataForType:type] : nil;
    if (!bytes)
      continue;
    const auto *begin = static_cast<const std::byte *>([bytes bytes]);
    out->formats.push_back({name, std::vector<std::byte>(begin, begin + [bytes length])});
  }
  return out;
}

// The pasteboard items a drag of ours offers: one per file, the first of them (or one of its own
// when there are none) carrying the text and the program's formats.
NSArray<NSPasteboardItem *> *drag_items(const drag_data_t &data)
{
  NSMutableArray<NSPasteboardItem *> *items = [NSMutableArray array];
  for (const auto &path : data.paths)
  {
    NSPasteboardItem *item = [[NSPasteboardItem alloc] init];
    [item setString:[[NSURL fileURLWithPath:utf8(path)] absoluteString] forType:NSPasteboardTypeFileURL];
    [items addObject:item];
  }
  if (items.count == 0)
    [items addObject:[[NSPasteboardItem alloc] init]];
  NSPasteboardItem *first = items[0];
  if (!data.text.empty())
    [first setString:utf8(data.text) forType:NSPasteboardTypeString];
  for (const auto &format : data.formats)
  {
    NSString *type = pasteboard_type(format.name);
    if (!type || format.bytes.empty())
      continue;
    [first setData:[NSData dataWithBytes:format.bytes.data() length:format.bytes.size()] forType:type];
  }
  // Every window of the program is registered for the marker, so a drag that carries the
  // program's object reaches them whatever else it offers.
  if (data.object.has_value() || [first types].count == 0)
    [first setData:[NSData data] forType:object_type];
  return items;
}

// What follows the pointer for text: its first line, cut short, on a plate.
NSImage *text_image(const std::string &text)
{
  std::string line = text.substr(0, text.find_first_of("\r\n"));
  if (line.size() > 40)
  {
    std::size_t cut = 40;
    while (cut > 0 && (static_cast<unsigned char>(line[cut]) & 0xC0) == 0x80)
      --cut;
    line = line.substr(0, cut) + "\u2026";
  }
  NSDictionary *style = @{NSFontAttributeName : [NSFont systemFontOfSize:13], NSForegroundColorAttributeName : [NSColor labelColor]};
  NSString *shown = utf8(line);
  const NSSize size = [shown sizeWithAttributes:style];
  const NSSize plate = NSMakeSize(std::ceil(size.width) + 12, std::ceil(size.height) + 6);
  return [NSImage imageWithSize:plate
                        flipped:NO
                 drawingHandler:^BOOL(NSRect rect) {
                   [[[NSColor windowBackgroundColor] colorWithAlphaComponent:0.85] setFill];
                   [[NSBezierPath bezierPathWithRoundedRect:rect xRadius:4 yRadius:4] fill];
                   [shown drawAtPoint:NSMakePoint(6, 3) withAttributes:style];
                   return YES;
                 }];
}

NSDragOperation operations_of(drop_action_t actions)
{
  NSDragOperation out = NSDragOperationNone;
  if (has(actions, drop_action_t::copy))
    out |= NSDragOperationCopy;
  // The Finder moves with Generic, the operation of a drag with no key held, as well as Move.
  if (has(actions, drop_action_t::move))
    out |= NSDragOperationMove | NSDragOperationGeneric;
  if (has(actions, drop_action_t::link))
    out |= NSDragOperationLink;
  return out;
}

drop_action_t actions_of(NSDragOperation operations)
{
  auto out = drop_action_t::none;
  if (operations & NSDragOperationCopy)
    out = out | drop_action_t::copy;
  if (operations & (NSDragOperationMove | NSDragOperationGeneric))
    out = out | drop_action_t::move;
  if (operations & NSDragOperationLink)
    out = out | drop_action_t::link;
  return out;
}

// The one operation to tell the dragging side for `action`, within what it allows: a move is
// Move where the source allows it, else Generic.
NSDragOperation operation_for(drop_action_t action, NSDragOperation allowed)
{
  switch (action)
  {
  case drop_action_t::copy: return allowed & NSDragOperationCopy;
  case drop_action_t::link: return allowed & NSDragOperationLink;
  case drop_action_t::move: return (allowed & NSDragOperationMove) ? NSDragOperationMove : (allowed & NSDragOperationGeneric);
  default: return NSDragOperationNone;
  }
}

enum class wait_state_t
{
  idle,
  waiting,
  polling
};
} // namespace

class cocoa_thread_t final : public vio::host_wait_t
{
public:
  explicit cocoa_thread_t(vio::event_loop_t &loop)
    : loop(loop)
  {
  }

  ~cocoa_thread_t() override
  {
    stop_watcher();
    (void)vio::loop_set_host_wait(loop, nullptr);
    if (_observer)
    {
      CFRunLoopObserverInvalidate(_observer);
      CFRelease(_observer);
    }
    drop_timer();
    if (_source)
    {
      CFRunLoopRemoveSource(CFRunLoopGetMain(), _source, kCFRunLoopCommonModes);
      CFRelease(_source);
    }
    if (_descriptor)
    {
      CFFileDescriptorInvalidate(_descriptor);
      CFRelease(_descriptor);
    }
  }

  int start()
  {
    if (![NSThread isMainThread])
      return vio::errc::not_supported;
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    if (![[NSRunningApplication currentApplication] isFinishedLaunching])
      [NSApp finishLaunching];
    const auto handle = vio::loop_native_handle(loop);
    if (handle < 0)
      return vio::errc::not_supported;
    CFRunLoopAddCommonMode(CFRunLoopGetMain(), (__bridge CFStringRef)NSEventTrackingRunLoopMode);
    CFRunLoopAddCommonMode(CFRunLoopGetMain(), (__bridge CFStringRef)NSModalPanelRunLoopMode);
    CFFileDescriptorContext context{0, this, nullptr, nullptr, nullptr};
    _descriptor = CFFileDescriptorCreate(kCFAllocatorDefault, static_cast<int>(handle), false, &cocoa_thread_t::on_descriptor, &context);
    if (!_descriptor)
      return vio::errc::out_of_memory;
    CFFileDescriptorEnableCallBacks(_descriptor, kCFFileDescriptorReadCallBack);
    _source = CFFileDescriptorCreateRunLoopSource(kCFAllocatorDefault, _descriptor, 0);
    CFRunLoopAddSource(CFRunLoopGetMain(), _source, kCFRunLoopCommonModes);
    CFRunLoopObserverContext observer_context{0, this, nullptr, nullptr, nullptr};
    _observer = CFRunLoopObserverCreate(kCFAllocatorDefault, kCFRunLoopBeforeWaiting, true, 0, &cocoa_thread_t::on_before_waiting, &observer_context);
    CFRunLoopAddObserver(CFRunLoopGetMain(), _observer, kCFRunLoopCommonModes);
    if (auto installed = vio::loop_set_host_wait(loop, this); !installed)
      return installed.error().code;
    start_watcher(static_cast<int>(handle));
    return 0;
  }

  void wait(std::optional<std::chrono::nanoseconds> timeout) override
  {
    const std::int64_t timeout_ns = detail::timeout_ns(timeout);
    arm_timer();
    if (timeout_ns == 0)
      return;
    NSDate *until = timeout_ns < 0 ? [NSDate distantFuture] : [NSDate dateWithTimeIntervalSinceNow:static_cast<double>(timeout_ns) / 1e9];
    _state = wait_state_t::waiting;
    arm_watcher();
    NSEvent *event = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until inMode:NSDefaultRunLoopMode dequeue:YES];
    _state = wait_state_t::idle;
    if (event && !is_wake(event))
      _pending.push_back(event);
  }

  void dispatch()
  {
    // Turns run to answer a drag inside AppKit's own call: events wait for the turn after it, so
    // no second drag callback comes inside the first.
    if (_answering > 0)
      return;
    ++_dispatching;
    struct leave_t
    {
      int &count;
      ~leave_t()
      {
        --count;
      }
    } leave{_dispatching};
    @autoreleasepool
    {
      auto pending = std::move(_pending);
      _pending.clear();
      for (NSEvent *event : pending)
        [NSApp sendEvent:event];
      for (;;)
      {
        _state = wait_state_t::polling;
        NSEvent *event = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate distantPast] inMode:NSDefaultRunLoopMode dequeue:YES];
        _state = wait_state_t::idle;
        if (!event)
          break;
        if (!is_wake(event))
          [NSApp sendEvent:event];
      }
      [NSApp updateWindows];
    }
  }

  void nested_turn()
  {
    if (_state != wait_state_t::idle)
      return;
    vio::loop_run_nested(loop);
    arm_timer();
  }

  // AppKit asks a drag destination for its answer and takes it from the same call, as OLE does
  // (G95), and makes the call from inside the run loop: in the loop's wait, or while dispatch()
  // pumps events. The loop turns there until the program has had its say, at most eight turns and
  // no further once nothing is due at once. From inside a turn of the loop (a coroutine, a test)
  // a nested turn cannot run the program, and the answer is the one standing. False when a turn
  // closed `view`'s window.
  [[nodiscard]] bool answer_turns(VioView *view)
  {
    if (_state != wait_state_t::waiting && _dispatching == 0)
      return true;
    ++_answering;
    for (int turn = 0; turn < 8 && view->owner; ++turn)
    {
      vio::loop_run_nested(loop);
      if (detail::timeout_ns(vio::loop_next_timeout(loop)) != 0)
        break;
    }
    --_answering;
    arm_timer();
    return view->owner != nullptr;
  }

  // Something a window system callback recorded wants a turn: the wait ends for it. Elsewhere the
  // turn that is running delivers it.
  void wake()
  {
    if (_state == wait_state_t::waiting)
      post_wake();
  }

  vio::event_loop_t &loop;
  std::size_t displays = 0;
  // What a drag this thread started carries, while it lasts: its own windows are handed this, with
  // the program's object, and not what can be read back off the pasteboard (G100).
  std::shared_ptr<const drag_data_t> dragging;

private:
  // Work posted from another thread wakes vio's loop through its kqueue, which the run loop
  // watches with a CFFileDescriptor. While the loop waits in nextEventMatchingMask, that callback
  // does not come -- the posted work then waits for the next event or timer, and a window
  // changed from another thread is not drawn. A thread of its own watches the kqueue instead, and
  // wakes the wait the way the callback would: once each time the loop goes to wait.
  void start_watcher(int fd)
  {
    if (::pipe(_watch_stop) != 0)
      return;
    _watcher = std::thread([this, fd] { watch(fd); });
  }

  void stop_watcher()
  {
    if (!_watcher.joinable())
      return;
    {
      std::lock_guard lock(_watch_mutex);
      _watch_quit = true;
    }
    _watch_wanted.notify_one();
    const char byte = 1;
    (void)::write(_watch_stop[1], &byte, 1);
    _watcher.join();
    ::close(_watch_stop[0]);
    ::close(_watch_stop[1]);
  }

  void arm_watcher()
  {
    if (!_watcher.joinable())
      return;
    {
      std::lock_guard lock(_watch_mutex);
      _watch_armed = true;
    }
    _watch_wanted.notify_one();
  }

  void watch(int fd)
  {
    for (;;)
    {
      {
        std::unique_lock lock(_watch_mutex);
        _watch_wanted.wait(lock, [this] { return _watch_armed || _watch_quit; });
        if (_watch_quit)
          return;
      }
      pollfd watched[2] = {{fd, POLLIN, 0}, {_watch_stop[0], POLLIN, 0}};
      if (::poll(watched, 2, -1) < 0)
      {
        if (errno == EINTR)
          continue;
        return;
      }
      // Asked to stop, or the kqueue is gone: nothing more to watch.
      if (watched[1].revents != 0 || (watched[0].revents & POLLIN) == 0)
        return;
      {
        std::lock_guard lock(_watch_mutex);
        _watch_armed = false;
      }
      @autoreleasepool
      {
        post_wake();
      }
    }
  }

  static bool is_wake(NSEvent *event)
  {
    return event.type == NSEventTypeApplicationDefined && event.subtype == wake_subtype;
  }

  void post_wake()
  {
    NSEvent *event = [NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0 context:nil subtype:wake_subtype data1:0 data2:0];
    [NSApp postEvent:event atStart:NO];
  }

  CFRunLoopTimerRef make_timer(double delay)
  {
    CFRunLoopTimerContext context{0, this, nullptr, nullptr, nullptr};
    CFRunLoopTimerRef timer = CFRunLoopTimerCreate(kCFAllocatorDefault, CFAbsoluteTimeGetCurrent() + delay, 0, 0, 0, &cocoa_thread_t::on_timer, &context);
    CFRunLoopAddTimer(CFRunLoopGetMain(), timer, kCFRunLoopCommonModes);
    return timer;
  }

  void arm_timer(bool now = false)
  {
    const std::int64_t next = detail::timeout_ns(vio::loop_next_timeout(loop));
    if (next < 0 && !now)
    {
      drop_timer();
      return;
    }
    const double delay = now ? 0 : static_cast<double>(std::max<std::int64_t>(next, 1'000'000)) / 1e9;
    const double when = CFAbsoluteTimeGetCurrent() + delay;
    if (_timer && _timer != _firing && CFRunLoopTimerIsValid(_timer) && std::abs(CFRunLoopTimerGetNextFireDate(_timer) - when) < 0.0005)
      return;
    drop_timer();
    _timer = make_timer(delay);
  }

  void drop_timer()
  {
    if (!_timer)
      return;
    CFRunLoopTimerInvalidate(_timer);
    CFRelease(_timer);
    _timer = nullptr;
  }

  static void on_descriptor(CFFileDescriptorRef descriptor, CFOptionFlags, void *info)
  {
    auto *self = static_cast<cocoa_thread_t *>(info);
    CFFileDescriptorEnableCallBacks(descriptor, kCFFileDescriptorReadCallBack);
    if (self->_state == wait_state_t::waiting)
    {
      self->post_wake();
      return;
    }
    ++self->_in_descriptor;
    self->nested_turn();
    --self->_in_descriptor;
  }

  static void on_before_waiting(CFRunLoopObserverRef, CFRunLoopActivity, void *info)
  {
    auto *self = static_cast<cocoa_thread_t *>(info);
    pollfd descriptor{static_cast<int>(vio::loop_native_handle(self->loop)), POLLIN, 0};
    self->arm_timer(self->_in_descriptor > 0 && ::poll(&descriptor, 1, 0) > 0);
  }

  static void on_timer(CFRunLoopTimerRef timer, void *info)
  {
    auto *self = static_cast<cocoa_thread_t *>(info);
    if (self->_state == wait_state_t::waiting)
    {
      self->post_wake();
      return;
    }
    if (self->_state != wait_state_t::idle)
      return;
    auto *outer = std::exchange(self->_firing, timer);
    self->nested_turn();
    self->_firing = outer;
  }

  CFFileDescriptorRef _descriptor = nullptr;
  CFRunLoopSourceRef _source = nullptr;
  CFRunLoopTimerRef _timer = nullptr;
  CFRunLoopObserverRef _observer = nullptr;
  CFRunLoopTimerRef _firing = nullptr;
  int _in_descriptor = 0;
  int _dispatching = 0;
  int _answering = 0;
  std::vector<NSEvent *> _pending;
  wait_state_t _state = wait_state_t::idle;
  std::thread _watcher;
  std::mutex _watch_mutex;
  std::condition_variable _watch_wanted;
  bool _watch_armed = false;
  bool _watch_quit = false;
  int _watch_stop[2] = {-1, -1};
};

namespace
{
std::weak_ptr<cocoa_thread_t> current_thread;
}

class cocoa_display_t;

class cocoa_window_t final : public window_backend_t
{
public:
  cocoa_window_t(cocoa_display_t &display, window_impl_t &window);
  ~cocoa_window_t() override;

  int create(const window_config_t &config);

  void set_title(std::string_view title) override;
  int set_size(extent_t size) override;
  int set_position(point_t position) override;
  [[nodiscard]] std::expected<point_t, int> position() const override;
  [[nodiscard]] std::expected<point_t, int> content_position() const override;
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
  bool start_drag(drag_data_t data, drop_action_t allowed) override;
  void drop_formats_changed() override;

  // What the view hears as a drag destination, and the operation to answer with.
  NSDragOperation drop(drop_phase_t phase, id<NSDraggingInfo> info);
  // The drag this window started is over: `operation` is what the target did, at `at` on the screen.
  void drag_ended(NSPoint at, NSDragOperation operation);
  void register_drop_types();

  void report_size();
  void update_visibility();
  void live_resize();
  void apply_cursor();
  void cursor_left();

  window_impl_t &window;
  VioWindow *ns_window = nil;
  VioView *view = nil;
  VioWindowDelegate *delegate = nil;
  CAMetalLayer *metal_layer = nil;
  cocoa_display_t &display;
  modifier_t modifiers = modifier_t::none;
  bool occluded = false;
  // The last press or drag of the left button, which a drag must be begun from, and whether the
  // button is down as far as the window has said.
  NSEvent *left_event = nil;
  bool left_down = false;
  // A drag of ours under way, and what it allows.
  bool dragging = false;
  NSDragOperation drag_allowed = NSDragOperationNone;

private:
  // What is being dragged over the window, and the operation it was last answered with.
  std::shared_ptr<const drag_data_t> _dragged_in;
  NSDragOperation _drop_operation = NSDragOperationNone;

  static void tick(void *context);

  frame_clock_t _clock;
  cursor_t _cursor = cursor_t::arrow;
  bool _cursor_hidden = false;
};

class cocoa_display_t final : public display_backend_t
{
public:
  explicit cocoa_display_t(display_impl_t &display)
    : impl(display)
  {
  }

  ~cocoa_display_t() override
  {
    if (thread && --thread->displays == 0)
      current_thread.reset();
  }

  int open()
  {
    thread = current_thread.lock();
    if (!thread)
    {
      thread = std::make_shared<cocoa_thread_t>(*impl.loop);
      if (int result = thread->start(); result < 0)
        return result;
      current_thread = thread;
    }
    else if (&thread->loop != impl.loop)
    {
      return vio::errc::busy;
    }
    ++thread->displays;
    return 0;
  }

  [[nodiscard]] const char *name() const noexcept override
  {
    return "cocoa";
  }
  [[nodiscard]] platform_t platform() const noexcept override
  {
    return platform_t::cocoa;
  }

  std::expected<std::unique_ptr<window_backend_t>, int> create_window(window_impl_t &window, const window_config_t &config) override
  {
    auto made = std::make_unique<cocoa_window_t>(*this, window);
    if (int result = made->create(config); result < 0)
      return std::unexpected(result);
    return made;
  }

  void dispatch() override
  {
    thread->dispatch();
  }

  void set_clipboard_text(std::string text) override
  {
    NSPasteboard *board = [NSPasteboard generalPasteboard];
    [board clearContents];
    [board setString:[NSString stringWithUTF8String:text.c_str()] forType:NSPasteboardTypeString];
  }

  void request_clipboard_text() override
  {
    NSString *text = [[NSPasteboard generalPasteboard] stringForType:NSPasteboardTypeString];
    impl.clipboard_arrived(std::string(text ? [text UTF8String] : ""));
  }

  [[nodiscard]] void *native_display() const noexcept override
  {
    return (__bridge void *)NSApp;
  }

  // Where the pointer is now (G111). AppKit knows it wherever it is, which a drag among the
  // program's windows needs once the window the button is held on is the one that moves under it:
  // where the pointer is in that window then says nothing. AppKit counts up from the bottom of the
  // first screen, and vui's places count down from its top, as position() has them.
  [[nodiscard]] std::optional<point_t> pointer_position() const override
  {
    NSScreen *primary = [[NSScreen screens] firstObject];
    if (!primary)
      return std::nullopt;
    const NSPoint at = [NSEvent mouseLocation];
    return point_t{at.x, primary.frame.size.height - at.y};
  }

  // The window server's own answer, over every program's windows: the top one at the place, and
  // when that is the window a drag carries, which is on top wherever the pointer goes, the one
  // below it. A window that is not one of vui's, another program's or a panel of this one, covers
  // what is under it.
  [[nodiscard]] std::optional<window_impl_t *> window_at(point_t screen, const window_impl_t *except) const override
  {
    NSScreen *primary = [[NSScreen screens] firstObject];
    if (!primary)
      return std::nullopt;
    const NSPoint at = NSMakePoint(screen.x, primary.frame.size.height - screen.y);
    const auto ours = [this](NSInteger number) -> window_impl_t *
    {
      for (auto *each : impl.open_windows)
      {
        if (each->open() && [static_cast<cocoa_window_t *>(each->backend.get())->ns_window windowNumber] == number)
          return each;
      }
      return nullptr;
    };
    NSInteger number = [NSWindow windowNumberAtPoint:at belowWindowWithWindowNumber:0];
    window_impl_t *found = number > 0 ? ours(number) : nullptr;
    if (found && found == except)
    {
      number = [NSWindow windowNumberAtPoint:at belowWindowWithWindowNumber:number];
      found = number > 0 ? ours(number) : nullptr;
    }
    return found;
  }

  display_impl_t &impl;
  std::shared_ptr<cocoa_thread_t> thread;
};

cocoa_window_t::cocoa_window_t(cocoa_display_t &display, window_impl_t &window)
  : window(window)
  , display(display)
  , _clock(*window.display.loop, refresh_interval(window.display.config.frame_interval_ns), &cocoa_window_t::tick, this)
{
}

cocoa_window_t::~cocoa_window_t()
{
  if (_cursor_hidden)
    [NSCursor unhide];
  if (view)
    view->owner = nullptr;
  if (delegate)
    delegate->owner = nullptr;
  if (ns_window)
  {
    [ns_window setDelegate:nil];
    [ns_window orderOut:nil];
    [ns_window close];
  }
}

int cocoa_window_t::create(const window_config_t &config)
{
  @autoreleasepool
  {
    NSWindowStyleMask style = NSWindowStyleMaskMiniaturizable;
    if (config.decorated)
    {
      style |= NSWindowStyleMaskTitled | NSWindowStyleMaskClosable;
      if (config.resizable)
        style |= NSWindowStyleMaskResizable;
    }
    else
    {
      style = NSWindowStyleMaskBorderless;
    }
    const NSRect content = NSMakeRect(0, 0, config.size.width, config.size.height);
    ns_window = [[VioWindow alloc] initWithContentRect:content styleMask:style backing:NSBackingStoreBuffered defer:NO];
    if (!ns_window)
      return vio::errc::out_of_memory;
    [ns_window setReleasedWhenClosed:NO];
    view = [[VioView alloc] initWithFrame:content];
    view->owner = this;
    delegate = [[VioWindowDelegate alloc] init];
    delegate->owner = this;
    [ns_window setContentView:view];
    [ns_window setDelegate:delegate];
    register_drop_types();
    [ns_window makeFirstResponder:view];
    [ns_window setAcceptsMouseMovedEvents:YES];
    [ns_window setRestorable:NO];
    [ns_window center];
    // A window that belongs to another (G111) floats, as a palette does on macOS: above the
    // program's ordinary windows, its owner among them, while the program is the active one, and
    // out of sight while it is not. It is not made a child window of its owner: AppKit moves a
    // child whenever its parent moves, and a panel taken out of a window stays where it was put.
    // It may show beside its owner in a full-screen space, and is no entry in the Window menu.
    if (window.owner)
    {
      [ns_window setLevel:NSFloatingWindowLevel];
      [ns_window setHidesOnDeactivate:YES];
      [ns_window setExcludedFromWindowsMenu:YES];
      [ns_window setCollectionBehavior:NSWindowCollectionBehaviorFullScreenAuxiliary];
    }
    if (config.transparent)
    {
      [ns_window setOpaque:NO];
      [ns_window setBackgroundColor:[NSColor clearColor]];
    }
    set_title(config.title);
    set_size_limits(config.min_size, config.max_size);
    report_size();
    if (config.visible)
    {
      [ns_window makeKeyAndOrderFront:nil];
      [NSApp activateIgnoringOtherApps:YES];
    }
    update_visibility();
    if (config.fullscreen)
      set_fullscreen(true);
  }
  return 0;
}

void cocoa_window_t::report_size()
{
  const NSRect bounds = [view bounds];
  const NSRect backing = [view convertRectToBacking:bounds];
  const extent_t size{static_cast<int>(bounds.size.width), static_cast<int>(bounds.size.height)};
  const extent_t framebuffer{static_cast<int>(backing.size.width), static_cast<int>(backing.size.height)};
  const float scale = static_cast<float>([ns_window backingScaleFactor]);
  if (metal_layer)
  {
    metal_layer.contentsScale = scale;
    metal_layer.drawableSize = backing.size;
  }
  window.on_resize(size, framebuffer, scale);
}

void cocoa_window_t::update_visibility()
{
  const bool visible = [ns_window isVisible] && ![ns_window isMiniaturized] && !occluded;
  window.on_visible(visible);
}

void cocoa_window_t::live_resize()
{
  if ([view inLiveResize])
    display.thread->nested_turn();
}

void cocoa_window_t::apply_cursor()
{
  if (_cursor == cursor_t::hidden)
  {
    if (!_cursor_hidden)
    {
      [NSCursor hide];
      _cursor_hidden = true;
    }
    return;
  }
  if (_cursor_hidden)
  {
    [NSCursor unhide];
    _cursor_hidden = false;
  }
  [cursor_for(_cursor) set];
}

void cocoa_window_t::cursor_left()
{
  if (_cursor_hidden)
  {
    [NSCursor unhide];
    _cursor_hidden = false;
  }
  [[NSCursor arrowCursor] set];
}

void cocoa_window_t::set_title(std::string_view title)
{
  const std::string copy(title);
  [ns_window setTitle:[NSString stringWithUTF8String:copy.c_str()]];
}

int cocoa_window_t::set_size(extent_t size)
{
  if ([ns_window styleMask] & NSWindowStyleMaskFullScreen)
    return vio::errc::busy;
  NSRect frame = [ns_window frame];
  const NSRect content = [ns_window contentRectForFrameRect:frame];
  const NSRect wanted = NSMakeRect(content.origin.x, content.origin.y + content.size.height - size.height, size.width, size.height);
  frame = [ns_window frameRectForContentRect:wanted];
  [ns_window setFrame:frame display:YES];
  return 0;
}

int cocoa_window_t::set_position(point_t position)
{
  NSScreen *primary = [[NSScreen screens] firstObject];
  const double height = primary ? primary.frame.size.height : 0;
  [ns_window setFrameTopLeftPoint:NSMakePoint(position.x, height - position.y)];
  return 0;
}

std::expected<point_t, int> cocoa_window_t::position() const
{
  NSScreen *primary = [[NSScreen screens] firstObject];
  const double height = primary ? primary.frame.size.height : 0;
  const NSRect frame = [ns_window frame];
  return point_t{frame.origin.x, height - (frame.origin.y + frame.size.height)};
}

// The frame without its title bar. move_content_to() is the default: the frame's corner, less what
// lies between it and this.
std::expected<point_t, int> cocoa_window_t::content_position() const
{
  NSScreen *primary = [[NSScreen screens] firstObject];
  const double height = primary ? primary.frame.size.height : 0;
  const NSRect content = [ns_window contentRectForFrameRect:[ns_window frame]];
  return point_t{content.origin.x, height - (content.origin.y + content.size.height)};
}

void cocoa_window_t::set_size_limits(extent_t min_size, extent_t max_size)
{
  [ns_window setContentMinSize:NSMakeSize(std::max(0, min_size.width), std::max(0, min_size.height))];
  if (max_size.width > 0 && max_size.height > 0)
    [ns_window setContentMaxSize:NSMakeSize(max_size.width, max_size.height)];
  else
    [ns_window setContentMaxSize:NSMakeSize(CGFLOAT_MAX, CGFLOAT_MAX)];
}

void cocoa_window_t::set_visible(bool visible)
{
  if (visible)
    [ns_window orderFront:nil];
  else
    [ns_window orderOut:nil];
  update_visibility();
}

void cocoa_window_t::set_fullscreen(bool fullscreen)
{
  const bool now = [ns_window styleMask] & NSWindowStyleMaskFullScreen;
  if (now != fullscreen)
    [ns_window toggleFullScreen:nil];
}

void cocoa_window_t::minimize()
{
  [ns_window miniaturize:nil];
}

void cocoa_window_t::maximize()
{
  if (![ns_window isZoomed])
    [ns_window zoom:nil];
}

void cocoa_window_t::restore()
{
  if ([ns_window isMiniaturized])
    [ns_window deminiaturize:nil];
  else if ([ns_window isZoomed])
    [ns_window zoom:nil];
}

void cocoa_window_t::focus()
{
  [NSApp activateIgnoringOtherApps:YES];
  [ns_window makeKeyAndOrderFront:nil];
}

void cocoa_window_t::set_cursor(cursor_t cursor)
{
  _cursor = cursor;
  const NSPoint at = [ns_window mouseLocationOutsideOfEventStream];
  if (NSPointInRect([view convertPoint:at fromView:nil], [view bounds]))
    apply_cursor();
}

void cocoa_window_t::set_opacity(float opacity)
{
  [ns_window setAlphaValue:static_cast<CGFloat>(opacity)];
}

void cocoa_window_t::frame_wanted()
{
  _clock.request();
}

void cocoa_window_t::tick(void *context)
{
  auto *self = static_cast<cocoa_window_t *>(context);
  self->window.on_frame(now_ns(self->window));
}

native_window_t cocoa_window_t::native() const
{
  return {platform_t::cocoa, nullptr, (__bridge void *)ns_window, 0, (__bridge void *)view, 0};
}

// An NSOpenPanel or NSSavePanel as a sheet on the window (G81), or on its own while the window is
// hidden. A panel has no list of filters to choose between, so every filter's extensions are allowed
// at once, and a filter with a pattern that is not "*.ext" allows everything.
void cocoa_window_t::open_file_dialog(std::shared_ptr<file_dialog_request_t> request)
{
  const auto &options = request->options;
  const bool save = options.mode == file_dialog_mode_t::save;
  const bool folder = options.mode == file_dialog_mode_t::folder;
  NSSavePanel *panel = nil;
  if (save)
    panel = [NSSavePanel savePanel];
  else
  {
    NSOpenPanel *open = [NSOpenPanel openPanel];
    open.canChooseFiles = !folder;
    open.canChooseDirectories = folder;
    open.allowsMultipleSelection = options.mode == file_dialog_mode_t::open_multiple;
    open.resolvesAliases = YES;
    panel = open;
  }
  panel.canCreateDirectories = YES;
  if (!options.title.empty())
  {
    panel.title = [NSString stringWithUTF8String:options.title.c_str()];
    panel.message = panel.title;
  }
  if (!options.folder.empty())
    panel.directoryURL = [NSURL fileURLWithPath:[NSString stringWithUTF8String:options.folder.c_str()] isDirectory:YES];
  if (save && !options.name.empty())
    panel.nameFieldStringValue = [NSString stringWithUTF8String:options.name.c_str()];
  if (!folder && !options.filters.empty())
  {
    NSMutableArray<UTType *> *types = [NSMutableArray array];
    bool everything = false;
    for (const auto &filter : options.filters)
    {
      for (const auto &pattern : filter.patterns)
      {
        UTType *type = nil;
        if (pattern.size() > 2 && pattern.starts_with("*.") && pattern.find_first_of("*?", 2) == std::string::npos)
          type = [UTType typeWithFilenameExtension:[NSString stringWithUTF8String:pattern.c_str() + 2]];
        if (type)
          [types addObject:type];
        else
          everything = true;
      }
    }
    if (!everything && types.count > 0)
      panel.allowedContentTypes = types;
  }

  std::shared_ptr<file_dialog_request_t> held = request;
  void (^answered)(NSModalResponse) = ^(NSModalResponse response) {
    std::vector<std::string> paths;
    if (response == NSModalResponseOK)
    {
      if (save)
      {
        if (panel.URL.path)
          paths.push_back(panel.URL.path.UTF8String);
      }
      else
      {
        for (NSURL *url in ((NSOpenPanel *)panel).URLs)
        {
          if (url.path)
            paths.push_back(url.path.UTF8String);
        }
      }
    }
    held->finish(std::move(paths));
  };
  NSWindow *parent = ns_window;
  if (parent && [parent isVisible])
  {
    request->abandon = [panel, parent] { [parent endSheet:panel returnCode:NSModalResponseCancel]; };
    [panel beginSheetModalForWindow:parent completionHandler:answered];
  }
  else
  {
    request->abandon = [panel] { [panel cancel:nil]; };
    [panel beginWithCompletionHandler:answered];
  }
}

void cocoa_window_t::register_drop_types()
{
  [view unregisterDraggedTypes];
  [view registerForDraggedTypes:drop_types(window.drop_formats)];
}

void cocoa_window_t::drop_formats_changed()
{
  register_drop_types();
}

// A system drag, which AppKit carries over every window, this program's own included. It must be
// begun from the press that started it, or the drag it became, so a window with no left button
// down cannot.
bool cocoa_window_t::start_drag(drag_data_t data, drop_action_t allowed)
{
  if (dragging || !left_down || !left_event)
    return false;
  const auto carried = std::make_shared<const drag_data_t>(std::move(data));
  NSArray<NSPasteboardItem *> *items = drag_items(*carried);
  const NSPoint at = [view convertPoint:[left_event locationInWindow] fromView:nil];
  NSMutableArray<NSDraggingItem *> *dragged = [NSMutableArray array];
  for (NSUInteger i = 0; i < items.count; ++i)
  {
    NSDraggingItem *item = [[NSDraggingItem alloc] initWithPasteboardWriter:items[i]];
    // Each file as the Finder draws it, held by its middle and fanned out a little; text as words
    // on a plate, held by its left end; an object of the program's alone, nothing.
    NSImage *image = nil;
    if (i < carried->paths.size())
    {
      image = [[NSWorkspace sharedWorkspace] iconForFile:utf8(carried->paths[i])];
      [image setSize:NSMakeSize(64, 64)];
    }
    else if (!carried->text.empty())
      image = text_image(carried->text);
    const NSSize size = image ? [image size] : NSMakeSize(1, 1);
    const CGFloat fan = CGFloat(std::min<NSUInteger>(i, 4)) * 6;
    const NSPoint origin = i < carried->paths.size() ? NSMakePoint(at.x - size.width / 2 + fan, at.y - size.height / 2 - fan) : NSMakePoint(at.x - 4, at.y - size.height / 2);
    [item setDraggingFrame:NSMakeRect(origin.x, origin.y, size.width, size.height) contents:image];
    [dragged addObject:item];
  }
  drag_allowed = operations_of(allowed);
  NSDraggingSession *session = [view beginDraggingSessionWithItems:dragged event:left_event source:view];
  session.animatesToStartingPositionsOnCancelOrFail = YES;
  dragging = true;
  display.thread->dragging = carried;
  return true;
}

void cocoa_window_t::drag_ended(NSPoint at, NSDragOperation operation)
{
  dragging = false;
  display.thread->dragging.reset();
  // Dropped on the Trash: the Finder has moved what was dragged there.
  const auto action = operation & NSDragOperationDelete ? drop_action_t::move : one_of(actions_of(operation));
  window.on_input(drag_end_event_t{action});
  // The session took the button's release; the window is told the button is up once the drag has
  // said how it ended, as on Windows.
  if (left_down)
  {
    left_down = false;
    const NSPoint in_window = [ns_window convertPointFromScreen:at];
    const NSPoint in_view = [view convertPoint:in_window fromView:nil];
    window.on_input(pointer_button_event_t{pointer_button_t::left, false, point_t{in_view.x, [view bounds].size.height - in_view.y}, translate_flags([NSEvent modifierFlags])});
  }
  display.thread->wake();
}

// A drag over the window, from this program or another. AppKit takes the answer to entered and
// updated from the call (G95), so the loop turns inside it until the program has answered; a drop
// does the operation last answered, which AppKit has already told the dragging side.
NSDragOperation cocoa_window_t::drop(drop_phase_t phase, id<NSDraggingInfo> info)
{
  const auto thread = display.thread;
  const NSPoint in_view = [view convertPoint:[info draggingLocation] fromView:nil];
  const point_t position{in_view.x, [view bounds].size.height - in_view.y};
  const auto modifiers = translate_flags([NSEvent modifierFlags]);
  const NSDragOperation allowed = [info draggingSourceOperationMask];
  if (phase == drop_phase_t::enter || (phase != drop_phase_t::leave && !_dragged_in))
  {
    // A drag of this program's own hands over what it was started with, its object included.
    const bool ours = [info draggingSource] != nil && thread->dragging;
    _dragged_in = ours ? thread->dragging : read_drag_data([info draggingPasteboard], window.drop_formats);
  }
  auto dragged = _dragged_in;
  switch (phase)
  {
  case drop_phase_t::enter:
  case drop_phase_t::over:
  {
    window.on_input(drop_event_t{phase, position, modifiers, actions_of(allowed), dragged, drop_action_t::none});
    if (!thread->answer_turns(view))
      return NSDragOperationNone;
    _drop_operation = operation_for(one_of(window.drop_answer & actions_of(allowed)), allowed);
    return _drop_operation;
  }
  case drop_phase_t::leave:
    _dragged_in.reset();
    _drop_operation = NSDragOperationNone;
    window.on_input(drop_event_t{phase, position, modifiers, actions_of(allowed), dragged, drop_action_t::none});
    thread->wake();
    return NSDragOperationNone;
  case drop_phase_t::drop:
  {
    const auto action = one_of(actions_of(_drop_operation));
    _dragged_in.reset();
    _drop_operation = NSDragOperationNone;
    window.on_input(drop_event_t{phase, position, modifiers, actions_of(allowed), dragged, action});
    thread->wake();
    return operation_for(action, allowed);
  }
  }
  return NSDragOperationNone;
}

void *cocoa_metal_layer(window_impl_t &window)
{
  auto *backend = static_cast<cocoa_window_t *>(window.backend.get());
  if (!backend->metal_layer)
  {
    backend->metal_layer = [CAMetalLayer layer];
    [backend->view setWantsLayer:YES];
    [backend->view setLayer:backend->metal_layer];
    backend->report_size();
  }
  return (__bridge void *)backend->metal_layer;
}

std::expected<std::unique_ptr<display_backend_t>, int> make_cocoa_backend(display_impl_t &display)
{
  auto made = std::make_unique<cocoa_display_t>(display);
  if (int result = made->open(); result < 0)
    return std::unexpected(result);
  return made;
}

namespace
{
constexpr std::intptr_t cl_context_property_use_cgl_sharegroup_apple = 0x10000000;

void *opengl_library()
{
  static void *library = dlopen("/System/Library/Frameworks/OpenGL.framework/OpenGL", RTLD_LAZY | RTLD_LOCAL);
  return library;
}

class cgl_context_t final : public gl_impl_t
{
public:
  ~cgl_context_t() override
  {
    release();
  }

  int create(window_impl_t &window, const gl_config_t &config)
  {
    if (config.es)
      return vio::errc::not_supported;
    auto *backend = static_cast<cocoa_window_t *>(window.backend.get());
    std::vector<NSOpenGLPixelFormatAttribute> attributes = {NSOpenGLPFADoubleBuffer, NSOpenGLPFAOpenGLProfile};
    if (config.major >= 4 && config.core_profile)
      attributes.push_back(NSOpenGLProfileVersion4_1Core);
    else if (config.major >= 3 && config.core_profile)
      attributes.push_back(NSOpenGLProfileVersion3_2Core);
    else
      attributes.push_back(NSOpenGLProfileVersionLegacy);
    attributes.insert(attributes.end(), {NSOpenGLPFAColorSize, 24, NSOpenGLPFAAlphaSize, static_cast<NSOpenGLPixelFormatAttribute>(config.transparent ? 8 : 0), NSOpenGLPFADepthSize, static_cast<NSOpenGLPixelFormatAttribute>(config.depth_bits), NSOpenGLPFAStencilSize, static_cast<NSOpenGLPixelFormatAttribute>(config.stencil_bits)});
    if (config.samples > 0)
      attributes.insert(attributes.end(), {NSOpenGLPFAMultisample, NSOpenGLPFASampleBuffers, 1, NSOpenGLPFASamples, static_cast<NSOpenGLPixelFormatAttribute>(config.samples)});
    attributes.push_back(0);
    NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:attributes.data()];
    if (!format)
      return vio::errc::not_supported;
    _context = [[NSOpenGLContext alloc] initWithFormat:format shareContext:nil];
    if (!_context)
      return vio::errc::not_supported;
    [backend->view setWantsBestResolutionOpenGLSurface:YES];
    if (config.transparent)
    {
      GLint opaque = 0;
      [_context setValues:&opaque forParameter:NSOpenGLContextParameterSurfaceOpacity];
    }
    [_context setView:backend->view];
    _window = &window;
    _framebuffer = window.framebuffer;
    window.attach(*this);
    if (int result = make_current(); result < 0)
      return result;
    set_swap_interval(config.vsync ? 1 : 0);
    return 0;
  }

  int make_current() override
  {
    if (!_context)
      return vio::errc::canceled;
    if (_window && _window->framebuffer != _framebuffer)
    {
      _framebuffer = _window->framebuffer;
      [_context update];
    }
    [_context makeCurrentContext];
    return 0;
  }

  void release_current() override
  {
    if (_context && [NSOpenGLContext currentContext] == _context)
      [NSOpenGLContext clearCurrentContext];
  }

  int swap_buffers() override
  {
    if (!_context)
      return vio::errc::canceled;
    [_context flushBuffer];
    return 0;
  }

  void *proc_address(const char *name) const override
  {
    void *library = opengl_library();
    return library ? dlsym(library, name) : nullptr;
  }

  int set_swap_interval(int interval) override
  {
    if (!_context)
      return vio::errc::canceled;
    GLint value = interval;
    [_context setValues:&value forParameter:NSOpenGLContextParameterSwapInterval];
    return 0;
  }

  gl_native_t native() const override
  {
    return {nullptr, (__bridge void *)_context, _context ? [_context CGLContextObj] : nullptr, nullptr};
  }

  std::vector<std::intptr_t> opencl_properties() const override
  {
    if (!_context)
      return {};
    CGLShareGroupObj group = CGLGetShareGroup([_context CGLContextObj]);
    return {cl_context_property_use_cgl_sharegroup_apple, reinterpret_cast<std::intptr_t>(group)};
  }

  void window_closing() noexcept override
  {
    release();
  }

private:
  void release() noexcept
  {
    if (!_context)
      return;
    if ([NSOpenGLContext currentContext] == _context)
      [NSOpenGLContext clearCurrentContext];
    [_context clearDrawable];
    _context = nil;
    _window = nullptr;
  }

  NSOpenGLContext *_context = nil;
  window_impl_t *_window = nullptr;
  extent_t _framebuffer;
};
} // namespace

std::expected<std::unique_ptr<gl_impl_t>, int> make_cgl_context(window_impl_t &window, const gl_config_t &config)
{
  auto context = std::make_unique<cgl_context_t>();
  if (int result = context->create(window, config); result < 0)
    return std::unexpected(result);
  return context;
}
} // namespace vui::internal

namespace vui
{
std::expected<void *, vio::error_t> metal_create_layer(window_t &window)
{
  if (!window)
    return std::unexpected(vio::make_error(vio::errc::canceled));
  return internal::cocoa_metal_layer(*window.impl());
}
} // namespace vui

using vui::drag_end_event_t;
using vui::focus_event_t;
using vui::key_event_t;
using vui::modifier_t;
using vui::point_t;
using vui::pointer_button_event_t;
using vui::pointer_button_t;
using vui::pointer_enter_event_t;
using vui::pointer_move_event_t;
using vui::scroll_event_t;
using vui::text_event_t;

@implementation VioView

- (BOOL)acceptsFirstResponder
{
  return YES;
}

- (BOOL)acceptsFirstMouse:(NSEvent *)event
{
  return YES;
}

- (BOOL)isOpaque
{
  return YES;
}

- (BOOL)wantsUpdateLayer
{
  return YES;
}

- (void)updateTrackingAreas
{
  if (tracking)
    [self removeTrackingArea:tracking];
  tracking = [[NSTrackingArea alloc] initWithRect:[self bounds] options:NSTrackingMouseEnteredAndExited | NSTrackingActiveInKeyWindow | NSTrackingCursorUpdate | NSTrackingInVisibleRect | NSTrackingEnabledDuringMouseDrag owner:self userInfo:nil];
  [self addTrackingArea:tracking];
  [super updateTrackingAreas];
}

- (point_t)pointFor:(NSEvent *)event
{
  const NSPoint at = [self convertPoint:[event locationInWindow] fromView:nil];
  return point_t{at.x, [self bounds].size.height - at.y};
}

- (void)setFrameSize:(NSSize)size
{
  [super setFrameSize:size];
  if (owner)
  {
    owner->report_size();
    owner->live_resize();
  }
}

- (void)drawRect:(NSRect)rect
{
  if (owner)
    owner->window.on_damage();
}

- (void)updateLayer
{
  if (owner)
    owner->window.on_damage();
}

- (void)viewDidChangeBackingProperties
{
  [super viewDidChangeBackingProperties];
  if (owner)
    owner->report_size();
}

- (void)cursorUpdate:(NSEvent *)event
{
  if (owner)
    owner->apply_cursor();
}

- (void)mouseEntered:(NSEvent *)event
{
  if (!owner)
    return;
  owner->apply_cursor();
  owner->window.on_input(pointer_enter_event_t{true, [self pointFor:event]});
}

- (void)mouseExited:(NSEvent *)event
{
  if (!owner)
    return;
  owner->cursor_left();
  owner->window.on_input(pointer_enter_event_t{false, [self pointFor:event]});
}

- (void)mouseMoved:(NSEvent *)event
{
  if (owner)
    owner->window.on_input(pointer_move_event_t{[self pointFor:event], vui::internal::translate_flags([event modifierFlags])});
}

- (void)mouseDragged:(NSEvent *)event
{
  if (owner)
    owner->left_event = event;
  [self mouseMoved:event];
}

- (void)rightMouseDragged:(NSEvent *)event
{
  [self mouseMoved:event];
}

- (void)otherMouseDragged:(NSEvent *)event
{
  [self mouseMoved:event];
}

- (void)button:(pointer_button_t)button pressed:(bool)pressed event:(NSEvent *)event
{
  if (owner)
    owner->window.on_input(pointer_button_event_t{button, pressed, [self pointFor:event], vui::internal::translate_flags([event modifierFlags])});
}

- (pointer_button_t)otherButton:(NSEvent *)event
{
  switch ([event buttonNumber])
  {
  case 2: return pointer_button_t::middle;
  case 3: return pointer_button_t::back;
  case 4: return pointer_button_t::forward;
  default: return pointer_button_t::other;
  }
}

- (void)mouseDown:(NSEvent *)event
{
  if (owner)
  {
    owner->left_event = event;
    owner->left_down = true;
  }
  [self button:pointer_button_t::left pressed:true event:event];
}

- (void)mouseUp:(NSEvent *)event
{
  if (owner)
  {
    owner->left_event = nil;
    owner->left_down = false;
  }
  [self button:pointer_button_t::left pressed:false event:event];
}

- (void)rightMouseDown:(NSEvent *)event
{
  [self button:pointer_button_t::right pressed:true event:event];
}

- (void)rightMouseUp:(NSEvent *)event
{
  [self button:pointer_button_t::right pressed:false event:event];
}

- (void)otherMouseDown:(NSEvent *)event
{
  [self button:[self otherButton:event] pressed:true event:event];
}

- (void)otherMouseUp:(NSEvent *)event
{
  [self button:[self otherButton:event] pressed:false event:event];
}

// ---- NSDraggingDestination: a drag over the view, from this program or another (G103).

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info
{
  return owner ? owner->drop(vui::drop_phase_t::enter, info) : NSDragOperationNone;
}

- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)info
{
  return owner ? owner->drop(vui::drop_phase_t::over, info) : NSDragOperationNone;
}

// Asked when the pointer moves or a key changes, not on a timer: an `over` event is a change.
- (BOOL)wantsPeriodicDraggingUpdates
{
  return NO;
}

- (void)draggingExited:(id<NSDraggingInfo>)info
{
  if (owner)
    owner->drop(vui::drop_phase_t::leave, info);
}

- (BOOL)prepareForDragOperation:(id<NSDraggingInfo>)info
{
  return owner != nullptr;
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)info
{
  return owner && owner->drop(vui::drop_phase_t::drop, info) != NSDragOperationNone;
}

// ---- NSDraggingSource: a drag this view started.

- (NSDragOperation)draggingSession:(NSDraggingSession *)session sourceOperationMaskForDraggingContext:(NSDraggingContext)context
{
  return owner ? owner->drag_allowed : NSDragOperationNone;
}

- (void)draggingSession:(NSDraggingSession *)session endedAtPoint:(NSPoint)at operation:(NSDragOperation)operation
{
  if (owner)
    owner->drag_ended(at, operation);
  else if (auto thread = vui::internal::current_thread.lock())
    thread->dragging.reset();
}

- (void)scrollWheel:(NSEvent *)event
{
  if (!owner)
    return;
  double dx = [event scrollingDeltaX];
  double dy = [event scrollingDeltaY];
  if ([event hasPreciseScrollingDeltas])
  {
    dx *= 0.1;
    dy *= 0.1;
  }
  if (dx != 0 || dy != 0)
    owner->window.on_input(scroll_event_t{dx, dy, [self pointFor:event], vui::internal::translate_flags([event modifierFlags])});
}

- (void)keyDown:(NSEvent *)event
{
  if (!owner)
    return;
  key_event_t key{vui::internal::translate_key([event keyCode]), [event keyCode], vui::internal::translate_flags([event modifierFlags]), true, static_cast<bool>([event isARepeat])};
  owner->window.on_input(key);
  NSString *characters = [event characters];
  std::string text;
  for (NSUInteger i = 0; i < [characters length]; ++i)
  {
    const unichar unit = [characters characterAtIndex:i];
    if (unit < 0x20 || unit == 0x7f || (unit >= 0xf700 && unit <= 0xf8ff))
      return;
  }
  if ([characters length] > 0)
    text = [characters UTF8String];
  if (!text.empty() && !([event modifierFlags] & NSEventModifierFlagCommand))
    owner->window.on_input(text_event_t{std::move(text)});
}

- (void)keyUp:(NSEvent *)event
{
  if (!owner)
    return;
  key_event_t key{vui::internal::translate_key([event keyCode]), [event keyCode], vui::internal::translate_flags([event modifierFlags]), false, false};
  owner->window.on_input(key);
}

- (void)flagsChanged:(NSEvent *)event
{
  if (!owner)
    return;
  const auto key = vui::internal::translate_key([event keyCode]);
  const NSEventModifierFlags flag = vui::internal::flag_for(key);
  if (!flag)
    return;
  const bool pressed = ([event modifierFlags] & flag) != 0;
  owner->window.on_input(key_event_t{key, [event keyCode], vui::internal::translate_flags([event modifierFlags]), pressed, false});
}

@end

@implementation VioWindowDelegate

- (BOOL)windowShouldClose:(NSWindow *)sender
{
  if (owner)
    owner->window.on_close_request();
  return NO;
}

- (void)windowDidResize:(NSNotification *)notification
{
  if (owner)
    owner->report_size();
}

- (void)windowDidChangeBackingProperties:(NSNotification *)notification
{
  if (owner)
    owner->report_size();
}

- (void)windowDidMiniaturize:(NSNotification *)notification
{
  if (owner)
    owner->update_visibility();
}

- (void)windowDidDeminiaturize:(NSNotification *)notification
{
  if (owner)
    owner->update_visibility();
}

- (void)windowDidChangeOcclusionState:(NSNotification *)notification
{
  if (!owner)
    return;
  owner->occluded = !([owner->ns_window occlusionState] & NSWindowOcclusionStateVisible);
  owner->update_visibility();
}

- (void)windowDidBecomeKey:(NSNotification *)notification
{
  if (owner)
    owner->window.on_input(focus_event_t{true});
}

- (void)windowDidResignKey:(NSNotification *)notification
{
  if (owner)
    owner->window.on_input(focus_event_t{false});
}

@end
