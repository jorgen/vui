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

#include "vui/ui/ui.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <vio/event_loop.h>

#if defined(_MSC_VER) && !defined(__clang__) && (defined(_M_X64) || defined(_M_IX86))
#include <xmmintrin.h>
#endif

#include "ui_dock.h"
#include "ui_renderer.h"
#include "ui_text.h"
#include "vui/context.h"

namespace vui
{
namespace internal
{
using namespace detail;

// How many input sources name formats they take from a drag (G102): while none does, no frame looks
// for them (G119).
std::atomic<std::size_t> &formats_named() noexcept
{
  static std::atomic<std::size_t> named{0};
  return named;
}

namespace
{
// What a test has set to be told of a fault in what the runtime keeps (set_walk_check).
walk_fault_t &walk_fault();
} // namespace

// One laid-out piece of a component's own output: a primitive in the component's coordinates, or a
// mounted child placed at an offset. `box` is set on the primitive that draws a box, which is what
// hit testing reports; a shadow's primitive has none. A clipping box brackets its children with two
// markers that draw nothing: `clip` 1 opens a clip to the prim's rectangle, -1 closes it (G50).
// `texture` is set on a texture prim and names the node it draws (G107); like `box` it points into
// the slot's output, which lives as long as its entries do.
struct entry_t
{
  prim_t prim;
  slot_t *child = nullptr;
  const box_t *box = nullptr;
  const texture_t *texture = nullptr;
  float x = 0;
  float y = 0;
  int ordinal = 0;
  std::int8_t clip = 0;
  // A box a press can be aimed at: it has an input source or a handler.
  bool target = false;
};

// Ask for the memory at `at` before it is read. A slot's entries name its children in the order
// they are drawn, which is not the order they are in memory, so a pass over 100,000 of them is a
// wait for memory at each; asked for some entries ahead, the waits run into one another.
inline void fetch_ahead(const void *at) noexcept
{
#if defined(__GNUC__) || defined(__clang__)
  __builtin_prefetch(at);
#elif defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
  _mm_prefetch(static_cast<const char *>(at), _MM_HINT_T0);
#else
  (void)at;
#endif
}

// To the nearest whole number, halves away from zero, as std::lround gives it and several times
// as fast: a box's place in the window is four of these, and there may be a hundred thousand
// boxes. The sum is exact in a double for any float a whole number can hold.
[[nodiscard]] inline int round_away(float v) noexcept
{
  return v >= 0 ? int(double(v) + 0.5) : -int(0.5 - double(v));
}

// A clip rectangle, left, top, right and bottom.
using clip_rect_t = std::array<float, 4>;
constexpr clip_rect_t no_clip{-run_t::clip_none, -run_t::clip_none, run_t::clip_none, run_t::clip_none};

clip_rect_t intersect(const clip_rect_t &a, const clip_rect_t &b) noexcept
{
  return {std::max(a[0], b[0]), std::max(a[1], b[1]), std::min(a[2], b[2]), std::min(a[3], b[3])};
}

bool empty(const clip_rect_t &r) noexcept
{
  return r[2] <= r[0] || r[3] <= r[1];
}

// The box around both. One whose right is left of its left, or whose bottom is above its top, is
// no box.
void join(clip_rect_t &box, const clip_rect_t &more) noexcept
{
  if (more[2] < more[0] || more[3] < more[1])
    return;
  if (box[2] < box[0] || box[3] < box[1])
    box = more;
  else
    box = {std::min(box[0], more[0]), std::min(box[1], more[1]), std::max(box[2], more[2]), std::max(box[3], more[3])};
}

// What a subtree draws on (G116): inside `box` grown by `reach`, and inside `bound`. `box` and
// `bound` are in the subtree's own units, and are as many times as large in the window as the run
// it is drawn in. `reach` is how far past the box it draws on each side at any scale, in the
// window's units: a glyph keeps its size in pixels in a scaled run (G45), and every edge is
// antialiased over a pixel. Left, top, right and bottom. `bound` is the clipping box around it,
// which nothing draws past however far it reaches; kept apart from the box, as whether something
// outside its clip reaches into it depends on the scale. Where it is not exact it is larger than
// what is drawn, never smaller.
struct ink_t
{
  clip_rect_t box{0, 0, -1, -1};
  std::array<float, 4> reach{0, 0, 0, 0};
  clip_rect_t bound = no_clip;
  friend bool operator==(const ink_t &, const ink_t &) = default;

  [[nodiscard]] bool none() const noexcept
  {
    return box[2] < box[0] || box[3] < box[1];
  }
  // Inside a clipping box as well.
  void cut(const clip_rect_t &clip) noexcept
  {
    if (none())
      return;
    bound = intersect(bound, clip);
    if (empty(bound))
      *this = {};
  }
  // The box brought inside the bound, so that the two say where it draws under a wider bound too.
  // A side that is outside the bound goes to the bound's nearest side: what reaches in from
  // there is still within `reach` of it.
  void settle() noexcept
  {
    if (none() || bound == no_clip)
      return;
    box = {std::clamp(box[0], bound[0], bound[2]), std::clamp(box[1], bound[1], bound[3]), std::clamp(box[2], bound[0], bound[2]), std::clamp(box[3], bound[1], bound[3])};
  }
  // And what `more` draws on. Under one bound the boxes are joined as they are, and a page of
  // rows that a clipping box cuts away is known to draw nothing; under two, each is settled in its
  // own and the bound is the one around both.
  void add(const ink_t &more) noexcept
  {
    if (more.none())
      return;
    if (none())
    {
      *this = more;
      return;
    }
    if (bound != more.bound)
    {
      ink_t other = more;
      settle();
      other.settle();
      if (bound == no_clip || other.bound == no_clip)
        bound = no_clip;
      else
        bound = {std::min(bound[0], other.bound[0]), std::min(bound[1], other.bound[1]), std::max(bound[2], other.bound[2]), std::max(bound[3], other.bound[3])};
      join(box, other.box);
    }
    else
      join(box, more.box);
    for (std::size_t i = 0; i < 4; ++i)
      reach[i] = std::max(reach[i], more.reach[i]);
  }
  // As it is in what draws it at (x, y), `s` times its size: settled, and with no bound of its
  // own, as what it is added to has another.
  [[nodiscard]] ink_t in(float x, float y, float s) const noexcept
  {
    ink_t out = *this;
    out.settle();
    out.bound = no_clip;
    if (!out.none())
      out.box = {x + out.box[0] * s, y + out.box[1] * s, x + out.box[2] * s, y + out.box[3] * s};
    return out;
  }
  // Where that is in the window, drawn at (x, y) and `s` times its size: empty for nothing.
  [[nodiscard]] clip_rect_t placed(float x, float y, float s) const noexcept
  {
    if (none())
      return {0, 0, 0, 0};
    const clip_rect_t at{x + box[0] * s - reach[0], y + box[1] * s - reach[1], x + box[2] * s + reach[2], y + box[3] * s + reach[3]};
    if (bound == no_clip)
      return at;
    return intersect(at, {x + bound[0] * s, y + bound[1] * s, x + bound[2] * s, y + bound[3] * s});
  }
};

// What there is of a subtree, or of a run of a slot's entries, for emit to decide by without
// looking inside: what it draws on; the box around the lazy children in it (G112), which are kept
// while they are near the view though nothing of them is drawn; and whether a popup is mounted in
// it, which is drawn wherever it fits.
struct drawn_t
{
  ink_t ink;
  clip_rect_t lazy{0, 0, -1, -1};
  // The box around what a press can be aimed at in it (G117), cut to the clips around each: what
  // is under a point is looked for only where that can be. The lazy children are not in it, whose
  // boxes `lazy` is around.
  clip_rect_t press{0, 0, -1, -1};
  bool popups = false;
  friend bool operator==(const drawn_t &, const drawn_t &) = default;
};

// A chunk is the flattened output of a subtree too small to keep apart (G29): its own primitives
// and its inlined descendants', in its own coordinates, cut into segments wherever a descendant
// large enough to hold a chunk of its own sits in painter's order.
struct segment_t
{
  std::uint32_t begin = 0;
  std::uint32_t end = 0;
  slot_t *child = nullptr;
  float x = 0;
  float y = 0;
  // In the holder's coordinates.
  clip_rect_t clip = no_clip;
  // For a segment of one texture prim, one more than the index in the page's textures (G107).
  std::uint32_t texture = 0;
  friend bool operator==(const segment_t &, const segment_t &) = default;
};

// A chunk is kept in pages (G116): each the prims and segments of some of the holder's entries,
// one after another in painter's order, of about run_config_t::chunk_page prims and child chunks.
// What changes below a holder is flattened again a page at a time, and a page is what a renderer
// that keeps chunks is sent (G114).
struct page_t
{
  // The holder's entries it is made from: [first, last).
  std::uint32_t first = 0;
  std::uint32_t last = 0;
  std::vector<prim_t> prims;
  // `begin` and `end` count in `prims`.
  std::vector<segment_t> segments;
  // What the page's texture prims show. Copies, so a page owns what it draws.
  std::vector<native_texture_t> textures;
  // What it was flattened from besides the holder's own prims, in the order of the entries: each
  // child, where it was and how its mount had it drawn, whether it held a chunk of its own and
  // what it added to `prims` and `textures`; and each clip opened or closed, an opened one's
  // rectangle next in `opened`.
  struct part_t
  {
    const slot_t *child = nullptr;
    float x = 0;
    float y = 0;
    std::uint32_t prims = 0;
    std::uint16_t textures = 0;
    bool holder = false;
    std::int8_t clip = 0;
    // What its mount said of how it is drawn here, which a view may change without anything
    // changing in the child: its scale, whether it is a popup, and the size stated for a lazy
    // one, which for any other is none.
    float scale = 1;
    bool popup = false;
    extent_t lazy_size{-1, -1};
  };
  std::vector<part_t> parts;
  std::vector<clip_rect_t> opened;
  // The clips open where it begins, innermost last.
  std::vector<clip_rect_t> clips{no_clip};
  // What its entries draw on, in the holder's units.
  drawn_t drawn;
  // The emit in which something below a child of it had changed: where the page is not drawn,
  // the chunks on the way to that are told they are stale.
  std::uint64_t stale = 0;
  // What its entries count for (weight()), and the emit it was last compared with them in.
  std::size_t filled = 0;
  std::uint64_t compared = 0;
  // Which of the holder's own prims in it a press can be aimed at, by their place in `prims`:
  // `drawn` says where those are, and is found again when they are others (G117).
  std::vector<std::uint32_t> aimed;
  // Whether `prims` and `segments` are what its entries flatten to. One that is not is flattened
  // when it is next drawn.
  bool valid = false;
  // What names these prims to a renderer that keeps chunks (G114): another each time they are
  // flattened to something else, and never one that any page in the process has had.
  std::uint64_t id = 0;
  // Its place among the chunks of the display list being made, one more than its index, and which
  // emit that was.
  std::uint32_t listed = 0;
  std::uint64_t listed_in = 0;
};

struct chunk_t
{
  std::vector<page_t> pages;
  // Whether the pages have been brought up to the holder's entries since it last changed unseen.
  bool valid = false;
  // How many entries the holder had when the pages were cut: with as many, each keeps its entries.
  std::size_t cut_for = std::size_t(-1);
  // What all the pages count for.
  std::size_t all = 0;
};

// What the framework keeps for one mounted component.
struct alignas(64) slot_t
{
  // First and together, what the slot that mounts it reads of it: as that lays its own output
  // out, brings its pages up to date, draws and looks for what a press can be aimed at, which it
  // does for each of what may be a hundred thousand children. These are the first cache line and
  // most of the second, and the rest of the slot is not touched for it.

  // Its mount's scale (mount_t::scale): a scaled slot always holds its own chunk.
  float scale = 1;
  // A popup (mount_t::popup): it holds its own chunk too, which is drawn after everything else.
  bool popup = false;
  // A lazy mount (mount_t::lazy_size, G112): its view runs and it is laid out from emit, and only
  // while it is in view or near it, and it always holds its own chunk.
  bool lazy = false;
  // Whether it holds a chunk of its own (decide_holder).
  bool holder = false;
  // It or something below it changed since the last frame, so its layout, entries and chunk are
  // stale. Set from a view that ran, on it and on what mounts it, up to the root; never re-runs
  // this slot's own view.
  bool subtree_dirty = false;
  // It or something below it changed since its input sources' boxes were last placed
  // (update_bounds, G117). As subtree_dirty, but kept until that has looked at it, which it does
  // not while the slot is out of the window. Set by unplace(), which tells the slot that mounts it.
  bool unplaced = true;
  // `placed` is where it is in the window, and it and all that mount it were in the window when
  // that was looked at: what it shows of input sources is shown.
  bool placed_valid = false;
  // Its entries were made anew since its boxes were last placed: every one of them is looked at.
  // Otherwise only the children in `below` are, if `told` of any.
  bool relaid = true;
  bool told = false;
  extent_t lazy_size;
  extent_t size;
  // Boxes in this subtree a press can be aimed at; a subtree with none is skipped by hit testing.
  std::uint32_t targets = 0;
  std::size_t subtree_prims = 0;
  // What the subtree draws on, in its own units, as of its layout (G116).
  drawn_t drawn;

  // Next, in a cache line of their own, what placing its input sources' boxes reads and writes
  // beside the above (update_bounds, G117): for a slot that moved that is every frame, and there
  // may be a hundred thousand of them.
  // Where it was drawn when they were last placed, and the clip around it, in the window's units.
  struct placed_t
  {
    float x = 0;
    float y = 0;
    float s = 1;
    clip_rect_t clip = no_clip;
    friend bool operator==(const placed_t &, const placed_t &) = default;
  };
  alignas(64) placed_t placed;
  // How many mounts name it, in all the views as they last ran (see `parent`).
  std::uint32_t refs = 0;
  // Counted anew each time its boxes are placed, and told to each input source they show
  // (input_source_t::_listing): one that has another count is not shown by this slot any more.
  std::uint64_t listing = 0;
  // What its output is laid out as: its own prims and the children it mounts, in the order drawn.
  std::vector<entry_t> entries;

  // As `listing`, for the backdrop of a popup, the box that reports to its dismiss.
  std::uint64_t backdrop = 0;
  // Of a popup: the last time boxes were placed that it was shown (runtime_t::_bounds_pass).
  std::uint64_t popup_shown = 0;
  // The children that changed, or have something below them that did, since its boxes were last
  // placed; each with where its entry was when it was put here (unplace()).
  std::vector<std::pair<slot_t *, std::uint32_t>> below;

  // A list item's ownership, released last: after the scope, whose behaviours hold the component.
  std::shared_ptr<void> keep;
  void *component = nullptr;
  node_t (*view)(const void *) = nullptr;
  behaviour_t (*behave)(void *, scope_t &) = nullptr;
  std::unique_ptr<scope_t> scope;
  node_t output;
  const input_source_t *dismiss = nullptr;
  // For a lazy mount: `shown` is whether `output` is what its view made; it is nothing before the
  // child first comes into view and after it has left. `in_view` is what its view was last told
  // is in view, and `seen` the frame emit last found it in view or near.
  void (*set_in_view)(void *, const rect_t &) = nullptr;
  bool shown = false;
  rect_t in_view;
  std::uint64_t seen = 0;
  // The mounts in `output`, found when the view ran.
  std::vector<const mount_t *> mounts;
  // Its view must run again.
  bool dirty = true;
  // In the list of views to run (G115), and the build its view last ran in: a view runs once in
  // a build, so one that invalidates itself as it runs, to be shown again as time goes, has its
  // next turn in the next frame.
  bool queued = false;
  std::uint64_t built = 0;
  // The run of a view that last took it up (take()), for that view to know what it still mounts.
  std::uint64_t taken = 0;
  // What mounts it: the slot whose view does, and the first that did if more than one does. None
  // for the root, and for a slot nothing mounts. `refs` is how many mounts name it, in all the
  // views as they last ran, and `children` the slots of `mounts`, one for one.
  slot_t *parent = nullptr;
  std::vector<slot_t *> children;
  // Some of what its view mounts went to another window (adopt), and those of `children` are
  // null until the next build finds or makes their slots again, without running the view.
  bool remount = false;
  // Leaving the tree, and how many of the mounts that name it are in slots that are (leave()).
  bool leaving = false;
  std::uint32_t gone = 0;
  // In the list of lazy slots that are shown.
  bool listed = false;
  // Its entries are what its output and what it mounts make of `want`.
  bool laid_out = false;

  // What it was last laid out to fill, -1 where nothing was given (G42).
  extent_t want{-1, -1};
  // What it has been asked to fill and the size it came to each time (G117), for as long as that
  // holds: until its view runs or something below it comes to another size. The one for nothing
  // given is what a flex parent measures it by. `asked` is the layout pass it was last asked in.
  struct answer_t
  {
    extent_t want;
    extent_t size;
    std::uint64_t asked = 0;
  };
  std::array<answer_t, 4> answers;
  std::uint8_t answer_count = 0;
  // The pass from which all it answers was found, and the pass in which an answer its parent may
  // still count on had to go for want of room.
  std::uint64_t since = 0;
  std::uint64_t lost_in = 0;
  // Its output is not the one its entries were made from: its view ran, or what it mounts is other
  // slots.
  bool stale = true;
  // Its entries were made anew since its pages were last brought up to them.
  bool remade = true;
  // In `changed` of the slot that mounts it, which is its children that changed this frame or have
  // something below them that did: what a slot that keeps its entries looks at, and nothing else.
  bool noted = false;
  std::vector<slot_t *> changed;
  // Where its entry is among those of the slot that mounts it.
  std::uint32_t entry_at = 0;
  // The layout pass it was last brought up to date in (prepare()).
  std::uint64_t done_in = 0;
  chunk_t chunk;
  // Where its corner was when every box was last listed (all()), at what scale, and the stamp of
  // that list (runtime_t::placed): a box with no size has no bounds to ask.
  float corner_x = 0;
  float corner_y = 0;
  float corner_scale = 1;
  std::uint64_t corner_in = 0;
};

// Nothing of its layout stands: it is laid out as if for the first time.
inline void unlay(slot_t &slot) noexcept
{
  slot.laid_out = false;
  slot.stale = true;
  slot.answer_count = 0;
  slot.placed_valid = false;
  slot.listing = 0;
  slot.backdrop = 0;
  slot.relaid = true;
  slot.told = false;
  slot.below.clear();
}

// Where a press is aimed. A box with a source is that source wherever it moves; a box with only an
// on_press handler is its place in its component's output, which survives a rebuild of the same
// shape.
struct target_t
{
  const input_source_t *source = nullptr;
  slot_t *slot = nullptr;
  int ordinal = -1;

  [[nodiscard]] bool empty() const noexcept
  {
    return source == nullptr && slot == nullptr;
  }
  friend bool operator==(const target_t &, const target_t &) = default;
};

namespace
{
prim_t box_prim(const box_t &box, float x, float y, extent_t size)
{
  prim_t prim;
  prim.x = x;
  prim.y = y;
  prim.width = float(size.width);
  prim.height = float(size.height);
  for (auto &radius : prim.radii)
    radius = box.radius;
  prim.fill = box.color;
  prim.border_color = box.border_color;
  prim.border_width = box.border_width;
  return prim;
}

bool has_shadow(const box_t &box) noexcept
{
  return box.shadow.color.a > 0 && (box.shadow.blur > 0 || box.shadow.x != 0 || box.shadow.y != 0);
}

prim_t shadow_prim(const box_t &box, float x, float y, extent_t size)
{
  prim_t prim = box_prim(box, x, y, size);
  prim.x += box.shadow.x;
  prim.y += box.shadow.y;
  prim.fill = box.shadow.color;
  prim.border_color = {0, 0, 0, 0};
  prim.border_width = 0;
  prim.blur = box.shadow.blur;
  return prim;
}

// Move a prim by (dx, dy). A segment's and an area's far ends are positions too. Every prim moves
// by the same additions, so two areas that share an x still share it bit for bit after any move.
void move_prim(prim_t &prim, float dx, float dy) noexcept
{
  prim.x += dx;
  prim.y += dy;
  if (prim.kind == prim_kind_t::segment)
  {
    prim.radii[0] += dx;
    prim.radii[1] += dy;
  }
  else if (prim.kind == prim_kind_t::area)
  {
    prim.radii[0] += dx;
    prim.radii[1] += dy;
    prim.radii[2] += dy;
  }
}

// The prim of a texture node placed at (x, y) (G107).
prim_t texture_prim(const texture_t &texture, float x, float y) noexcept
{
  prim_t prim;
  prim.kind = prim_kind_t::texture;
  prim.x = x;
  prim.y = y;
  prim.width = float(texture.size.width);
  prim.height = float(texture.size.height);
  prim.radii[0] = texture.source.x;
  prim.radii[1] = texture.source.y;
  prim.radii[2] = texture.source.width;
  prim.radii[3] = texture.source.height;
  prim.border_width = texture.radius;
  prim.fill = {1, 1, 1, texture.opacity};
  prim.border_color = {float(texture.texture.alpha), texture.texture.encoded ? 1.0f : 0.0f, 0, 0};
  return prim;
}

// M4 decimation for a line whose x never decreases: per pixel column the first, lowest, highest
// and last point, in their original order. Empty when x does decrease somewhere, which M4 cannot
// keep the look of.
std::vector<vec2_t> decimate_m4(const std::vector<vec2_t> &points, float scale)
{
  std::vector<vec2_t> out;
  const std::size_t n = points.size();
  std::size_t i = 0;
  while (i < n)
  {
    const float column = std::floor(points[i].x * scale);
    std::size_t first = i;
    std::size_t low = i;
    std::size_t high = i;
    std::size_t last = i;
    for (++i; i < n; ++i)
    {
      if (points[i].x < points[i - 1].x)
        return {};
      if (std::floor(points[i].x * scale) != column)
        break;
      if (points[i].y < points[low].y)
        low = i;
      if (points[i].y > points[high].y)
        high = i;
      last = i;
    }
    const std::size_t picks[4] = {first, std::min(low, high), std::max(low, high), last};
    for (std::size_t k = 0; k < 4; ++k)
    {
      if (k == 0 || picks[k] != picks[k - 1])
        out.push_back(points[picks[k]]);
    }
  }
  return out;
}

// The nodes inside a container, or null.
const std::vector<node_t> *children_of(const node_t &node) noexcept
{
  if (const auto *row = std::get_if<row_t>(&node))
    return &row->children;
  if (const auto *column = std::get_if<column_t>(&node))
    return &column->children;
  if (const auto *grid = std::get_if<grid_t>(&node))
    return &grid->children;
  if (const auto *box = std::get_if<box_t>(&node))
    return &box->children;
  if (const auto *at = std::get_if<at_t>(&node))
    return &at->children;
  return nullptr;
}

// Where a child of `size` starts in `room`, by alignment. Baseline is resolved by the row itself. A
// centred child is snapped to the nearest pixel rather than floored to a whole unit: at 1.5x a unit
// is a pixel and a half, and flooring left a centred label visibly off (G41).
float aligned(align_t align, int room, int size, float scale) noexcept
{
  switch (align)
  {
  case align_t::center:
    return std::round(float(room - size) * 0.5f * scale) / scale;
  case align_t::end:
    return float(room - size);
  default:
    return 0;
  }
}
} // namespace

// A line through `points`, offset by (x, y), as segment prims (G44). The join plane at each inner
// point goes through it, square to the sum of the two directions -- the mitre line. Both segments
// meeting there carry the same normal, so they split the joint's pixels exactly. Sharper than the
// mitre limit, or where the line doubles back, the joint is round instead: a zero normal, and the
// two segments' round ends overlap there. Polylines and a canvas's curly lines both draw this way.
void append_line_segments(std::span<const vec2_t> points, float x, float y, float width, color_t color, std::vector<prim_t> &out)
{
  constexpr float mitre_limit = 4;
  std::vector<vec2_t> joins(points.size());
  for (std::size_t i = 1; i + 1 < points.size(); ++i)
  {
    const vec2_t d0{points[i].x - points[i - 1].x, points[i].y - points[i - 1].y};
    const vec2_t d1{points[i + 1].x - points[i].x, points[i + 1].y - points[i].y};
    const float l0 = std::hypot(d0.x, d0.y);
    const float l1 = std::hypot(d1.x, d1.y);
    if (l0 <= 0 || l1 <= 0)
      continue;
    const vec2_t sum{d0.x / l0 + d1.x / l1, d0.y / l0 + d1.y / l1};
    const float length = std::hypot(sum.x, sum.y);
    // length / 2 is the cosine of half the turn, and the mitre is 1 / that times the width.
    if (length * 0.5f < 1.0f / mitre_limit)
      continue;
    joins[i] = {sum.x / length, sum.y / length};
  }
  for (std::size_t i = 1; i < points.size(); ++i)
  {
    prim_t prim;
    prim.kind = prim_kind_t::segment;
    prim.x = x + points[i - 1].x;
    prim.y = y + points[i - 1].y;
    prim.radii[0] = x + points[i].x;
    prim.radii[1] = y + points[i].y;
    prim.radii[2] = joins[i - 1].x;
    prim.radii[3] = joins[i - 1].y;
    prim.border_color = {joins[i].x, joins[i].y, 0, 0};
    prim.border_width = width;
    prim.fill = color;
    out.push_back(prim);
  }
}

class runtime_t
{
public:
  runtime_t(window_t &window, run_config_t config)
    : _window(window)
    , _loop(window.impl()->display.loop)
    , _config(std::move(config))
    , _beat(*_loop, [this] { beat(); })
    , _finish(*_loop,
              [this]
              {
                if (auto handle = std::exchange(_drained_waiter, {}))
                  handle.resume();
              })
  {
  }
  runtime_t(const runtime_t &) = delete;
  runtime_t &operator=(const runtime_t &) = delete;

