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

#include <doctest/doctest.h>

#include <any>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <vio/event_loop.h>
#include <vui/context.h>
#include <vui/vui.h>
#include <vui/ui/ui.h>
#include <vio/operation/sleep.h>
#include <vio/task.h>

#include "gui_test_helpers.h"

#import <Cocoa/Cocoa.h>
#import <QuartzCore/CAMetalLayer.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

using namespace std::chrono_literals;

// A drag as AppKit describes it to a destination, over a pasteboard of the test's own.
@interface VuiTestDrag : NSObject <NSDraggingInfo>
@property(strong) NSPasteboard *board;
@property NSPoint location;
@property NSDragOperation mask;
@property(weak) NSWindow *window;
@property(strong) id source;
@property NSDraggingFormation draggingFormation;
@property BOOL animatesToDestination;
@property NSInteger numberOfValidItemsForDrop;
@end

@implementation VuiTestDrag
- (NSWindow *)draggingDestinationWindow
{
  return self.window;
}
- (NSDragOperation)draggingSourceOperationMask
{
  return self.mask;
}
- (NSPoint)draggingLocation
{
  return self.location;
}
- (NSPoint)draggedImageLocation
{
  return self.location;
}
- (NSImage *)draggedImage
{
  return nil;
}
- (NSPasteboard *)draggingPasteboard
{
  return self.board;
}
- (id)draggingSource
{
  return self.source;
}
- (NSInteger)draggingSequenceNumber
{
  return 1;
}
- (void)slideDraggedImageTo:(NSPoint)screenPoint
{
}
- (NSArray<NSString *> *)namesOfPromisedFilesDroppedAtDestination:(NSURL *)dropDestination
{
  return nil;
}
- (void)enumerateDraggingItemsWithOptions:(NSDraggingItemEnumerationOptions)enumOpts
                                  forView:(NSView *)view
                                  classes:(NSArray<Class> *)classArray
                            searchOptions:(NSDictionary<NSPasteboardReadingOptionKey, id> *)searchOptions
                               usingBlock:(void (^)(NSDraggingItem *, NSInteger, BOOL *))block
{
}
- (NSSpringLoadingHighlight)springLoadingHighlight
{
  return NSSpringLoadingHighlightNone;
}
- (void)resetSpringLoading
{
}
@end

namespace
{
vui::display_t open_cocoa(vio::event_loop_t &loop)
{
  auto display = vui::display_t::open(loop);
  if (!display)
    FAIL("display: " << display.error().msg);
  CHECK(std::string(display->backend_name()) == "cocoa");
  return std::move(*display);
}

NSWindow *ns_window_of(vui::window_t &window)
{
  return (__bridge NSWindow *)window.native().handle;
}

NSView *ns_view_of(vui::window_t &window)
{
  return (__bridge NSView *)window.native().view;
}
} // namespace

TEST_CASE("cocoa: a shown window delivers its first frame at the size asked for")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_cocoa(loop);
    {
      auto window = vui::window_t::create(display, {.title = "first frame", .size = {320, 200}});
      REQUIRE(window.has_value());
      auto frame = co_await window->frame();
      REQUIRE(frame.has_value());
      CHECK(frame->size == vui::extent_t{320, 200});
      CHECK(frame->framebuffer.width == static_cast<int>(320 * frame->scale));
    }
    loop.stop();
  }(loop));
}

TEST_CASE("cocoa: a size change comes back as a resize")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_cocoa(loop);
    {
      auto window = vui::window_t::create(display, {.size = {200, 200}});
      co_await window->frame();
      auto sizes = window->subscribe<vui::resize_event_t>();
      REQUIRE(window->set_size({410, 270}).has_value());
      for (;;)
      {
        auto resized = co_await sizes;
        REQUIRE(resized.has_value());
        if (resized->size == vui::extent_t{410, 270})
          break;
      }
    }
    loop.stop();
  }(loop));
}

TEST_CASE("cocoa: the close button is a close request and the window stays open")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_cocoa(loop);
    {
      auto window = vui::window_t::create(display);
      co_await window->frame();
      auto requests = window->subscribe<vui::close_request_t>();
      [ns_window_of(*window) performClose:nil];
      auto request = co_await requests;
      CHECK(request.has_value());
      CHECK([ns_window_of(*window) isVisible]);
    }
    loop.stop();
  }(loop));
}

