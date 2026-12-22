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

// Chunks a renderer keeps between frames (G114): the store that says where each chunk's prims are
// and which have to be written, and the renderers that draw from it.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <deque>
#include <functional>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <vector>

#include <vio/event_loop.h>
#include <vio/operation/sleep.h>
#include <vio/task.h>
#include <vui/ui/ui.h>
#include <vui/vui.h>

#include "gui_test_helpers.h"
#include "ui_prim_store.h"
#include "ui_renderer.h"

using namespace std::chrono_literals;
using vui::internal::prim_store_t;

namespace
{
constexpr vui::color_t red{1, 0, 0, 1};
constexpr vui::color_t green{0, 1, 0, 1};
constexpr vui::color_t blue{0, 0, 1, 1};
constexpr vui::color_t black{0, 0, 0, 1};
constexpr vui::color_t white{1, 1, 1, 1};
constexpr vui::color_t grey{0.5f, 0.5f, 0.5f, 1};
constexpr vui::color_t yellow{1, 1, 0, 1};

// An id no chunk in this process has had: the same id is the same prims, always.
std::uint64_t new_id()
{
  static std::uint64_t last = 1u << 20;
  return ++last;
}

// `count` prims that say which they are: the `tag` they were made with, and their place.
std::vector<vui::prim_t> tagged(std::size_t count, float tag)
{
  std::vector<vui::prim_t> prims(count);
  for (std::size_t i = 0; i < count; ++i)
  {
    prims[i].x = tag;
    prims[i].y = float(i);
  }
  return prims;
}

// A display list that draws from chunks, with the storage behind it.
struct listed_t
{
  std::vector<vui::prim_t> own;
  std::deque<std::vector<vui::prim_t>> storage;
  std::vector<vui::prim_chunk_t> chunks;
  std::vector<vui::run_t> runs;
  vui::extent_t size{160, 120};

  // Names a chunk, and gives what a run says to draw from it.
  std::uint32_t add(std::uint64_t id, std::vector<vui::prim_t> prims)
  {
    storage.push_back(std::move(prims));
    chunks.push_back({id, storage.back()});
    return std::uint32_t(chunks.size());
  }
  // A run of the whole of a chunk, or of the list's own prims for chunk 0.
  vui::run_t &draw(std::uint32_t chunk, float x = 0, float y = 0)
  {
    vui::run_t run;
    run.count = std::uint32_t(chunk == 0 ? own.size() : chunks[chunk - 1].prims.size());
    run.x = x;
    run.y = y;
    run.chunk = chunk;
    runs.push_back(run);
    return runs.back();
  }
  [[nodiscard]] vui::display_list_t list() const
  {
    vui::display_list_t out;
    out.prims = own;
    out.chunks = chunks;
    out.runs = runs;
    out.background = white;
    out.logical = size;
    out.framebuffer = size;
    out.scale = 1;
    return out;
  }
  // The same drawing with every prim in the list's own array, as a renderer that keeps nothing is
  // given it.
  [[nodiscard]] listed_t whole() const
  {
    listed_t out;
    out.size = size;
    const auto from = list();
    for (auto run : runs)
    {
      const auto prims = vui::run_prims(from, run);
      run.first = std::uint32_t(out.own.size());
      run.chunk = 0;
      out.own.insert(out.own.end(), prims.begin(), prims.end());
      out.runs.push_back(run);
    }
    return out;
  }
};

bool same(const vui::prim_t &a, const vui::prim_t &b)
{
  return a.x == b.x && a.y == b.y;
}
} // namespace