  // Kept from construction: a behaviour woken by its own timer after the window closed, before
  // the frame loop has noticed, still asks for the loop, and the closed window no longer has it.
  [[nodiscard]] vio::event_loop_t &loop() const noexcept
  {
    return *_loop;
  }

  [[nodiscard]] window_t &window() const noexcept
  {
    return _window;
  }
  [[nodiscard]] extent_t viewport() const noexcept
  {
    return _logical;
  }
  [[nodiscard]] float scale() const noexcept
  {
    return _scale;
  }
  frame_stats_t &stats() noexcept
  {
    return _stats;
  }
  // Whether the display list leaves its prims in their chunks, for a renderer that keeps them
  // (G114). From the next frame on. Told whenever another renderer is to draw, and that one has
  // drawn nothing yet (G118).
  void keep_chunks(bool keep) noexcept
  {
    _keep_chunks = keep;
    _redraw = true;
  }

  [[nodiscard]] const run_config_t &config() const noexcept
  {
    return _config;
  }

  // ---- resumption: everything the toolkit resumes, it resumes here, from the loop's deferred
  // queue, so nothing it wakes runs on the stack of whatever recorded the event.
  void ready(waiter_t &waiter) noexcept
  {
    _ready.push_back(waiter);
    schedule();
  }
  void bury(std::coroutine_handle<> frame) noexcept
  {
    _dead.push_back(frame);
    schedule();
  }
  void schedule() noexcept
  {
    _beat.schedule();
  }

  void beat()
  {
    for (;;)
    {
      if (auto *waiter = _ready.pop_front())
      {
        waiter->handle.resume();
        continue;
      }
      if (!_dead.empty())
      {
        for (auto frame : std::exchange(_dead, {}))
          frame.destroy();
        reap();
        continue;
      }
      break;
    }
    // A behaviour that just heard a drag may have answered it: told now, not at the next frame,
    // since the window system asks again only every so often and a drop takes the last answer (G95).
    if (_drop_target)
      report_drop_answer();
  }

  // Everything still waiting to be resumed or freed here, now: the runtime's last act. With panels
  // moving between windows (G111) a behaviour that lives on in another runtime may have been woken
  // through this one, and must not be left in a list that is about to go.
  void flush()
  {
    while (!_ready.empty() || !_dead.empty())
      beat();
  }

  // ---- invalidation
  void invalidate(slot_t &slot) noexcept
  {
    slot.dirty = true;
    queue(slot);
    wake_frame();
  }
  void wake_frame() noexcept
  {
    _changed = true;
    if (_change_waiter.handle && !_change_waiter.list)
      ready(_change_waiter);
  }

  struct change_awaitable_t
  {
    runtime_t &runtime;
    [[nodiscard]] bool await_ready() const noexcept
    {
      return runtime._changed;
    }
    void await_suspend(std::coroutine_handle<> handle) noexcept
    {
      runtime._change_waiter.handle = handle;
    }
    void await_resume() const noexcept
    {
      runtime._change_waiter.handle = {};
    }
  };
  [[nodiscard]] change_awaitable_t changed() noexcept
  {
    return {*this};
  }

  // ---- the frame step: views that are dirty, layout and entries of the subtrees they are in, the
  // pages those fall in; then the display list, and where the input sources are in what moved or
  // changed (G117). Nothing lists every box unless something asks for them all.
  void step(const frame_t &frame)
  {
    using clock = std::chrono::steady_clock;
    const auto started = clock::now();
    _stats = {};
    _stats.interval = _last_frame.time_since_epoch().count() ? started - _last_frame : clock::duration{};
    _last_frame = started;
    _changed = false;
    // Before the window's size is taken: by the boxes as the last frame left them.
    const auto owners = tracked_owners();
    // The renderer has drawn the previous list, so what it uploaded is no longer new.
    _text.clear_dirty();
    if (set_units(frame))
    {
      // Text is rasterized at its size in pixels, so a new scale lays everything out again.
      _text.set_scale(_scale);
      for (auto &[component, slot] : _slots)
        unlay(*slot);
    }
    if (!_root)
    {
      _root = make_slot(_root_mount);
      queue(*_root);
    }
    check_walk(walk_at_t::start);
    build();
    // A view that waited on one that left, and is mounted from elsewhere too, runs now.
    while (leave(owners))
      build();
    check_walk(walk_at_t::built);
    // The entries name boxes of views that have run since: nothing is where it was until the
    // frame is laid out.
    forget_boxes();
    _stats.views = clock::now() - started;

    const auto laying = clock::now();
    _measured.clear();
    _text.begin_layout();
    ++_pass;
    lay_out(*_root, _logical);
    if (_text.take_reset())
    {
      // The atlas filled and was emptied part way through: whatever was laid out before that names
      // rectangles that are gone. Once more, from an empty atlas (G39).
      for (auto &[component, slot] : _slots)
      {
        mark(*slot);
        slot->stale = true;
      }
      _measured.clear();
      ++_pass;
      lay_out(*_root, _logical);
    }
    const auto emitting = clock::now();
    _stats.layout = emitting - laying;
    ++_frame;
    _late_views = {};
    _late_layout = {};
    emit_all();
    if (_text.take_reset())
    {
      // A lazy child laid out on the way (G112) filled the atlas, and it was emptied: everything
      // once more, as above. The views that ran on the way do not run again.
      for (auto &[component, slot] : _slots)
      {
        mark(*slot);
        slot->stale = true;
      }
      _measured.clear();
      ++_pass;
      lay_out(*_root, _logical);
      emit_all();
    }
    sweep_lazy();
    check_walk(walk_at_t::emitted);
    for (auto *slot : std::exchange(_touched, {}))
    {
      slot->subtree_dirty = false;
      slot->noted = false;
      slot->changed.clear();
    }
    // What emit ran of views and layout is counted as that.
    _stats.views += _late_views;
    _stats.layout += _late_layout;

    for (auto &popup : _popups)
    {
      // Under the popup and over everything else is the whole window, reporting to its dismiss.
      if (popup.slot->dismiss)
        popup.backdrop.events = *popup.slot->dismiss;
      const float right = popup.x + float(popup.slot->size.width) * popup.s;
      const float bottom = popup.y + float(popup.slot->size.height) * popup.s;
      const int x = int(std::floor(popup.x));
      const int y = int(std::floor(popup.y));
      _popup_rects.push_back(rect_t{x, y, int(std::ceil(right)) - x, int(std::ceil(bottom)) - y});
    }
    // From here the boxes are where the entries say, until a view runs.
    _list = list_state_t::ready;
    update_bounds();
    // A drag of a panel shows where it can go by where things are now (G111).
    if (_dock)
      dock_laid_out(*_dock, *this);
    take_focus_request();
    // Every box, for the two that ask for them all each frame: the formats while an input source
    // names some, and once more to take back what the window was told (G119).
    const bool formats = formats_named().load(std::memory_order_relaxed) != 0 || !_reported_formats.empty();
    if (_config.on_layout || formats)
      (void)all();
    _stats.display_list = clock::now() - emitting - _late_views - _late_layout;
    _stats.prims = _drawn;
    _stats.runs = _runs.size();
    _stats.items = _list == list_state_t::whole ? _items.size() : _placed;
    _stats.components = _slots.size();
    if (_has_pointer)
      hover(_pointer);
    // An answer to a drag given since the last event: told now rather than at the next move.
    if (_drop_target)
      report_drop_answer();
    if (formats)
      report_drop_formats();
    if (_config.on_layout)
      _config.on_layout(all());
    _stats.entries = std::exchange(_went, 0);
    if (_config.on_display_list)
      _config.on_display_list(display_list());
  }

  [[nodiscard]] display_list_t display_list() const noexcept
  {
    return {_prims, _runs, _config.background, _logical, _framebuffer, _scale, _text.atlas(), _text.images(), _textures, _chunks};
  }

  // ---- a frame that shows what the last one drawn shows is not drawn again (G118). What a frame
  // shows is its runs, each a range of a page's prims, which the page's id stands for (G114), at a
  // place, and what the whole list is drawn with. Two things are not the toolkit's to know: what
  // is in a texture of the program's (G107), so a frame that shows one is always drawn, and
  // whether the window still shows what was drawn, which the window says (redraw()).
  [[nodiscard]] bool same_picture() const noexcept
  {
    if (_redraw || !_textures.empty() || _picture != _drawn_picture)
      return false;
    // What is new in an atlas a renderer is told of once, by the frame that put it there: glyphs
    // and images that nothing in the window shows yet, or pixels changed where they were.
    const auto unsent = [](const atlas_view_t &atlas) { return atlas.dirty.width > 0 && atlas.dirty.height > 0; };
    if (unsent(_text.atlas()) || unsent(_text.images()))
      return false;
    return drawn_with() == _drawn_with;
  }
  // The frame was drawn.
  void drawn()
  {
    _redraw = false;
    _drawn_picture = _picture;
    _drawn_with = drawn_with();
  }
  // The window may no longer show what was drawn: it was resized, uncovered, shown again.
  void redraw() noexcept
  {
    _redraw = true;
    wake_frame();
  }

  // ---- input. Pointer positions arrive in the window system's units (G9) and are kept in layout
  // units.
  void pointer_moved(point_t position, modifier_t modifiers = modifier_t::none)
  {
    _pointer = to_logical(position);
    _has_pointer = true;
    hover(_pointer);
    if (_hovered)
      hovering(_hovered, true);
    mouse_moved(_pointer, modifiers);
    if (_drag)
    {
      dragging(modifiers);
      return;
    }
    // A press that became a drag gets no more moves, even once the drag is over.
    if (_held.source && !_dragged)
      drag(_held.source, drag_phase_t::move, _pointer, modifiers, _clicks);
    update_cursor();
  }

  // ---- drag and drop (G70, G72). A drag begun by vui::start_drag goes to the window system at
  // once where the backend can take one, so it looks and behaves the same over this window as over
  // any other, and arrives here as the window system's drop events. Where it cannot, or
  // run_config_t::system_drag is off, the runtime carries the drag itself, inside the window.
  bool start_drag(drag_data_t data, drop_action_t allowed)
  {
    if (!_held.source || _drag || (data.paths.empty() && data.text.empty() && !data.object.has_value() && data.formats.empty()))
      return false;
    _drag = drag_session_t{_held.source, std::make_shared<const drag_data_t>(std::move(data)), allowed};
    _dragged = true;
    _drop_data = _drag->data;
    _drop_allowed = allowed;
    _drop_from_here = true;
    drop_leave();
    if (_config.system_drag && _window.start_drag(*_drag->data, allowed))
    {
      _drag->handed_off = true;
      return true;
    }
    // The window system cannot take it: it stays inside, and leaving the window goes nowhere.
    drop_over(_pointer);
    return true;
  }

  // The pointer moved while the runtime carries a drag.
  void dragging(modifier_t modifiers)
  {
    if (_drag->handed_off)
      return;
    _drop_modifiers = modifiers;
    drop_over(_pointer);
  }

  // Escape while the runtime carries a drag: nothing is dropped, and the source hears so. The press
  // stays held, and its release is no press. A drag the window system has, it cancels itself.
  bool cancel_drag(modifier_t modifiers)
  {
    if (!_drag || _drag->handed_off)
      return false;
    drop_leave();
    _drop_data.reset();
    _drop_from_here = false;
    finish_drag(drop_action_t::none, _pointer, modifiers);
    if (_cursor != cursor_t::arrow)
    {
      _cursor = cursor_t::arrow;
      _window.set_cursor(cursor_t::arrow);
    }
    return true;
  }

  // Whether an input source is still on screen: one that was is gone when its component unmounted.
  // Where each popup's own boxes are in a list of boxes, and such a list with that (G117).
  using ranges_t = std::vector<std::pair<std::size_t, std::size_t>>;
  struct listed_t
  {
    const std::vector<draw_item_t> *items;
    const ranges_t *popups;
  };

  [[nodiscard]] bool shown(const input_source_t *source) const
  {
    return owner_of(source) != nullptr;
  }

  // The first item of the topmost popup `position` is inside, or 0. A popup is a floor: what it
  // covers cannot be seen, so nothing under it is pressed, pointed at or dropped on through it.
  // By the popup's rectangle, not by its input sources, since most of a popup is not one.
  [[nodiscard]] std::size_t popup_floor(point_t position, const listed_t &listed) const noexcept
  {
    for (std::size_t popup = std::min(_popup_rects.size(), listed.popups->size()); popup-- > 0;)
    {
      if (_popup_rects[popup].contains(position))
        return (*listed.popups)[popup].first;
    }
    return 0;
  }

  // The topmost input source under the drag that listens for drops.
  [[nodiscard]] const input_source_t *drop_target_at(point_t position) const
  {
    const auto listed = at(position);
    const auto &items = *listed.items;
    const std::size_t floor = popup_floor(position, listed);
    for (std::size_t i = items.size(); i-- > floor;)
    {
      const auto &item = items[i];
      const auto *source = item.box->events.source;
      if (source && item.rect.contains(position) && static_cast<const detail::source_t<drop_event_t> &>(*source).subscribed())
        return source;
    }
    return nullptr;
  }

  void drop_emit(const input_source_t *target, drop_phase_t phase, point_t position, drop_action_t action = drop_action_t::none)
  {
    auto &drops = static_cast<detail::source_t<drop_event_t> &>(*const_cast<input_source_t *>(target));
    drops.emit(drop_event_t{phase, position, _drop_modifiers, _drop_allowed, _drop_data, action, target, _drop_from_here}, *this);
  }

  // The drag at `position`: leave what it was over, enter what it is over now, or move over it.
  void drop_over(point_t position)
  {
    if (_drop_target && !shown(_drop_target))
      _drop_target = nullptr;
    const auto *target = drop_target_at(position);
    if (target != _drop_target)
    {
      if (_drop_target)
        drop_emit(_drop_target, drop_phase_t::leave, position);
      _drop_target = target;
      if (target)
      {
        const_cast<input_source_t *>(target)->_drop_answer = drop_action_t::none;
        drop_emit(target, drop_phase_t::enter, position);
      }
    }
    else if (target)
      drop_emit(target, drop_phase_t::over, position);
    report_drop_answer();
  }

  void drop_leave()
  {
    if (_drop_target && shown(_drop_target))
      drop_emit(_drop_target, drop_phase_t::leave, _pointer);
    _drop_target = nullptr;
    report_drop_answer();
  }

  // What the input source under the drag answers, as far as the drag allows it.
  [[nodiscard]] drop_action_t drop_answer() const noexcept
  {
    if (!_drop_target || !shown(_drop_target))
      return drop_action_t::none;
    return _drop_target->_drop_answer & _drop_allowed;
  }

  // The formats the window reads from another program's drag: those named by the views that are
  // shown and listen for drops (G102). The window's own list is the toolkit's from then on.
  void report_drop_formats()
  {
    std::vector<std::string> names;
    for (const auto &item : all())
    {
      const auto *source = item.box->events.source;
      if (!source || source->_drop_formats.empty() || !static_cast<const detail::source_t<drop_event_t> &>(*source).subscribed())
        continue;
      names.insert(names.end(), source->_drop_formats.begin(), source->_drop_formats.end());
    }
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    if (names == _reported_formats)
      return;
    _reported_formats = names;
    _window.drop_formats(std::move(names));
  }

  // The answer to the window system, and while the drag is the runtime's own, to the pointer.
  void report_drop_answer()
  {
    const auto answer = drop_answer();
    if (answer != _reported_answer)
    {
      _reported_answer = answer;
      _window.accept_drop(answer);
    }
    if (_drag && !_drag->handed_off)
    {
      const auto wanted = answer == drop_action_t::none ? cursor_t::not_allowed : cursor_t::arrow;
      if (wanted != _cursor)
      {
        _cursor = wanted;
        _window.set_cursor(wanted);
      }
    }
  }

  // Let go over the input source under it: dropped there if it accepted, else nothing. One action,
  // as the window system picks one from an answer of several. Where the window system carries the
  // drag it has told the dragging side its `verdict` already, from the answer the input source
  // under the drag gave before: the drop goes there, as that action, and is not looked up again,
  // since a input source that hears the drop's own position or keys may answer otherwise by now
  // (G95).
  drop_action_t drop_here(point_t position, std::optional<drop_action_t> verdict = std::nullopt)
  {
    if (verdict)
    {
      if (_drop_target && !shown(_drop_target))
        _drop_target = nullptr;
    }
    else
      drop_over(position);
    const auto answer = verdict ? *verdict : one_of(drop_answer());
    if (_drop_target && answer != drop_action_t::none)
      drop_emit(_drop_target, drop_phase_t::drop, position, answer);
    else if (_drop_target)
      drop_emit(_drop_target, drop_phase_t::leave, position);
    _drop_target = nullptr;
    _drop_data.reset();
    _drop_from_here = false;
    report_drop_answer();
    return answer;
  }

  // The drag is over: its input source hears how.
  void finish_drag(drop_action_t result, point_t position, modifier_t modifiers)
  {
    const auto session = std::move(*_drag);
    _drag.reset();
    if (shown(session.source))
    {
      auto &drags = static_cast<detail::source_t<drag_event_t> &>(*const_cast<input_source_t *>(session.source));
      drags.emit(drag_event_t{session.source, drag_phase_t::end, position, modifiers, _clicks, result}, *this);
    }
    _cursor = cursor_t::hidden;
    update_cursor();
  }

  // The window system's drop events: a drag from elsewhere, or this window's own come back.
  void window_drop(const vui::drop_event_t &event)
  {
    const auto position = to_logical(event.position);
    // A panel on its way to another place (G111): the dock manager's to answer, not an input
    // source's.
    if (event.phase == drop_phase_t::enter)
      _dock_drag = _dock && event.data && dock_carries(*event.data);
    if (_dock_drag)
    {
      const auto answer = dock_dragged(*_dock, *this, event.phase, position);
      // Gone or dropped, there is nothing left to answer, and the next drag is answered afresh.
      const bool over = event.phase == drop_phase_t::leave || event.phase == drop_phase_t::drop;
      if (over)
        _dock_drag = false;
      _reported_answer = over ? drop_action_t::none : answer;
      _window.accept_drop(_reported_answer);
      return;
    }
    _drop_modifiers = event.modifiers;
    switch (event.phase)
    {
    case drop_phase_t::enter:
      _drop_data = event.data;
      _drop_allowed = event.allowed;
      _drop_from_here = _drag && _drag->handed_off;
      _drop_target = nullptr;
      drop_over(position);
      break;
    case drop_phase_t::over:
      if (event.data)
        _drop_data = event.data;
      drop_over(position);
      break;
    case drop_phase_t::leave:
      drop_leave();
      _drop_data.reset();
      break;
    case drop_phase_t::drop:
      if (event.data)
        _drop_data = event.data;
      _drop_allowed = event.allowed;
      (void)drop_here(position, event.action);
      break;
    }
  }

  // A drag handed to the window system has ended there.
  void window_drag_ended(const drag_end_event_t &event)
  {
    if (_drag && _drag->handed_off)
      finish_drag(event.action, _pointer, modifier_t::none);
    else if (_dock)
      dock_drag_ended(*_dock, *this, event.action);
  }

  // ---- panels that leave the window (G111)

  // The manager, made the first time a view here mounts a dockable child.
  [[nodiscard]] dock_manager_t &dock()
  {
    if (!_dock)
    {
      _dock = make_dock_manager(*this);
      _dock_host = true;
    }
    return *_dock;
  }
  void set_dock(std::shared_ptr<dock_manager_t> dock) noexcept
  {
    _dock = std::move(dock);
  }
  // The manager if this runtime made it, to shut it down with.
  [[nodiscard]] std::shared_ptr<dock_manager_t> hosted_dock() const noexcept
  {
    return _dock_host ? _dock : nullptr;
  }
  [[nodiscard]] dock_manager_t *dock_if_any() const noexcept
  {
    return _dock.get();
  }
  [[nodiscard]] point_t to_window(point_t logical) const noexcept
  {
    return {_input_x > 0 ? logical.x / _input_x : logical.x, _input_y > 0 ? logical.y / _input_y : logical.y};
  }
  [[nodiscard]] extent_t extent() const noexcept
  {
    return _logical;
  }
  // Where the last layout put a mounted component, in layout units; nothing for one it did not
  // reach: not mounted, far out of sight, or with its corner cut away by a clip. And nothing while
  // a frame is being built. It is the list of every box that says it, which this makes if the
  // frame has not (G117): a slot with nothing to press in it is placed by nothing else.
  [[nodiscard]] std::optional<rect_t> placed(void *component, node_t (*view)(const void *)) const
  {
    if (_list == list_state_t::none)
      return std::nullopt;
    (void)all();
    const auto it = _slots.find(key_t{component, view});
    if (it == _slots.end() || it->second->corner_in != _list_stamp)
      return std::nullopt;
    const auto &slot = *it->second;
    const int x = int(std::lround(slot.corner_x));
    const int y = int(std::lround(slot.corner_y));
    return rect_t{x, y, int(std::lround(slot.corner_x + float(slot.size.width) * slot.corner_scale)) - x,
                  int(std::lround(slot.corner_y + float(slot.size.height) * slot.corner_scale)) - y};
  }

  // Take the component `mount` mounts, and everything mounted under it, over from `from`: the
  // slots themselves, so their scopes and the behaviours in them go on as they were. What `from`
  // knew of them is forgotten there, and here they are laid out and drawn afresh, at this window's
  // scale and into this window's atlas. What a component among `ends` mounts stays behind: a
  // panel's home, whose view may not have run since what it holds changed, so that what it last
  // mounted is not what it holds. The dock manager says what goes with it.
  bool adopt(runtime_t &from, const mount_t &mount, const std::vector<void *> &ends)
  {
    if (&from == this)
      return false;
    // One that is mounted here already is not taken: two slots cannot have one key.
    const auto here = [&](const slot_t &slot) { return _slots.contains(key_t{slot.component, slot.view}); };
    auto *top = from.existing(mount);
    if (!top || top == from._root || here(*top))
      return false;
    std::vector<slot_t *> moved{top};
    for (std::size_t i = 0; i < moved.size(); ++i)
    {
      if (std::find(ends.begin(), ends.end(), moved[i]->component) != ends.end())
        continue;
      for (const auto *below : moved[i]->mounts)
      {
        auto *child = from.existing(*below);
        if (child && !here(*child) && std::find(moved.begin(), moved.end(), child) == moved.end())
          moved.push_back(child);
      }
    }
    const auto *focused = from.let_go(moved);
    for (auto *slot : moved)
    {
      auto node = from._slots.extract(key_t{slot->component, slot->view});
      slot->scope->_home->runtime = this;
      slot->dirty = true;
      // The build it last ran in was counted by the other runtime.
      slot->built = 0;
      slot->subtree_dirty = false;
      unlay(*slot);
      slot->noted = false;
      slot->changed.clear();
      slot->holder = false;
      slot->want = {-1, -1};
      slot->entries.clear();
      slot->subtree_prims = 0;
      slot->targets = 0;
      slot->chunk = {};
      _slots.insert(std::move(node));
      // Nothing here mounts it yet (let_go). The view that takes it up puts it in the list of
      // views to run, and it leaves at the end of the next build if none has by then.
      _orphans.push_back(slot);
      if (slot->lazy && slot->shown)
      {
        slot->listed = true;
        _shown.push_back(slot);
      }
    }
    from.wake_frame();
    wake_frame();
    // The keyboard goes with what had it.
    if (focused)
      request_focus(focused);
    return true;
  }

private:
  // Forget slots that are leaving for another runtime: nothing here points at them or at their
  // input sources afterwards, and what the pointer was doing with them is over. Returns the input
  // source that had the keyboard, if it was one of theirs.
  const input_source_t *let_go(const std::vector<slot_t *> &slots)
  {
    // The boxes as they are now, every one: the tree is not what places them from here on, until
    // the next frame.
    if (_list != list_state_t::none)
    {
      (void)all();
      _list = list_state_t::pinned;
    }
    _place_all = true;
    const auto leaving = [&](const input_source_t *source)
    {
      const auto *owner = source ? owner_of(source) : nullptr;
      return owner && std::find(slots.begin(), slots.end(), owner) != slots.end();
    };
    const input_source_t *focused = nullptr;
    if (leaving(_hovered))
      set_hovered(nullptr);
    if (leaving(_focused))
    {
      focused = _focused;
      set_focus(nullptr, false);
    }
    if (_held.source ? leaving(_held.source) : std::find(slots.begin(), slots.end(), _held.slot) != slots.end())
    {
      if (_held.source)
        set_flag(_held.source, &input_source_t::_held, false);
      _held = {};
    }
    if (leaving(_mouse_capture))
    {
      _mouse_capture = nullptr;
      _mouse_held = 0;
    }
    if (leaving(_drop_target))
      _drop_target = nullptr;
    if (leaving(_focus_request))
      _focus_request = nullptr;
    if (leaving(_click_source))
      _click_source = nullptr;
    if (_drag && leaving(_drag->source))
      _drag.reset();
    // What is on screen until the next frame still names their boxes: those entries take nothing
    // from now on. They keep their place in the list, which the popups' ranges count on.
    static const box_t nothing;
    for (auto &item : _items)
    {
      if (std::find(slots.begin(), slots.end(), item.slot) != slots.end())
        item.box = &nothing;
    }
    // Nothing here mounts them from now on, and what they mount that stays has that many mounts
    // fewer. Among themselves they start over where they go: every view of theirs runs again there.
    for (auto *slot : slots)
      slot->leaving = true;
    for (auto &[key, other] : _slots)
    {
      if (other->leaving)
        continue;
      for (auto *&child : other->children)
      {
        if (child && child->leaving)
        {
          child = nullptr;
          other->remount = true;
        }
      }
      // If its view goes on mounting them, the next build makes them anew here.
      if (other->remount)
        queue(*other);
    }
    for (auto *slot : slots)
    {
      std::vector<slot_t *> before;
      before.swap(slot->children);
      for (auto *child : before)
      {
        if (child && !child->leaving)
          release(*slot, *child);
      }
    }
    const auto going = [](const slot_t *slot) { return slot->leaving; };
    std::erase_if(_touched, going);
    std::erase_if(_dirty, going);
    std::erase_if(_orphans, going);
    std::erase_if(_shown, going);
    for (auto *slot : slots)
    {
      slot->leaving = false;
      slot->queued = false;
      slot->listed = false;
      slot->remount = false;
      slot->parent = nullptr;
      slot->refs = 0;
      slot->gone = 0;
    }
    return focused;
  }

public:

  // The pointer's shape: the cursor of the topmost box under it that takes events, or the arrow.
  // Held still while a press is, so dragging off a thin grip does not flicker back to the arrow.
  void update_cursor()
  {
    if (!_held.empty())
      return;
    const auto *item = hit(_pointer);
    const auto wanted = item && item->box->cursor ? *item->box->cursor : cursor_t::arrow;
    if (wanted == _cursor)
      return;
    _cursor = wanted;
    _window.set_cursor(wanted);
  }

  // The wheel goes to the topmost input source under the pointer that has a wheel subscriber.
  void wheel(const scroll_event_t &event)
  {
    const auto position = to_logical(event.position);
    const auto &items = *at(position).items;
    for (auto it = items.rbegin(); it != items.rend(); ++it)
    {
      const auto *source = it->box->events.source;
      if (!source || !it->rect.contains(position))
        continue;
      auto &wheels = static_cast<detail::source_t<wheel_event_t> &>(*const_cast<input_source_t *>(source));
      if (!wheels.subscribed())
        continue;
      wheels.emit(wheel_event_t{source, event.dx, event.dy, position, event.modifiers}, *this);
      return;
    }
  }

  // Back and forward go to the topmost input source under the pointer with a subscriber, as the
  // wheel does.
  void navigate(point_t position, bool forward, modifier_t modifiers)
  {
    const auto &items = *at(position).items;
    for (auto it = items.rbegin(); it != items.rend(); ++it)
    {
      const auto *source = it->box->events.source;
      if (!source || !it->rect.contains(position))
        continue;
      auto &navigates = static_cast<detail::source_t<navigate_event_t> &>(*const_cast<input_source_t *>(source));
      if (!navigates.subscribed())
        continue;
      navigates.emit(navigate_event_t{source, forward, position, modifiers}, *this);
      return;
    }
  }

  // The right button goes to the topmost input source under the pointer with a context subscriber.
  // A popup keeps it, as it keeps presses: nothing under a menu opens another.
  void context(point_t position, modifier_t modifiers)
  {
    _pointer = position;
    _has_pointer = true;
    hover(position);
    const auto listed = at(position);
    const auto &items = *listed.items;
    std::size_t floor = popup_floor(position, listed);
    bool landed = false;
    for (std::size_t i = items.size(); i-- > floor;)
    {
      const auto &item = items[i];
      const auto *source = item.box->events.source;
      if (!source || !item.rect.contains(position))
        continue;
      auto &contexts = static_cast<detail::source_t<context_event_t> &>(*const_cast<input_source_t *>(source));
      if (contexts.subscribed())
      {
        contexts.emit(context_event_t{source, position, modifiers}, *this);
        return;
      }
      if (!landed)
      {
        landed = true;
        for (const auto &[first, last] : *listed.popups)
        {
          if (i >= first && i < last)
            floor = first;
        }
      }
    }
  }

  // Typed text goes to the focused input source if it is a text input, in one queue with its keys.
  void text(const text_event_t &event)
  {
    if (_focused && !owner_of(_focused))
      set_focus(nullptr, false);
    if (_focused && _focused->text_input())
      typing(typing_event_t{event});
  }

  void typing(const typing_event_t &event)
  {
    auto &typed = static_cast<detail::source_t<typing_event_t> &>(*const_cast<input_source_t *>(_focused));
    typed.emit(event, *this);
  }
  void pointer_left()
  {
    _has_pointer = false;
    set_hovered(nullptr);
  }
  void button(const pointer_button_event_t &event)
  {
    mouse_button(event);
    if (event.button == pointer_button_t::right && event.pressed)
    {
      context(to_logical(event.position), event.modifiers);
      return;
    }
    if ((event.button == pointer_button_t::back || event.button == pointer_button_t::forward) && event.pressed)
    {
      navigate(to_logical(event.position), event.button == pointer_button_t::forward, event.modifiers);
      return;
    }
    if (event.button != pointer_button_t::left)
      return;
    const auto position = to_logical(event.position);
    _pointer = position;
    _has_pointer = true;
    hover(position);
    if (event.pressed)
    {
      _held = target_at(position);
      if (_held.source)
        set_flag(_held.source, &input_source_t::_held, true);
      if (_held.source && _held.source->focusable())
        set_focus(_held.source, false);
      if (_held.source)
      {
        // A press soon after the last, on the same input source and close to it, counts on.
        const auto now = std::chrono::steady_clock::now();
        const bool again = _held.source == _click_source && now - _click_time < std::chrono::milliseconds(500) && std::abs(position.x - _click_at.x) <= 4 && std::abs(position.y - _click_at.y) <= 4;
        _clicks = again ? _clicks % 3 + 1 : 1;
        _click_source = _held.source;
        _click_time = now;
        _click_at = position;
        drag(_held.source, drag_phase_t::begin, position, event.modifiers, _clicks);
      }
      return;
    }
    // A drag the runtime carries ends where it is let go; one the window system has ends when the
    // window system says, and its input source hears of it then.
    if (_drag && !_drag->handed_off)
    {
      _drop_modifiers = event.modifiers;
      const auto result = drop_here(position);
      finish_drag(result, position, event.modifiers);
    }
    auto held = std::exchange(_held, {});
    const bool dragged = std::exchange(_dragged, false);
    if (held.source)
    {
      set_flag(held.source, &input_source_t::_held, false);
      if (!dragged)
        drag(held.source, drag_phase_t::end, position, event.modifiers, _clicks);
    }
    update_cursor();
    if (dragged || held.empty() || !(target_at(position) == held))
      return;
    const auto *item = find(held);
    // The handler mutates its component, so that component is rebuilt. Copied first, and before
    // anything hears of the press: the handler may invalidate, and nothing here rebuilds before it
    // returns, but the copy keeps that true however the handler is written.
    auto handler = item ? item->box->on_press : std::function<void()>{};
    auto *slot = item ? item->slot : nullptr;
    if (held.source)
      press(held.source, position);
    if (handler)
    {
      handler();
      invalidate(*slot);
    }
  }

  // ---- every mouse button, raw (G78). A press goes to the topmost input source under the pointer
  // with a mouse subscriber, which then has the pointer until its last button is up: releases and
  // moves go to it wherever the pointer is, as an X11 grab does. Kept inside a popup, as presses
  // are.
  [[nodiscard]] const input_source_t *mouse_target_at(point_t position) const
  {
    const auto listed = at(position);
    const auto &items = *listed.items;
    std::size_t floor = popup_floor(position, listed);
    bool landed = false;
    for (std::size_t i = items.size(); i-- > floor;)
    {
      const auto &item = items[i];
      const auto *source = item.box->events.source;
      if (!source || !item.rect.contains(position))
        continue;
      if (static_cast<const detail::source_t<mouse_event_t> &>(*source).subscribed())
        return source;
      if (!landed)
      {
        landed = true;
        for (const auto &[first, last] : *listed.popups)
        {
          if (i >= first && i < last)
            floor = first;
        }
      }
    }
    return nullptr;
  }

  void emit_mouse(const input_source_t *target, mouse_phase_t phase, pointer_button_t which, point_t position, modifier_t modifiers)
  {
    auto &mice = static_cast<detail::source_t<mouse_event_t> &>(*const_cast<input_source_t *>(target));
    mice.emit(mouse_event_t{target, phase, which, position, modifiers, _mouse_held}, *this);
  }

  void mouse_button(const pointer_button_event_t &event)
  {
    const auto position = to_logical(event.position);
    const auto bit = std::uint8_t(1u << unsigned(event.button));
    if (event.pressed)
    {
      const auto *target = _mouse_capture && _mouse_held != 0 ? _mouse_capture : mouse_target_at(position);
      if (!target)
        return;
      _mouse_capture = target;
      _mouse_held = std::uint8_t(_mouse_held | bit);
      emit_mouse(target, mouse_phase_t::press, event.button, position, event.modifiers);
      return;
    }
    if (!_mouse_capture || (_mouse_held & bit) == 0)
      return;
    _mouse_held = std::uint8_t(_mouse_held & ~bit);
    const auto *target = _mouse_capture;
    if (_mouse_held == 0)
      _mouse_capture = nullptr;
    if (shown(target))
      emit_mouse(target, mouse_phase_t::release, event.button, position, event.modifiers);
  }

  void mouse_moved(point_t position, modifier_t modifiers)
  {
    const input_source_t *target = nullptr;
    if (_mouse_capture && _mouse_held != 0)
      target = shown(_mouse_capture) ? _mouse_capture : nullptr;
    else
      target = mouse_target_at(position);
    if (!target)
      return;
    pointer_button_t first = pointer_button_t::other;
    for (const auto which : {pointer_button_t::left, pointer_button_t::middle, pointer_button_t::right, pointer_button_t::back, pointer_button_t::forward})
    {
      if (first == pointer_button_t::other && (_mouse_held & (1u << unsigned(which))) != 0)
        first = which;
    }
    emit_mouse(target, mouse_phase_t::move, first, position, modifiers);
  }

  // ---- the keyboard (G46). Every key goes to the focused input source; Tab then moves focus, and
  // Space presses it -- held while down, pressed on release.
  void key(const key_event_t &event)
  {
    if (event.pressed && event.key == vui::key_t::escape && cancel_drag(event.modifiers))
      return;
    if (_focused && !owner_of(_focused))
      set_focus(nullptr, false);
    if (_focused)
    {
      if (event.pressed)
        set_flag(_focused, &input_source_t::_focus_visible, true);
      auto &keys = static_cast<detail::source_t<key_event_t> &>(*const_cast<input_source_t *>(_focused));
      keys.emit(event, *this);
      if (_focused && _focused->text_input())
        typing(typing_event_t{event});
    }
    // A raw input keeps Tab (G78): the keyboard does not move focus away from it.
    if (event.pressed && event.key == vui::key_t::tab && !(_focused && _focused->raw_input()))
    {
      move_focus(has(event.modifiers, modifier_t::shift));
      return;
    }
    if (!_focused || _focused->text_input() || event.key != vui::key_t::space || event.repeat)
      return;
    if (event.pressed)
    {
      set_flag(_focused, &input_source_t::_held, true);
      return;
    }
    if (!_focused->held())
      return;
    set_flag(_focused, &input_source_t::_held, false);
    const auto *item = find(target_t{_focused, nullptr, -1});
    press(_focused, item ? point_t{item->rect.x + item->rect.width / 2.0, item->rect.y + item->rect.height / 2.0} : point_t{});
  }

  // The focusable boxes in the order they are drawn, which is the order a view lists them in.
  void move_focus(bool back)
  {
    std::vector<const input_source_t *> order;
    for (const auto &item : all())
    {
      const auto *source = item.box->events.source;
      if (source && source->focusable() && std::find(order.begin(), order.end(), source) == order.end())
        order.push_back(source);
    }
    if (order.empty())
      return;
    const auto n = order.size();
    const auto at = std::size_t(std::find(order.begin(), order.end(), _focused) - order.begin());
    const std::size_t next = at == n ? (back ? n - 1 : 0) : (back ? (at + n - 1) % n : (at + 1) % n);
    set_focus(order[next], true);
  }

  void set_focus(const input_source_t *source, bool visible)
  {
    if (_focused != source)
    {
      if (_focused)
      {
        set_flag(_focused, &input_source_t::_focused, false);
        set_flag(_focused, &input_source_t::_focus_visible, false);
      }
      _focused = source;
      if (source)
        set_flag(source, &input_source_t::_focused, true);
    }
    if (source)
      set_flag(source, &input_source_t::_focus_visible, visible);
  }

  void hovering(const input_source_t *source, bool inside)
  {
    auto &hovers = static_cast<detail::source_t<hover_event_t> &>(*const_cast<input_source_t *>(source));
    if (hovers.subscribed())
      hovers.emit(hover_event_t{source, _pointer, inside}, *this);
  }

  void drag(const input_source_t *source, drag_phase_t phase, point_t position, modifier_t modifiers, int clicks)
  {
    auto &drags = static_cast<detail::source_t<drag_event_t> &>(*const_cast<input_source_t *>(source));
    drags.emit(drag_event_t{source, phase, position, modifiers, clicks}, *this);
  }

  void press(const input_source_t *source, point_t position)
  {
    auto &presses = static_cast<detail::source_t<press_event_t> &>(*const_cast<input_source_t *>(source));
    presses.emit(press_event_t{source, position}, *this);
  }

  // ---- teardown
  void shutdown()
  {
    std::vector<slot_t *> leaving;
    for (auto &[component, slot] : _slots)
    {
      slot->leaving = true;
      leaving.push_back(slot.get());
      _dying.push_back(std::move(slot));
    }
    _slots.clear();
    _root = nullptr;
    _dirty.clear();
    _orphans.clear();
    _shown.clear();
    forget_boxes();
    _place_all = true;
    _popups.clear();
    _prims.clear();
    _runs.clear();
    _textures.clear();
    // What the pointer left on an input source goes with the window: one that is shown in another
    // by now, the tab of a panel that went home from here (G111), is not hovered or held there.
    if (_hovered)
      const_cast<input_source_t *>(_hovered)->_hovered = false;
    if (_held.source)
      const_cast<input_source_t *>(_held.source)->_held = false;
    _hovered = nullptr;
    _focused = nullptr;
    _focus_request = nullptr;
    _held = {};
    _mouse_capture = nullptr;
    _mouse_held = 0;
    _drag.reset();
    _drop_target = nullptr;
    for (auto *slot : leaving)
      unmount(*slot, {});
    reap();
  }

  struct drained_awaitable_t
  {
    runtime_t &runtime;
    [[nodiscard]] bool await_ready() const noexcept
    {
      return false;
    }
    void await_suspend(std::coroutine_handle<> handle) noexcept
    {
      runtime._drained_waiter = handle;
      runtime.check_drained();
    }
    void await_resume() const noexcept
    {
    }
  };
  // Resolves once every scope has no behaviour left. Always suspends and is resumed from a node of
  // its own, never from inside beat(): what it resumes goes on to destroy this runtime.
  [[nodiscard]] drained_awaitable_t drained() noexcept
  {
    return {*this};
  }

  void request_focus(const input_source_t *source) noexcept
  {
    _focus_request = source;
    _focus_request_frames = 0;
    take_focus_request();
    if (_focus_request)
      wake_frame();
  }

  // A requested focus lands once a box showing it is in the hit-test list, and is given up after a
  // few frames without one: whatever asked has changed its mind.
  void take_focus_request() noexcept
  {
    if (!_focus_request)
      return;
    if (owner_of(_focus_request))
    {
      set_focus(std::exchange(_focus_request, nullptr), true);
      return;
    }
    if (++_focus_request_frames > 3)
      _focus_request = nullptr;
  }

  void invalidate_component(void *component, node_t (*view)(const void *)) noexcept
  {
    if (auto it = _slots.find(key_t{component, view}); it != _slots.end())
      invalidate(*it->second);
  }

  void set_root(mount_t root) noexcept
  {
    _root_mount = root;
  }

private:
  // Layout is in logical units: the framebuffer divided by the scale, which is the window's size on
  // Wayland and macOS and its size divided by the UI scale on Windows and X11 (G9).
  // Returns whether the scale changed.
  bool set_units(const frame_t &frame)
  {
    _framebuffer = frame.framebuffer;
    const float previous = _scale;
    _scale = frame.scale > 0 ? frame.scale : 1.0f;
    _logical = {int(std::lround(frame.framebuffer.width / _scale)), int(std::lround(frame.framebuffer.height / _scale))};
    _input_x = frame.size.width > 0 ? double(_logical.width) / frame.size.width : 1.0;
    _input_y = frame.size.height > 0 ? double(_logical.height) / frame.size.height : 1.0;
    return _scale != previous;
  }

public:
  [[nodiscard]] point_t to_logical(point_t position) const noexcept
  {
    return {position.x * _input_x, position.y * _input_y};
  }

private:
  slot_t *make_slot(const mount_t &mount)
  {
    auto slot = std::make_unique<slot_t>();
    slot->component = mount.component;
    slot->view = mount.view;
    slot->behave = mount.behave;
    slot->scope = std::make_unique<scope_t>(*this, slot.get());
    slot->keep = mount.keep;
    slot->scale = mount.scale > 0 ? mount.scale : 1;
    slot->popup = mount.popup;
    slot->dismiss = mount.dismiss;
    if (mount.props)
      mount.apply_props(slot->component, mount.props.get());
    auto *raw = slot.get();
    _slots.emplace(key_of(mount), std::move(slot));
    if (raw->behave)
      raw->scope->spawn(raw->behave(raw->component, *raw->scope));
    return raw;
  }

  slot_t *slot_for(const mount_t &mount)
  {
    auto it = _slots.find(key_of(mount));
    return it == _slots.end() ? make_slot(mount) : it->second.get();
  }

  slot_t *existing(const mount_t &mount) const
  {
    auto it = _slots.find(key_of(mount));
    return it == _slots.end() ? nullptr : it->second.get();
  }

  // Whether `below` is mounted somewhere under `slot`, by the views as they last ran.
  [[nodiscard]] bool mounts_below(const slot_t &slot, const slot_t &below) const
  {
    std::vector<const slot_t *> seen{&slot};
    for (std::size_t i = 0; i < seen.size(); ++i)
    {
      for (const auto *child : seen[i]->children)
      {
        if (child == &below)
          return true;
        if (child && std::find(seen.begin(), seen.end(), child) == seen.end())
          seen.push_back(child);
      }
    }
    return false;
  }

  // ---- the views that have to run, and what is no longer mounted (G115). Nothing here looks at
  // a component that did not change: a slot knows what mounts it and how many mounts name it, a
  // view that is to run is in a list, and a slot the last mount of which has gone is in another.

  // Into the list of views to run. Not one that has left the tree: a behaviour of its that is
  // still winding up invalidates it, and it is freed with no notice to that list.
  void queue(slot_t &slot) noexcept
  {
    if (slot.queued || slot.leaving)
      return;
    slot.queued = true;
    _dirty.push_back(&slot);
  }

  // What stands between a dirty slot and its view running.
  enum class standing_t : std::uint8_t
  {
    // Nothing.
    run,
    // A view above it that is to run too, which may give it other props or stop mounting it.
    wait,
    // Nothing mounts it, or what does is itself not mounted; or, in a build from emit, it is not
    // below the lazy slot being shown, and its turn is the next frame's.
    hold,
  };
  [[nodiscard]] standing_t standing(const slot_t &slot, const slot_t *under) const noexcept
  {
    bool waits = false;
    const slot_t *top = &slot;
    for (const auto *above = slot.parent; above; above = above->parent)
    {
      top = above;
      // What is above the slot being shown was built by this frame already.
      if (above == under)
        return waits ? standing_t::wait : standing_t::run;
      if (above->dirty && !above->lazy)
        waits = true;
    }
    if (under || top != _root)
      return standing_t::hold;
    return waits ? standing_t::wait : standing_t::run;
  }

  // Run the views that are dirty, those nearest the root first, and mark the subtrees they are in.
  // A view that ran is followed at once by those below it that it left dirty, in the order it
  // mounts them, so that what is new is made depth first. A lazy slot's own view is not run here:
  // it waits for emit to find it in view (G112). `under` is a build from there, for what the lazy
  // slot being shown mounts: only what is below it runs, and the rest keeps its place in the list.
  void build(slot_t *under = nullptr)
  {
    ++_builds;
    std::vector<slot_t *> round;
    for (bool ran = true; ran && !_dirty.empty();)
    {
      ran = false;
      round.clear();
      round.swap(_dirty);
      for (auto *slot : round)
      {
        slot->queued = false;
        const bool view = slot->dirty && !slot->lazy;
        if (!view && !slot->remount)
          continue;
        if (standing(*slot, under) != standing_t::run)
        {
          queue(*slot);
          continue;
        }
        ++_stats.visited;
        if (view && slot->built != _builds)
        {
          run_from(*slot, under);
          ran = true;
          continue;
        }
        if (slot->remount)
        {
          mount_again(*slot, under);
          ran = true;
        }
        // Its view ran in this build already: its turn is the next frame's.
        if (view)
          queue(*slot);
      }
    }
  }

  void run_from(slot_t &slot, slot_t *under)
  {
    slot.built = _builds;
    run_view(slot);
    mark_up(slot, under);
    // By index: a child's view takes and lets go of slots, never of this one's.
    for (std::size_t i = 0; i < slot.children.size(); ++i)
    {
      auto *child = slot.children[i];
      if (child && child->dirty && !child->lazy && child->built != _builds)
        run_from(*child, under);
    }
  }

  // The slot changed: it and what mounts it, up to the root, are laid out and drawn again.
  // Each slot on the way is put in the list of the one that mounts it, so that a slot whose own
  // view did not run knows which of its children to look at (G117).
  void mark_up(slot_t &slot, slot_t *under)
  {
    for (auto *above = &slot; above; above = above->parent)
    {
      mark(*above);
      // A lazy slot's size is its mount's, and its chunk its own: nothing above it changed, but
      // for where the boxes below it are, which mark() has seen to.
      if (above == under)
        break;
      // From one that is in its parent's list already, the way up has been gone.
      if (!above->parent || above->noted)
        break;
      above->noted = true;
      above->parent->changed.push_back(above);
    }
  }

  // Find or make the slots of the mounts whose slots went to another window: a view that mounts a
  // component still, after that, has it made anew here, as a mount whose slot is not there always was.
  void mount_again(slot_t &slot, slot_t *under)
  {
    slot.remount = false;
    for (std::size_t i = 0; i < slot.children.size(); ++i)
    {
      if (slot.children[i])
        continue;
      auto *child = take(slot, *slot.mounts[i], ++_takes);
      slot.stale = true;
      slot.children[i] = child;
      if (child->dirty && !child->lazy && child->built != _builds)
        run_from(*child, under);
    }
    mark_up(slot, under);
  }

  // Run the slot's view, and take up what it mounts now and let go of what it mounted before, in
  // that order: a child it still mounts is never without a mount in between.
  void run_view(slot_t &slot)
  {
    slot.dirty = false;
    slot.remount = false;
    slot.stale = true;
    ++_stats.views_run;
    slot.output = slot.view(slot.component);
    slot.mounts.clear();
    find_mounts(slot.output, slot.mounts);
    std::vector<slot_t *> before;
    before.swap(slot.children);
    slot.children.reserve(slot.mounts.size());
    const std::uint64_t run = ++_takes;
    for (const auto *mount : slot.mounts)
      slot.children.push_back(take(slot, *mount, run));
    // What this run took is what the view mounts still: looking for each in `children` would be
    // the square of them.
    for (auto *child : before)
    {
      if (child)
        release(slot, *child, child->taken == run);
    }
  }

  // The mounts in a view's output. A dockable one (G111) is replaced, there in the output, by the
  // mount of its home, which shows the child when the child is at home: from here on nothing in the
  // runtime knows a dockable mount from any other.
  void find_mounts(node_t &node, std::vector<const mount_t *> &out)
  {
    if (auto *mount = std::get_if<mount_t>(&node))
    {
      if (mount->dock)
        *mount = dock_site(dock(), *mount);
      out.push_back(mount);
      return;
    }
    if (auto *children = const_cast<std::vector<node_t> *>(children_of(node)))
    {
      for (auto &child : *children)
        find_mounts(child, out);
    }
  }

  // The slot of what `mount` mounts, in the view of `parent` that just ran: found or made, counted
  // as mounted once more, and given what the mount says. One that is dirty for it, or new, is in
  // the list of views to run. `run` is one number for all that one run of a view takes.
  slot_t *take(slot_t &parent, const mount_t &mount, std::uint64_t run)
  {
    auto *child = slot_for(mount);
    ++_stats.visited;
    ++child->refs;
    child->taken = run;
    if (!child->parent && child != _root)
      child->parent = &parent;
    if (mount.keep && child->keep != mount.keep)
      child->keep = mount.keep;
    child->scale = mount.scale > 0 ? mount.scale : 1;
    child->popup = mount.popup;
    child->dismiss = mount.dismiss;
    // A popup takes no room and is drawn wherever it fits, so there is no place to wait for.
    const bool lazy = mount.lazy_size.has_value() && !mount.popup;
    if (lazy != child->lazy)
    {
      // Whatever it has was made the other way: it starts over.
      drop(*child);
      child->lazy = lazy;
      child->dirty = true;
      child->built = 0;
    }
    if (lazy)
    {
      child->lazy_size = *mount.lazy_size;
      child->set_in_view = mount.set_in_view;
    }
    if (mount.props && !mount.props_equal(child->component, mount.props.get()))
    {
      // Other props are shown by this frame, whether or not its view has run in this build.
      mount.apply_props(child->component, mount.props.get());
      child->dirty = true;
      child->built = 0;
    }
    if (child->dirty && !child->lazy)
      queue(*child);
    return child;
  }