TEST_CASE("cocoa: a key down becomes a key event and its text")
{
  vio::event_loop_t loop;
  std::vector<vui::window_event_t> events;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::vector<vui::window_event_t> &events) -> vio::task_t<void> {
    auto display = open_cocoa(loop);
    {
      auto window = vui::window_t::create(display);
      co_await window->frame();
      auto keys = window->subscribe<vui::key_event_t, vui::text_event_t>();
      NSEvent *down = [NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:[ns_window_of(*window) windowNumber] context:nil characters:@"q" charactersIgnoringModifiers:@"q" isARepeat:NO keyCode:0x0C];
      [ns_view_of(*window) keyDown:down];
      while (events.size() < 2)
      {
        auto event = co_await keys;
        REQUIRE(event.has_value());
        std::visit([&](auto &typed) { events.push_back(typed); }, *event);
      }
    }
    loop.stop();
  }(loop, events));
  REQUIRE(events.size() == 2);
  CHECK(std::get<vui::key_event_t>(events[0]).key == vui::key_t::q);
  CHECK(std::get<vui::text_event_t>(events[1]).text == "q");
}

TEST_CASE("cocoa: the loop keeps turning while the run loop tracks")
{
  vio::event_loop_t loop;
  int ticks_inside = 0;
  run_gui_test(loop, [](vio::event_loop_t &loop, int &ticks_inside) -> vio::task_t<void> {
    auto display = open_cocoa(loop);
    {
      auto window = vui::window_t::create(display);
      co_await window->frame();
      int ticks = 0;
      bool stop_ticking = false;
      auto ticker = [](vio::event_loop_t &loop, int &ticks, bool &stop) -> vio::task_t<void> {
        while (!stop)
        {
          co_await vio::sleep(loop, 5ms);
          ++ticks;
        }
      }(loop, ticks, stop_ticking);
      co_await vio::sleep(loop, 20ms);
      const int before = ticks;
      NSDate *until = [NSDate dateWithTimeIntervalSinceNow:0.2];
      while ([until timeIntervalSinceNow] > 0)
        [[NSRunLoop currentRunLoop] runMode:NSEventTrackingRunLoopMode beforeDate:until];
      ticks_inside = ticks - before;
      stop_ticking = true;
      co_await std::move(ticker);
    }
    loop.stop();
  }(loop, ticks_inside));
  CHECK(ticks_inside >= 5);
}

TEST_CASE("cocoa: clipboard text round-trips through the pasteboard")
{
  vio::event_loop_t loop;
  std::string text;
  run_gui_test(loop, [](vio::event_loop_t &loop, std::string &text) -> vio::task_t<void> {
    auto display = open_cocoa(loop);
    display.set_clipboard_text("vio \xc3\xa6\xc3\xb8\xc3\xa5");
    auto got = co_await display.clipboard_text();
    REQUIRE(got.has_value());
    text = *got;
    loop.stop();
  }(loop, text));
  CHECK(text == "vio \xc3\xa6\xc3\xb8\xc3\xa5");
}

TEST_CASE("cocoa: a Metal layer backs the view and follows its size")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_cocoa(loop);
    {
      auto window = vui::window_t::create(display, {.size = {300, 200}});
      auto layer = vui::metal::create_layer(*window);
      REQUIRE(layer.has_value());
      auto *metal = (__bridge CAMetalLayer *)*layer;
      const bool backed = [ns_view_of(*window) layer] == metal;
      CHECK(backed);
      auto frame = co_await window->frame();
      CHECK(metal.drawableSize.width == frame->framebuffer.width);
      auto sizes = window->subscribe<vui::resize_event_t>();
      REQUIRE(window->set_size({400, 250}).has_value());
      for (;;)
      {
        auto resized = co_await sizes;
        if (resized->size == vui::extent_t{400, 250})
        {
          CHECK(metal.drawableSize.width == resized->framebuffer.width);
          break;
        }
      }
    }
    loop.stop();
  }(loop));
}