TEST_CASE("prim store: a chunk is written once, and is where it was for as long as it is drawn")
{
  const auto a = new_id();
  const auto b = new_id();
  listed_t frame;
  frame.draw(frame.add(a, tagged(10, 1)));
  auto &part = frame.draw(frame.add(b, tagged(20, 2)));
  part.first = 5;
  part.count = 3;

  prim_store_t store;
  const auto first = store.plan(frame.list());
  CHECK(first.frame == 1);
  CHECK(first.fresh);
  CHECK(first.capacity >= 30);
  CHECK(first.sent == 30);
  REQUIRE(first.writes.size() == 2);
  REQUIRE(first.firsts.size() == 2);
  // A run is drawn from where its chunk was put, as far in as it says.
  CHECK(first.firsts[0] == first.writes[0].first);
  CHECK(first.firsts[1] == first.writes[1].first + 5);
  // The two ranges are apart.
  CHECK((first.writes[0].first + 10 <= first.writes[1].first || first.writes[1].first + 20 <= first.writes[0].first));

  // The same chunks again, in another order, with a third: only the third is written.
  const auto c = new_id();
  listed_t next;
  next.draw(next.add(b, tagged(20, 2)));
  next.draw(next.add(c, tagged(7, 3)));
  next.draw(next.add(a, tagged(10, 1)));
  const auto second = store.plan(next.list());
  CHECK(second.frame == 2);
  CHECK_FALSE(second.fresh);
  CHECK(second.capacity == first.capacity);
  CHECK(second.sent == 7);
  REQUIRE(second.writes.size() == 1);
  CHECK(second.firsts[0] == first.writes[1].first);
  CHECK(second.firsts[2] == first.writes[0].first);
  CHECK(second.firsts[1] == second.writes[0].first);

  // Nothing new: nothing written.
  const auto third = store.plan(next.list());
  CHECK(third.sent == 0);
  CHECK(third.writes.empty());
  CHECK(third.firsts == second.firsts);
}

TEST_CASE("prim store: the list's own prims, and chunks with no id, are written every time")
{
  listed_t frame;
  frame.own = tagged(12, 1);
  frame.draw(0);
  frame.draw(frame.add(0, tagged(5, 2)));
  prim_store_t store;
  for (int i = 0; i < 4; ++i)
  {
    const auto &plan = store.plan(frame.list());
    CHECK(plan.fresh == (i == 0));
    CHECK(plan.sent == 17);
    REQUIRE(plan.writes.size() == 2);
    CHECK(plan.firsts[0] == plan.writes[0].first);
    CHECK(plan.firsts[1] == plan.writes[1].first);
  }
}

TEST_CASE("prim store: a run that names prims the list does not have is not drawn")
{
  listed_t frame;
  frame.own = tagged(4, 1);
  const auto chunk = frame.add(new_id(), tagged(6, 2));
  frame.draw(0);
  frame.draw(chunk);
  frame.draw(chunk).count = 0;
  frame.draw(chunk).first = 1; // six from the second on: one too many
  frame.draw(chunk).chunk = chunk + 1; // no such chunk
  frame.draw(0).first = 4;             // past the end of the list's own
  auto &last = frame.draw(chunk);
  last.first = 5;
  last.count = 1;
  prim_store_t store;
  const auto &plan = store.plan(frame.list());
  REQUIRE(plan.firsts.size() == 7);
  CHECK(plan.firsts[0] != prim_store_t::not_drawn);
  CHECK(plan.firsts[1] != prim_store_t::not_drawn);
  CHECK(plan.firsts[2] == prim_store_t::not_drawn);
  CHECK(plan.firsts[3] == prim_store_t::not_drawn);
  CHECK(plan.firsts[4] == prim_store_t::not_drawn);
  CHECK(plan.firsts[5] == prim_store_t::not_drawn);
  CHECK(plan.firsts[6] == plan.firsts[1] + 5);

  // A list that draws nothing asks for nothing.
  listed_t empty;
  const auto &none = store.plan(empty.list());
  CHECK(none.writes.empty());
  CHECK(none.firsts.empty());
}

TEST_CASE("prim store: a range is given out again only once the frames that drew from it are finished")
{
  // 400 prims in a buffer of 1024: two fit, a third only in the place of the first.
  const auto frame_of = [](std::uint64_t id, float tag)
  {
    listed_t frame;
    frame.draw(frame.add(id, tagged(400, tag)));
    return frame;
  };
  SUBCASE("finished: the changed chunk goes where the one before last was")
  {
    prim_store_t store;
    const auto first = store.plan(frame_of(new_id(), 1).list(), 0);
    CHECK(first.capacity == 1024);
    const auto second = store.plan(frame_of(new_id(), 2).list(), 1);
    CHECK_FALSE(second.fresh);
    CHECK(second.firsts[0] != first.firsts[0]);
    // The first plan's frame is done, and nothing draws its chunk any more.
    const auto third = store.plan(frame_of(new_id(), 3).list(), 2);
    CHECK_FALSE(third.fresh);
    CHECK(third.capacity == 1024);
    CHECK(third.firsts[0] == first.firsts[0]);
  }
  SUBCASE("not finished: nothing is written over, and the buffer is replaced by a larger one")
  {
    prim_store_t store;
    const auto first = store.plan(frame_of(new_id(), 1).list(), 0);
    const auto second = store.plan(frame_of(new_id(), 2).list(), 0);
    CHECK_FALSE(second.fresh);
    CHECK(second.firsts[0] != first.firsts[0]);
    const auto third = store.plan(frame_of(new_id(), 3).list(), 0);
    CHECK(third.fresh);
    CHECK(third.capacity == 2048);
    CHECK(third.sent == 400);
  }
}