  // `parent`'s view no longer mounts `child`, or, with `still`, not as often. One that nothing
  // mounts now leaves at the end of the next build, unless a view takes it up before then.
  void release(slot_t &parent, slot_t &child, bool still = false)
  {
    assert(child.refs > 0);
    if (--child.refs == 0)
    {
      child.parent = nullptr;
      _orphans.push_back(&child);
      return;
    }
    if (child.parent == &parent && !still)
      child.parent = other_parent(child);
  }

  // Another slot that mounts `slot`, for one mounted from more than one view whose first has let
  // go of it. Looked for among them all: it is rare, and no slot keeps a list for it.
  [[nodiscard]] slot_t *other_parent(const slot_t &slot) const
  {
    for (const auto &[key, other] : _slots)
    {
      if (!other->leaving && std::find(other->children.begin(), other->children.end(), &slot) != other->children.end())
        return other.get();
    }
    return nullptr;
  }

  // What nothing mounts any more, and everything only it mounts. Nothing is changed but the two
  // notes this leaves on the slots, which forgive() takes back.
  void gather(std::vector<slot_t *> &leaving)
  {
    leaving.clear();
    for (auto *slot : _orphans)
    {
      if (slot->refs == 0 && !slot->leaving && slot != _root)
      {
        slot->leaving = true;
        leaving.push_back(slot);
      }
    }
    for (std::size_t i = 0; i < leaving.size(); ++i)
    {
      for (auto *child : leaving[i]->children)
      {
        if (child && !child->leaving && ++child->gone == child->refs)
        {
          child->leaving = true;
          leaving.push_back(child);
        }
      }
    }
  }
  void forgive(const std::vector<slot_t *> &leaving)
  {
    for (auto *slot : leaving)
    {
      slot->leaving = false;
      for (auto *child : slot->children)
      {
        if (child)
          child->gone = 0;
      }
    }
  }

  // Unmount what nothing mounts any more. With panels that leave their place (G111) one thing
  // comes first: a panel's home that is leaving may hold panels that were declared elsewhere.
  // Those go to their own homes before anything is unmounted, and the views are built again to
  // find them there, or they would be unmounted with it and start afresh at home. The outermost
  // such homes first: one inside a panel that is sent home is not leaving at all, and keeps what
  // it holds. Each pass leaves fewer panels astray, so this ends; the count is for a tree that
  // does not hold what the manager thinks it does.
  // Returns whether a view may be waiting on what left: one whose first mount was among it.
  struct tracked_owners_t;
  bool leave(const tracked_owners_t &owners)
  {
    if (_orphans.empty())
      return false;
    std::vector<slot_t *> leaving;
    for (int pass = 0;; ++pass)
    {
      gather(leaving);
      if (!_dock || pass == 32)
        break;
      std::vector<slot_t *> holders;
      for (auto *slot : leaving)
      {
        if (dock_holds_strays(*_dock, slot->component))
          holders.push_back(slot);
      }
      std::vector<const void *> outermost;
      for (const auto *holder : holders)
      {
        if (std::none_of(holders.begin(), holders.end(), [&](const slot_t *other) { return other != holder && mounts_below(*other, *holder); }))
          outermost.push_back(holder->component);
      }
      if (outermost.empty())
        break;
      forgive(leaving);
      for (const auto *home : outermost)
        dock_send_strays_home(*_dock, home);
      build();
    }
    _orphans.clear();
    if (leaving.empty())
      return false;
    // What a leaving slot mounted and something else still does is mounted that much less.
    bool waited = false;
    for (auto *slot : leaving)
    {
      for (auto *child : slot->children)
      {
        if (!child || child->leaving)
          continue;
        child->gone = 0;
        --child->refs;
        if (child->parent == slot)
        {
          child->parent = other_parent(*child);
          waited = true;
        }
      }
    }
    const auto gone = [](const slot_t *slot) { return slot->leaving; };
    std::erase_if(_dirty, gone);
    std::erase_if(_touched, gone);
    std::erase_if(_shown, gone);
    for (auto *slot : leaving)
    {
      const auto it = _slots.find(key_t{slot->component, slot->view});
      _dying.push_back(std::move(it->second));
      _slots.erase(it);
    }
    for (auto *slot : leaving)
      unmount(*slot, owners);
    return waited && !_dirty.empty();
  }

  // For tests (set_walk_check): what the slots say of each other is what their views mount, and
  // the lists hold what they are said to. At a frame's start only the lists are looked at: what
  // happened since the last one may have left slots to be mounted again, or without a mount.
  // After the build nothing is without one; after emit a lazy slot may have let go of what it
  // mounted, which the next build unmounts.
  enum class walk_at_t : std::uint8_t
  {
    start,
    built,
    emitted,
  };
  void check_walk(walk_at_t at) const;

  void mark(slot_t &slot)
  {
    unplace(slot);
    if (slot.subtree_dirty)
      return;
    slot.subtree_dirty = true;
    _touched.push_back(&slot);
  }

  // ---- layout. A subtree that did not change keeps its size and its entries; one that did lays
  // its children out first and then places its own output around them, in one pass, since a row
  // or column needs each child's size only once it has been placed.
  // `want` is the size the parent gives it, -1 in a dimension it leaves to the content (G42). A
  // slot laid out for the same want and unchanged below keeps what it has.
  //
  // A slot's layout is made of its own output and of what its children answer when it asks them
  // their size for a want. So a slot whose view did not run, with something changed below it,
  // keeps its entries if the children on the way to what changed answer everything as they did
  // (G117): each is asked again what it was asked before, which is the layout it needs anyway. A
  // column of 100,000 rows with one row changed is that row laid out, and not 100,000 placed.
  void lay_out(slot_t &slot, extent_t want = unconstrained)
  {
    prepare(slot);
    if (slot.laid_out && slot.want == want)
    {
      if (auto *known = answer(slot, want))
        known->asked = _pass;
      return;
    }
    place_all(slot, want);
  }

  [[nodiscard]] static slot_t::answer_t *answer(slot_t &slot, extent_t want) noexcept
  {
    for (std::size_t i = 0; i < slot.answer_count; ++i)
    {
      if (slot.answers[i].want == want)
        return &slot.answers[i];
    }
    return nullptr;
  }

  void note_answer(slot_t &slot, extent_t want, extent_t size)
  {
    if (auto *known = answer(slot, want))
    {
      known->size = size;
      known->asked = _pass;
      return;
    }
    std::size_t at = slot.answer_count;
    if (at < slot.answers.size())
      ++slot.answer_count;
    else
    {
      // The one asked for longest ago makes room. If a layout of its parent's that still stands
      // may have asked it, the parent is told when it next looks (same()).
      at = 0;
      for (std::size_t i = 1; i < slot.answers.size(); ++i)
      {
        if (slot.answers[i].asked < slot.answers[at].asked)
          at = i;
      }
      if (slot.parent && slot.answers[at].asked >= slot.parent->since)
        slot.lost_in = _pass;
    }
    slot.answers[at] = {want, size, _pass};
  }

  // Once a pass, for a slot that changed or has something below it that did: either its entries
  // and all it has answered stand, or none of it does and it is laid out when it is next asked.
  void prepare(slot_t &slot)
  {
    if (!slot.subtree_dirty || slot.done_in == _pass)
      return;
    slot.done_in = _pass;
    if (!slot.stale && slot.laid_out && children_same(slot))
    {
      if (walk_fault())
        check_kept(slot);
      return;
    }
    slot.laid_out = false;
    slot.answer_count = 0;
    slot.since = _pass;
  }

  // Whether the children of `slot` that changed, or have something below them that did, answer
  // as they did. They are laid out on the way, and what the slot adds up of them is brought up
  // to what they are now.
  bool children_same(slot_t &slot)
  {
    bool redraw = false;
    for (auto *child : slot.changed)
    {
      // One that two views mount is given what the second says, whichever of them ran.
      if (child->parent != &slot || child->refs != 1)
        return false;
      // Laid out from emit, and as large as its mount says (G112).
      if (child->lazy)
        continue;
      const std::size_t prims = child->subtree_prims;
      const std::uint32_t targets = child->targets;
      const drawn_t drawn = child->drawn;
      if (!same(*child))
        return false;
      slot.subtree_prims += child->subtree_prims - prims;
      slot.targets += child->targets - targets;
      redraw = redraw || !(child->drawn == drawn);
    }
    went(slot.changed.size());
    if (redraw)
    {
      slot.drawn = {};
      _clips.assign(1, no_clip);
      add_drawn(slot.drawn, slot.entries, 0, slot.entries.size(), _clips, 1.0f / _scale);
      went(slot.entries.size());
    }
    return true;
  }

  // Whether a child that changed, or has something below it that did, comes to the size it did
  // for each want its parent's layouts asked it, those of them that still stand. It is left laid
  // out for the want it was placed with.
  bool same(slot_t &child)
  {
    const slot_t &parent = *child.parent;
    std::array<slot_t::answer_t, 4> asked;
    std::size_t count = 0;
    for (std::size_t i = 0; i < child.answer_count; ++i)
    {
      if (child.answers[i].asked >= parent.since)
        asked[count++] = child.answers[i];
    }
    const bool lost = child.lost_in != 0 && child.lost_in >= parent.since;
    const bool had = child.laid_out;
    const extent_t placed = child.want;
    prepare(child);
    // A popup takes no room, whatever its size (G46).
    if (child.popup)
    {
      lay_out(child);
      return true;
    }
    // Its own view did not run and nothing below it sizes otherwise: all it ever answered stands.
    if (child.laid_out)
      return true;
    if (!had || lost)
      return false;
    const slot_t::answer_t *last = nullptr;
    for (std::size_t i = 0; i < count; ++i)
    {
      if (asked[i].want == placed)
        last = &asked[i];
    }
    if (!last)
      return false;
    for (std::size_t i = 0; i < count; ++i)
    {
      if (&asked[i] == last)
        continue;
      place_all(child, asked[i].want);
      if (child.size != asked[i].size)
        return false;
    }
    place_all(child, placed);
    return child.size == last->size;
  }

  // For tests (set_walk_check): a slot that kept its entries has the ones it would be given if it
  // were laid out from nothing.
  void check_kept(slot_t &slot)
  {
    const uncounted_t uncounted{_went};
    std::vector<entry_t> kept = std::move(slot.entries);
    const extent_t size = slot.size;
    const std::size_t prims = slot.subtree_prims;
    const std::uint32_t targets = slot.targets;
    const drawn_t drawn = slot.drawn;
    // Laying it out says that it was: none of that is so, of a slot that kept what it had.
    const bool remade = slot.remade;
    const bool relaid = slot.relaid;
    const auto answers = slot.answers;
    const auto answer_count = slot.answer_count;
    const auto lost_in = slot.lost_in;
    std::vector<slot_t *> changed = slot.changed;
    slot.entries = {};
    place_all(slot, slot.want);
    bool ok = size == slot.size && prims == slot.subtree_prims && targets == slot.targets && drawn == slot.drawn && kept.size() == slot.entries.size();
    for (std::size_t i = 0; ok && i < kept.size(); ++i)
    {
      const auto &a = kept[i];
      const auto &b = slot.entries[i];
      ok = std::memcmp(&a.prim, &b.prim, sizeof(prim_t)) == 0 && a.child == b.child && a.box == b.box && a.texture == b.texture && a.x == b.x && a.y == b.y && a.ordinal == b.ordinal && a.clip == b.clip;
    }
    slot.remade = remade;
    slot.relaid = relaid;
    slot.answers = answers;
    slot.answer_count = answer_count;
    slot.lost_in = lost_in;
    slot.changed = std::move(changed);
    if (!ok)
    {
      char text[160];
      std::snprintf(text, sizeof text, "frame %llu, component %p: it kept a layout that is not the one it would be given", static_cast<unsigned long long>(_frame), slot.component);
      walk_fault()(text);
    }
  }

  // Lay a slot out from its output, for `want`.
  void place_all(slot_t &slot, extent_t want)
  {
    mark(slot);
    slot.done_in = _pass;
    // What changed below it is looked at as it is placed.
    slot.changed.clear();
    slot.stale = false;
    slot.remade = true;
    slot.relaid = true;
    slot.entries.clear();
    slot.subtree_prims = 0;
    int ordinal = 0;
    slot.size = place(slot, slot.output, 0, 0, ordinal, want).size;
    went(slot.entries.size());
    // A lazy slot is as large as its mount said, whatever its view put in it (G112).
    if (slot.lazy)
      slot.size = slot.lazy_size;
    slot.want = want;
    slot.laid_out = true;
    slot.targets = 0;
    const std::size_t count = slot.entries.size();
    for (std::size_t i = 0; i < count; ++i)
    {
      const auto &entry = slot.entries[i];
      if (i + ahead < count)
        fetch_ahead(slot.entries[i + ahead].child);
      // A lazy child counts as one whatever it holds: it is laid out after its parent, from emit,
      // and what it holds then must not be skipped for a count taken before.
      if (entry.child)
        slot.targets += entry.child->lazy ? std::max<std::uint32_t>(entry.child->targets, 1) : entry.child->targets;
      else if (entry.target)
        ++slot.targets;
    }
    slot.drawn = {};
    _clips.assign(1, no_clip);
    add_drawn(slot.drawn, slot.entries, 0, slot.entries.size(), _clips, 1.0f / _scale);
    note_answer(slot, want, slot.size);
  }

  static constexpr extent_t unconstrained{-1, -1};

  // What placing a node produced: its size, and its first baseline below its top if it has one.
  struct placed_t
  {
    extent_t size;
    float baseline = -1;
    [[nodiscard]] bool has_baseline() const noexcept
    {
      return baseline >= 0;
    }
  };

  // A child a container has placed at its start position: the range of entries it produced, so
  // that moving it into position reaches all of them.
  struct placed_child_t
  {
    std::size_t begin = 0;
    std::size_t end = 0;
    placed_t placed;
  };

  placed_child_t place_child(slot_t &slot, const node_t &node, float x, float y, int &ordinal, extent_t want = unconstrained)
  {
    placed_child_t child;
    child.begin = slot.entries.size();
    child.placed = place(slot, node, x, y, ordinal, want);
    child.end = slot.entries.size();
    return child;
  }

  void shift(slot_t &slot, const placed_child_t &child, float dx, float dy)
  {
    if (dx == 0 && dy == 0)
      return;
    for (std::size_t i = child.begin; i < child.end; ++i)
    {
      auto &entry = slot.entries[i];
      entry.x += dx;
      entry.y += dy;
      if (!entry.child)
        move_prim(entry.prim, dx, dy);
    }
  }

  // A node's size with nothing given to it: placed and then taken back. Cached for the frame by
  // the node's address, so a flex container's children are measured once however deep it nests; a
  // mounted child that did not change answers from its last layout.
  placed_t measure(slot_t &slot, const node_t &node)
  {
    if (const auto *mount = std::get_if<mount_t>(&node))
    {
      if (auto *child = existing(*mount))
      {
        // One that changed answers too, if what changed leaves its sizes as they were. Not a popup
        // or a lazy child, which are not placed by their size.
        if (child->subtree_dirty && !child->popup && !child->lazy)
          prepare(*child);
        if (!child->subtree_dirty || (child->done_in == _pass && !child->popup && !child->lazy))
        {
          if (auto *known = answer(*child, unconstrained))
          {
            known->asked = _pass;
            return {scaled(known->size, child->scale)};
          }
        }
      }
    }
    if (auto it = _measured.find(&node); it != _measured.end())
      return it->second;
    const auto entries = slot.entries.size();
    const auto prims = slot.subtree_prims;
    int ordinal = 0;
    const auto placed = place(slot, node, 0, 0, ordinal, unconstrained);
    slot.entries.resize(entries);
    slot.subtree_prims = prims;
    _measured.emplace(&node, placed);
    return placed;
  }

  static float grow_of(const node_t &node) noexcept
  {
    if (const auto *box = std::get_if<box_t>(&node))
      return box->grow;
    if (const auto *row = std::get_if<row_t>(&node))
      return row->grow;
    if (const auto *column = std::get_if<column_t>(&node))
      return column->grow;
    if (const auto *grid = std::get_if<grid_t>(&node))
      return grid->grow;
    if (const auto *spacer = std::get_if<spacer_t>(&node))
      return spacer->grow;
    return 0;
  }

  // Layout is children first. A container places each child at its start position, and moves it
  // once its own size is known -- which is only once every child has been placed. Only a container
  // that hands out space -- to children that grow or stretch, or because it was given a size --
  // measures its children first (G42).
  placed_t place(slot_t &slot, const node_t &node, float x, float y, int &ordinal, extent_t want = unconstrained)
  {
    if (const auto *box = std::get_if<box_t>(&node))
      return place_box(slot, *box, x, y, ordinal, want);
    if (const auto *text = std::get_if<text_t>(&node))
    {
      const auto laid = _text.add_text(*text, default_font(), x, y, _glyphs);
      place_glyphs(slot);
      return {laid.size, laid.baseline};
    }
    if (const auto *icon = std::get_if<icon_t>(&node))
    {
      const auto size = _text.add_icon(*icon, x, y, _glyphs);
      place_glyphs(slot);
      return {size};
    }
    if (const auto *line = std::get_if<polyline_t>(&node))
      return place_polyline(slot, *line, x, y);
    if (const auto *map = std::get_if<heatmap_t>(&node))
    {
      _text.add_heatmap(*map, x, y, _glyphs);
      place_glyphs(slot);
      return {map->size};
    }
    if (const auto *image = std::get_if<image_t>(&node))
    {
      _text.add_image(*image, x, y, _glyphs);
      place_glyphs(slot);
      return {image->size};
    }
    if (const auto *canvas = std::get_if<canvas_t>(&node))
    {
      _text.add_canvas(*canvas, x, y, _glyphs);
      place_glyphs(slot);
      return {canvas->size};
    }
    if (const auto *texture = std::get_if<texture_t>(&node))
    {
      if (texture->texture && texture->size.width > 0 && texture->size.height > 0)
      {
        entry_t entry{texture_prim(*texture, x, y)};
        entry.texture = texture;
        slot.entries.push_back(entry);
        ++slot.subtree_prims;
      }
      return {texture->size};
    }
    if (const auto *spacer = std::get_if<spacer_t>(&node))
      return {{std::max(spacer->size.width, want.width), std::max(spacer->size.height, want.height)}};
    if (const auto *at = std::get_if<at_t>(&node))
    {
      extent_t size;
      for (const auto &child : at->children)
      {
        const auto placed = place(slot, child, x + at->x, y + at->y, ordinal);
        size.width = std::max(size.width, int(std::ceil(at->x + float(placed.size.width))));
        size.height = std::max(size.height, int(std::ceil(at->y + float(placed.size.height))));
      }
      return {size};
    }
    if (const auto *mount = std::get_if<mount_t>(&node))
    {
      auto *child = existing(*mount);
      if (!child)
        return {};
      if (child->popup)
      {
        // Laid out for its own content, placed here, and taking no room (G46).
        lay_out(*child);
        entry_t entry;
        entry.child = child;
        entry.x = x;
        entry.y = y;
        child->entry_at = std::uint32_t(slot.entries.size());
        slot.entries.push_back(entry);
        slot.subtree_prims += child->subtree_prims;
        return {};
      }
      const float s = child->scale;
      if (child->lazy)
      {
        // Its size was stated, and that is all there is of it until emit finds it in view (G112).
        // Its prims are in a chunk of its own, always, and never count towards this slot's.
        entry_t entry;
        entry.child = child;
        entry.x = x;
        entry.y = y;
        child->entry_at = std::uint32_t(slot.entries.size());
        slot.entries.push_back(entry);
        return {scaled(child->lazy_size, s)};
      }
      // A scaled child is laid out in its own units and takes up its scaled size.
      lay_out(*child, s == 1 ? want : extent_t{want.width >= 0 ? int(float(want.width) / s) : -1, want.height >= 0 ? int(float(want.height) / s) : -1});
      entry_t entry;
      entry.child = child;
      entry.x = x;
      entry.y = y;
      child->entry_at = std::uint32_t(slot.entries.size());
      slot.entries.push_back(entry);
      slot.subtree_prims += child->subtree_prims;
      // A component's baseline is not kept between frames, so a mounted child has none.
      return {scaled(child->size, s)};
    }
    if (const auto *row = std::get_if<row_t>(&node))
      return place_line(slot, row->children, true, row->gap, row->align, row->padding, x, y, ordinal, want, row->shares);
    if (const auto *grid = std::get_if<grid_t>(&node))
      return place_grid(slot, *grid, x, y, ordinal, want);
    const auto &column = std::get<column_t>(node);
    return place_line(slot, column.children, false, column.gap, column.align, column.padding, x, y, ordinal, want, column.shares);
  }

  placed_t place_box(slot_t &slot, const box_t &box, float x, float y, int &ordinal, extent_t want)
  {
    // The box is drawn before its children, so its entries go in first and are filled in once the
    // children have given it its size.
    const bool shadowed = has_shadow(box);
    if (shadowed)
    {
      slot.entries.push_back(entry_t{});
      ++slot.subtree_prims;
    }
    const std::size_t index = slot.entries.size();
    slot.entries.push_back(entry_t{});
    ++slot.subtree_prims;
    const int box_ordinal = ordinal++;

    const auto &pad = box.padding;
    const bool stretch_x = box.align_x == align_t::stretch;
    const bool stretch_y = box.align_y == align_t::stretch;
    // A child stretched to the room needs the room first, and the room needs the children's sizes.
    extent_t room{-1, -1};
    if (stretch_x || stretch_y)
    {
      extent_t content;
      for (const auto &node : box.children)
      {
        const auto natural = measure(slot, node).size;
        content.width = std::max(content.width, natural.width);
        content.height = std::max(content.height, natural.height);
      }
      room = {fit(box, box.size.width, content.width + pad.left + pad.right, want.width) - pad.left - pad.right, fit(box, box.size.height, content.height + pad.top + pad.bottom, want.height) - pad.top - pad.bottom};
    }
    const extent_t child_want{stretch_x ? room.width : -1, stretch_y ? room.height : -1};
    const std::size_t clip_index = slot.entries.size();
    if (box.clip)
      slot.entries.push_back(entry_t{.clip = 1});

    std::vector<placed_child_t> children;
    children.reserve(box.children.size());
    extent_t content;
    for (const auto &node : box.children)
    {
      children.push_back(place_child(slot, node, x + float(pad.left), y + float(pad.top), ordinal, child_want));
      content.width = std::max(content.width, children.back().placed.size.width);
      content.height = std::max(content.height, children.back().placed.size.height);
    }
    const extent_t size{fit(box, box.size.width, content.width + pad.left + pad.right, want.width), fit(box, box.size.height, content.height + pad.top + pad.bottom, want.height)};
    room = {size.width - pad.left - pad.right, size.height - pad.top - pad.bottom};
    float baseline = -1;
    for (const auto &child : children)
    {
      const float dx = aligned(box.align_x, room.width, child.placed.size.width, _scale);
      const float dy = aligned(box.align_y, room.height, child.placed.size.height, _scale);
      shift(slot, child, dx, dy);
      if (baseline < 0 && child.placed.has_baseline())
        baseline = float(pad.top) + dy + child.placed.baseline;
    }

    if (box.clip)
    {
      auto &open = slot.entries[clip_index].prim;
      open.x = x + box.border_width;
      open.y = y + box.border_width;
      open.width = std::max(float(size.width) - 2 * box.border_width, 0.0f);
      open.height = std::max(float(size.height) - 2 * box.border_width, 0.0f);
      slot.entries.push_back(entry_t{.clip = -1});
    }
    if (shadowed)
      slot.entries[index - 1].prim = shadow_prim(box, x, y, size);
    auto &entry = slot.entries[index];
    entry.prim = box_prim(box, x, y, size);
    entry.box = &box;
    entry.target = box.events.source || box.on_press;
    entry.x = x;
    entry.y = y;
    entry.ordinal = box_ordinal;
    return {size, baseline};
  }

  // A box's size along one dimension: at least its own and what it is given, and big enough for its
  // content unless it clips and one of the other two decided.
  static int fit(const box_t &box, int own, int content, int given) noexcept
  {
    if (box.clip && (own > 0 || given >= 0))
      return std::max(own, given);
    return std::max({own, content, given});
  }