TEST_CASE("cocoa: a GL context draws into the window")
{
  vio::event_loop_t loop;
  std::array<std::uint8_t, 4> pixel{};
  run_gui_test(loop, [](vio::event_loop_t &loop, std::array<std::uint8_t, 4> &pixel) -> vio::task_t<void> {
    auto display = open_cocoa(loop);
    {
      auto window = vui::window_t::create(display, {.size = {64, 48}});
      auto context = vui::gl_context_t::create(*window, {.major = 3, .minor = 2});
      if (!context)
        FAIL("gl: " << context.error().msg);
      auto clear_color = context->proc<void (*)(float, float, float, float)>("glClearColor");
      auto clear = context->proc<void (*)(unsigned)>("glClear");
      auto read_pixels = context->proc<void (*)(int, int, int, int, unsigned, unsigned, void *)>("glReadPixels");
      auto finish = context->proc<void (*)()>("glFinish");
      REQUIRE(clear_color);
      auto frame = co_await window->frame();
      REQUIRE(context->make_current().has_value());
      clear_color(0, 1, 0, 1);
      clear(0x4000);
      finish();
      read_pixels(frame->framebuffer.width / 2, frame->framebuffer.height / 2, 1, 1, 0x1908, 0x1401, pixel.data());
      CHECK(context->swap_buffers().has_value());
      auto properties = context->opencl_properties();
      CHECK(properties.size() == 3);
      CHECK(properties[0] == 0x10000000);
    }
    loop.stop();
  }(loop, pixel));
  CHECK(pixel == std::array<std::uint8_t, 4>{0, 255, 0, 255});
}

TEST_CASE("cocoa: a file dialog is a sheet on its window, and ending the sheet answers with nothing")
{
  vio::event_loop_t loop;
  std::optional<std::expected<std::vector<std::string>, vio::error_t>> answer;
  bool sheet = false;
  run_gui_test(
    loop,
    [](vio::event_loop_t &loop, auto &answer, bool &sheet) -> vio::task_t<void> {
      auto display = open_cocoa(loop);
      {
        auto window = vui::window_t::create(display);
        co_await window->frame();
        // The NSWindow is looked up each time rather than kept across an await.
        auto ending = [](vio::event_loop_t &loop, vui::window_t &window, bool &sheet) -> vio::task_t<void> {
          for (int i = 0; i < 150 && !((__bridge NSWindow *)window.native().handle).attachedSheet; ++i)
            (void)co_await vio::sleep(loop, 20ms);
          sheet = ((__bridge NSWindow *)window.native().handle).attachedSheet != nil;
          if (sheet)
          {
            NSWindow *ns = (__bridge NSWindow *)window.native().handle;
            [ns endSheet:ns.attachedSheet returnCode:NSModalResponseCancel];
          }
          else
            window.close();
        }(loop, *window, sheet);
        answer = co_await window->file_dialog({.mode = vui::file_dialog_mode_t::open, .filters = {{"Text", {"*.txt"}}}});
        co_await std::move(ending);
      }
      loop.stop();
    }(loop, answer, sheet),
    10s);
  REQUIRE(answer.has_value());
  if (sheet)
  {
    REQUIRE(answer->has_value());
    CHECK((*answer)->empty());
  }
  else
  {
    // A runner without a window server to show sheets on still ends the dialog with its window.
    MESSAGE("no sheet appeared; the window was closed instead");
    REQUIRE_FALSE(answer->has_value());
    CHECK(answer->error().code == vio::errc::canceled);
  }
}

namespace
{
// A drag over the middle of `view`, allowing copy and move, of what `fill` puts on a pasteboard of
// its own.
VuiTestDrag *test_drag(NSView *view, void (^fill)(NSPasteboardItem *))
{
  VuiTestDrag *drag = [[VuiTestDrag alloc] init];
  drag.board = [NSPasteboard pasteboardWithUniqueName];
  [drag.board clearContents];
  NSPasteboardItem *item = [[NSPasteboardItem alloc] init];
  fill(item);
  [drag.board writeObjects:@[ item ]];
  drag.window = [view window];
  drag.location = [view convertPoint:NSMakePoint(NSMidX([view bounds]), NSMidY([view bounds])) toView:nil];
  drag.mask = NSDragOperationCopy | NSDragOperationMove;
  return drag;
}

// Run `call` from the main queue, which AppKit serves from inside the loop's wait, where it makes
// a drag destination's calls; and wait for it.
vio::task_t<void> from_the_run_loop(vio::event_loop_t &loop, void (^call)())
{
  __block bool done = false;
  dispatch_async(dispatch_get_main_queue(), ^{
    call();
    done = true;
  });
  for (int i = 0; i < 400 && !done; ++i)
    (void)co_await vio::sleep(loop, 5ms);
  REQUIRE(done);
}

// A zone that takes copies, and keeps what it heard.
struct drop_zone_t
{
  int heard = 0;
  std::vector<vui::drop_phase_t> phases;
  vui::drop_action_t dropped = vui::drop_action_t::none;
  std::vector<std::string> paths;
  vui::ui::input_source_t zone;