TEST_CASE("prim store: a list too large for the buffer gets a larger one, with all it draws written into it")
{
  const auto kept = new_id();
  listed_t few;
  few.draw(few.add(kept, tagged(100, 1)));
  prim_store_t store;
  const auto first = store.plan(few.list());
  CHECK(first.capacity == 1024);

  listed_t many;
  many.draw(many.add(kept, tagged(100, 1)));
  many.draw(many.add(new_id(), tagged(5000, 2)));
  const auto second = store.plan(many.list());
  CHECK(second.fresh);
  CHECK(second.capacity == 8192);
  // The chunk the old buffer held is written too: nothing is carried over.
  CHECK(second.sent == 5100);
  CHECK(second.writes.size() == 2);

  // And from then on it is kept, as before.
  const auto third = store.plan(many.list());
  CHECK_FALSE(third.fresh);
  CHECK(third.sent == 0);

  // A buffer that could not be made is forgotten, and the next plan starts again.
  store.forget();
  const auto fourth = store.plan(many.list());
  CHECK(fourth.fresh);
  CHECK(fourth.sent == 5100);
}

// Lists of chunks that come, change, go and come back, planned with the GPU up to three frames
// behind: against a buffer kept as a renderer keeps it, every run finds the prims it names, and
// no write lands under a run of a frame that has not finished.
TEST_CASE("prim store: whatever is drawn is in the buffer, and nothing is written under a frame not yet finished")
{
  std::mt19937 random(20261221);
  const auto below = [&](std::uint32_t n) { return std::uniform_int_distribution<std::uint32_t>(0, n - 1)(random); };
  struct live_t
  {
    std::uint64_t id = 0;
    std::vector<vui::prim_t> prims;
  };
  std::vector<live_t> live;
  float tag = 1;
  const auto make = [&]
  {
    const std::size_t size = below(10) == 0 ? 200 + below(900) : 1 + below(120);
    return live_t{new_id(), tagged(size, tag++)};
  };
  struct range_t
  {
    std::uint64_t frame = 0;
    std::uint32_t first = 0;
    std::uint32_t count = 0;
  };
  prim_store_t store;
  std::vector<vui::prim_t> buffer;
  std::vector<range_t> drawn;
  std::uint64_t completed = 0;
  std::size_t freshes = 0;
  std::size_t sent = 0;
  std::size_t shown = 0;
  std::size_t largest = 0;
  for (int step = 0; step < 600; ++step)
  {
    // Some chunks change, some go, some come.
    for (auto &chunk : live)
    {
      if (below(8) == 0)
        chunk = make();
    }
    if (!live.empty() && below(4) == 0)
      live.erase(live.begin() + below(std::uint32_t(live.size())));
    for (std::uint32_t n = below(4); n > 0 && live.size() < 40; --n)
      live.push_back(make());
    // Most are in view.
    listed_t frame;
    frame.own = tagged(below(40), tag++);
    if (!frame.own.empty())
      frame.draw(0);
    std::size_t needed = frame.own.size();
    for (const auto &chunk : live)
    {
      if (below(5) == 0)
        continue;
      const auto named = frame.add(chunk.id, chunk.prims);
      needed += chunk.prims.size();
      frame.draw(named);
      if (below(3) == 0)
      {
        auto &part = frame.draw(named);
        part.first = below(std::uint32_t(chunk.prims.size()));
        part.count = 1 + below(std::uint32_t(chunk.prims.size()) - part.first);
      }
    }
    largest = std::max(largest, needed);
    // The GPU is done with all but the last few frames.
    completed = std::max<std::uint64_t>(completed, store.frame() - std::min<std::uint64_t>(store.frame(), below(4)));
    const auto list = frame.list();
    const auto &plan = store.plan(list, completed);
    if (plan.fresh)
    {
      buffer.assign(plan.capacity, vui::prim_t{});
      drawn.clear();
      ++freshes;
    }
    REQUIRE(buffer.size() == plan.capacity);
    std::erase_if(drawn, [&](const range_t &range) { return range.frame <= completed; });
    for (const auto &write : plan.writes)
    {
      REQUIRE(std::size_t(write.first) + write.prims.size() <= buffer.size());
      for (const auto &range : drawn)
      {
        const bool apart = write.first + write.prims.size() <= range.first || range.first + range.count <= write.first;
        REQUIRE_MESSAGE(apart, "plan " << plan.frame << " writes " << write.first << "+" << write.prims.size() << " under plan " << range.frame << "'s " << range.first << "+" << range.count);
      }
      std::copy(write.prims.begin(), write.prims.end(), buffer.begin() + write.first);
    }
    REQUIRE(plan.firsts.size() == list.runs.size());
    for (std::size_t i = 0; i < list.runs.size(); ++i)
    {
      const auto wanted = vui::run_prims(list, list.runs[i]);
      REQUIRE(plan.firsts[i] != prim_store_t::not_drawn);
      REQUIRE(std::size_t(plan.firsts[i]) + wanted.size() <= buffer.size());
      bool found = true;
      for (std::size_t p = 0; p < wanted.size(); ++p)
        found = found && same(buffer[plan.firsts[i] + p], wanted[p]);
      REQUIRE_MESSAGE(found, "plan " << plan.frame << ", run " << i);
      drawn.push_back({plan.frame, plan.firsts[i], list.runs[i].count});
    }
    sent += plan.sent;
    shown += needed;
  }
  MESSAGE(freshes << " buffers, the last of " << buffer.size() << " prims for lists of up to " << largest << "; " << sent << " prims sent of " << shown << " drawn");
  // The buffer grew a few times and settled, and most of what was drawn was not sent again.
  CHECK(freshes < 20);
  CHECK(buffer.size() <= largest * 8);
  CHECK(sent < shown / 2);
}