  placed_t place_line(slot_t &slot, const std::vector<node_t> &nodes, bool horizontal, int gap, align_t align, const edges_t &pad, float x, float y, int &ordinal, extent_t want, bool shares = false)
  {
    const int pad_along = horizontal ? pad.left + pad.right : pad.top + pad.bottom;
    const int pad_across = horizontal ? pad.top + pad.bottom : pad.left + pad.right;
    const int want_along = horizontal ? want.width : want.height;
    const int want_across = horizontal ? want.height : want.width;

    // What each child is given: its share of the space left along the line if it grows, the line's
    // whole breadth if the line stretches. Without either, nothing is measured.
    std::vector<extent_t> wants(nodes.size(), unconstrained);
    int across_room = -1;
    float total_grow = 0;
    for (const auto &node : nodes)
      total_grow += std::max(grow_of(node), 0.0f);
    if (total_grow > 0 || align == align_t::stretch || want_along >= 0 || want_across >= 0)
    {
      std::vector<extent_t> naturals;
      naturals.reserve(nodes.size());
      int natural_along = 0;
      int natural_across = 0;
      for (std::size_t i = 0; i < nodes.size(); ++i)
      {
        naturals.push_back(measure(slot, nodes[i]).size);
        natural_along += (horizontal ? naturals.back().width : naturals.back().height) + (i > 0 ? gap : 0);
        natural_across = std::max(natural_across, horizontal ? naturals.back().height : naturals.back().width);
      }
      across_room = std::max(natural_across, want_across - pad_across);
      const int extra = std::max(want_along - pad_along - natural_along, 0);
      // Shares are whole units; what rounding leaves over goes to the last child that grows.
      int handed = 0;
      std::size_t last = nodes.size();
      for (std::size_t i = 0; i < nodes.size(); ++i)
      {
        if (grow_of(nodes[i]) > 0)
          last = i;
      }
      // A line that shares (row_t::shares) divides everything its growing children have between
      // them: the length it is given, or what they all need, less what the others take.
      int whole = 0;
      if (shares)
      {
        int fixed = 0;
        for (std::size_t i = 0; i < nodes.size(); ++i)
        {
          if (grow_of(nodes[i]) <= 0)
            fixed += horizontal ? naturals[i].width : naturals[i].height;
        }
        const int gaps = nodes.empty() ? 0 : gap * int(nodes.size() - 1);
        whole = std::max((want_along >= 0 ? want_along - pad_along : natural_along) - fixed - gaps, 0);
      }
      for (std::size_t i = 0; i < nodes.size(); ++i)
      {
        auto &w = wants[i];
        const float g = std::max(grow_of(nodes[i]), 0.0f);
        if (g > 0 && shares)
        {
          const int share = i == last ? whole - handed : int(float(whole) * g / total_grow);
          handed += share;
          (horizontal ? w.width : w.height) = share;
        }
        else if (g > 0 && extra > 0)
        {
          const int share = i == last ? extra - handed : int(float(extra) * g / total_grow);
          handed += share;
          (horizontal ? w.width : w.height) = (horizontal ? naturals[i].width : naturals[i].height) + share;
        }
        if (align == align_t::stretch)
          (horizontal ? w.height : w.width) = across_room;
      }
    }

    std::vector<placed_child_t> children;
    children.reserve(nodes.size());
    // Where each child starts along the line, from the content's edge.
    std::vector<int> starts;
    starts.reserve(nodes.size());
    int along = 0;
    for (std::size_t i = 0; i < nodes.size(); ++i)
    {
      if (i > 0)
        along += gap;
      starts.push_back(along);
      const float cx = x + float(pad.left + (horizontal ? along : 0));
      const float cy = y + float(pad.top + (horizontal ? 0 : along));
      children.push_back(place_child(slot, nodes[i], cx, cy, ordinal, wants[i]));
      const auto &size = children.back().placed.size;
      along += horizontal ? size.width : size.height;
    }
    along = std::max(along, want_along - pad_along);

    int across = std::max(across_room, 0);
    float baseline = -1;
    if (horizontal && align == align_t::baseline)
    {
      // Above the shared baseline, the tallest ascent; below it, the deepest descent. A child with
      // no baseline stands on it. Text moves by a fraction of a unit here, and that is exact: each
      // baseline is a whole number of pixels below its anchor, so all of them land on one pixel row.
      const auto baseline_of = [](const placed_t &placed) { return placed.has_baseline() ? placed.baseline : float(placed.size.height); };
      float above = 0;
      float below = 0;
      for (const auto &child : children)
      {
        above = std::max(above, baseline_of(child.placed));
        below = std::max(below, float(child.placed.size.height) - baseline_of(child.placed));
      }
      for (const auto &child : children)
        shift(slot, child, 0, above - baseline_of(child.placed));
      across = std::max(across, int(std::ceil(above + below - 1e-3f)));
      if (!children.empty())
        baseline = float(pad.top) + above;
    }
    else
    {
      for (const auto &child : children)
        across = std::max(across, horizontal ? child.placed.size.height : child.placed.size.width);
      for (std::size_t i = 0; i < children.size(); ++i)
      {
        const auto &child = children[i];
        const auto &size = child.placed.size;
        const float d = aligned(align, across, horizontal ? size.height : size.width, _scale);
        shift(slot, child, horizontal ? 0.0f : d, horizontal ? d : 0.0f);
        if (baseline < 0 && child.placed.has_baseline())
          baseline = float(pad.top) + (horizontal ? d : float(starts[i])) + child.placed.baseline;
      }
    }
    const extent_t content = horizontal ? extent_t{along, across} : extent_t{across, along};
    return {{content.width + pad.left + pad.right, content.height + pad.top + pad.bottom}, baseline};
  }

  placed_t place_grid(slot_t &slot, const grid_t &grid, float x, float y, int &ordinal, extent_t want)
  {
    assert(grid.columns > 0);
    const auto &pad = grid.padding;
    const auto columns = std::size_t(grid.columns);
    const std::size_t rows = (grid.children.size() + columns - 1) / columns;

    int cell_width = 0;
    std::vector<int> row_heights(rows, 0);
    for (std::size_t i = 0; i < grid.children.size(); ++i)
    {
      const auto natural = measure(slot, grid.children[i]).size;
      cell_width = std::max(cell_width, natural.width);
      row_heights[i / columns] = std::max(row_heights[i / columns], natural.height);
    }
    const int gaps_x = grid.gap_x * (grid.columns - 1);
    if (want.width >= 0)
      cell_width = std::max(cell_width, (want.width - pad.left - pad.right - gaps_x) / grid.columns);

    const bool stretch = grid.align == align_t::stretch;
    float baseline = -1;
    int top = 0;
    for (std::size_t r = 0; r < rows; ++r)
    {
      if (r > 0)
        top += grid.gap_y;
      for (std::size_t c = 0; c < columns && r * columns + c < grid.children.size(); ++c)
      {
        const int left = int(c) * (cell_width + grid.gap_x);
        const extent_t cell_want = stretch ? extent_t{cell_width, row_heights[r]} : unconstrained;
        const auto child = place_child(slot, grid.children[r * columns + c], x + float(pad.left + left), y + float(pad.top + top), ordinal, cell_want);
        const float dx = aligned(grid.align, cell_width, child.placed.size.width, _scale);
        const float dy = aligned(grid.align, row_heights[r], child.placed.size.height, _scale);
        shift(slot, child, dx, dy);
        if (baseline < 0 && child.placed.has_baseline())
          baseline = float(pad.top + top) + dy + child.placed.baseline;
      }
      top += row_heights[r];
    }
    const int content_width = rows > 0 ? cell_width * grid.columns + gaps_x : 0;
    return {{std::max(content_width + pad.left + pad.right, want.width), std::max(top + pad.top + pad.bottom, want.height)}, baseline};
  }

  // Areas first, so the line covers the antialiased top edge of its own fill; then the segments;
  // then the markers over both.
  placed_t place_polyline(slot_t &slot, const polyline_t &line, float x, float y)
  {
    // Past four points a pixel column, M4 decimation: what is drawn is the same, and a million
    // points become a few thousand segments (G28, G44). Markers are each drawn, so never decimated.
    std::vector<vec2_t> decimated;
    const float columns = float(line.size.width) * _scale;
    if (line.marker <= 0 && columns > 0 && float(line.points.size()) > 4 * columns + 8)
      decimated = decimate_m4(line.points, _scale);
    const auto &points = decimated.empty() ? line.points : decimated;
    const auto push = [&](const prim_t &prim)
    {
      slot.entries.push_back(entry_t{prim});
      ++slot.subtree_prims;
    };
    if (line.fill.a > 0)
    {
      const float bottom = y + float(line.size.height);
      for (std::size_t i = 1; i < points.size(); ++i)
      {
        if (!(points[i].x > points[i - 1].x))
          continue;
        prim_t prim;
        prim.kind = prim_kind_t::area;
        prim.x = x + points[i - 1].x;
        prim.y = y + points[i - 1].y;
        prim.radii[0] = x + points[i].x;
        prim.radii[1] = y + points[i].y;
        prim.radii[2] = bottom;
        prim.fill = line.fill;
        push(prim);
      }
    }
    if (line.width > 0 && line.color.a > 0)
    {
      append_line_segments(points, x, y, line.width, line.color, _glyphs);
      place_glyphs(slot);
    }
    if (line.marker > 0 && line.color.a > 0)
    {
      const float r = line.marker * 0.5f;
      for (const auto &point : points)
      {
        prim_t prim;
        prim.x = x + point.x - r;
        prim.y = y + point.y - r;
        prim.width = line.marker;
        prim.height = line.marker;
        for (auto &radius : prim.radii)
          radius = r;
        prim.fill = line.color;
        push(prim);
      }
    }
    return {line.size};
  }

  void place_glyphs(slot_t &slot)
  {
    for (const auto &prim : _glyphs)
      slot.entries.push_back(entry_t{prim});
    slot.subtree_prims += _glyphs.size();
    _glyphs.clear();
  }

  // The font for text that names none, looked up on first use.
  const font_t &default_font()
  {
    if (!_default_font && !_looked_for_font)
    {
      _looked_for_font = true;
      if (_config.font)
        _default_font = _config.font;
      else if (auto font = font_t::system_default())
        _default_font = std::move(*font);
    }
    return _default_font;
  }

  // ---- chunks (G29). The root always holds one. Any other subtree holds one from the threshold
  // up and gives it back below half of it, so a subtree near the limit does not switch every frame.
  static extent_t scaled(extent_t size, float s) noexcept
  {
    if (s == 1)
      return size;
    return {int(std::ceil(float(size.width) * s - 1e-3f)), int(std::ceil(float(size.height) * s - 1e-3f))};
  }

  bool decide_holder(slot_t &slot)
  {
    const std::size_t threshold = std::max<std::size_t>(_config.chunk_threshold, 1);
    // A scaled subtree is drawn as runs of its own, since the scale is a run's. A lazy one is made
    // after the chunk it would otherwise be part of (G112).
    const bool now = slot.scale != 1 || slot.popup || slot.lazy || (slot.holder ? slot.subtree_prims >= std::max<std::size_t>(threshold / 2, 1) : slot.subtree_prims >= threshold);
    if (now != slot.holder)
    {
      slot.holder = now;
      slot.chunk = {};
    }
    return now;
  }

  // ---- what is drawn on (G116)

  // What the entries [first, last) of a slot draw on, added to `to`: its own prims, from how the
  // shader places each kind (src/shaders/ui.slang), and its children where they are placed.
  // `clips` is the clips open at `first`, innermost last, and is followed; `pixel` is a pixel in
  // the window's units. The prims between one clip and the next are under one bound, so their
  // boxes are joined as they come and cut once: this is gone through for every entry of every
  // slot that is laid out.
  static void add_drawn(drawn_t &to, const std::vector<entry_t> &entries, std::size_t first, std::size_t last, std::vector<clip_rect_t> &clips, float pixel)
  {
    constexpr float none = 3.0e38f;
    clip_rect_t box{none, none, -none, -none};
    std::array<float, 4> reach{0, 0, 0, 0};
    const auto grow = [&](float left, float top, float right, float bottom, float past_left, float past_top, float past_right, float past_bottom)
    {
      box = {std::min(box[0], left), std::min(box[1], top), std::max(box[2], right), std::max(box[3], bottom)};
      reach = {std::max(reach[0], past_left), std::max(reach[1], past_top), std::max(reach[2], past_right), std::max(reach[3], past_bottom)};
    };
    const auto flush = [&]
    {
      if (box[2] < box[0])
        return;
      ink_t own{box, reach, no_clip};
      own.cut(clips.back());
      to.ink.add(own);
      box = {none, none, -none, -none};
      reach = {0, 0, 0, 0};
    };
    for (std::size_t i = first; i < last; ++i)
    {
      const entry_t &entry = entries[i];
      if (i + ahead < last)
        fetch_ahead(entries[i + ahead].child);
      if (entry.clip != 0)
      {
        flush();
        if (entry.clip > 0)
          clips.push_back(intersect(clips.back(), {entry.prim.x, entry.prim.y, entry.prim.x + entry.prim.width, entry.prim.y + entry.prim.height}));
        else if (clips.size() > 1)
          clips.pop_back();
        continue;
      }
      if (const slot_t *child = entry.child)
      {
        // Drawn apart, wherever it fits in the window (G46).
        if (child->popup)
        {
          to.popups = true;
          continue;
        }
        const float s = child->scale;
        const auto here = [&](const clip_rect_t &in) { return clip_rect_t{entry.x + in[0] * s, entry.y + in[1] * s, entry.x + in[2] * s, entry.y + in[3] * s}; };
        // What a lazy child's view makes is not known here, nor whether it has run: its stated
        // box is kept apart, and emit asks about the child itself while that is near the view
        // (G112).
        if (child->lazy)
        {
          join(to.lazy, here({0, 0, float(child->lazy_size.width), float(child->lazy_size.height)}));
          continue;
        }
        const drawn_t &below = child->drawn;
        to.popups = to.popups || below.popups;
        if (below.lazy[2] >= below.lazy[0])
          join(to.lazy, here(below.lazy));
        if (below.press[2] >= below.press[0])
        {
          const clip_rect_t press = intersect(clips.back(), here(below.press));
          if (!empty(press))
            join(to.press, press);
        }
        if (below.ink.none())
          continue;
        ink_t ink = below.ink.in(entry.x, entry.y, s);
        ink.cut(clips.back());
        to.ink.add(ink);
        continue;
      }
      const prim_t &prim = entry.prim;
      if (entry.target)
      {
        const clip_rect_t press = intersect(clips.back(), {entry.x, entry.y, entry.x + prim.width, entry.y + prim.height});
        if (!empty(press))
          join(to.press, press);
      }
      switch (prim.kind)
      {
      case prim_kind_t::coverage:
      case prim_kind_t::pixels:
      {
        // An anchor, and a rectangle of pixels at an offset from where the anchor rounds to.
        const float left = prim.radii[2];
        const float top = prim.radii[3];
        grow(prim.x, prim.y, prim.x, prim.y, (std::max(-left, 0.0f) + 1) * pixel, (std::max(-top, 0.0f) + 1) * pixel, (std::max(left + prim.width, 0.0f) + 1) * pixel, (std::max(top + prim.height, 0.0f) + 1) * pixel);
        break;
      }
      case prim_kind_t::segment:
      {
        // Half its width and a pixel and a half to either side, and five times that past a
        // mitred end, where the mitre limit stops it.
        const float wide = 2.5f * prim.border_width;
        const float past = 9 * pixel;
        grow(std::min(prim.x, prim.radii[0]) - wide, std::min(prim.y, prim.radii[1]) - wide, std::max(prim.x, prim.radii[0]) + wide, std::max(prim.y, prim.radii[1]) + wide, past, past, past, past);
        break;
      }
      case prim_kind_t::area:
        grow(std::min(prim.x, prim.radii[0]), std::min({prim.y, prim.radii[1], prim.radii[2]}), std::max(prim.x, prim.radii[0]), std::max({prim.y, prim.radii[1], prim.radii[2]}), pixel, pixel, pixel, pixel);
        break;
      default:
      {
        // A shape, with three sigmas of a shadow's tail; and an image, a heatmap or a texture,
        // which have no blur.
        const float tail = prim.kind == prim_kind_t::shape ? 3 * std::max(prim.blur, 0.0f) : 0;
        grow(prim.x - tail, prim.y - tail, prim.x + std::max(prim.width, 0.0f) + tail, prim.y + std::max(prim.height, 0.0f) + tail, pixel, pixel, pixel, pixel);
        break;
      }
      }
    }
    flush();
  }

  // ---- pages (G116)

  // What an entry counts for towards a page: a prim, a child that holds a chunk of its own, or all
  // the prims of a child that does not.
  [[nodiscard]] std::size_t weight(const entry_t &entry)
  {
    if (entry.clip != 0)
      return 0;
    if (!entry.child)
      return 1;
    return decide_holder(*entry.child) ? 1 : std::max<std::size_t>(entry.child->subtree_prims, 1);
  }

  // Cut the holder's entries into pages, each closed by the entry that fills it. A page that was
  // made from the same entries is kept, to be compared with them.
  void cut_pages(slot_t &holder, std::size_t target)
  {
    auto &chunk = holder.chunk;
    std::vector<page_t> before;
    before.swap(chunk.pages);
    const std::size_t count = holder.entries.size();
    std::size_t old = 0;
    std::size_t first = 0;
    std::size_t filled = 0;
    const auto close = [&](std::size_t last)
    {
      while (old < before.size() && before[old].first < first)
        ++old;
      if (old < before.size() && before[old].first == first && before[old].last == last)
        chunk.pages.push_back(std::move(before[old++]));
      else
      {
        auto &page = chunk.pages.emplace_back();
        page.first = std::uint32_t(first);
        page.last = std::uint32_t(last);
      }
      first = last;
      filled = 0;
    };
    for (std::size_t i = 0; i < count; ++i)
    {
      filled += weight(holder.entries[i]);
      if (filled >= target)
        close(i + 1);
    }
    if (first < count || chunk.pages.empty())
      close(count);
    chunk.cut_for = count;
  }

  // Bring a holder's pages up to its entries: which entries each is made from, whether each is
  // still what its entries flatten to, and what each draws on. Nothing below the entries is looked
  // at: a child that did not change added what it added before, and draws on what it drew on. A
  // page that is no longer what it was is flattened when it is next drawn (flatten_page), so what
  // changes out of view costs this and no more.
  //
  // A holder that kept its entries (G117) is looked at where a child of it changed, in the pages
  // those children are in, and nowhere else. Any other has every entry looked at once.
  void refresh(slot_t &holder)
  {
    const std::size_t target = std::max<std::size_t>(_config.chunk_page, 1);
    const std::size_t threshold = std::max<std::size_t>(_config.chunk_threshold, 1);
    if (holder.chunk.valid && !holder.remade && refresh_changed(holder, target, threshold))
    {
      if (walk_fault())
        check_refreshed(holder, target, threshold);
      return;
    }
    refresh_all(holder, target, threshold);
  }

  void refresh_all(slot_t &holder, std::size_t target, std::size_t threshold)
  {
    auto &chunk = holder.chunk;
    holder.remade = false;
    for (int pass = 0; pass < 2; ++pass)
    {
      if (chunk.cut_for != holder.entries.size())
        cut_pages(holder, target);
      _clips.assign(1, no_clip);
      std::size_t all = 0;
      bool again = false;
      for (auto &page : chunk.pages)
      {
        compare_page(holder, page, chunk.valid && page.clips == _clips);
        all += page.filled;
        // A page whose children grew is too much to flatten for one change.
        again = again || page.filled > 2 * target + threshold;
      }
      chunk.all = all;
      // And pages that shrank are more runs than there need be.
      again = again || chunk.pages.size() > 2 * (all / target + 1);
      if (!again)
        break;
      chunk.cut_for = std::size_t(-1);
    }
    chunk.valid = true;
  }

  // The pages with a child that changed in them, for a holder whose entries are the ones its pages
  // were last brought up to. False if that is not all there is to do: a child whose entry is not
  // where it says, or pages that have to be cut again.
  bool refresh_changed(slot_t &holder, std::size_t target, std::size_t threshold)
  {
    auto &chunk = holder.chunk;
    if (chunk.cut_for != holder.entries.size())
      return false;
    for (const auto *child : holder.changed)
    {
      if (child->entry_at >= holder.entries.size() || holder.entries[child->entry_at].child != child)
        return false;
    }
    went(holder.changed.size());
    for (const auto *child : holder.changed)
    {
      // The last page that begins at or before the child's entry.
      const auto next = std::upper_bound(chunk.pages.begin(), chunk.pages.end(), child->entry_at, [](std::uint32_t at, const page_t &page) { return at < page.first; });
      if (next == chunk.pages.begin())
        return false;
      auto &page = *(next - 1);
      if (child->entry_at >= page.last)
        return false;
      if (page.compared == _emits)
        continue;
      const std::size_t before = page.filled;
      _clips = page.clips;
      compare_page(holder, page, true);
      chunk.all += page.filled - before;
      if (page.filled > 2 * target + threshold)
        return false;
    }
    return chunk.pages.size() <= 2 * (chunk.all / target + 1);
  }

  // For tests (set_walk_check): the pages a holder did not look at are what looking at every one
  // of them makes them.
  void check_refreshed(slot_t &holder, std::size_t target, std::size_t threshold)
  {
    const uncounted_t uncounted{_went};
    auto &chunk = holder.chunk;
    struct seen_t
    {
      std::uint32_t first;
      std::uint32_t last;
      bool valid;
      std::uint64_t stale;
      drawn_t drawn;
      std::size_t filled;
      std::vector<clip_rect_t> clips;
    };
    std::vector<seen_t> before;
    for (const auto &page : chunk.pages)
      before.push_back({page.first, page.last, page.valid, page.stale, page.drawn, page.filled, page.clips});
    const std::size_t all = chunk.all;
    refresh_all(holder, target, threshold);
    bool ok = before.size() == chunk.pages.size() && all == chunk.all;
    for (std::size_t i = 0; ok && i < before.size(); ++i)
    {
      const auto &was = before[i];
      const auto &page = chunk.pages[i];
      ok = was.first == page.first && was.last == page.last && was.valid == page.valid && was.stale == page.stale && was.drawn == page.drawn && was.filled == page.filled && was.clips == page.clips;
    }
    if (!ok)
    {
      char text[160];
      std::snprintf(text, sizeof text, "frame %llu, component %p: its pages were not brought up to its entries", static_cast<unsigned long long>(_frame), holder.component);
      walk_fault()(text);
    }
  }

  // One page against the entries it is made from. `_clips` is the clips open where it begins, and
  // is followed to where it ends. `trusted` is whether the page can be what it was at all.
  void compare_page(slot_t &holder, page_t &page, bool trusted)
  {
    auto &chunk = holder.chunk;
    const float pixel = 1.0f / _scale;
    went(page.last - page.first);
    bool same = trusted && page.valid;
    if (page.clips != _clips)
      page.clips = _clips;
    // What it draws on is what it was for as long as the page is, unless a child with a chunk
    // of its own changed: that one is a place in the page whatever it has come to draw.
    bool redraw = !same;
    std::size_t filled = 0;
    std::size_t prim = 0;
    std::size_t texture = 0;
    std::size_t part = 0;
    std::size_t open = 0;
    std::size_t aimed = 0;
    for (std::size_t i = page.first; i < page.last; ++i)
    {
      const auto &entry = holder.entries[i];
      if (i + ahead < page.last)
        fetch_ahead(holder.entries[i + ahead].child);
      if (entry.clip != 0)
      {
        const clip_rect_t rect{entry.prim.x, entry.prim.y, entry.prim.x + entry.prim.width, entry.prim.y + entry.prim.height};
        if (same && part < page.parts.size())
        {
          const auto &was = page.parts[part++];
          same = was.clip == entry.clip && (entry.clip < 0 || (open < page.opened.size() && page.opened[open++] == rect));
        }
        else
          same = false;
        // The clips are followed here as add_drawn follows them, for the page after this one.
        if (entry.clip > 0)
          _clips.push_back(intersect(_clips.back(), rect));
        else if (_clips.size() > 1)
          _clips.pop_back();
        continue;
      }
      if (entry.child)
      {
        auto &child = *entry.child;
        const bool held = decide_holder(child);
        filled += held ? 1 : std::max<std::size_t>(child.subtree_prims, 1);
        // Whether it holds a chunk or not: one that does not may have one below it that does.
        if (child.subtree_dirty)
        {
          page.stale = _emits;
          redraw = true;
        }
        if (same && part < page.parts.size())
        {
          const auto &was = page.parts[part++];
          // One that holds its own chunk is a place in this one, whatever changed in it.
          same = was.clip == 0 && was.child == &child && was.x == entry.x && was.y == entry.y && was.holder == held && (held || !child.subtree_dirty) && was.scale == child.scale && was.popup == child.popup &&
                 was.lazy_size == (child.lazy ? child.lazy_size : extent_t{-1, -1});
          prim += was.prims;
          texture += was.textures;
        }
        else
          same = false;
        continue;
      }
      ++filled;
      same = same && prim < page.prims.size() && std::memcmp(&entry.prim, &page.prims[prim], sizeof(prim_t)) == 0 && (!entry.texture || (texture < page.textures.size() && entry.texture->texture == page.textures[texture]));
      // And aimed at as it was: a box may come to take presses with nothing of how it is drawn
      // changed.
      if (same)
      {
        const bool was = aimed < page.aimed.size() && page.aimed[aimed] == prim;
        same = was == entry.target;
        aimed += was ? 1 : 0;
      }
      ++prim;
      texture += entry.texture ? 1 : 0;
    }
    page.valid = same && prim == page.prims.size() && part == page.parts.size() && aimed == page.aimed.size();
    if (!page.valid || redraw)
    {
      // The one page of a chunk is all of its slot's entries, and layout found what those
      // draw on.
      if (chunk.pages.size() == 1)
        page.drawn = holder.drawn;
      else
      {
        _clips_again = page.clips;
        page.drawn = {};
        add_drawn(page.drawn, holder.entries, page.first, page.last, _clips_again, pixel);
      }
    }
    page.filled = filled;
    page.compared = _emits;
  }