  vui::ui::node_t view() const
  {
    return vui::ui::box_t{.size = {320, 200}, .color = {0.2f, 0.2f, 0.2f, 1}, .events = zone};
  }

  vui::ui::behaviour_t behave(vui::ui::scope_t &)
  {
    auto drops = vui::ui::subscribe<vui::ui::drop_event_t>(zone);
    while (auto drop = co_await drops)
    {
      ++heard;
      phases.push_back(drop->phase);
      if (drop->phase == vui::drop_phase_t::enter || drop->phase == vui::drop_phase_t::over)
        zone.accept_drop(vui::drop_action_t::copy);
      if (drop->phase == vui::drop_phase_t::drop)
      {
        dropped = drop->action;
        if (drop->data)
          paths = drop->data->paths;
      }
    }
  }
};

std::string self_path()
{
  return [[[NSBundle mainBundle] executablePath] UTF8String];
}
} // namespace

// AppKit drops with the operation the destination last returned, and takes it from the call that
// reports the drag, as OLE does (G95). The loop turns inside the call until the view's behaviour
// has answered, so the answer to entering is the answer to entering, not to what came before. The
// drop that follows does that copy and hands the view the file.
TEST_CASE("cocoa: a drop target answers the event it is asked about, and drops with that answer")
{
  vio::event_loop_t loop;
  NSDragOperation entered = NSDragOperationNone;
  BOOL performed = NO;
  drop_zone_t root;
  run_gui_test(loop, [](vio::event_loop_t &loop, drop_zone_t &root, NSDragOperation &entered, BOOL &performed) -> vio::task_t<void> {
    auto display = open_cocoa(loop);
    {
      auto window = vui::window_t::create(display, {.title = "drop answer", .size = {320, 200}});
      REQUIRE(window.has_value());
      NSView *view = ns_view_of(*window);
      vui::ui::run_config_t config;
      config.draw = false;
      auto running = vui::ui::run(*window, root, std::move(config));
      (void)co_await vio::sleep(loop, 100ms);
      const std::string path = self_path();
      VuiTestDrag *drag = test_drag(view, ^(NSPasteboardItem *item) {
        [item setString:[[NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]] absoluteString] forType:NSPasteboardTypeFileURL];
      });
      __block NSDragOperation answer = NSDragOperationNone;
      __block BOOL done = NO;
      co_await from_the_run_loop(loop, ^{
        answer = [(id<NSDraggingDestination>)view draggingEntered:drag];
        if ([(id<NSDraggingDestination>)view prepareForDragOperation:drag])
          done = [(id<NSDraggingDestination>)view performDragOperation:drag];
      });
      entered = answer;
      performed = done;
      for (int i = 0; i < 100 && root.dropped == vui::drop_action_t::none; ++i)
        (void)co_await vio::sleep(loop, 5ms);
      window->close();
      co_await std::move(running);
    }
    loop.stop();
  }(loop, root, entered, performed));
  CHECK(entered == NSDragOperationCopy);
  CHECK(performed);
  REQUIRE(root.phases.size() >= 2);
  CHECK(root.phases.front() == vui::drop_phase_t::enter);
  CHECK(root.phases.back() == vui::drop_phase_t::drop);
  CHECK(root.dropped == vui::drop_action_t::copy);
  REQUIRE(root.paths.size() == 1);
  CHECK(root.paths[0] == self_path());
}

namespace
{
// A view that takes one format of its own, and answers a drag by whether it offers that name.
struct format_taker_t
{
  vui::ui::input_source_t zone;
  std::vector<std::byte> got;
  bool offers_ours = false;
  bool offers_text = false;
  bool offers_html = true;
  std::string text;

  vui::ui::node_t view() const
  {
    return vui::ui::box_t{.size = {320, 200}, .color = {0.2f, 0.2f, 0.2f, 1}, .events = zone};
  }