// ---- the renderers

namespace
{
using image_t = vui::internal::offscreen_image_t;
using draw_t = std::function<std::optional<image_t>(std::span<const vui::display_list_t>, std::string &)>;
using rgba_t = std::array<int, 4>;

rgba_t pixel(const image_t &image, int x, int y)
{
  const auto *p = &image.rgba[(std::size_t(y) * image.extent.width + x) * 4];
  return {p[0], p[1], p[2], p[3]};
}

// `count` boxes four units square, eight to a row, six units apart.
std::vector<vui::prim_t> boxes(std::size_t count, vui::color_t color)
{
  std::vector<vui::prim_t> prims(count);
  for (std::size_t i = 0; i < count; ++i)
  {
    prims[i].x = float(i % 8) * 6;
    prims[i].y = float(i / 8) * 6;
    prims[i].width = 4;
    prims[i].height = 4;
    prims[i].fill = color;
  }
  return prims;
}

// Four frames of one window: chunks kept, moved, changed, dropped, and one too large for the buffer
// the first three were in.
std::vector<listed_t> frames()
{
  const auto a = new_id();
  const auto b = new_id();
  const auto d = new_id();
  // 3,000 dots, sixty to a row: more than the buffer the smaller frames made.
  std::vector<vui::prim_t> dots(3000);
  for (std::size_t i = 0; i < dots.size(); ++i)
  {
    dots[i].x = float(i % 60);
    dots[i].y = float(i / 60);
    dots[i].width = 0.75f;
    dots[i].height = 0.75f;
    dots[i].fill = grey;
  }
  std::vector<listed_t> out(4);
  {
    auto &frame = out[0];
    frame.own = boxes(2, black);
    frame.draw(frame.add(a, boxes(20, red)), 4, 4);
    frame.draw(frame.add(new_id(), boxes(12, green)), 70, 4);
    frame.draw(frame.add(new_id(), boxes(30, blue)), 4, 60);
    frame.draw(0, 120, 100);
  }
  {
    // The red ones moved, the green ones are yellow and more, the blue ones are gone.
    auto &frame = out[1];
    frame.own = boxes(1, black);
    frame.draw(frame.add(a, boxes(20, red)), 10, 8);
    frame.draw(frame.add(b, boxes(15, yellow)), 70, 4);
    frame.draw(0, 120, 100);
  }
  for (int i = 2; i < 4; ++i)
  {
    // The dots come, and some of the red ones are drawn a second time, cut.
    auto &frame = out[std::size_t(i)];
    frame.own = boxes(3, black);
    const auto reds = frame.add(a, boxes(20, red));
    frame.draw(reds, 10, 8);
    frame.draw(frame.add(b, boxes(15, yellow)), 80, 10);
    frame.draw(frame.add(d, dots), i == 2 ? 90.0f : 95.0f, i == 2 ? 60.0f : 62.0f);
    auto &again = frame.draw(reds, 4, 90);
    again.first = 5;
    again.count = 10;
    again.scale = i == 2 ? 1.0f : 1.5f;
    again.clip[0] = 0;
    again.clip[1] = 0;
    again.clip[2] = 40;
    again.clip[3] = 120;
    frame.draw(0, 120, 100);
  }
  return out;
}

// Every frame drawn after those before it, through one pipeline, is the frame drawn alone with all
// its prims sent: what a chunk kept from an earlier frame draws is what was sent then.
void check_renderer(const char *name, const draw_t &draw)
{
  const auto all = frames();
  std::vector<vui::display_list_t> lists;
  for (std::size_t i = 0; i < all.size(); ++i)
  {
    lists.push_back(all[i].list());
    std::string why;
    const auto kept = draw(lists, why);
    if (!kept)
    {
      MESSAGE("no " << std::string(name) << " here, skipped: " << why);
      return;
    }
    const auto whole = all[i].whole();
    const auto alone = whole.list();
    const auto sent = draw(std::span<const vui::display_list_t>(&alone, 1), why);
    REQUIRE(sent.has_value());
    REQUIRE(kept->rgba.size() == sent->rgba.size());
    std::size_t different = 0;
    for (std::size_t p = 0; p < kept->rgba.size(); ++p)
      different += kept->rgba[p] != sent->rgba[p];
    CAPTURE(i);
    CHECK(different == 0);
    if (i == 0)
    {
      MESSAGE(std::string(name) << " on " << kept->device);
      // And it drew: red at the first chunk's first box, blue at the third's, black at the list's own.
      CHECK(pixel(*kept, 6, 6) == rgba_t{255, 0, 0, 255});
      CHECK(pixel(*kept, 6, 62) == rgba_t{0, 0, 255, 255});
      CHECK(pixel(*kept, 122, 102) == rgba_t{0, 0, 0, 255});
      CHECK(pixel(*kept, 1, 1) == rgba_t{255, 255, 255, 255});
    }
    if (i == 1)
    {
      // The red ones moved with their run, and the blue are no longer drawn.
      CHECK(pixel(*kept, 12, 10) == rgba_t{255, 0, 0, 255});
      CHECK(pixel(*kept, 6, 62) == rgba_t{255, 255, 255, 255});
      CHECK(pixel(*kept, 72, 6) == rgba_t{255, 255, 0, 255});
    }
    if (i == 3)
      CHECK(pixel(*kept, 12, 10) == rgba_t{255, 0, 0, 255});
  }
}

std::optional<image_t> draw_with_gl(std::span<const vui::display_list_t> lists, std::string &why)
{
  vio::event_loop_t loop;
  std::optional<image_t> image;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, std::span<const vui::display_list_t> lists, std::optional<image_t> &image, std::string &why) -> vio::task_t<void>
               {
                 auto display = vui::display_t::open(loop);
                 if (display)
                 {
                   auto window = vui::window_t::create(*display, {.title = "gl offscreen", .size = {64, 64}, .visible = false});
                   if (window)
                     image = vui::internal::render_offscreen_gl(*window, lists, why);
                   else
                     why = window.error().msg;
                 }
                 else
                   why = display.error().msg;
                 loop.stop();
                 co_return;
               }(loop, lists, image, why));
  return image;
}
} // namespace