  // Flatten a page's entries: the prims of the holder's own and of the children that hold no chunk
  // of their own, and a segment for each one that does. If those are the prims the page has, it
  // keeps its id, and a renderer that holds it is sent nothing.
  void flatten_page(slot_t &holder, page_t &page)
  {
    auto &prims = _flat_prims;
    auto &segments = _flat_segments;
    auto &textures = _flat_textures;
    went(page.last - page.first);
    prims.clear();
    segments.clear();
    textures.clear();
    page.parts.clear();
    page.opened.clear();
    page.aimed.clear();
    std::uint32_t begin = 0;
    std::vector<clip_rect_t> clips = page.clips;
    auto close_run = [&]
    {
      const auto end = std::uint32_t(prims.size());
      if (end > begin)
        segments.push_back(segment_t{begin, end, nullptr, 0, 0, clips.back()});
      begin = end;
    };
    auto walk = [&](auto &self, const slot_t &slot, std::size_t first, std::size_t last, float dx, float dy, bool top) -> void
    {
      for (std::size_t i = first; i < last; ++i)
      {
        const auto &entry = slot.entries[i];
        if (entry.clip != 0)
        {
          close_run();
          if (top)
          {
            page.parts.push_back({.clip = entry.clip});
            if (entry.clip > 0)
              page.opened.push_back({entry.prim.x, entry.prim.y, entry.prim.x + entry.prim.width, entry.prim.y + entry.prim.height});
          }
          if (entry.clip > 0)
            clips.push_back(intersect(clips.back(), {entry.prim.x + dx, entry.prim.y + dy, entry.prim.x + dx + entry.prim.width, entry.prim.y + dy + entry.prim.height}));
          else if (clips.size() > 1)
            clips.pop_back();
          continue;
        }
        if (!entry.child)
        {
          prim_t prim = entry.prim;
          if (top && entry.target)
            page.aimed.push_back(std::uint32_t(prims.size()));
          // Not by nothing: that would make a zero of a negative zero, and the prim another.
          if (dx != 0 || dy != 0)
            move_prim(prim, dx, dy);
          if (entry.texture)
          {
            // A texture is bound for a draw, so its prim is a segment, and so a run, of its own.
            close_run();
            prims.push_back(prim);
            textures.push_back(entry.texture->texture);
            segments.push_back(segment_t{begin, begin + 1, nullptr, 0, 0, clips.back(), std::uint32_t(textures.size())});
            ++begin;
            continue;
          }
          prims.push_back(prim);
          continue;
        }
        const std::size_t prims_before = prims.size();
        const std::size_t textures_before = textures.size();
        const bool held = decide_holder(*entry.child);
        if (held)
        {
          close_run();
          segments.push_back(segment_t{0, 0, entry.child, dx + entry.x, dy + entry.y, clips.back()});
        }
        else
          self(self, *entry.child, 0, entry.child->entries.size(), dx + entry.x, dy + entry.y, false);
        if (top)
          page.parts.push_back({.child = entry.child,
                                .x = entry.x,
                                .y = entry.y,
                                .prims = std::uint32_t(prims.size() - prims_before),
                                .textures = std::uint16_t(textures.size() - textures_before),
                                .holder = held,
                                .scale = entry.child->scale,
                                .popup = entry.child->popup,
                                .lazy_size = entry.child->lazy ? entry.child->lazy_size : extent_t{-1, -1}});
      }
    };
    walk(walk, holder, page.first, page.last, 0, 0, true);
    close_run();
    page.valid = true;
    // The id names the prims, which are what a renderer is sent: where a child's chunk is, how the
    // prims are cut into runs and which textures they show are the page's own business.
    if (page.id == 0 || prims.size() != page.prims.size() || (!prims.empty() && std::memcmp(prims.data(), page.prims.data(), prims.size() * sizeof(prim_t)) != 0))
    {
      page.prims.swap(prims);
      page.id = new_chunk_id();
    }
    page.segments.swap(segments);
    page.textures.swap(textures);
    // A texture is the program's, kept for as long as something here names it (G107): the page
    // does, and what was flattened beside it must not.
    textures.clear();
  }

  // Counted across every runtime, as a renderer may be shown the lists of more than one.
  [[nodiscard]] static std::uint64_t new_chunk_id() noexcept
  {
    static std::atomic<std::uint64_t> last{0};
    return ++last;
  }

  // The page's place among this display list's chunks, one more than its index: named once,
  // however many runs draw from it.
  [[nodiscard]] std::uint32_t list_chunk(page_t &page)
  {
    if (page.listed_in != _emits)
    {
      _chunks.push_back({page.id, page.prims});
      page.listed = std::uint32_t(_chunks.size());
      page.listed_in = _emits;
    }
    return page.listed;
  }

  // Whether a subtree's layout box at (x, y) is in the window or within a margin of it: what
  // decides whether a popup mounted in a subtree that draws nothing in view is shown, as it did
  // before what a subtree draws on was known (G116).
  [[nodiscard]] bool box_in_window(const slot_t &slot, float x, float y, float s) const noexcept
  {
    constexpr float margin = overhang;
    return x + float(slot.size.width) * s + margin > 0 && y + float(slot.size.height) * s + margin > 0 && x - margin < float(_logical.width) && y - margin < float(_logical.height);
  }

  // The whole frame: the root's chunks and those below it, then the popups.
  void emit_all()
  {
    _prims.clear();
    _runs.clear();
    _textures.clear();
    _chunks.clear();
    _picture.clear();
    _drawn = 0;
    ++_emits;
    _root->holder = true;
    _popups.clear();
    emit(*_root, 0, 0, 1);
    // Popups last, each moved inside the window; one may open another, which lands behind it in
    // the list and so is drawn over it.
    for (std::size_t i = 0; i < _popups.size(); ++i)
    {
      auto &popup = _popups[i];
      const float w = float(popup.slot->size.width) * popup.s;
      const float h = float(popup.slot->size.height) * popup.s;
      popup.x = std::max(0.0f, std::min(popup.x, float(_logical.width) - w));
      popup.y = std::max(0.0f, std::min(popup.y, float(_logical.height) - h));
      emit(*popup.slot, popup.x, popup.y, popup.s);
    }
  }

  // A holder skipped while something below it changed: its chunk, and those of the holders below
  // it on the changed path, no longer match their entries. They are flattened again when next drawn.
  void forget_chunks(slot_t &slot)
  {
    slot.chunk.valid = false;
    // What it kept of the program's goes now: it may not be drawn again for a long time, and its
    // view may no longer show that texture (G107).
    for (auto &page : slot.chunk.pages)
      page.textures.clear();
    went(slot.entries.size());
    for (const auto &entry : slot.entries)
    {
      if (entry.child && entry.child->subtree_dirty)
        forget_chunks(*entry.child);
    }
  }

  // `s` is the scale the holder is drawn at: its own times its ancestors'. `clip` is in the window's
  // units, what the holder's ancestors cut it to. A page that draws on nothing in view is passed
  // over without a look at what is in it, unless something in it is not a matter of what is drawn:
  // a popup, or a lazy child near the view.
  void emit(slot_t &holder, float x, float y, float s, const clip_rect_t &clip = no_clip)
  {
    if (holder.subtree_dirty || !holder.chunk.valid)
      refresh(holder);
    // What it can be seen through, and how far around that a lazy child is kept (show()).
    const clip_rect_t window{0, 0, float(_logical.width), float(_logical.height)};
    const clip_rect_t screen = intersect(clip, window);
    const clip_rect_t around = grown(screen, overhang + (screen[2] - screen[0]) / 2, overhang + (screen[3] - screen[1]) / 2);
    const auto lazy_near = [&](const clip_rect_t &lazy, float lx, float ly, float ls)
    {
      return lazy[2] >= lazy[0] && !empty(screen) && !empty(intersect({lx + lazy[0] * ls, ly + lazy[1] * ls, lx + lazy[2] * ls, ly + lazy[3] * ls}, around));
    };
    went(holder.chunk.pages.size());
    for (auto &page : holder.chunk.pages)
    {
      const bool drawn = !empty(screen) && !empty(intersect(page.drawn.ink.placed(x, y, s), screen));
      if (!drawn && !page.drawn.popups && !lazy_near(page.drawn.lazy, x, y, s))
      {
        // Passed over. What changed below it is not flattened for a frame that does not draw it,
        // so the chunks there are told they no longer match their entries; and a page that is not
        // what its entries make lets go of the program's textures, which its view may no longer
        // show (G107).
        if (page.stale == _emits)
        {
          went(page.last - page.first);
          for (std::size_t i = page.first; i < page.last; ++i)
          {
            auto *child = holder.entries[i].child;
            if (child && child->subtree_dirty)
              forget_chunks(*child);
          }
        }
        if (!page.valid)
          page.textures.clear();
        continue;
      }
      if (!page.valid)
        flatten_page(holder, page);
      went(page.segments.size());
      for (const auto &segment : page.segments)
      {
        clip_rect_t cut = clip;
        if (segment.clip != no_clip)
          cut = intersect(clip, {x + segment.clip[0] * s, y + segment.clip[1] * s, x + segment.clip[2] * s, y + segment.clip[3] * s});
        if (segment.child)
        {
          auto &child = *segment.child;
          const float cx = x + segment.x * s;
          const float cy = y + segment.y * s;
          const float cs = s * child.scale;
          // A popup is drawn after everything else, from step().
          if (child.popup)
          {
            _popups.push_back(popup_t{&child, cx, cy, cs});
            continue;
          }
          // A lazy child is made here, if it is in view and has to be (G112).
          if (child.lazy)
          {
            if (show(child, cx, cy, cs, cut))
              emit(child, cx, cy, cs, cut);
            continue;
          }
          // A chunk that draws on nothing in the window, or is cut away entirely, is not drawn
          // (G45), unless there is a lazy child near the view in it or a popup. Its own pages
          // would each be passed over; this passes over them all at once, and leaves one that
          // changed to be brought up to its entries when it is next drawn.
          const bool seen = drawn && !empty(cut) && !empty(intersect(child.drawn.ink.placed(cx, cy, cs), intersect(cut, window)));
          if (!seen && (empty(cut) || !((child.drawn.popups && box_in_window(child, cx, cy, cs)) || lazy_near(child.drawn.lazy, cx, cy, cs))))
          {
            if (child.subtree_dirty)
              forget_chunks(child);
            continue;
          }
          emit(child, cx, cy, cs, cut);
          continue;
        }
        if (!drawn || empty(cut))
          continue;
        run_t run{segment.begin, segment.end - segment.begin, x, y, s};
        std::copy(cut.begin(), cut.end(), run.clip);
        _drawn += run.count;
        _picture.push_back({page.id, run.first, run.count, x, y, s, cut});
        // For a renderer that keeps chunks the prims stay where they are and the run says which
        // page (G114); for any other they are copied into the frame's own array.
        if (_keep_chunks)
          run.chunk = list_chunk(page);
        else
        {
          run.first = std::uint32_t(_prims.size());
          _prims.insert(_prims.end(), page.prims.begin() + segment.begin, page.prims.begin() + segment.end);
        }
        if (segment.texture != 0)
        {
          _textures.push_back(page.textures[segment.texture - 1]);
          run.texture = std::uint32_t(_textures.size());
        }
        _runs.push_back(run);
      }
    }
  }

  // ---- lazy children (G112). Layout gives one its stated size and nothing else; emit, which is
  // the first to know where anything is in the window, calls show() for each it reaches.

  // How many entries ahead a child is asked for (fetch_ahead).
  static constexpr std::size_t ahead = 16;
  // How far outside its stated size a lazy child may draw and still be seen in time, and how far
  // outside the window a box may be and still be looked at for what a press can be aimed at.
  static constexpr float overhang = 64;

  static clip_rect_t grown(const clip_rect_t &r, float dx, float dy) noexcept
  {
    return {r[0] - dx, r[1] - dy, r[2] + dx, r[3] + dy};
  }

  // A lazy child drawn at (x, y), `s` times its size and cut to `clip`, all in the window's units.
  // In view, its view runs if it has to and it is laid out, here, in the frame that brought it
  // into view. Out of view but within half a view's worth of it, what it has is kept, so that a
  // child at the edge is not made again each time the view moves a little; farther out it is left
  // for the sweep that follows emit, as is one emit never reaches. Returns whether there is
  // anything of it to draw.
  bool show(slot_t &slot, float x, float y, float s, const clip_rect_t &clip)
  {
    using clock = std::chrono::steady_clock;
    // What it can be seen through: the window, cut to the clipping boxes around it.
    const clip_rect_t screen = intersect(clip, {0, 0, float(_logical.width), float(_logical.height)});
    if (empty(screen))
      return false;
    const clip_rect_t box{x, y, x + float(slot.lazy_size.width) * s, y + float(slot.lazy_size.height) * s};
    const clip_rect_t in_view = intersect(box, grown(screen, overhang, overhang));
    const clip_rect_t around = intersect(box, grown(screen, overhang + (screen[2] - screen[0]) / 2, overhang + (screen[3] - screen[1]) / 2));
    if (empty(around) || (empty(in_view) && !slot.shown))
      return false;
    slot.seen = _frame;
    // A window rectangle inside the box, in the child's own units, rounded outwards.
    const auto own = [&](const clip_rect_t &r)
    {
      const int left = std::max(0, int(std::floor((r[0] - x) / s)));
      const int top = std::max(0, int(std::floor((r[1] - y) / s)));
      const int right = std::min(slot.lazy_size.width, int(std::ceil((r[2] - x) / s)));
      const int bottom = std::min(slot.lazy_size.height, int(std::ceil((r[3] - y) / s)));
      return rect_t{left, top, right - left, bottom - top};
    };
    if (!empty(in_view))
    {
      const auto inside = [](const rect_t &part, const rect_t &of) { return part.x >= of.x && part.y >= of.y && part.x + part.width <= of.x + of.width && part.y + part.height <= of.y + of.height; };
      if (!slot.shown || slot.dirty || (slot.set_in_view && !inside(own(in_view), slot.in_view)))
      {
        const auto started = clock::now();
        if (slot.set_in_view)
        {
          slot.in_view = own(around);
          slot.set_in_view(slot.component, slot.in_view);
        }
        run_view(slot);
        slot.shown = true;
        if (!slot.listed)
        {
          slot.listed = true;
          _shown.push_back(&slot);
        }
        // What it mounts that is new, or was given other props, is built now, for this frame:
        // this frame's build is over.
        build(&slot);
        // What it mounted until now and no longer does is unmounted by the next frame's build,
        // which has to be asked for.
        if (!_orphans.empty())
          wake_frame();
        mark(slot);
        _late_views += clock::now() - started;
      }
    }
    // Near but out of view it is laid out all the same when something below it changed: its
    // entries would otherwise go on naming what a view below it has since replaced.
    if (slot.subtree_dirty || !slot.laid_out || slot.want != slot.lazy_size)
    {
      const auto started = clock::now();
      lay_out(slot, slot.lazy_size);
      _late_layout += clock::now() - started;
    }
    if (empty(in_view))
    {
      // Changed but not drawn: its chunk is flattened again when it next is.
      if (slot.subtree_dirty)
        forget_chunks(slot);
      return false;
    }
    return true;
  }

  // Let go of what a lazy slot's view made. What it mounted has one mount fewer, and what
  // nothing mounts now is unmounted by the next frame, which this asks for.
  void drop(slot_t &slot)
  {
    if (!slot.children.empty())
    {
      std::vector<slot_t *> before;
      before.swap(slot.children);
      for (auto *child : before)
      {
        if (child)
          release(slot, *child);
      }
      wake_frame();
    }
    slot.remount = false;
    slot.output = {};
    slot.mounts.clear();
    slot.entries.clear();
    slot.chunk = {};
    slot.targets = 0;
    slot.subtree_prims = 0;
    slot.shown = false;
    unlay(slot);
    // It shows nothing, and is told of above when it next does.
    slot.unplaced = false;
  }

  // After emit: every lazy slot that is shown and that emit did not find in view or near this
  // frame, because it is far out of view or because nothing that holds it was drawn at all, lets
  // go of what it has.
  void sweep_lazy()
  {
    // Whether any lazy child that is shown has something to press outside the box it stated, or a
    // lazy child of its own there: what is above it knows only the box (drawn_t::press).
    _press_overflow = false;
    went(_shown.size());
    const auto outside = [](const clip_rect_t &r, extent_t size) { return r[2] >= r[0] && r[3] >= r[1] && (r[0] < 0 || r[1] < 0 || r[2] > float(size.width) || r[3] > float(size.height)); };
    std::erase_if(_shown,
                  [&](slot_t *slot)
                  {
                    if (slot->shown && slot->seen == _frame)
                    {
                      _press_overflow = _press_overflow || outside(slot->drawn.press, slot->lazy_size) || outside(slot->drawn.lazy, slot->lazy_size);
                      return false;
                    }
                    if (slot->shown)
                      drop(*slot);
                    slot->listed = false;
                    return true;
                  });
  }

  // ---- what is where on screen (G117). Three things are asked of the boxes that layout placed:
  // which of them is under the pointer, at every event of it and once a frame; where each input
  // source's box is, for whoever asks it (bounds(), G50); and, seldom, every box there is, for the
  // order Tab goes in and for on_layout. The list of every box was made each frame for all three,
  // at a walk of every slot in the window. Now the first is a descent to the point, the second a
  // walk of what moved or changed, and the list is made when something asks for it.

  // The box of an entry in the window, drawn at (x, y), `s` times its size and cut to `clip`:
  // `rect` as cut, `whole` as laid out. False for one that is cut away.
  [[nodiscard]] static bool box_at(const entry_t &entry, float x, float y, float s, const clip_rect_t &clip, rect_t &rect, rect_t &whole) noexcept
  {
    const clip_rect_t full{x + entry.x * s, y + entry.y * s, x + (entry.x + entry.prim.width) * s, y + (entry.y + entry.prim.height) * s};
    const clip_rect_t edges = intersect(clip, full);
    if (empty(edges))
      return false;
    const int left = round_away(edges[0]);
    const int top = round_away(edges[1]);
    rect = {left, top, round_away(edges[2]) - left, round_away(edges[3]) - top};
    const int whole_left = round_away(full[0]);
    const int whole_top = round_away(full[1]);
    whole = {whole_left, whole_top, round_away(full[2]) - whole_left, round_away(full[3]) - whole_top};
    return true;
  }

  // Whether what a press can be aimed at in a subtree, or in a page of one, can be at `at`: drawn
  // at (x, y), `s` times its size. A unit wider than the boxes are, as each is rounded to whole
  // units where it is in the window.
  [[nodiscard]] static bool may_hold(const drawn_t &drawn, float x, float y, float s, const point_t &at) noexcept
  {
    const auto in = [&](const clip_rect_t &r)
    {
      return r[2] >= r[0] && r[3] >= r[1] && at.x >= double(x + r[0] * s) - 1 && at.x <= double(x + r[2] * s) + 1 && at.y >= double(y + r[1] * s) - 1 && at.y <= double(y + r[3] * s) + 1;
    };
    return in(drawn.press) || in(drawn.lazy);
  }

  // Whether a holder's pages say what its entries are now: brought up to them, and to what they
  // are aimed at, at the emit that last drew it.
  [[nodiscard]] static bool paged(const slot_t &slot) noexcept
  {
    return slot.holder && slot.chunk.valid && !slot.remade && slot.chunk.cut_for == slot.entries.size() && slot.chunk.pages.size() > 1;
  }

  // The boxes of the tree as it stands, in the order they are drawn, each cut to the clips around
  // it; one cut away entirely cannot be hit. No view runs for it. With `at`, only those a press can
  // be aimed at that hold the point; and with `descend`, without a look at what cannot hold it: a
  // page of a holder, by what the page's entries are aimed at, and a child by what it is.
  void list(const point_t *at, bool descend, std::vector<draw_item_t> &items, ranges_t &popups) const
  {
    items.clear();
    popups.clear();
    if (!_root)
      return;
    list_slot(*_root, 0, 0, 1, no_clip, at, descend, items);
    for (const auto &popup : _popups)
    {
      // Under the popup and over everything else: the whole window, reporting to its dismiss.
      const rect_t window{0, 0, _logical.width, _logical.height};
      if (popup.slot->dismiss && (!at || window.contains(*at)))
        items.push_back(draw_item_t{window, {}, &popup.backdrop, popup.slot, -1, window});
      const auto first = items.size();
      list_slot(*popup.slot, popup.x, popup.y, popup.s, no_clip, at, descend, items);
      popups.emplace_back(first, items.size());
    }
  }

  void list_slot(slot_t &slot, float x, float y, float s, const clip_rect_t &clip, const point_t *at, bool descend, std::vector<draw_item_t> &items) const
  {
    // Only what a press can be aimed at, unless someone asked for every box.
    const bool every_box = !at && bool(_config.on_layout);
    // Where its corner is, for what asks where a component was put (placed()): the list of every
    // box is the one walk that comes to every slot the window shows.
    if (&items == &_items && x >= clip[0] && y >= clip[1] && x <= clip[2] && y <= clip[3])
    {
      slot.corner_in = _list_stamp;
      slot.corner_x = x;
      slot.corner_y = y;
      slot.corner_scale = s;
    }
    if (!every_box && slot.targets == 0)
      return;
    std::vector<clip_rect_t> clips;
    if (!descend || !paged(slot))
    {
      list_entries(slot, 0, slot.entries.size(), x, y, s, clip, clips, at, descend, every_box, items);
      return;
    }
    went(slot.chunk.pages.size());
    for (const auto &page : slot.chunk.pages)
    {
      if (!may_hold(page.drawn, x, y, s, *at))
        continue;
      // The clips open where the page begins, as they are in the window: what going through the
      // entries before it would have come to.
      clips.clear();
      clip_rect_t open = clip;
      for (std::size_t i = 1; i < page.clips.size(); ++i)
      {
        clips.push_back(open);
        const auto &inner = page.clips[i];
        open = intersect(clip, {x + inner[0] * s, y + inner[1] * s, x + inner[2] * s, y + inner[3] * s});
      }
      list_entries(slot, page.first, page.last, x, y, s, open, clips, at, descend, every_box, items);
    }
  }

  void list_entries(slot_t &slot, std::size_t first, std::size_t last, float x, float y, float s, clip_rect_t clip, std::vector<clip_rect_t> &clips, const point_t *at, bool descend, bool every_box, std::vector<draw_item_t> &items) const
  {
    went(last - first);
    for (std::size_t i = first; i < last; ++i)
    {
      const auto &entry = slot.entries[i];
      if (entry.clip > 0)
      {
        clips.push_back(clip);
        clip = intersect(clip, {x + entry.prim.x * s, y + entry.prim.y * s, x + (entry.prim.x + entry.prim.width) * s, y + (entry.prim.y + entry.prim.height) * s});
        continue;
      }
      if (entry.clip < 0)
      {
        if (!clips.empty())
        {
          clip = clips.back();
          clips.pop_back();
        }
        continue;
      }
      if (entry.child)
      {
        auto &child = *entry.child;
        if (child.popup)
          continue;
        const float cx = x + entry.x * s;
        const float cy = y + entry.y * s;
        const float cs = s * child.scale;
        if (empty(clip) || !box_in_window(child, cx, cy, cs))
          continue;
        if (descend && !may_hold(child.drawn, cx, cy, cs, *at))
          continue;
        list_slot(child, cx, cy, cs, clip, at, descend, items);
        continue;
      }
      if (!entry.box || (!every_box && !entry.target))
        continue;
      rect_t rect;
      rect_t whole;
      if (!box_at(entry, x, y, s, clip, rect, whole))
        continue;
      if (at && !rect.contains(*at))
        continue;
      items.push_back(draw_item_t{rect, entry.box->color, entry.box, &slot, entry.ordinal, whole});
    }
  }

  // Every box, for what asks for them all: made the first time something does after a frame.
  [[nodiscard]] const std::vector<draw_item_t> &all() const
  {
    if (_list == list_state_t::ready)
    {
      // Counted across every runtime: a slot that came over from another window's runtime (G111)
      // carries that one's stamp, which must not pass for this list's.
      static std::uint64_t lists = 0;
      _list_stamp = ++lists;
      list(nullptr, false, _items, _popup_items);
      _list = list_state_t::whole;
    }
    return _items;
  }

  // What a press at `position` can be aimed at, and where each popup's own boxes are among that.
  // By descent, unless the list of every box is all there is to go by: the tree has changed under
  // it (let_go), or a lazy child has something to press outside the box it stated, which nothing
  // above it knows of.
  [[nodiscard]] listed_t at(point_t position) const
  {
    if (_list == list_state_t::none || _list == list_state_t::pinned || _press_overflow)
      return {&all(), &_popup_items};
    if (!_under_valid || !(_under_at == position))
    {
      list(&position, true, _under, _under_popups);
      _under_at = position;
      _under_valid = true;
      if (walk_fault())
        check_under(position);
    }
    return {&_under, &_under_popups};
  }

  void fault(const char *what, const void *component) const
  {
    char text[200];
    std::snprintf(text, sizeof text, "frame %llu, component %p: %s", static_cast<unsigned long long>(_frame), component, what);
    walk_fault()(text);
  }

  [[nodiscard]] static bool same_item(const draw_item_t &a, const draw_item_t &b) noexcept
  {
    return a.rect == b.rect && a.box == b.box && a.slot == b.slot && a.ordinal == b.ordinal && a.whole == b.whole;
  }