  vui::ui::behaviour_t behave(vui::ui::scope_t &)
  {
    zone.take_formats({"application/x-vui-test"});
    auto drops = vui::ui::subscribe<vui::ui::drop_event_t>(zone);
    while (auto drop = co_await drops)
    {
      if (drop->phase != vui::drop_phase_t::enter || !drop->data)
        continue;
      got.clear();
      if (const auto *bytes = drop->data->format("application/x-vui-test"))
        got = *bytes;
      offers_ours = drop->data->offers("application/x-vui-test");
      offers_text = drop->data->offers("text/plain");
      offers_html = drop->data->offers("text/html");
      text = drop->data->text;
      zone.accept_drop(offers_ours ? vui::drop_action_t::copy : vui::drop_action_t::none);
    }
  }
};
} // namespace

// A view names the format it takes (G102), a MIME type, which on the pasteboard is the UTI that
// carries it. The view is registered for it, so a drag that offers only that is delivered at all;
// a drag that offers it is read and taken, and one without it is refused.
TEST_CASE("cocoa: a view takes a drag that offers the format it names, and refuses one that does not")
{
  vio::event_loop_t loop;
  format_taker_t root;
  bool registered = false;
  NSDragOperation with = NSDragOperationNone;
  NSDragOperation without = NSDragOperationCopy;
  format_taker_t after_without;
  run_gui_test(loop, [](vio::event_loop_t &loop, format_taker_t &root, bool &registered, NSDragOperation &with, NSDragOperation &without, format_taker_t &after) -> vio::task_t<void> {
    auto display = open_cocoa(loop);
    {
      auto window = vui::window_t::create(display, {.title = "formats", .size = {320, 200}});
      REQUIRE(window.has_value());
      NSView *view = ns_view_of(*window);
      vui::ui::run_config_t config;
      config.draw = false;
      auto running = vui::ui::run(*window, root, std::move(config));
      (void)co_await vio::sleep(loop, 100ms);
      NSString *type = [UTType typeWithMIMEType:@"application/x-vui-test"].identifier;
      registered = [[view registeredDraggedTypes] containsObject:type];

      VuiTestDrag *ours = test_drag(view, ^(NSPasteboardItem *item) {
        [item setData:[NSData dataWithBytes:"vui!" length:4] forType:type];
        [item setString:@"words" forType:NSPasteboardTypeString];
      });
      __block NSDragOperation answer = NSDragOperationNone;
      co_await from_the_run_loop(loop, ^{
        answer = [(id<NSDraggingDestination>)view draggingEntered:ours];
        [(id<NSDraggingDestination>)view draggingExited:ours];
      });
      with = answer;
      (void)co_await vio::sleep(loop, 20ms);

      VuiTestDrag *theirs = test_drag(view, ^(NSPasteboardItem *item) {
        [item setString:@"<b>words</b>" forType:@"public.html"];
      });
      co_await from_the_run_loop(loop, ^{
        answer = [(id<NSDraggingDestination>)view draggingEntered:theirs];
        [(id<NSDraggingDestination>)view draggingExited:theirs];
      });
      without = answer;
      after.offers_ours = root.offers_ours;
      after.offers_html = root.offers_html;
      window->close();
      co_await std::move(running);
    }
    loop.stop();
  }(loop, root, registered, with, without, after_without));
  CHECK(registered);
  CHECK(with == NSDragOperationCopy);
  // The first drag's view of it, kept before the second came.
  CHECK(without == NSDragOperationNone);
  CHECK_FALSE(after_without.offers_ours);
  CHECK(after_without.offers_html);
}

// What the view read from the first drag, which offered the format and text.
TEST_CASE("cocoa: a drag's own format arrives as its bytes, and the drag says what it offers")
{
  vio::event_loop_t loop;
  format_taker_t root;
  run_gui_test(loop, [](vio::event_loop_t &loop, format_taker_t &root) -> vio::task_t<void> {
    auto display = open_cocoa(loop);
    {
      auto window = vui::window_t::create(display, {.title = "formats", .size = {320, 200}});
      REQUIRE(window.has_value());
      NSView *view = ns_view_of(*window);
      vui::ui::run_config_t config;
      config.draw = false;
      auto running = vui::ui::run(*window, root, std::move(config));
      (void)co_await vio::sleep(loop, 100ms);
      NSString *type = [UTType typeWithMIMEType:@"application/x-vui-test"].identifier;
      VuiTestDrag *ours = test_drag(view, ^(NSPasteboardItem *item) {
        [item setData:[NSData dataWithBytes:"vui!" length:4] forType:type];
        [item setString:@"words" forType:NSPasteboardTypeString];
      });
      co_await from_the_run_loop(loop, ^{
        (void)[(id<NSDraggingDestination>)view draggingEntered:ours];
        [(id<NSDraggingDestination>)view draggingExited:ours];
      });
      window->close();
      co_await std::move(running);
    }
    loop.stop();
  }(loop, root));
  REQUIRE(root.got.size() == 4);
  CHECK(std::memcmp(root.got.data(), "vui!", 4) == 0);
  CHECK(root.offers_ours);
  CHECK(root.offers_text);
  CHECK_FALSE(root.offers_html);
  CHECK(root.text == "words");
}