TEST_CASE("vulkan: frames drawn from kept chunks are the frames drawn with every prim sent")
{
  check_renderer("Vulkan", [](std::span<const vui::display_list_t> lists, std::string &why) { return vui::internal::render_offscreen_vulkan(lists, why); });
}

TEST_CASE("gl: frames drawn from kept chunks are the frames drawn with every prim sent")
{
  check_renderer("GL 4.1", draw_with_gl);
}

#if defined(_WIN32)
TEST_CASE("d3d11: frames drawn from kept chunks are the frames drawn with every prim sent")
{
  check_renderer("Direct3D 11", [](std::span<const vui::display_list_t> lists, std::string &why) { return vui::internal::render_offscreen_d3d11(lists, why); });
}

TEST_CASE("d3d12: frames drawn from kept chunks are the frames drawn with every prim sent")
{
  check_renderer("Direct3D 12", [](std::span<const vui::display_list_t> lists, std::string &why) { return vui::internal::render_offscreen_d3d12(lists, why); });
}
#endif

// ---- a window: what a frame sends

namespace
{
// 200 boxes that never change: a chunk of its own.
struct still_t
{
  vui::node_t view() const
  {
    std::vector<vui::node_t> rows;
    for (int row = 0; row < 10; ++row)
    {
      std::vector<vui::node_t> cells;
      for (int i = 0; i < 20; ++i)
        cells.push_back(vui::box_t{.size = {6, 6}, .color = (row + i) % 2 ? red : blue});
      rows.push_back(vui::row_t{.gap = 2, .children = std::move(cells)});
    }
    return vui::column_t{.gap = 2, .children = std::move(rows)};
  }
};

// A box that changes colour every few milliseconds, beside them.
struct blinking_t
{
  still_t still;
  int ticks = 0;