  // For tests (set_walk_check): the descent found what going through every box finds.
  void check_under(point_t position) const
  {
    const uncounted_t uncounted{_went};
    std::vector<draw_item_t> items;
    ranges_t popups;
    list(&position, false, items, popups);
    bool ok = items.size() == _under.size() && popups == _under_popups;
    for (std::size_t i = 0; ok && i < items.size(); ++i)
      ok = same_item(items[i], _under[i]);
    if (!ok)
      fault("what is under the pointer is not what the list of every box has there", _root ? _root->component : nullptr);
  }

  // ---- where each input source's box is. A slot's boxes are where they were if it is drawn where
  // it was, cut as it was, and nothing in it or below it changed: such a subtree is passed over.

  [[nodiscard]] static std::uint64_t next_listing() noexcept
  {
    // Counted across every runtime, so that no two slots ever have the same.
    static std::uint64_t last = 0;
    return ++last;
  }

  // Where its boxes are is looked at again, and so, for that, is each slot above it, which is
  // told which of its children to look at. Up to the root: a lazy slot's size is its mount's
  // whatever it holds, but where its input sources are is what it holds. It stops where the way up
  // has been gone already, which is where a slot and the one that mounts it both know.
  static void unplace(slot_t &slot)
  {
    for (auto *above = &slot; above; above = above->parent)
    {
      auto *parent = above->parent;
      if (above->unplaced && (!parent || parent->unplaced))
        break;
      above->unplaced = true;
      if (parent)
      {
        parent->below.emplace_back(above, above->entry_at);
        parent->told = true;
      }
    }
  }

  // The clip around the entry at `index` of a slot drawn at (x, y), `s` times its size, inside
  // `around`: what going through the entries before it comes to. From the page it is in, where
  // the slot's pages say what its entries are.
  [[nodiscard]] clip_rect_t clip_at(const slot_t &slot, std::size_t index, float x, float y, float s, const clip_rect_t &around) const
  {
    std::size_t first = 0;
    clip_rect_t clip = around;
    std::vector<clip_rect_t> clips;
    if (paged(slot))
    {
      const auto &pages = slot.chunk.pages;
      const auto next = std::upper_bound(pages.begin(), pages.end(), index, [](std::size_t at, const page_t &page) { return at < page.first; });
      if (next != pages.begin())
      {
        const auto &page = *(next - 1);
        first = page.first;
        for (std::size_t i = 1; i < page.clips.size(); ++i)
        {
          clips.push_back(clip);
          const auto &inner = page.clips[i];
          clip = intersect(around, {x + inner[0] * s, y + inner[1] * s, x + inner[2] * s, y + inner[3] * s});
        }
      }
    }
    went(index - first);
    for (std::size_t i = first; i < index; ++i)
    {
      const auto &entry = slot.entries[i];
      if (entry.clip > 0)
      {
        clips.push_back(clip);
        clip = intersect(clip, {x + entry.prim.x * s, y + entry.prim.y * s, x + (entry.prim.x + entry.prim.width) * s, y + (entry.prim.y + entry.prim.height) * s});
      }
      else if (entry.clip < 0 && !clips.empty())
      {
        clip = clips.back();
        clips.pop_back();
      }
    }
    return clip;
  }

  // A child of a slot that is being gone through, drawn at (x, y), `s` times its size and cut to
  // `clip`: its boxes are placed if it is in the window, and it shows nothing if it is not.
  void place_child(slot_t &child, float x, float y, float s, const clip_rect_t &clip, bool every, bool rescaled, bool back)
  {
    if (!empty(clip) && box_in_window(child, x, y, s))
      place_boxes(child, x, y, s, clip, every, rescaled, back);
    else if (child.unplaced || child.placed_valid)
    {
      // Out of the window: nothing of it is shown, and when it comes back it is gone through
      // whatever it was when it left.
      child.unplaced = false;
      child.placed_valid = false;
    }
  }

  // Each input source's box as drawn this frame; the first box showing it wins. A change rebuilds
  // the component that shows it, which is how a view learns its own size (G50), if anything has
  // asked for the box (G113). Only the slots that moved or changed are gone through, unless one
  // input source is shown by two slots: which of them is first is then a matter of them all.
  void update_bounds()
  {
    // Counted across every runtime: an input source that came over from another window's runtime
    // (G111) carries that one's stamp, which must not pass for this frame's.
    static std::uint64_t frames = 0;
    // A new scale is a new size in pixels for every box, though none moved.
    const bool rescaled = _scale != _bounds_scale;
    _bounds_scale = _scale;
    bool every = rescaled || _place_all || _duplicates || !(_placed_in == _logical);
    ++_bounds_pass;
    _place_all = false;
    _placed_in = _logical;
    _placed = 0;
    for (;;)
    {
      _bounds_frame = ++frames;
      _conflict = false;
      if (every)
        _duplicates = false;
      place_boxes(*_root, 0, 0, 1, no_clip, every, rescaled, false);
      for (const auto &popup : _popups)
      {
        auto &slot = *popup.slot;
        // One that the frame before did not show was shown by nothing then.
        const bool back = slot.popup_shown + 1 != _bounds_pass && slot.popup_shown != _bounds_pass;
        slot.popup_shown = _bounds_pass;
        // The backdrop is a box of the popup's, before all its others: the whole window.
        const std::uint64_t before = std::exchange(slot.backdrop, slot.dismiss ? next_listing() : 0);
        const rect_t window{0, 0, _logical.width, _logical.height};
        if (slot.dismiss)
          place_one(const_cast<input_source_t *>(slot.dismiss), window, window, slot, before, slot.backdrop, every, rescaled);
        place_boxes(slot, popup.x, popup.y, popup.s, no_clip, every, rescaled, back);
      }
      if (every || !_conflict)
        break;
      // Two slots show one input source, and only one of them was gone through: all of them, then.
      every = true;
    }
    if (walk_fault())
      check_bounds();
    // A behaviour that fits something to the box hears of it too (G107), once every box is placed.
    for (std::size_t i = 0; i < _bounds_events.size(); ++i)
    {
      const auto event = _bounds_events[i];
      auto &listeners = static_cast<detail::source_t<bounds_event_t> &>(*const_cast<input_source_t *>(event.source));
      listeners.emit(event, *this);
    }
    _bounds_events.clear();
  }

  // `back`: something that mounts it showed nothing when boxes were last placed, out of the
  // window as it was. Its input sources were no one's then, and another slot that shows one of them
  // may have it now: it is gone through, though it is where it was the last time it was shown.
  void place_boxes(slot_t &slot, float x, float y, float s, const clip_rect_t &around, bool every, bool rescaled, bool back)
  {
    const bool changed = slot.unplaced;
    slot.unplaced = false;
    if (slot.targets == 0)
    {
      slot.placed_valid = false;
      return;
    }
    const slot_t::placed_t now{x, y, s, around};
    const bool where_it_was = !every && !back && slot.placed_valid && slot.placed == now;
    if (where_it_was && !changed)
      return;
    // One that two views mount is two boxes for each of its input sources.
    if (slot.refs > 1)
      (every ? _duplicates : _conflict) = true;
    if (where_it_was && !slot.relaid && place_below(slot, x, y, s, around, rescaled))
      return;
    slot.relaid = false;
    if (slot.told)
    {
      slot.told = false;
      slot.below.clear();
    }
    // The same of what it mounts, if it showed nothing itself.
    back = back || !slot.placed_valid;
    slot.placed = now;
    slot.placed_valid = true;
    // What it showed when it was last gone through and does not show now is no longer its own.
    const std::uint64_t before = slot.listing;
    slot.listing = next_listing();
    clip_rect_t clip = around;
    std::vector<clip_rect_t> clips;
    const std::size_t count = slot.entries.size();
    went(count);
    for (std::size_t i = 0; i < count; ++i)
    {
      const auto &entry = slot.entries[i];
      // A child is asked for in two steps: the slot, both of the lines this reads of it, and
      // once that is likely here, the entries it names.
      if (i + ahead < count)
      {
        if (const auto *next = slot.entries[i + ahead].child)
        {
          fetch_ahead(next);
          fetch_ahead(&next->placed);
        }
      }
      if (i + ahead / 2 < count)
      {
        if (const auto *next = slot.entries[i + ahead / 2].child)
          fetch_ahead(next->entries.data());
      }
      if (entry.clip > 0)
      {
        clips.push_back(clip);
        clip = intersect(clip, {x + entry.prim.x * s, y + entry.prim.y * s, x + (entry.prim.x + entry.prim.width) * s, y + (entry.prim.y + entry.prim.height) * s});
        continue;
      }
      if (entry.clip < 0)
      {
        if (!clips.empty())
        {
          clip = clips.back();
          clips.pop_back();
        }
        continue;
      }
      if (entry.child)
      {
        auto &child = *entry.child;
        if (child.popup)
          continue;
        place_child(child, x + entry.x * s, y + entry.y * s, s * child.scale, clip, every, rescaled, back);
        continue;
      }
      if (!entry.target)
        continue;
      auto *source = const_cast<input_source_t *>(entry.box->events.source);
      if (!source)
        continue;
      rect_t rect;
      rect_t whole;
      if (!box_at(entry, x, y, s, clip, rect, whole))
        continue;
      place_one(source, rect, whole, slot, before, slot.listing, every, rescaled);
    }
  }

  // A slot that is where it was, with the entries it had: its own boxes are where they were, and
  // so is every child but those that changed or have something below them that did, which are
  // the ones gone through. False if what it was told of them is not what its entries say, and
  // nothing has been done.
  bool place_below(slot_t &slot, float x, float y, float s, const clip_rect_t &around, bool rescaled)
  {
    for (const auto &[child, at] : slot.below)
    {
      if (at >= slot.entries.size() || slot.entries[at].child != child)
        return false;
    }
    went(slot.below.size());
    // By index: a child gone through tells nothing to this one, but the list is this one's own.
    for (std::size_t i = 0; i < slot.below.size(); ++i)
    {
      const auto [child, at] = slot.below[i];
      // A popup is placed where it fits, from update_bounds.
      if (child->popup)
        continue;
      const auto &entry = slot.entries[at];
      place_child(*child, x + entry.x * s, y + entry.y * s, s * child->scale, clip_at(slot, at, x, y, s, around), false, rescaled, false);
    }
    slot.told = false;
    slot.below.clear();
    return true;
  }

  // One box that shows `source`, where it is in the window: a box of `slot`, or the backdrop of
  // the popup it is. `listing` is the count the slot's boxes, or its backdrop, are being placed
  // with, and `before` the count they were placed with last.
  void place_one(input_source_t *source, const rect_t &rect, const rect_t &whole, slot_t &slot, std::uint64_t before, std::uint64_t listing, bool every, bool rescaled)
  {
    ++_placed;
    if (source->_bounds_frame == _bounds_frame)
    {
      // A box before this one showed it. If that was another slot's, the input source is two
      // slots' to place for as long as both show it.
      if (source->_listing != listing)
        (every ? _duplicates : _conflict) = true;
      return;
    }
    if (!every && source->_listing != 0 && source->_listing != before)
    {
      // Last shown by another slot, as far as it knows. If that one shows it still, which of the
      // two is first cannot be said from here.
      bool unsure = false;
      if (lister_of(source, unsure) || unsure)
      {
        _conflict = true;
        return;
      }
    }
    source->_bounds_frame = _bounds_frame;
    source->_lister = slot.component;
    source->_lister_view = reinterpret_cast<void *>(slot.view);
    source->_listing = listing;
    const bool moved = source->_bounds != rect || source->_laid_out != whole;
    if (moved)
    {
      source->_bounds = rect;
      source->_laid_out = whole;
      // Kept for whoever asks; the view runs again only if something has (G113). Most boxes
      // are never asked about, and one that moved would otherwise run its view each frame.
      if (source->_bounds_read)
        invalidate(slot);
    }
    if ((moved || rescaled) && static_cast<detail::source_t<bounds_event_t> &>(*source).subscribed())
      _bounds_events.push_back(bounds_event_t{source, rect, whole});
  }

  // The slot whose box shows `source`, the first of them in the order they are drawn, from what
  // the input source was told when its box was last placed: that slot is still here, has shown
  // nothing else since, and it and all that mount it are in the window still. `unsure` if that
  // cannot be said without every box: a slot on the way is mounted by two views.
  [[nodiscard]] slot_t *lister_of(const input_source_t *source, bool &unsure) const noexcept
  {
    if (source->_listing == 0)
      return nullptr;
    const auto it = _slots.find(key_t{source->_lister, reinterpret_cast<node_t (*)(const void *)>(source->_lister_view)});
    if (it == _slots.end())
      return nullptr;
    slot_t *slot = it->second.get();
    // One that two views mount is gone through once for each, and counted anew each time.
    for (const slot_t *above = slot; above; above = above->popup ? nullptr : above->parent)
    {
      if (above->refs > 1)
      {
        unsure = true;
        return nullptr;
      }
    }
    // A popup's backdrop is a box of its own, which is there whatever the popup holds.
    const bool backdrop = slot->backdrop != 0 && slot->backdrop == source->_listing;
    if (!backdrop && slot->listing != source->_listing)
      return nullptr;
    for (const slot_t *above = slot;; above = above->parent)
    {
      if (!above->placed_valid && !(backdrop && above == slot))
        return nullptr;
      // A popup is shown if emit came to it, wherever it is mounted.
      if (above->popup)
        return std::any_of(_popups.begin(), _popups.end(), [&](const popup_t &popup) { return popup.slot == above; }) ? slot : nullptr;
      if (!above->parent)
        return above == _root ? slot : nullptr;
    }
  }

  [[nodiscard]] static slot_t *owner_in(const std::vector<draw_item_t> &items, const input_source_t *source) noexcept
  {
    for (const auto &item : items)
    {
      if (item.box->events.source == source)
        return item.slot;
    }
    return nullptr;
  }

  [[nodiscard]] static const draw_item_t *find_in(const std::vector<draw_item_t> &items, const target_t &target) noexcept
  {
    for (const auto &item : items)
    {
      if (target.source ? item.box->events.source == target.source : (item.slot == target.slot && item.ordinal == target.ordinal))
        return &item;
    }
    return nullptr;
  }

  // For tests (set_walk_check): every input source that a box shows has that box's place, the first
  // such box's, and is found in the slot that box is in; and none that no box shows is found.
  void check_bounds() const
  {
    const uncounted_t uncounted{_went};
    std::vector<draw_item_t> items;
    ranges_t popups;
    list(nullptr, false, items, popups);
    std::unordered_set<const input_source_t *> seen;
    for (const auto &item : items)
    {
      const auto *source = item.box->events.source;
      if (!source || !seen.insert(source).second)
        continue;
      bool unsure = false;
      const slot_t *owner = lister_of(source, unsure);
      if (source->_bounds != item.rect || source->_laid_out != item.whole)
        fault("an input source's box is not where the list of every box has it", item.slot->component);
      else if (!unsure && owner != item.slot)
        fault("an input source is not found in the slot whose box shows it", item.slot->component);
    }
    for (const auto *source : {_hovered, _focused, _held.source, _drop_target, _mouse_capture, _focus_request})
    {
      bool unsure = false;
      if (source && !seen.contains(source) && lister_of(source, unsure))
        fault("an input source that no box shows is taken to be shown", nullptr);
    }
  }

  [[nodiscard]] const draw_item_t *hit(point_t position) const
  {
    const auto &items = *at(position).items;
    for (auto it = items.rbegin(); it != items.rend(); ++it)
    {
      if (it->rect.contains(position) && (it->box->events.source || it->box->on_press))
        return &*it;
    }
    return nullptr;
  }

  // Whether a press on this box is its own. An input source nothing listens to for presses or
  // drags, and that cannot take focus, lets the press through to what is under it, as the wheel
  // does (G52): a chart that tracks the pointer inside a card that is pressed.
  [[nodiscard]] static bool takes_press(const draw_item_t &item) noexcept
  {
    if (item.box->on_press)
      return true;
    const auto *source = item.box->events.source;
    if (!source)
      return false;
    return source->focusable() || static_cast<const detail::source_t<press_event_t> &>(*source).subscribed() || static_cast<const detail::source_t<drag_event_t> &>(*source).subscribed();
  }

  // A press that lands in a popup stays in it: it may fall through to another of the popup's boxes,
  // never to the backdrop that dismisses it or to anything under it.
  [[nodiscard]] const draw_item_t *press_hit(point_t position) const
  {
    const auto listed = at(position);
    const auto &items = *listed.items;
    std::size_t floor = popup_floor(position, listed);
    bool landed = false;
    for (std::size_t i = items.size(); i-- > floor;)
    {
      const auto &item = items[i];
      if (!item.rect.contains(position) || (!item.box->events.source && !item.box->on_press))
        continue;
      if (takes_press(item))
        return &item;
      if (!landed)
      {
        landed = true;
        for (const auto &[first, last] : *listed.popups)
        {
          if (i >= first && i < last)
            floor = first;
        }
      }
    }
    return nullptr;
  }

  [[nodiscard]] target_t target_at(point_t position) const
  {
    const auto *item = press_hit(position);
    if (!item)
      return {};
    if (item->box->events.source)
      return {item->box->events.source, nullptr, -1};
    return {nullptr, item->slot, item->ordinal};
  }

  // The first box of a slot that shows `source`, where the slot was last placed.
  [[nodiscard]] const draw_item_t *first_box(slot_t &slot, const input_source_t *source) const
  {
    clip_rect_t clip = slot.placed.clip;
    std::vector<clip_rect_t> clips;
    const float x = slot.placed.x;
    const float y = slot.placed.y;
    const float s = slot.placed.s;
    for (const auto &entry : slot.entries)
    {
      if (entry.clip > 0)
      {
        clips.push_back(clip);
        clip = intersect(clip, {x + entry.prim.x * s, y + entry.prim.y * s, x + (entry.prim.x + entry.prim.width) * s, y + (entry.prim.y + entry.prim.height) * s});
        continue;
      }
      if (entry.clip < 0)
      {
        if (!clips.empty())
        {
          clip = clips.back();
          clips.pop_back();
        }
        continue;
      }
      if (entry.child || !entry.target || entry.box->events.source != source)
        continue;
      rect_t rect;
      rect_t whole;
      if (!box_at(entry, x, y, s, clip, rect, whole))
        continue;
      _found = draw_item_t{rect, entry.box->color, entry.box, &slot, entry.ordinal, whole};
      return &_found;
    }
    return nullptr;
  }

  // The first box that shows a target. An input source's is in the slot that was told it shows it;
  // a box with only a handler is looked for under the pointer, where the press that names it was.
  [[nodiscard]] const draw_item_t *find(const target_t &target) const
  {
    if (_list == list_state_t::none)
      return nullptr;
    if (_list == list_state_t::pinned)
      return find_in(_items, target);
    const draw_item_t *found = nullptr;
    bool known = false;
    if (target.source)
    {
      bool unsure = false;
      auto *slot = lister_of(target.source, unsure);
      if (!unsure)
      {
        found = slot ? first_box(*slot, target.source) : nullptr;
        known = !slot || found;
      }
    }
    else if (_under_valid)
    {
      found = find_in(_under, target);
      known = found != nullptr;
    }
    if (!known)
      return find_in(all(), target);
    if (walk_fault())
    {
      const uncounted_t uncounted{_went};
      const auto *listed = find_in(all(), target);
      // A box with only a handler is the same box wherever its slot is drawn.
      const bool same = found && listed && (target.source ? same_item(*found, *listed) : found->box == listed->box && found->slot == listed->slot);
      if ((found == nullptr) != (listed == nullptr) || (found && !same))
        fault("the box of what was pressed is not the one the list of every box has", target.slot ? target.slot->component : nullptr);
    }
    return found;
  }

  // The slot whose view shows `source`, which is the one to rebuild when its state changes: none
  // if no box in the window shows it.
  [[nodiscard]] slot_t *owner_of(const input_source_t *source) const
  {
    if (!source || _list == list_state_t::none)
      return nullptr;
    if (_list == list_state_t::pinned)
      return owner_in(_items, source);
    bool unsure = false;
    auto *owner = lister_of(source, unsure);
    if (unsure)
      return owner_in(all(), source);
    if (walk_fault())
    {
      const uncounted_t uncounted{_went};
      if (owner != owner_in(all(), source))
        fault("the slot that shows an input source is not the one the list of every box has", owner ? owner->component : nullptr);
    }
    return owner;
  }

  void set_flag(const input_source_t *source, bool input_source_t::*flag, bool value)
  {
    auto *mutable_source = const_cast<input_source_t *>(source);
    if (mutable_source->*flag == value)
      return;
    mutable_source->*flag = value;
    if (auto *slot = owner_of(source))
      invalidate(*slot);
  }

  void hover(point_t position)
  {
    const auto *item = hit(position);
    set_hovered(item ? item->box->events.source : nullptr);
  }

  void set_hovered(const input_source_t *source)
  {
    if (source == _hovered)
      return;
    if (_hovered)
    {
      set_flag(_hovered, &input_source_t::_hovered, false);
      hovering(_hovered, false);
    }
    _hovered = source;
    if (source)
      set_flag(source, &input_source_t::_hovered, true);
  }

  struct tracked_owners_t
  {
    slot_t *hovered = nullptr;
    slot_t *focused = nullptr;
    slot_t *held = nullptr;
  };
  [[nodiscard]] tracked_owners_t tracked_owners() const noexcept
  {
    return {_hovered ? owner_of(_hovered) : nullptr, _focused ? owner_of(_focused) : nullptr, _held.source ? owner_of(_held.source) : nullptr};
  }

  void unmount(slot_t &slot, const tracked_owners_t &owners)
  {
    // What the pointer left behind on the input source goes with it: a component mounted again
    // later, a tab that moved to another window's strip (G111), is not hovered or held there.
    if (owners.hovered == &slot)
    {
      const_cast<input_source_t *>(_hovered)->_hovered = false;
      _hovered = nullptr;
    }
    if (owners.focused == &slot)
      _focused = nullptr;
    if (_held.slot == &slot || owners.held == &slot)
    {
      if (_held.source)
        const_cast<input_source_t *>(_held.source)->_held = false;
      _held = {};
    }
    std::erase(_touched, &slot);
    slot.scope->cancel();
  }

  // Free what has left the tree once nothing in it runs.
  void reap()
  {
    std::erase_if(_dying, [](const std::unique_ptr<slot_t> &slot) { return slot->scope->running() == 0; });
    check_drained();
  }

  void check_drained() noexcept
  {
    if (!_drained_waiter || !_dying.empty() || !_slots.empty())
      return;
    _finish.schedule();
  }

  window_t &_window;
  cursor_t _cursor = cursor_t::arrow;
  vio::event_loop_t *_loop;
  run_config_t _config;
  vio::deferred_call_t _beat;
  vio::deferred_call_t _finish;
  waiter_list_t _ready;
  std::vector<std::coroutine_handle<>> _dead;

  mount_t _root_mount;
  slot_t *_root = nullptr;
  // Keyed by address and type: a component and its first member share an address, never a view.
  struct key_t
  {
    void *component;
    node_t (*view)(const void *);
    friend bool operator==(const key_t &, const key_t &) = default;
  };
  struct key_hash_t
  {
    std::size_t operator()(const key_t &key) const noexcept
    {
      return std::hash<void *>()(key.component) ^ (std::hash<void *>()(reinterpret_cast<void *>(key.view)) << 1);
    }
  };
  static key_t key_of(const mount_t &mount) noexcept
  {
    return {mount.component, mount.view};
  }
  std::unordered_map<key_t, std::unique_ptr<slot_t>, key_hash_t> _slots;
  std::vector<std::unique_ptr<slot_t>> _dying;
  std::vector<slot_t *> _touched;
  // Lazy children (G112): whether any slot is one, the frame count their `seen` is taken from, and
  // what this frame's emit spent running their views and laying them out.
  // The views to run (G115): slots that are dirty, in the order they were made so. One stays in
  // it while nothing mounts it, and a build from emit leaves what is not its own.
  // For following the clips of a slot's entries, and for flattening a page before it is known
  // whether that is what the page has (G116).
  std::vector<clip_rect_t> _clips;
  std::vector<clip_rect_t> _clips_again;
  std::vector<prim_t> _flat_prims;
  std::vector<segment_t> _flat_segments;
  std::vector<native_texture_t> _flat_textures;
  std::vector<slot_t *> _dirty;
  std::uint64_t _builds = 0;
  std::uint64_t _takes = 0;
  // Slots whose last mount went, since the last time what is not mounted was unmounted.
  std::vector<slot_t *> _orphans;
  // The lazy slots that are shown (G112), for the sweep after emit.
  std::vector<slot_t *> _shown;
  std::uint64_t _frame = 0;
  std::chrono::nanoseconds _late_views{0};
  std::chrono::nanoseconds _late_layout{0};
  // Every box (all()), and what is under one point (at()): G117. `ready` is the frame laid out
  // and neither made yet; `whole` is every box made; `pinned` is that and the tree no longer what
  // it was made from (let_go), so that nothing is looked for in the tree; `none` is no boxes at
  // all, as while a frame is being built.
  enum class list_state_t : std::uint8_t
  {
    none,
    ready,
    whole,
    pinned,
  };
  mutable list_state_t _list = list_state_t::none;
  // The stamp of the list of every box as it was last made (slot_t::corner_in).
  mutable std::uint64_t _list_stamp = 0;
  mutable std::vector<draw_item_t> _items;
  mutable std::vector<draw_item_t> _under;
  mutable ranges_t _under_popups;
  mutable point_t _under_at;
  mutable bool _under_valid = false;
  mutable draw_item_t _found;
  bool _press_overflow = false;
  // The walk that places each input source's box (update_bounds): whether the next goes through
  // every slot, whether one input source was found in two slots, in a walk of every slot and in one
  // of some; the window's size at the last; and how many boxes it placed.
  bool _place_all = true;
  bool _duplicates = false;
  bool _conflict = false;
  extent_t _placed_in{-1, -1};
  std::size_t _placed = 0;
  std::vector<bounds_event_t> _bounds_events;