// A drag this window started ends in AppKit's session: the window hears what the target did, one
// action, and then that the button is up, since the session took its release. A drag cannot be
// begun without the left button down.
TEST_CASE("cocoa: a drag's end says what the target did, then that the button is up")
{
  vio::event_loop_t loop;
  bool refused_without_press = false;
  std::vector<std::variant<vui::pointer_button_event_t, vui::drag_end_event_t>> heard;
  run_gui_test(loop, [](vio::event_loop_t &loop, bool &refused, std::vector<std::variant<vui::pointer_button_event_t, vui::drag_end_event_t>> &heard) -> vio::task_t<void> {
    auto display = open_cocoa(loop);
    {
      auto window = vui::window_t::create(display, {.title = "drag end", .size = {200, 120}});
      REQUIRE(window.has_value());
      co_await window->frame();
      refused = !window->start_drag(vui::drag_data_t{.text = "words"}, vui::drop_action_t::copy);
      auto events = window->subscribe<vui::pointer_button_event_t, vui::drag_end_event_t>();
      NSWindow *ns_window = ns_window_of(*window);
      NSView *view = ns_view_of(*window);
      NSEvent *down = [NSEvent mouseEventWithType:NSEventTypeLeftMouseDown location:NSMakePoint(50, 50) modifierFlags:0 timestamp:[[NSProcessInfo processInfo] systemUptime] windowNumber:[ns_window windowNumber] context:nil eventNumber:0 clickCount:1 pressure:1];
      const NSPoint at = [ns_window convertPointToScreen:NSMakePoint(60, 40)];
      for (NSDragOperation operation : {NSDragOperationGeneric, NSDragOperationCopy, NSDragOperationNone, NSDragOperationDelete})
      {
        [ns_window sendEvent:down];
        [(id<NSDraggingSource>)view draggingSession:(NSDraggingSession *_Nonnull)nil endedAtPoint:at operation:operation];
      }
      for (int i = 0; i < 12; ++i)
      {
        auto event = co_await events;
        REQUIRE(event.has_value());
        heard.push_back(*event);
      }
    }
    loop.stop();
  }(loop, refused_without_press, heard));
  CHECK(refused_without_press);
  // Each round: the press, the end, the release where the drag ended.
  REQUIRE(heard.size() == 12);
  const vui::drop_action_t expected[] = {vui::drop_action_t::move, vui::drop_action_t::copy, vui::drop_action_t::none, vui::drop_action_t::move};
  for (int round = 0; round < 4; ++round)
  {
    const auto *press = std::get_if<vui::pointer_button_event_t>(&heard[round * 3]);
    const auto *end = std::get_if<vui::drag_end_event_t>(&heard[round * 3 + 1]);
    const auto *release = std::get_if<vui::pointer_button_event_t>(&heard[round * 3 + 2]);
    REQUIRE(press);
    REQUIRE(end);
    REQUIRE(release);
    CHECK(press->pressed);
    CHECK(end->action == expected[round]);
    CHECK_FALSE(release->pressed);
    CHECK(release->position.x == doctest::Approx(60));
  }
}