  vui::node_t view() const
  {
    return vui::column_t{.gap = 4, .children = {vui::box_t{.size = {40, 10}, .color = ticks % 2 ? green : yellow}, vui::mount(still)}};
  }

  vui::behaviour_t behave(vui::scope_t &scope)
  {
    while (co_await vio::sleep(scope.loop(), 4ms, scope.token()))
      ++ticks;
  }
};

struct sends_t
{
  std::string renderer;
  // Of each frame: the prims drawn, and those sent.
  std::vector<std::pair<std::size_t, std::size_t>> frames;
};

void check_window(vui::render_api_t api, std::string_view named)
{
  vio::event_loop_t loop;
  sends_t seen;
  run_gui_test(loop,
               [](vio::event_loop_t &loop, sends_t &seen, vui::render_api_t api) -> vio::task_t<void>
               {
                 auto display = vui::display_t::open(loop);
                 REQUIRE(display.has_value());
                 {
                   auto window = vui::window_t::create(*display, {.size = {320, 240}});
                   REQUIRE(window.has_value());
                   blinking_t root;
                   vui::run_config_t config;
                   config.api = api;
                   config.on_renderer = [&seen](std::string_view what) { seen.renderer = what; };
                   config.on_stats = [&seen](const vui::frame_stats_t &stats) { seen.frames.emplace_back(stats.prims, stats.sent); };
                   auto running = vui::run(*window, root, std::move(config));
                   for (int i = 0; i < 300 && seen.frames.size() < 12 && !seen.renderer.starts_with("none"); ++i)
                     (void)co_await vio::sleep(loop, 10ms);
                   window->close();
                   co_await std::move(running);
                 }
                 loop.stop();
               }(loop, seen, api));
  if (!seen.renderer.starts_with(named))
  {
    MESSAGE("no " << named << " renderer here, skipped: " << seen.renderer);
    return;
  }
  REQUIRE(seen.frames.size() >= 12);
  // The first frame sends all it draws. Every frame draws the 200 boxes, and after the first few
  // none sends them: only the chunk the blinking box is in.
  CHECK(seen.frames[0].first >= 201);
  CHECK(seen.frames[0].second == seen.frames[0].first);
  std::size_t most = 0;
  for (std::size_t i = 4; i < seen.frames.size(); ++i)
  {
    CHECK(seen.frames[i].first >= 201);
    most = std::max(most, seen.frames[i].second);
  }
  MESSAGE(seen.renderer << ": " << seen.frames[0].second << " prims sent for the first frame, at most " << most << " for a later one, of " << seen.frames.back().first << " drawn");
  CHECK(most <= 8);
}
} // namespace

TEST_CASE("vulkan: a window's frame sends the chunks that changed, not the ones it only draws again")
{
  check_window(vui::render_api_t::vulkan, "vulkan");
}

TEST_CASE("gl: a window's frame sends the chunks that changed, not the ones it only draws again")
{
  check_window(vui::render_api_t::gl, "gl");
}

#if defined(_WIN32)
TEST_CASE("d3d11: a window's frame sends the chunks that changed, not the ones it only draws again")
{
  check_window(vui::render_api_t::d3d11, "d3d11");
}

TEST_CASE("d3d12: a window's frame sends the chunks that changed, not the ones it only draws again")
{
  check_window(vui::render_api_t::d3d12, "d3d12");
}
#endif