  // What frame_stats_t::entries counts, and a stretch of work that is not the frame's own: what
  // a test asks for, to hold the frame to (set_walk_check).
  mutable std::size_t _went = 0;
  void went(std::size_t entries) const noexcept
  {
    _went += entries;
  }
  struct uncounted_t
  {
    std::size_t &count;
    std::size_t before = count;
    ~uncounted_t()
    {
      count = before;
    }
  };

  void forget_boxes() noexcept
  {
    _list = list_state_t::none;
    _items.clear();
    _popup_items.clear();
    _popup_rects.clear();
    _under.clear();
    _under_popups.clear();
    _under_valid = false;
  }
  std::vector<prim_t> _prims;
  std::vector<run_t> _runs;
  // For a renderer that keeps chunks (G114): the display list leaves the prims in their chunks and
  // names those it draws from, here. `_emits` counts the lists made, to tell which of them a chunk
  // was last named in, and `_drawn` the prims of this one's runs.
  bool _keep_chunks = false;
  std::vector<prim_chunk_t> _chunks;
  std::uint64_t _emits = 0;
  // Counts the layouts of the whole tree: what a slot notes of a pass holds for that pass.
  std::uint64_t _pass = 0;
  std::size_t _drawn = 0;
  // The program's textures this frame's runs show (G107). Emptied and filled again each frame, so
  // a texture nothing shows any more is let go of at the next one.
  std::vector<native_texture_t> _textures;
  // What a run shows (G118): which prims, by the id of the page they are in and where in it, and
  // where it draws them.
  struct shown_t
  {
    std::uint64_t page = 0;
    std::uint32_t first = 0;
    std::uint32_t count = 0;
    float x = 0;
    float y = 0;
    float scale = 1;
    clip_rect_t clip{};
    friend bool operator==(const shown_t &, const shown_t &) = default;
  };
  // What every run is drawn with: the window's size, in its units and in pixels.
  struct drawn_with_t
  {
    extent_t logical;
    extent_t framebuffer;
    float scale = 0;
    friend bool operator==(const drawn_with_t &, const drawn_with_t &) = default;
  };
  [[nodiscard]] drawn_with_t drawn_with() const noexcept
  {
    return {_logical, _framebuffer, _scale};
  }
  // This frame's runs, and those of the last frame a renderer drew, with what it drew them with.
  // `_redraw` says that one is not to be gone by: nothing was drawn yet, by this renderer, or the
  // window lost it.
  std::vector<shown_t> _picture;
  std::vector<shown_t> _drawn_picture;
  drawn_with_t _drawn_with;
  bool _redraw = true;
  // The scale the bounds were last told at (bounds_event_t).
  float _bounds_scale = 0;
  text_engine_t _text;
  std::vector<prim_t> _glyphs;
  std::unordered_map<const node_t *, placed_t> _measured;
  frame_stats_t _stats;
  std::chrono::steady_clock::time_point _last_frame;
  font_t _default_font;
  bool _looked_for_font = false;

  extent_t _logical;
  extent_t _framebuffer;
  float _scale = 1;
  double _input_x = 1;
  double _input_y = 1;

  bool _changed = true;
  waiter_t _change_waiter;
  std::coroutine_handle<> _drained_waiter;

  point_t _pointer;
  bool _has_pointer = false;
  const input_source_t *_hovered = nullptr;
  target_t _held;
  const input_source_t *_focused = nullptr;
  const input_source_t *_focus_request = nullptr;
  int _focus_request_frames = 0;
  const input_source_t *_click_source = nullptr;
  std::chrono::steady_clock::time_point _click_time;
  point_t _click_at;
  int _clicks = 1;
  std::uint64_t _bounds_frame = 0;
  // Counts the times boxes were placed, once a frame.
  std::uint64_t _bounds_pass = 0;
  // The input source that has the pointer for its mouse events, and the buttons down on it (G78).
  const input_source_t *_mouse_capture = nullptr;
  std::uint8_t _mouse_held = 0;

  // A drag begun by vui::start_drag (G70). `handed_off` when the window system carries it (G72);
  // otherwise the runtime does, inside the window.
  struct drag_session_t
  {
    const input_source_t *source = nullptr;
    std::shared_ptr<const drag_data_t> data;
    drop_action_t allowed = drop_action_t::none;
    bool handed_off = false;
  };
  std::optional<drag_session_t> _drag;
  // The press under way became a drag: its release is no press, and its end came from the drag.
  bool _dragged = false;
  // Panels that leave their window (G111): the manager, whether this runtime made it, and whether
  // the drag now over the window is a panel's.
  std::shared_ptr<dock_manager_t> _dock;
  bool _dock_host = false;
  bool _dock_drag = false;
  const input_source_t *_drop_target = nullptr;
  std::shared_ptr<const drag_data_t> _drop_data;
  drop_action_t _drop_allowed = drop_action_t::none;
  modifier_t _drop_modifiers = modifier_t::none;
  bool _drop_from_here = false;
  drop_action_t _reported_answer = drop_action_t::none;
  std::vector<std::string> _reported_formats;

  // This frame's popups, where they are drawn, in drawing order. `backdrop` is the box a dismissing
  // popup's whole-window hit-test entry points at.
  struct popup_t
  {
    slot_t *slot = nullptr;
    float x = 0;
    float y = 0;
    float s = 1;
    box_t backdrop;
  };
  std::vector<popup_t> _popups;
  // Where each popup's own boxes are in _items, its backdrop not included.
  mutable ranges_t _popup_items;
  // Where each popup of _popup_items is, in the same order.
  std::vector<rect_t> _popup_rects;
};


namespace
{
renderer_source_t &renderer_source()
{
  static renderer_source_t source;
  return source;
}

void report_renderer(const run_config_t &config, std::string_view what)
{
  if (config.on_renderer)
    config.on_renderer(what);
}

const char *api_name(render_api_t api)
{
  switch (api)
  {
  case render_api_t::vulkan: return "vulkan";
  case render_api_t::gl: return "gl";
  case render_api_t::webgpu: return "webgpu";
  case render_api_t::d3d11: return "d3d11";
  case render_api_t::d3d12: return "d3d12";
  case render_api_t::metal: return "metal";
  case render_api_t::automatic: break;
  }
  return "automatic";
}

// VUI_RENDER_API=vulkan|gl|d3d11|d3d12|metal|webgpu picks the API for a program that left the choice
// open, so the renderers can be compared in any program without building it again. A browser has
// only WebGPU and does not ask.
[[maybe_unused]] render_api_t api_asked()
{
#if defined(_MSC_VER)
  char *value = nullptr;
  std::size_t size = 0;
  if (_dupenv_s(&value, &size, "VUI_RENDER_API") != 0 || !value)
    return render_api_t::automatic;
  const std::string asked(value);
  std::free(value);
#else
  const char *value = std::getenv("VUI_RENDER_API");
  const std::string asked(value ? value : "");
#endif
  for (auto api : {render_api_t::vulkan, render_api_t::gl, render_api_t::webgpu, render_api_t::d3d11, render_api_t::d3d12, render_api_t::metal})
  {
    if (asked == api_name(api))
      return api;
  }
  return render_api_t::automatic;
}

// The renderer for one API, or nullptr with `why`.
vio::task_t<std::unique_ptr<renderer_t>> make_renderer(render_api_t api, window_t &window, const run_config_t &config, std::string &why)
{
  switch (api)
  {
  case render_api_t::webgpu: co_return co_await make_webgpu_renderer(window, config.webgpu_device, &why);
  case render_api_t::vulkan: co_return make_vulkan_renderer(window, config.vulkan_device, why);
  case render_api_t::gl: co_return make_gl_renderer(window, config.gl_context, why);
  case render_api_t::d3d11:
#if defined(_WIN32)
    co_return make_d3d11_renderer(window, config.d3d11_device, why);
#else
    break;
#endif
  case render_api_t::d3d12:
#if defined(_WIN32)
    co_return make_d3d12_renderer(window, config.d3d12_device, why);
#else
    break;
#endif
  case render_api_t::metal:
#if defined(__APPLE__)
    co_return make_metal_renderer(window, config.metal_device, why);
#else
    break;
#endif
  case render_api_t::automatic: break;
  }
  why = "not on this platform";
  co_return nullptr;
}

vio::task_t<std::unique_ptr<renderer_t>> choose_renderer(window_t &window, const run_config_t &config)
{
  auto report = [&config](std::string_view what) { report_renderer(config, what); };
  if (!config.draw)
  {
    report("none: drawing is off");
    co_return nullptr;
  }
  if (const auto &source = renderer_source())
  {
    auto renderer = source(window);
    report(renderer ? renderer->describe() : std::string("none: the test's source gave none"));
    co_return renderer;
  }
  // A window with nothing native under it (the null backend) can have no surface. Asking anyway
  // would load the Vulkan driver only to fail, which is slow and, under LeakSanitizer, noisy (G18).
  const auto native = window.native();
  if (!native.handle && !native.id)
  {
    report("none: the window has no native surface");
    co_return nullptr;
  }
  // What to try, in order. An API asked for by name is tried alone: a program that names one
  // wants to know when it is not there, not to be handed another.
  std::vector<render_api_t> order;
#if defined(__EMSCRIPTEN__)
  // A browser has WebGPU and nothing else this renderer can use.
  order = {render_api_t::webgpu};
#else
  const render_api_t api = config.api != render_api_t::automatic ? config.api : api_asked();
  if (api != render_api_t::automatic)
    order = {api};
#if defined(_WIN32)
  // A program that lends a device wants what it lent it for (G98).
  else if (config.d3d11_device)
    order = {render_api_t::d3d11};
  else if (config.d3d12_device)
    order = {render_api_t::d3d12};
#elif defined(__APPLE__)
  else if (config.metal_device)
    order = {render_api_t::metal};
#endif
  // The same for a GL context (G109), on every platform.
  else if (config.gl_context)
    order = {render_api_t::gl};
  else
  {
    // On Windows Direct3D 11 first (G99): every Windows has it, in software where there is no
    // driver, and it resizes in a third of the time. On Apple Metal first (G103): every Mac has it,
    // and Vulkan there is MoltenVK, which few have installed. Then Vulkan, then GL (G106), which
    // draws the same with the same shader; those two are the whole order elsewhere and for a
    // program that lends its Vulkan device. Direct3D 12 is still asked for by name.
#if defined(_WIN32)
    if (!config.vulkan_device)
      order.push_back(render_api_t::d3d11);
#elif defined(__APPLE__)
    if (!config.vulkan_device)
      order.push_back(render_api_t::metal);
#endif
    order.push_back(render_api_t::vulkan);
    order.push_back(render_api_t::gl);
  }
#endif
  std::string tried;
  for (const auto candidate : order)
  {
    std::string why;
    if (auto renderer = co_await make_renderer(candidate, window, config, why))
    {
      report(renderer->describe() + (tried.empty() ? "" : " (" + tried + ")"));
      co_return renderer;
    }
    tried += (tried.empty() ? "" : "; ") + std::string(api_name(candidate)) + ": " + why;
  }
  report("none: " + tried);
  co_return nullptr;
}

vio::task_t<void> pointer_loop(window_t &window, runtime_t &runtime)
{
  // Drops in the same queue as the pointer: a drag the window system ends is reported before the
  // release it swallowed, and the order matters.
  auto events = window.subscribe<pointer_move_event_t, pointer_button_event_t, pointer_enter_event_t, scroll_event_t, vui::drop_event_t, drag_end_event_t>();
  while (auto event = co_await events)
  {
    if (auto *move = std::get_if<pointer_move_event_t>(&*event))
      runtime.pointer_moved(move->position, move->modifiers);
    else if (auto *drop = std::get_if<vui::drop_event_t>(&*event))
      runtime.window_drop(*drop);
    else if (auto *ended = std::get_if<drag_end_event_t>(&*event))
      runtime.window_drag_ended(*ended);
    else if (auto *scroll = std::get_if<scroll_event_t>(&*event))
      runtime.wheel(*scroll);
    else if (auto *button = std::get_if<pointer_button_event_t>(&*event))
      runtime.button(*button);
    else if (auto *enter = std::get_if<pointer_enter_event_t>(&*event); enter && !enter->entered)
      runtime.pointer_left();
  }
}

vio::task_t<void> key_loop(window_t &window, runtime_t &runtime)
{
  auto events = window.subscribe<key_event_t, text_event_t>();
  while (auto event = co_await events)
  {
    if (auto *key = std::get_if<key_event_t>(&*event))
      runtime.key(*key);
    else
      runtime.text(std::get<text_event_t>(*event));
  }
}

// A resize or an expose needs a new frame although no view changed, and needs it drawn although it
// shows what the last one did (G118); an expose redraws the display list as it stands, since the
// chunks are clean. The end of this subscription is how the frame loop learns the window closed
// while it was waiting for a change.
vio::task_t<void> repaint_loop(window_t &window, runtime_t &runtime)
{
  auto events = window.subscribe<resize_event_t, expose_event_t>();
  while (co_await events)
    runtime.redraw();
  runtime.wake_frame();
}
} // namespace

namespace
{
walk_fault_t &walk_fault()
{
  static walk_fault_t fault;
  return fault;
}
} // namespace

void set_walk_check(walk_fault_t fault)
{
  walk_fault() = std::move(fault);
}

void runtime_t::check_walk(walk_at_t at) const
{
  const auto &fault = walk_fault();
  if (!fault)
    return;
  const bool settled = at == walk_at_t::built;
  const auto say = [&](const slot_t *slot, const char *what)
  {
    static constexpr const char *when[] = {" before the build", "", " after emit"};
    char text[200];
    std::snprintf(text, sizeof text, "frame %llu%s, component %p: %s", static_cast<unsigned long long>(_frame), when[int(at)], slot ? slot->component : nullptr, what);
    fault(text);
  };
  // Each slot there is, with the slots whose views mount it, once for each mount.
  std::unordered_map<const slot_t *, std::vector<const slot_t *>> mounted;
  for (const auto &[key, slot] : _slots)
    mounted.emplace(slot.get(), std::vector<const slot_t *>{});
  const auto live = [&](const slot_t *slot) { return mounted.contains(slot); };
  const auto in = [](const std::vector<slot_t *> &list, const slot_t *slot) { return std::count(list.begin(), list.end(), slot); };
  const auto all_live = [&](const std::vector<slot_t *> &list, const char *what)
  {
    for (const auto *slot : list)
    {
      if (!live(slot))
      {
        say(nullptr, what);
        return;
      }
    }
  };
  all_live(_dirty, "the list of views to run has a slot that is not there");
  all_live(_shown, "the list of lazy slots shown has a slot that is not there");
  all_live(_touched, "the list of slots that changed has a slot that is not there");
  all_live(_orphans, "the list of slots nothing mounts has a slot that is not there");
  if (at == walk_at_t::start)
    return;
  for (const auto &[key, slot] : _slots)
  {
    // One whose view is yet to run again here, having come from another window, mounts nothing.
    if (slot->children.size() != slot->mounts.size() && !(slot->children.empty() && slot->dirty))
      say(slot.get(), "the slots it mounts are not one for each mount of its view");
    for (const auto *child : slot->children)
    {
      if (!child)
      {
        if (!slot->remount || !slot->queued)
          say(slot.get(), "a mount of its view has no slot, and it is not to be given one");
        continue;
      }
      if (const auto it = mounted.find(child); it != mounted.end())
        it->second.push_back(slot.get());
      else
        say(slot.get(), "it mounts a slot that is not there");
    }
  }
  const bool few = _slots.size() <= 4096;
  for (const auto &[key, owned] : _slots)
  {
    const auto *slot = owned.get();
    const auto &by = mounted[slot];
    if (slot->refs != by.size())
      say(slot, "its count of mounts is not the mounts that name it");
    if (slot->leaving || slot->gone != 0)
      say(slot, "it is marked as leaving, and is still here");
    if (slot == _root)
    {
      if (slot->parent || slot->refs != 0)
        say(slot, "the root is mounted");
    }
    else if (slot->refs == 0)
    {
      if (slot->parent)
        say(slot, "nothing mounts it, and it has a parent");
      if (settled || in(_orphans, slot) == 0)
        say(slot, "nothing mounts it, and it is not about to leave");
    }
    else
    {
      if (!slot->parent || std::find(by.begin(), by.end(), slot->parent) == by.end())
        say(slot, "its parent does not mount it");
      else if (settled)
      {
        std::size_t steps = 0;
        const auto *top = slot;
        while (top->parent && live(top->parent) && steps++ <= _slots.size())
          top = top->parent;
        if (top != _root)
          say(slot, "what mounts it does not lead to the root");
      }
    }
    if (slot->dirty && !slot->lazy && !slot->queued)
      say(slot, "its view is to run, and it is not in the list of those");
    if (slot->lazy && slot->shown && !slot->listed)
      say(slot, "it is lazy and shown, and not in the list of those");
    // Looking a slot up in a list is the list's length: for the trees of tests that are not about size.
    if (few && (slot->queued ? 1 : 0) != in(_dirty, slot))
      say(slot, "it is not in the list of views to run as often as it says");
    if (few && (slot->listed ? 1 : 0) != in(_shown, slot))
      say(slot, "it is not in the list of lazy slots shown as often as it says");
  }
  if (settled && !_orphans.empty())
    say(nullptr, "slots that nothing mounts were left after the build");
}

void set_renderer_source(renderer_source_t source)
{
  renderer_source() = std::move(source);
}

vio::task_t<void> run_root(window_t &window, mount_t root, run_config_t config, std::shared_ptr<dock_manager_t> dock, runtime_t **started)
{
  // A renderer that fails is replaced (G88), but only so many times before a frame draws: a
  // device that fails again at once would otherwise be made and lost every frame.
  constexpr int most_replaced = 3;
  int replaced = 0;
  runtime_t runtime(window, std::move(config));
  runtime.set_root(root);
  runtime.set_dock(std::move(dock));
  if (started)
    *started = &runtime;
  auto renderer = co_await choose_renderer(window, runtime.config());
  runtime.keep_chunks(renderer && renderer->keeps_chunks());
  auto pointer = pointer_loop(window, runtime);
  auto keys = key_loop(window, runtime);
  auto repaints = repaint_loop(window, runtime);
  while (window)
  {
    co_await runtime.changed();
    auto frame = co_await window.frame();
    if (!frame)
      break;
    runtime.step(*frame);
    const auto rendering = std::chrono::steady_clock::now();
    // A frame that shows what the last one drawn shows is not drawn again (G118), unless the
    // window says that one is lost: the frame says so, and so does the event (repaint_loop), for
    // a program that takes frames of its own and got that one.
    const bool draws = renderer && (frame->damaged || !runtime.same_picture());
    // `given`: the renderer took the frame. `drawn`: and the display has it.
    bool given = false;
    bool drawn = false;
    if (draws && !renderer->render(runtime.display_list()))
    {
      report_renderer(runtime.config(), "lost: " + renderer->describe());
      // Everything goes first, the device last, so a new device is not made beside a dead one.
      renderer.reset();
      if (replaced++ < most_replaced)
      {
        renderer = co_await choose_renderer(window, runtime.config());
        runtime.keep_chunks(renderer && renderer->keeps_chunks());
        // The display list as it stands, into the new renderer, without waiting for a change.
        if (renderer)
          runtime.wake_frame();
      }
      else
        report_renderer(runtime.config(), "none: the renderer failed " + std::to_string(replaced) + " times in a row");
    }
    else if (draws)
    {
      replaced = 0;
      given = true;
      // A renderer that had nothing to draw into has shown nothing (G120): the display has what
      // it had, and the next frame is drawn though it shows what this one does.
      drawn = renderer->presented();
      if (drawn)
        runtime.drawn();
    }
    // The window gave a frame and the display gets none for it.
    if (!drawn)
      window.drop_frame();
    runtime.stats().presented = drawn;
    runtime.stats().render = draws ? std::chrono::steady_clock::now() - rendering : std::chrono::nanoseconds{};
    runtime.stats().sent = !given ? 0 : renderer->keeps_chunks() ? renderer->sent() : runtime.stats().prims;
    runtime.stats().present = given ? renderer->presenting() : std::chrono::nanoseconds{};
    if (runtime.config().on_stats)
      runtime.config().on_stats(runtime.stats());
  }
  // The windows panels float in go first (G111): what they show are components of the program's,
  // which is free to go once this returns.
  if (auto hosted = runtime.hosted_dock())
    co_await dock_shutdown(std::move(hosted));
  if (started)
    *started = nullptr;
  renderer.reset();
  runtime.shutdown();
  co_await std::move(pointer);
  co_await std::move(keys);
  co_await std::move(repaints);
  co_await runtime.drained();
  runtime.flush();
}

window_t &runtime_window(runtime_t &runtime) noexcept
{
  return runtime.window();
}

const run_config_t &runtime_config(const runtime_t &runtime) noexcept
{
  return runtime.config();
}

void runtime_wake(runtime_t &runtime) noexcept
{
  runtime.wake_frame();
}

point_t runtime_to_window(const runtime_t &runtime, point_t logical) noexcept
{
  return runtime.to_window(logical);
}

extent_t runtime_extent(const runtime_t &runtime) noexcept
{
  return runtime.extent();
}

std::optional<rect_t> runtime_placed(const runtime_t &runtime, void *component, node_t (*view)(const void *))
{
  return runtime.placed(component, view);
}

bool runtime_adopt(runtime_t &to, runtime_t &from, const mount_t &mount, const std::vector<void *> &ends)
{
  return to.adopt(from, mount, ends);
}

dock_manager_t *runtime_dock(runtime_t &runtime) noexcept
{
  return runtime.dock_if_any();
}
} // namespace internal

// What vui/ui/ui.h declares for its templates to call.
namespace detail
{
vio::task_t<void> run_root(window_t &window, mount_t root, run_config_t config)
{
  return internal::run_root(window, std::move(root), std::move(config), nullptr, nullptr);
}

void ready(internal::runtime_t &runtime, waiter_t &waiter) noexcept
{
  runtime.ready(waiter);
}

void invalidate_component(internal::runtime_t &runtime, void *component, node_t (*view)(const void *)) noexcept
{
  runtime.invalidate_component(component, view);
}

void request_focus(internal::runtime_t &runtime, const input_source_t *source) noexcept
{
  runtime.request_focus(source);
}

bool start_drag(internal::runtime_t &runtime, drag_data_t data, drop_action_t allowed)
{
  return runtime.start_drag(std::move(data), allowed);
}

bool scope_cancelled(const scope_t &scope) noexcept
{
  return scope.cancelled();
}

internal::runtime_t &scope_runtime(scope_t &scope) noexcept
{
  return *scope._home->runtime;
}

std::shared_ptr<home_t> scope_home(scope_t &scope) noexcept
{
  return scope._home;
}

vio::cancellation_t &scope_token(scope_t &scope) noexcept
{
  return scope._token;
}

void scope_woke(scope_t &scope) noexcept
{
  scope.invalidate();
}

void scope_refused(scope_t &scope, std::coroutine_handle<> frame) noexcept
{
  scope.forget(frame);
  scope._home->runtime->bury(frame);
}

void scope_finished(scope_t &scope, std::coroutine_handle<> frame) noexcept
{
  scope.forget(frame);
  scope._home->runtime->bury(frame);
}
} // namespace detail

scope_t::scope_t(scope_t &parent)
  : _home(parent._home)
  , _slot(parent._slot)
{
  if (parent._token.is_cancelled())
    _token.cancel();
  else
    _on_parent = parent._token.register_callback([this] { _token.cancel(); });
}

void scope_t::spawn(behaviour_t behaviour)
{
  start(behaviour.release());
}

void scope_t::start(std::coroutine_handle<> frame)
{
  if (!frame)
    return;
  if (_token.is_cancelled())
  {
    frame.destroy();
    return;
  }
  _running.push_back(frame);
  invalidate();
  frame.resume();
}

void scope_t::invalidate() noexcept
{
  if (_slot)
    _home->runtime->invalidate(*_slot);
}

vio::event_loop_t &scope_t::loop() const noexcept
{
  return _home->runtime->loop();
}

vui::window_t &scope_t::window() const noexcept
{
  return _home->runtime->window();
}

point_t scope_t::to_logical(point_t position) const noexcept
{
  return _home->runtime->to_logical(position);
}

extent_t scope_t::viewport() const noexcept
{
  return _home->runtime->viewport();
}

float scope_t::scale() const noexcept
{
  return _home->runtime->scale();
}

void input_source_t::take_formats(std::vector<std::string> names)
{
  // Counted for as long as it names some (G119).
  if (_drop_formats.empty() && !names.empty())
    internal::formats_named().fetch_add(1, std::memory_order_relaxed);
  else if (!_drop_formats.empty() && names.empty())
    internal::formats_named().fetch_sub(1, std::memory_order_relaxed);
  _drop_formats = std::move(names);
}

void scope_t::cancel()
{
  _token.cancel();
}

void scope_t::forget(std::coroutine_handle<> frame) noexcept
{
  std::erase(_running, frame);
  if (_running.empty() && _joiner)
    _home->runtime->ready(*std::exchange(_joiner, nullptr));
}
} // namespace vui