// A real drag through AppKit's session, run by hand with VUI_REAL_DRAG=1. It is begun from a press
// posted to the window, not made with the mouse, so the session follows the real pointer, finds
// the button up, and drops at once where the pointer is: the window is put under it first. The
// drag offers only a format of the test's own, which no other program takes, should the pointer
// be moved off the window meanwhile. A drop of this program's own drag hands over the object it
// was started with (G100).
TEST_CASE("cocoa: a real drag goes through AppKit's session and drops on a window of this program")
{
  const char *wanted = std::getenv("VUI_REAL_DRAG");
  if (!wanted || std::string(wanted) != "1")
  {
    MESSAGE("set VUI_REAL_DRAG=1 to run a drag through the window server, skipped");
    return;
  }
  struct seen_t
  {
    bool started = false;
    std::vector<vui::drop_phase_t> phases;
    vui::drop_action_t dropped = vui::drop_action_t::none;
    int object = 0;
    std::vector<std::byte> bytes;
    std::optional<vui::drop_action_t> ended;
  };
  vio::event_loop_t loop;
  seen_t seen;
  run_gui_test(loop, [](vio::event_loop_t &loop, seen_t &seen) -> vio::task_t<void> {
    auto display = open_cocoa(loop);
    {
      auto window = vui::window_t::create(display, {.title = "real drag", .size = {300, 200}});
      REQUIRE(window.has_value());
      NSWindow *ns_window = ns_window_of(*window);
      [ns_window setLevel:NSFloatingWindowLevel];
      const NSPoint pointer = [NSEvent mouseLocation];
      [ns_window setFrameOrigin:NSMakePoint(pointer.x - 150, pointer.y - 100)];
      co_await window->frame();
      auto events = window->subscribe<vui::pointer_button_event_t, vui::drop_event_t, vui::drag_end_event_t>();
      const NSPoint inside = [ns_window convertPointFromScreen:pointer];
      NSEvent *down = [NSEvent mouseEventWithType:NSEventTypeLeftMouseDown location:inside modifierFlags:0 timestamp:[[NSProcessInfo processInfo] systemUptime] windowNumber:[ns_window windowNumber] context:nil eventNumber:0 clickCount:1 pressure:1];
      [NSApp postEvent:down atStart:NO];
      for (;;)
      {
        auto event = co_await events;
        REQUIRE(event.has_value());
        if (const auto *press = std::get_if<vui::pointer_button_event_t>(&*event); press && press->pressed)
          break;
      }
      vui::drag_data_t data;
      data.object = 42;
      data.formats.push_back({"application/x-vui-test", {std::byte{'v'}, std::byte{'u'}, std::byte{'i'}}});
      seen.started = window->start_drag(std::move(data), vui::drop_action_t::copy | vui::drop_action_t::move);
      REQUIRE(seen.started);
      for (int i = 0; i < 200 && !seen.ended; ++i)
      {
        auto event = co_await events;
        REQUIRE(event.has_value());
        if (const auto *drop = std::get_if<vui::drop_event_t>(&*event))
        {
          seen.phases.push_back(drop->phase);
          if (drop->phase == vui::drop_phase_t::enter || drop->phase == vui::drop_phase_t::over)
            window->accept_drop(vui::drop_action_t::copy);
          if (drop->phase == vui::drop_phase_t::drop)
          {
            seen.dropped = drop->action;
            if (const auto *object = drop->data ? std::any_cast<int>(&drop->data->object) : nullptr)
              seen.object = *object;
            if (const auto *bytes = drop->data ? drop->data->format("application/x-vui-test") : nullptr)
              seen.bytes = *bytes;
          }
        }
        else if (const auto *end = std::get_if<vui::drag_end_event_t>(&*event))
          seen.ended = end->action;
      }
    }
    loop.stop();
  }(loop, seen), 20s);
  CHECK(seen.started);
  REQUIRE(!seen.phases.empty());
  CHECK(seen.phases.front() == vui::drop_phase_t::enter);
  CHECK(seen.phases.back() == vui::drop_phase_t::drop);
  CHECK(seen.dropped == vui::drop_action_t::copy);
  CHECK(seen.object == 42);
  CHECK(seen.bytes.size() == 3);
  REQUIRE(seen.ended.has_value());
  CHECK(*seen.ended == vui::drop_action_t::copy);
}

// Owner windows and a drag among the program's own windows (G111). The pointer is the machine's
// own and stays where it is, so what is checked of the drag is what does not depend on where that
// is: the carried window comes under it, and the release ends the drag.
TEST_CASE("cocoa: a window that belongs to another floats, and a drag among the program's windows carries it under the pointer")
{
  vio::event_loop_t loop;
  run_gui_test(loop, [](vio::event_loop_t &loop) -> vio::task_t<void> {
    auto display = open_cocoa(loop);
    {
      auto owner = vui::window_t::create(display, {.title = "owner", .size = {300, 200}});
      REQUIRE(owner.has_value());
      auto owned = vui::window_t::create(display, {.title = "owned", .size = {160, 120}, .visible = false, .owner = &*owner});
      REQUIRE(owned.has_value());
      co_await owner->frame();
      NSWindow *owner_window = ns_window_of(*owner);
      NSWindow *owned_window = ns_window_of(*owned);
      CHECK([owner_window level] == NSNormalWindowLevel);
      CHECK([owned_window level] == NSFloatingWindowLevel);
      CHECK([owned_window hidesOnDeactivate]);

      // The content's place is the frame's below its title bar, and a window is put by either.
      auto *backend = owner->impl()->backend.get();
      REQUIRE(backend->move_content_to({200, 300}) == 0);
      const auto content = backend->content_position();
      const auto frame = owner->position();
      REQUIRE((content.has_value() && frame.has_value()));
      CHECK(*content == vui::point_t{200, 300});
      CHECK(frame->x == 200);
      CHECK(frame->y < 300);

      // The window at a place is asked of the window server: with the owner left out, what is
      // under it is not the owner.
      auto *screen = display.impl()->backend.get();
      // AppKit tells the window server where a window went when the turn is over, so the window
      // is looked for there over a few of them.
      auto top = screen->window_at({250, 350}, nullptr);
      for (int i = 0; i < 40 && top && *top != owner->impl(); ++i)
      {
        (void)co_await vio::sleep(loop, 50ms);
        top = screen->window_at({250, 350}, nullptr);
      }
      REQUIRE(top.has_value());
      if ([NSApp isActive])
      {
        // What the window server has on top there, should it not be the owner: its number, the
        // owner's, and where the window server has the owner.
        NSScreen *primary = [[NSScreen screens] firstObject];
        const NSInteger found = [NSWindow windowNumberAtPoint:NSMakePoint(250, primary.frame.size.height - 350) belowWindowWithWindowNumber:0];
        CAPTURE(found);
        CAPTURE([owner_window windowNumber]);
        CAPTURE([owner_window isVisible]);
        CAPTURE(NSStringFromRect([owner_window frame]).UTF8String);
        CAPTURE(primary.frame.size.height);
        CHECK(*top == owner->impl());
      }
      const auto below = screen->window_at({250, 350}, owner->impl());
      REQUIRE(below.has_value());
      CHECK(*below == nullptr);

      // A press on the owner holds the drag; the window it carries comes under the pointer, held
      // where it was grabbed; the release ends it, and nobody took the drop.
      auto ends = owner->subscribe<vui::drag_end_event_t>();
      vui::drag_data_t data;
      data.object = 5;
      CHECK_FALSE(owner->start_local_drag(data, {.carry = &*owned, .grab = {10, 5}}));
      const NSTimeInterval now = [[NSProcessInfo processInfo] systemUptime];
      NSEvent *down = [NSEvent mouseEventWithType:NSEventTypeLeftMouseDown location:NSMakePoint(50, 50) modifierFlags:0 timestamp:now windowNumber:[owner_window windowNumber] context:nil eventNumber:0 clickCount:1 pressure:1];
      [owner_window sendEvent:down];
      REQUIRE(owner->start_local_drag(data, {.carry = &*owned, .grab = {10, 5}}));
      const auto held = screen->pointer_position();
      const auto carried = owned->impl()->backend->content_position();
      REQUIRE((held.has_value() && carried.has_value()));
      CHECK(std::abs(carried->x - (held->x - 10)) <= 1.0);
      // AppKit keeps a title bar from going under the menu bar, so only away from the top.
      if (held->y > 100)
        CHECK(std::abs(carried->y - (held->y - 5)) <= 1.0);
      NSEvent *up = [NSEvent mouseEventWithType:NSEventTypeLeftMouseUp location:NSMakePoint(50, 50) modifierFlags:0 timestamp:now windowNumber:[owner_window windowNumber] context:nil eventNumber:0 clickCount:1 pressure:0];
      [owner_window sendEvent:up];
      const auto ended = co_await ends;
      REQUIRE(ended.has_value());
      CHECK(ended->action == vui::drop_action_t::none);
    }
    loop.stop();
  }(loop));
}
