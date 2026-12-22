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

// Panels that leave their window (G111).
//
// A child mounted with mount_t::dockable is a panel. Where its parent mounts it stands a site, a
// component of the toolkit's own that the runtime puts in the parent's output in place of the
// mount: the panel's home. A place holds a tree of panels: a leaf is a strip of tabs over the one
// panel shown, a split is two trees side by side with a divider between them. A site is a place
// in its parent's layout; a floating window is a place that fills a window the manager opened,
// with a runtime of its own.
//
// Dragging a tab takes its panel out, and dragging the strip beside the tabs takes all the panels
// of the leaf. Where the window system can move a window with a drag (window_t::carries_window)
// what is dragged is in a window of its own from that moment and the window goes with the
// pointer; elsewhere it stays put until it is let go. Over a window of the program the drag shows
// where it would go, in squares drawn over the window: five over the leaf under the pointer, the
// middle one to become a tab there and the others to split it on that side, and one for each
// home in that window that holds nothing. Let go anywhere else, it floats. A tab dragged along its
// own strip changes places with its neighbours.
//
// A panel that moves between windows moves between runtimes, and its slots go with it
// (runtime_adopt): its behaviours never notice. The tabs, leaves and splits are the toolkit's and
// are simply mounted where they are now.

#include "ui_dock.h"

#include <algorithm>
#include <any>
#include <cmath>
#include <optional>
#include <unordered_map>

#include "vui/ui/widgets.h"
#include "vui/vui.h"

namespace vui::internal
{
namespace
{
// A box draws its colour, and one given none is black: every box here that only places what it
// holds is given this one, so that a panel is drawn over what its parent draws, as a child
// mounted without the setting is.
constexpr color_t clear{0, 0, 0, 0};
// How far a press on a tab goes before it is a drag, the divider between two panes, and the
// squares a drag is aimed at with the room between them.
constexpr double drag_distance = 6;
constexpr int divider_width = 4;
constexpr int target_size = 34;
constexpr int target_gap = 6;
// The least a panel beside a dock space is given, and the least a divider leaves either side.
constexpr int space_least = 40;
constexpr extent_t smallest_float{200, 120};
constexpr extent_t default_float{420, 300};
// How much of a window that goes with the pointer is drawn while it is over a place.
constexpr float carried_opacity = 0.55f;

struct dock_key_t
{
  void *component = nullptr;
  node_t (*view)(const void *) = nullptr;
  friend bool operator==(const dock_key_t &, const dock_key_t &) = default;
};
struct dock_key_hash_t
{
  std::size_t operator()(const dock_key_t &key) const noexcept
  {
    return std::hash<void *>()(key.component) ^ (std::hash<void *>()(reinterpret_cast<void *>(key.view)) << 1);
  }
};

// What a drag of a panel carries: whose it is. Everything else the manager knows.
struct dock_payload_t
{
  dock_manager_t *manager = nullptr;
};

// Where in a leaf a dragged panel is aimed: among its tabs, or beside it.
enum class zone_t : std::uint8_t
{
  none,
  center,
  left,
  right,
  top,
  bottom,
};

struct targets_t
{
  rect_t center, left, right, top, bottom;
};

// The five squares over a leaf, around its middle; smaller in a small leaf.
targets_t targets_in(rect_t area) noexcept
{
  const int size = std::clamp((std::min(area.width, area.height) - 4 * target_gap) / 3, 12, target_size);
  const int x = area.x + (area.width - size) / 2;
  const int y = area.y + (area.height - size) / 2;
  const int step = size + target_gap;
  return {{x, y, size, size}, {x - step, y, size, size}, {x + step, y, size, size}, {x, y - step, size, size}, {x, y + step, size, size}};
}

// The room a panel dropped on `zone` of a leaf would take.
rect_t room_of(rect_t area, zone_t zone) noexcept
{
  switch (zone)
  {
  case zone_t::left:
    return {area.x, area.y, area.width / 2, area.height};
  case zone_t::right:
    return {area.x + area.width - area.width / 2, area.y, area.width / 2, area.height};
  case zone_t::top:
    return {area.x, area.y, area.width, area.height / 2};
  case zone_t::bottom:
    return {area.x, area.y + area.height - area.height / 2, area.width, area.height / 2};
  default:
    return area;
  }
}

// While a behaviour of a component runs, the component is mounted, and its scope says in which
// window. A component that moved to another window's strip has two for a moment, the old one on
// its way out: the newer one's scope stands.
struct mounted_t
{
  mounted_t(scope_t *&slot, scope_t &scope) noexcept
    : _slot(slot)
    , _scope(scope)
  {
    _slot = &scope;
  }
  ~mounted_t()
  {
    if (_slot == &_scope)
      _slot = nullptr;
  }
  mounted_t(const mounted_t &) = delete;
  mounted_t &operator=(const mounted_t &) = delete;

private:
  scope_t *&_slot;
  scope_t &_scope;
};

mount_t without_dock(mount_t mount)
{
  mount.dock = nullptr;
  return mount;
}

// A colour of a panel's style, or the theme's where the style left it with no alpha.
color_t or_theme(color_t styled, color_t themed) noexcept
{
  return styled.a > 0 ? styled : themed;
}
} // namespace

class dock_panel_t;
class dock_place_t;
class dock_tree_t;

// Where a panel was docked, told by the panels that were around it: the tree changes while it is
// away, and its nodes come and go.
struct dock_spot_t
{
  using panels_t = std::vector<std::weak_ptr<dock_panel_t>>;
  // A split it was in: what was across the divider, on which side of that it was, and how the two
  // shared the room. `length` is the panel's own side's, 0 when that had none.
  struct split_t
  {
    panels_t across;
    bool horizontal = true;
    bool first = true;
    float ratio = 0.5f;
    int length = 0;
  };
  std::weak_ptr<dock_place_t> place;
  // The panels it shared its tabs with, and which of the tabs it was.
  panels_t tabs;
  std::size_t index = 0;
  // From the one it was directly in outwards.
  std::vector<split_t> splits;
};

// A panel: a dockable child, and as a component its tab.
class dock_panel_t : public std::enable_shared_from_this<dock_panel_t>
{
public:
  explicit dock_panel_t(dock_manager_t &manager_) noexcept
    : manager(manager_)
  {
  }
  [[nodiscard]] node_t view() const;
  behaviour_t behave(scope_t &scope);
  [[nodiscard]] const std::string &title() const noexcept
  {
    static const std::string unnamed = "Panel";
    return settings.title.empty() ? unnamed : settings.title;
  }
  void touch() const noexcept
  {
    if (scope)
      scope->invalidate();
  }

  dock_manager_t &manager;
  // The child as its parent mounts it, without the setting that made it a panel.
  mount_t declared;
  dock_t settings;
  // Where it was declared, until its parent stops mounting it; and the leaf it is a tab of.
  dock_place_t *home = nullptr;
  dock_tree_t *leaf = nullptr;
  // Where it was last docked, once it floats.
  dock_spot_t spot;
  input_source_t tab;
  scope_t *scope = nullptr;
};

// A node of a place's tree: a leaf with its tabs, or a split with its two sides.
class dock_tree_t : public std::enable_shared_from_this<dock_tree_t>
{
public:
  explicit dock_tree_t(dock_manager_t &manager_) noexcept
    : manager(manager_)
  {
  }
  [[nodiscard]] node_t view() const;
  behaviour_t behave(scope_t &scope);
  [[nodiscard]] bool is_leaf() const noexcept
  {
    return !a;
  }
  void touch() const noexcept
  {
    if (scope)
      scope->invalidate();
  }

  dock_manager_t &manager;
  dock_place_t *place = nullptr;
  dock_tree_t *parent = nullptr;
  // A leaf: its panels in tab order, the one shown, its whole box and its strip of tabs.
  std::vector<std::shared_ptr<dock_panel_t>> panels;
  std::size_t active = 0;
  input_source_t area;
  input_source_t strip;
  // A tab changed places and the layout has not shown it yet: where that tab was (reorder).
  bool reordered = false;
  int reordered_from = 0;
  // A split: `a` left of or above `b`, and how much of the room `a` has.
  std::shared_ptr<dock_tree_t> a;
  std::shared_ptr<dock_tree_t> b;
  bool horizontal = true;
  float ratio = 0.5f;
  // Above 0, one side is this long and the other has the rest: what was dropped beside a dock
  // space keeps its size and the space takes what a window that grows adds. `length_of_a` says
  // which side.
  int length = 0;
  bool length_of_a = false;
  input_source_t pane_a;
  input_source_t pane_b;
  input_source_t divider;
  scope_t *scope = nullptr;
};

// What a drag shows over the leaf it is aimed at: the room the panel would take, and the five
// squares to aim at. For a home that holds nothing it is that home's one square, and the room
// once it is aimed at. A component so that it is mounted on top (G46): drawn over everything in
// the window and taking no room in its place, which would otherwise grow to hold it, be measured
// larger, and grow again.
class dock_overlay_t
{
public:
  struct props_t
  {
    // The leaf aimed at, from the corner of the place that shows this; the square aimed at; and
    // the room what is dragged would take there, shown while a square is aimed at.
    rect_t area;
    zone_t zone = zone_t::none;
    rect_t room;
    // Whether the middle square is among them: not over a dock space, which shares its room
    // with nothing.
    bool middle = true;
    // A home that holds nothing: its one square, from the same corner. `zone` is the middle
    // while it is aimed at.
    std::optional<rect_t> home;
    friend bool operator==(const props_t &, const props_t &) = default;
  };
  props_t props;
  [[nodiscard]] node_t view() const;
};

// A place panels are shown in: a site, where a dockable child was declared, or a floating window.
class dock_place_t : public std::enable_shared_from_this<dock_place_t>
{
public:
  // A site's props: the dockable mount as the parent gives it, so a change of the child's own
  // props, or of the panel's title, arrives here like any other prop.
  using props_t = mount_t;
  props_t props;

  explicit dock_place_t(dock_manager_t &manager_) noexcept
    : manager(manager_)
  {
  }
  [[nodiscard]] node_t view() const;
  behaviour_t behave(scope_t &scope);
  // The runtime of the window it is in, nullptr when it is not mounted.
  [[nodiscard]] runtime_t *runtime() const noexcept
  {
    if (!site)
      return shown_in;
    return scope ? &detail::scope_runtime(*scope) : nullptr;
  }
  void touch() const noexcept
  {
    if (scope)
      scope->invalidate();
  }

  dock_manager_t &manager;
  bool site = true;
  dock_key_t key;
  // The sites in the order they were first mounted, which is the order their parents lay them
  // out in.
  std::uint64_t serial = 0;
  // A site's own panel, wherever it is now.
  std::shared_ptr<dock_panel_t> own;
  std::shared_ptr<dock_tree_t> root;
  // How large a site was when it last held something: the room a drag shows for it while it
  // holds nothing and has no size of its own.
  extent_t held;
  // A floating window: the window, and the runtime vui::run made for it while it runs.
  window_t window;
  runtime_t *shown_in = nullptr;
  bool finished = false;
  input_source_t area;
  dock_overlay_t overlay;
  // Never shown: what a behaviour with nothing to hear waits on until it is cancelled.
  input_source_t idle;
  scope_t *scope = nullptr;
};

class dock_manager_t : public std::enable_shared_from_this<dock_manager_t>
{
public:
  explicit dock_manager_t(runtime_t &host_) noexcept
    : host(host_)
  {
  }

  // Where a dragged panel is aimed. Held by shared ownership: the tree may change under a drag.
  struct aim_t
  {
    std::shared_ptr<dock_place_t> place;
    std::shared_ptr<dock_tree_t> leaf;
    rect_t area;
    zone_t zone = zone_t::none;
    // The room what is dragged would take there. Beside a dock space it is as long as `length`,
    // which the split then keeps; elsewhere `length` is 0 and a split halves the leaf.
    rect_t room;
    int length = 0;
    friend bool operator==(const aim_t &, const aim_t &) = default;
  };
  // A home that holds nothing, as a drag over its window shows it: where the home is, the square
  // that stands for it and the room a panel put there would take, in the window's layout units.
  struct vacant_t
  {
    dock_place_t *place = nullptr;
    rect_t at;
    rect_t square;
    rect_t room;
    friend bool operator==(const vacant_t &, const vacant_t &) = default;
  };
  struct drag_t
  {
    // One panel taken by its tab, or all of a leaf's taken by the strip they share: one leaf's
    // either way, in tab order.
    std::vector<std::shared_ptr<dock_panel_t>> panels;
    // The floating window that goes with the pointer, if one does.
    dock_place_t *carried = nullptr;
    // The runtime of the window it began in, which is the one told how it ended.
    runtime_t *source = nullptr;
    aim_t aim;
    // The runtime of the window it is over now, and the homes there that hold nothing.
    runtime_t *over = nullptr;
    std::vector<vacant_t> vacant;
    // Whether the window that goes with the pointer is drawn see-through now.
    bool veiled = false;
  };
  struct float_t
  {
    std::shared_ptr<dock_place_t> place;
    vio::task_t<void> task;
  };

  [[nodiscard]] mount_t site(const mount_t &declared)
  {
    const dock_key_t key{declared.component, declared.view};
    auto &place = sites[key];
    if (!place)
    {
      place = std::make_shared<dock_place_t>(*this);
      place->key = key;
      place->serial = ++serials;
      place->own = std::make_shared<dock_panel_t>(*this);
      place->own->home = place.get();
      place->own->declared = without_dock(declared);
      place->own->settings = *declared.dock;
      put(place->own, *place);
    }
    return vui::mount(place, declared);
  }

  // A site's parent no longer mounts it: its panel is no more, wherever it was, and what else had
  // been docked in its place goes home.
  void site_gone(dock_place_t &site)
  {
    if (closing)
      return;
    const auto it = sites.find(site.key);
    if (it == sites.end() || it->second.get() != &site)
      return;
    [[maybe_unused]] const auto keep = std::move(it->second);
    sites.erase(it);
    if (drag)
    {
      std::erase_if(drag->vacant, [&](const vacant_t &home) { return home.place == &site; });
      if (drag->aim.place.get() == &site)
        aim({});
      std::erase(drag->panels, site.own);
      // With nothing left to drag there is no drag, whatever the pointer still does.
      if (drag->panels.empty())
        abandon();
      else
        touch_all();
    }
    site.own->home = nullptr;
    take(*site.own);
    for (const auto &panel : panels_of(site.root.get()))
    {
      if (panel->home && panel->home != &site)
        go_home(panel);
      else
        take(*panel);
    }
    site.root.reset();
  }

  // ---- the tree

  // A panel into a place that holds nothing.
  void put(const std::shared_ptr<dock_panel_t> &panel, dock_place_t &place)
  {
    auto leaf = std::make_shared<dock_tree_t>(*this);
    leaf->place = &place;
    leaf->panels.push_back(panel);
    panel->leaf = leaf.get();
    place.root = std::move(leaf);
    place.touch();
  }

  // `with` where `old` is in its tree.
  static void replace(dock_tree_t &old, std::shared_ptr<dock_tree_t> with)
  {
    auto *place = old.place;
    auto *parent = old.parent;
    with->parent = parent;
    if (!parent)
    {
      place->root = std::move(with);
      place->touch();
      return;
    }
    (parent->a.get() == &old ? parent->a : parent->b) = std::move(with);
    parent->touch();
  }

  // A panel out of its leaf. An emptied leaf leaves the tree, what was beside it takes the room of
  // both, and a floating window left with nothing closes.
  void take(dock_panel_t &panel)
  {
    auto *leaf = panel.leaf;
    if (!leaf)
      return;
    panel.leaf = nullptr;
    const auto at = std::size_t(std::find_if(leaf->panels.begin(), leaf->panels.end(), [&](const auto &p) { return p.get() == &panel; }) - leaf->panels.begin());
    if (at < leaf->panels.size())
      leaf->panels.erase(leaf->panels.begin() + std::ptrdiff_t(at));
    if (at < leaf->active)
      --leaf->active;
    if (leaf->active >= leaf->panels.size())
      leaf->active = leaf->panels.empty() ? 0 : leaf->panels.size() - 1;
    leaf->touch();
    for (const auto &other : leaf->panels)
      other->touch();
    if (!leaf->panels.empty())
      return;
    auto *place = leaf->place;
    auto *split = leaf->parent;
    // Out of its tree, which whatever still holds it (a drag aimed at it, its own behaviour) can
    // tell from this: the split it was in may be gone before they are.
    leaf->place = nullptr;
    leaf->parent = nullptr;
    if (!split)
    {
      if (place->site)
      {
        const auto was = place->area.laid_out();
        if (was.width > 0 && was.height > 0)
          place->held = {was.width, was.height};
      }
      place->root.reset();
      place->touch();
      if (!place->site)
        close(*place);
      return;
    }
    replace(*split, split->a.get() == leaf ? split->b : split->a);
  }

  // A panel into a leaf: among its tabs, or into a new leaf beside it, which is `length` long
  // when that is given and has half the room otherwise.
  void join(const std::shared_ptr<dock_panel_t> &panel, dock_tree_t &target, zone_t zone, int length = 0)
  {
    if (zone == zone_t::center || zone == zone_t::none)
    {
      target.panels.push_back(panel);
      target.active = target.panels.size() - 1;
      panel->leaf = &target;
      target.touch();
      for (const auto &other : target.panels)
        other->touch();
      return;
    }
    beside(panel, target, zone == zone_t::left || zone == zone_t::right, zone == zone_t::left || zone == zone_t::top, 0.5f, length);
  }

  // A panel into a new leaf beside a part of a tree, a leaf or a split, and before it when `first`.
  // The panel's side is `length` long when that is given; otherwise `ratio` is the first side's.
  void beside(const std::shared_ptr<dock_panel_t> &panel, dock_tree_t &part, bool horizontal, bool first, float ratio, int length)
  {
    auto fresh = std::make_shared<dock_tree_t>(*this);
    fresh->place = part.place;
    fresh->panels.push_back(panel);
    panel->leaf = fresh.get();
    auto split = std::make_shared<dock_tree_t>(*this);
    split->place = part.place;
    split->horizontal = horizontal;
    const auto self = part.shared_from_this();
    replace(part, split);
    split->a = first ? fresh : self;
    split->b = first ? self : fresh;
    split->ratio = ratio;
    split->length = length;
    split->length_of_a = first;
    fresh->parent = split.get();
    part.parent = split.get();
  }

  // Whether a leaf is a dock space's: the child the panels are docked around, which has no tab
  // and shares its leaf with nothing.
  [[nodiscard]] static bool is_space(const dock_tree_t &leaf) noexcept
  {
    return std::any_of(leaf.panels.begin(), leaf.panels.end(), [](const auto &panel) { return panel->settings.space; });
  }

  // A panel from wherever it is to a place: into `leaf` there, or into the place itself when that
  // holds nothing. Between two windows its slots go from the one runtime to the other, before
  // either draws another frame.
  void move(const std::shared_ptr<dock_panel_t> &panel, dock_place_t &place, dock_tree_t *leaf, zone_t zone, int length = 0)
  {
    if (leaf && panel->leaf == leaf && (zone == zone_t::center || leaf->panels.size() == 1))
      return;
    // Kept through take(), which lets go of a tree that empties.
    [[maybe_unused]] const auto keep_leaf = leaf ? leaf->shared_from_this() : nullptr;
    relocate(panel, place,
             [&]
             {
               if (leaf)
                 join(panel, *leaf, zone, length);
               else if (place.root)
                 join(panel, first_leaf(*place.root), zone_t::center);
               else
                 put(panel, place);
             });
  }

  // A panel out of where it is, and into `place` by `into`, which puts it in the tree there.
  template <typename into_t>
  void relocate(const std::shared_ptr<dock_panel_t> &panel, dock_place_t &place, into_t into)
  {
    auto *from = panel->leaf ? panel->leaf->place->runtime() : nullptr;
    [[maybe_unused]] const auto keep_place = place.shared_from_this();
    take(*panel);
    into();
    auto *to = place.runtime();
    if (from && to && from != to)
      carry(*panel, *to, *from);
    panel->touch();
  }

  // A panel's component from one window's runtime to another's, with all it mounts, and with the
  // panels in the homes inside it as the trees here have them: what a home's view last mounted is
  // a frame behind that when a panel came or went in this turn, so the runtime stops at each home
  // and what goes with it is said here.
  void carry(const dock_panel_t &panel, runtime_t &to, runtime_t &from)
  {
    std::vector<void *> homes;
    std::vector<dock_place_t *> there;
    for (const auto &[key, site] : sites)
    {
      homes.push_back(site.get());
      if (site->runtime() == &from)
        there.push_back(site.get());
    }
    if (!runtime_adopt(to, from, panel.declared, homes))
      return;
    for (auto *site : there)
    {
      if (site->runtime() != &to)
        continue;
      for (const auto &inside : panels_of(site->root.get()))
        carry(*inside, to, from);
    }
  }

  // The panels of one leaf together: the first makes the room and the rest join it there as tabs,
  // with the one that was shown still the one shown.
  void move_all(const std::vector<std::shared_ptr<dock_panel_t>> &panels, dock_place_t &place, dock_tree_t *leaf, zone_t zone, int length = 0)
  {
    if (panels.empty())
      return;
    const auto shown = shown_of(panels);
    // Into a window from where they were docked: each remembers that, before any of them has left.
    for (const auto &panel : panels)
    {
      if (!place.site && panel->leaf && panel->leaf->place->site)
        panel->spot = spot_of(*panel);
    }
    move(panels.front(), place, leaf, zone, length);
    for (std::size_t i = 1; i < panels.size(); ++i)
      move(panels[i], place, panels.front()->leaf, zone_t::center);
    if (shown)
      activate(*shown);
  }

  // Which of some panels of one leaf is the one that leaf shows; the first if none is.
  [[nodiscard]] static std::shared_ptr<dock_panel_t> shown_of(const std::vector<std::shared_ptr<dock_panel_t>> &panels) noexcept
  {
    for (const auto &panel : panels)
    {
      const auto *leaf = panel->leaf;
      if (leaf && leaf->active < leaf->panels.size() && leaf->panels[leaf->active] == panel)
        return panel;
    }
    return panels.empty() ? nullptr : panels.front();
  }

  [[nodiscard]] bool drags(const dock_panel_t &panel) const noexcept
  {
    return drag && std::any_of(drag->panels.begin(), drag->panels.end(), [&](const auto &p) { return p.get() == &panel; });
  }

  [[nodiscard]] static dock_tree_t &first_leaf(dock_tree_t &tree) noexcept
  {
    auto *node = &tree;
    while (!node->is_leaf())
      node = node->a.get();
    return *node;
  }

  [[nodiscard]] static std::vector<std::shared_ptr<dock_panel_t>> panels_of(const dock_tree_t *tree)
  {
    std::vector<std::shared_ptr<dock_panel_t>> all;
    const auto walk = [&](const auto &self, const dock_tree_t *node) -> void
    {
      if (!node)
        return;
      all.insert(all.end(), node->panels.begin(), node->panels.end());
      self(self, node->a.get());
      self(self, node->b.get());
    };
    walk(walk, tree);
    return all;
  }

  // Whether a leaf is still in its place's tree.
  [[nodiscard]] static bool attached(const dock_tree_t &leaf) noexcept
  {
    if (leaf.panels.empty())
      return false;
    const auto *node = &leaf;
    while (node->parent)
      node = node->parent;
    return node->place && node->place->root.get() == node;
  }

  void go_home(const std::shared_ptr<dock_panel_t> &panel)
  {
    auto *home = panel->home;
    if (home && !(panel->leaf && panel->leaf->place == home))
      move(panel, *home, nullptr, zone_t::center);
  }

  // ---- where a panel was last docked

  [[nodiscard]] static dock_spot_t spot_of(const dock_panel_t &panel)
  {
    dock_spot_t spot;
    const auto *leaf = panel.leaf;
    spot.place = leaf->place->weak_from_this();
    for (std::size_t i = 0; i < leaf->panels.size(); ++i)
    {
      if (leaf->panels[i].get() == &panel)
        spot.index = i;
      else
        spot.tabs.push_back(leaf->panels[i]);
    }
    for (const auto *node = leaf; node->parent; node = node->parent)
    {
      const auto &split = *node->parent;
      const bool first = split.a.get() == node;
      const auto across = panels_of(first ? split.b.get() : split.a.get());
      dock_spot_t::split_t kept;
      kept.across.assign(across.begin(), across.end());
      kept.horizontal = split.horizontal;
      kept.first = first;
      kept.ratio = split.ratio;
      kept.length = split.length_of_a == first ? split.length : 0;
      spot.splits.push_back(std::move(kept));
    }
    return spot;
  }

  // The smallest part of a place's tree that holds those of `panels` that are in the place now,
  // nullptr when none is.
  [[nodiscard]] static dock_tree_t *part_with(const dock_place_t &place, const dock_spot_t::panels_t &panels) noexcept
  {
    const auto inside = [](const dock_tree_t *node, const dock_tree_t *part)
    {
      while (node && node != part)
        node = node->parent;
      return node != nullptr;
    };
    dock_tree_t *part = nullptr;
    for (const auto &weak : panels)
    {
      const auto panel = weak.lock();
      if (!panel || !panel->leaf || panel->leaf->place != &place)
        continue;
      if (!part)
        part = panel->leaf;
      while (part->parent && !inside(panel->leaf, part))
        part = part->parent;
    }
    return part;
  }

  // How long a part of a tree is, along a row or down a column, as the last layout had it.
  [[nodiscard]] static int extent_of(const dock_tree_t &part, bool horizontal) noexcept
  {
    const auto along = [&](const input_source_t &box)
    {
      const auto r = box.laid_out();
      return horizontal ? r.width : r.height;
    };
    if (part.is_leaf())
      return along(part.area);
    const int a = along(part.pane_a);
    const int b = along(part.pane_b);
    return part.horizontal == horizontal ? a + divider_width + b : std::max(a, b);
  }

  // A floating panel back to where it was last docked: among the tabs it shared, or on the side it
  // was on of what was nearest to it, of those that are still there. Home when that place is gone,
  // or is in the panel's own window, where it may be inside the panel itself.
  void go_back(const std::shared_ptr<dock_panel_t> &panel)
  {
    const auto &spot = panel->spot;
    const auto place = spot.place.lock();
    const auto site = place ? sites.find(place->key) : sites.end();
    if (site == sites.end() || site->second != place || !place->scope || place->runtime() == panel->leaf->place->runtime())
    {
      go_home(panel);
      return;
    }
    for (const auto &weak : spot.tabs)
    {
      const auto other = weak.lock();
      if (!other || !other->leaf || other->leaf->place != place.get())
        continue;
      auto &leaf = *other->leaf;
      move(panel, *place, &leaf, zone_t::center);
      const auto to = std::min(spot.index, leaf.panels.size() - 1);
      std::rotate(leaf.panels.begin() + std::ptrdiff_t(to), leaf.panels.end() - 1, leaf.panels.end());
      leaf.active = to;
      return;
    }
    for (const auto &split : spot.splits)
    {
      auto *part = part_with(*place, split.across);
      if (!part)
        continue;
      // As long as it was. The window may be smaller by now: where that would leave what it stands
      // beside next to nothing, it has half, which is the most a drop gives it.
      int length = split.length;
      if (const int room = extent_of(*part, split.horizontal); length > 0 && room > 0 && length > room - divider_width - space_least)
        length = std::max(room / 2, 1);
      relocate(panel, *place, [&] { beside(panel, *part, split.horizontal, split.first, split.ratio, length); });
      return;
    }
    move(panel, *place, nullptr, zone_t::center);
  }

  // ---- floating windows

  [[nodiscard]] dock_place_t *open(const std::string &title, extent_t size)
  {
    if (closing)
      return nullptr;
    std::erase_if(floats, [](const float_t &f) { return f.place->finished && f.task.done(); });
    auto &owner = runtime_window(host);
    // A page in a browser has canvases where it lays them out and no windows: nothing floats.
    if (!owner || owner.impl()->display.backend->platform() == platform_t::web)
      return nullptr;
    window_config_t config;
    config.title = title;
    config.size = size;
    // Shown once it is where it belongs: under the pointer that drags it.
    config.visible = false;
    config.owner = &owner;
    auto window = window_t::create(owner.impl()->display, config);
    if (!window)
      return nullptr;
    auto place = std::make_shared<dock_place_t>(*this);
    place->site = false;
    place->window = std::move(*window);
    auto *raw = place.get();
    floats.push_back(float_t{place, run(place)});
    return raw;
  }

  // One floating window, from its first frame until it is gone. It ends when the user closes it,
  // and what it holds then goes home, or when the manager does, with nothing left in it.
  vio::task_t<void> run(std::shared_ptr<dock_place_t> place)
  {
    auto closes = place->window.subscribe<close_request_t>();
    auto config = runtime_config(host);
    // The program's own hooks watch the window it runs, and a GL context it lent is that window's.
    config.on_layout = nullptr;
    config.on_display_list = nullptr;
    config.on_stats = nullptr;
    config.gl_context = nullptr;
    auto shown = run_root(place->window, vui::mount(place), std::move(config), shared_from_this(), &place->shown_in);
    (void)co_await closes;
    if (place->window && !closing)
    {
      for (const auto &panel : panels_of(place->root.get()))
      {
        if (panel->home)
          go_home(panel);
      }
    }
    close(*place);
    co_await std::move(shown);
    place->finished = true;
  }

  void close(dock_place_t &place) noexcept
  {
    // A drag does not outlast the window it carries, nor the one it began in: that one would have
    // been told how it ended, and the display tells nobody once it is gone.
    if (drag && (drag->carried == &place || (place.shown_in && drag->source == place.shown_in)))
    {
      if (drag->carried == &place)
        drag->carried = nullptr;
      abandon();
    }
    place.window.close();
  }

  // The drag is over, and nothing more will be heard of it.
  void abandon()
  {
    const auto session = std::move(*drag);
    drag.reset();
    if (session.carried)
      see_through(*session.carried, false);
    touch_all();
  }

  // Panels of one leaf out of where they are into a window of their own, not yet shown. The window
  // is as large as their leaf was, and named after the one that was shown.
  [[nodiscard]] dock_place_t *float_out(const std::vector<std::shared_ptr<dock_panel_t>> &panels)
  {
    if (panels.empty() || !panels.front()->leaf)
      return nullptr;
    auto *leaf = panels.front()->leaf;
    auto *source = leaf->place->runtime();
    extent_t size = default_float;
    if (source && leaf->scope)
    {
      const auto area = leaf->area.laid_out();
      const auto in_window = runtime_to_window(*source, {double(std::max(area.width, smallest_float.width)), double(std::max(area.height, smallest_float.height))});
      size = {int(std::lround(in_window.x)), int(std::lround(in_window.y))};
    }
    auto *place = open(shown_of(panels)->title(), size);
    if (place)
      move_all(panels, *place, nullptr, zone_t::center);
    return place;
  }
  [[nodiscard]] dock_place_t *float_out(const std::shared_ptr<dock_panel_t> &panel)
  {
    return float_out(std::vector<std::shared_ptr<dock_panel_t>>{panel});
  }

  // Whether these panels are all a floating window holds: it is theirs as it is.
  [[nodiscard]] static bool alone_in_float(const std::vector<std::shared_ptr<dock_panel_t>> &panels) noexcept
  {
    const auto *leaf = panels.empty() ? nullptr : panels.front()->leaf;
    return leaf && !leaf->place->site && leaf->place->root.get() == leaf && leaf->panels.size() == panels.size();
  }

  // ---- what a tab asks for

  void activate(dock_panel_t &panel)
  {
    auto *leaf = panel.leaf;
    if (!leaf)
      return;
    const auto at = std::size_t(std::find_if(leaf->panels.begin(), leaf->panels.end(), [&](const auto &p) { return p.get() == &panel; }) - leaf->panels.begin());
    if (at >= leaf->panels.size() || at == leaf->active)
      return;
    leaf->active = at;
    leaf->touch();
    for (const auto &other : leaf->panels)
      other->touch();
  }

  // A tab dragged along its strip, to `x`: it changes places with a neighbour once it is over as
  // much of it as it is wide itself, so that two tabs of different widths do not change back.
  void reorder(dock_panel_t &panel, double x)
  {
    auto *leaf = panel.leaf;
    if (!leaf || leaf->panels.size() < 2)
      return;
    const auto own = panel.tab.bounds();
    // Where the tabs are is known a frame late: nothing more until the last change shows.
    if (leaf->reordered && own.x == leaf->reordered_from)
      return;
    leaf->reordered = false;
    const auto at = std::size_t(std::find_if(leaf->panels.begin(), leaf->panels.end(), [&](const auto &p) { return p.get() == &panel; }) - leaf->panels.begin());
    if (at >= leaf->panels.size())
      return;
    std::size_t to = at;
    if (at > 0)
    {
      const auto before = leaf->panels[at - 1]->tab.bounds();
      if (x < before.x + std::min(before.width, own.width))
        to = at - 1;
    }
    if (to == at && at + 1 < leaf->panels.size())
    {
      const auto after = leaf->panels[at + 1]->tab.bounds();
      if (x > after.x + after.width - std::min(after.width, own.width))
        to = at + 1;
    }
    if (to == at)
      return;
    const auto shown = leaf->panels[leaf->active];
    std::swap(leaf->panels[at], leaf->panels[to]);
    leaf->active = std::size_t(std::find(leaf->panels.begin(), leaf->panels.end(), shown) - leaf->panels.begin());
    leaf->reordered = true;
    leaf->reordered_from = own.x;
    leaf->touch();
  }

  // A double click on a tab: out into a window of its own, or from one back to where it was last
  // docked.
  void toggle(const std::shared_ptr<dock_panel_t> &panel)
  {
    if (drag || closing || !panel->leaf)
      return;
    if (!panel->leaf->place->site)
    {
      if (panel->home)
        go_back(panel);
      return;
    }
    if (auto *place = float_out(panel))
      place->window.show();
  }

  // A tab, or the strip of a leaf, was dragged far enough to mean it: `panels` are the one panel
  // or all of the leaf's. `pointer` is where the pointer is in the window, and `grab` where it was
  // pressed, measured from the corner of the leaf, both in layout units.
  void begin_drag(std::vector<std::shared_ptr<dock_panel_t>> panels, scope_t &scope, point_t pointer, point_t grab)
  {
    if (drag || closing || panels.empty() || !panels.front()->leaf)
      return;
    auto &source = detail::scope_runtime(scope);
    auto &window = runtime_window(source);
    local_drag_t options;
    dock_place_t *carried = nullptr;
    bool opened = false;
    if (alone_in_float(panels))
    {
      // The window is theirs already: it goes as it is, held where the pointer is on it.
      carried = panels.front()->leaf->place;
      options.grab = runtime_to_window(source, pointer);
    }
    else if (window.carries_window())
    {
      carried = float_out(panels);
      opened = carried != nullptr;
      // The leaf fills the new window from its corner: held where it was pressed. A tab that was
      // not the first of its strip is the first of the new one.
      options.grab = runtime_to_window(source, grab);
    }
    if (carried)
      options.carry = &carried->window;
    drag_data_t data;
    data.object = dock_payload_t{this};
    drag = drag_t{std::move(panels), carried, &source, {}};
    if (!window.start_local_drag(std::move(data), options))
      drag.reset();
    if (opened)
      carried->window.show();
    touch_all();
  }

  // ---- the drag over a window

  [[nodiscard]] static zone_t zone_at(const dock_tree_t &leaf, rect_t area, point_t position) noexcept
  {
    // A dock space has no tabs to join: only its sides.
    const bool space = is_space(leaf);
    if (!space && leaf.strip.bounds().contains(position))
      return zone_t::center;
    const auto targets = targets_in(area);
    if (!space && targets.center.contains(position))
      return zone_t::center;
    if (targets.left.contains(position))
      return zone_t::left;
    if (targets.right.contains(position))
      return zone_t::right;
    if (targets.top.contains(position))
      return zone_t::top;
    if (targets.bottom.contains(position))
      return zone_t::bottom;
    return zone_t::none;
  }

  // What stays where it is while it is dragged still shows what it holds, and nothing in there is
  // a place for it: the box of the leaf it is dragged from, if that is in `runtime`'s window and no
  // window goes with the pointer. Empty otherwise.
  [[nodiscard]] rect_t staying(const runtime_t &runtime) const noexcept
  {
    const auto *moving = drag->panels.front()->leaf;
    if (drag->carried || !moving || !moving->scope || !moving->place || moving->place->runtime() != &runtime)
      return {};
    if (moving->active >= moving->panels.size() || !drags(*moving->panels[moving->active]))
      return {};
    return moving->area.bounds();
  }
  [[nodiscard]] static bool holds(rect_t outer, rect_t r) noexcept
  {
    return outer.width > 0 && r.x >= outer.x && r.y >= outer.y && r.x + r.width <= outer.x + outer.width && r.y + r.height <= outer.y + outer.height;
  }

  // The homes that hold nothing in a runtime's window, as a drag over it shows them. Such a home
  // has no size, or the size its parent gives it, and takes no room for the drag's sake: a square
  // stands for it, in the middle of where it is, moved inside the window, and aside from the
  // square of another home it would cover (two empty homes side by side are in one spot).
  // None in a window that shows a dock space: the squares over that are where a panel goes back
  // in, and a home's square beside them is one more that does nearly the same.
  [[nodiscard]] std::vector<vacant_t> vacant_in(runtime_t &runtime) const
  {
    std::vector<vacant_t> found;
    const auto window = runtime_extent(runtime);
    if (window.width < target_size || window.height < target_size)
      return found;
    std::vector<dock_place_t *> homes;
    for (const auto &[key, site] : sites)
    {
      if (!site->scope || site->runtime() != &runtime)
        continue;
      if (!site->root)
        homes.push_back(site.get());
      else if (site->own && site->own->settings.space)
      {
        const auto node = vui::mount(*site);
        if (runtime_placed(runtime, node.component, node.view))
          return found;
      }
    }
    std::sort(homes.begin(), homes.end(), [](const dock_place_t *a, const dock_place_t *b) { return a->serial < b->serial; });
    const auto within = staying(runtime);
    const auto *moving = drag->panels.front()->leaf;
    // As near an edge of the window as the squares over a leaf are to each other.
    const auto into = [](int at, int room)
    {
      const int last = room - target_size - target_gap;
      return last < target_gap ? (room - target_size) / 2 : std::clamp(at, target_gap, last);
    };
    const auto clear_of_others = [&](rect_t r)
    {
      return std::none_of(found.begin(), found.end(),
                          [&](const vacant_t &other)
                          {
                            const auto &o = other.square;
                            return r.x < o.x + o.width + target_gap && o.x < r.x + r.width + target_gap && r.y < o.y + o.height + target_gap && o.y < r.y + r.height + target_gap;
                          });
    };
    for (auto *home : homes)
    {
      // Asked of the layout: a box with no size has no bounds. One it did not reach is in a tab
      // that is not shown, or scrolled out of sight.
      const auto node = vui::mount(*home);
      const auto at = runtime_placed(runtime, node.component, node.view);
      if (!at || at->x > window.width || at->y > window.height || at->x + at->width < 0 || at->y + at->height < 0 || holds(within, *at))
        continue;
      const rect_t first{into(at->x + (at->width - target_size) / 2, window.width), into(at->y + (at->height - target_size) / 2, window.height), target_size, target_size};
      // Homes with no width stand side by side in a row; anything else is taken to be stacked.
      const bool sideways = at->width == 0 && at->height > 0;
      auto square = first;
      for (int n = 1; n <= 16 && !clear_of_others(square); ++n)
      {
        for (const int steps : {n, -n})
        {
          auto tried = first;
          (sideways ? tried.x : tried.y) += steps * (target_size + target_gap);
          if (tried.x >= 0 && tried.y >= 0 && tried.x + tried.width <= window.width && tried.y + tried.height <= window.height && clear_of_others(tried))
          {
            square = tried;
            break;
          }
        }
      }
      // The room a panel would take: where the home is, as large as it is along what its parent
      // gives it, and along what it has nothing of, as large as it was with something in it.
      extent_t guess = home->held;
      if (guess.width <= 0 || guess.height <= 0)
      {
        guess = smallest_float;
        if (moving && moving->scope)
        {
          const auto leaf = moving->area.laid_out();
          if (leaf.width > 0 && leaf.height > 0)
            guess = {leaf.width, leaf.height};
        }
      }
      rect_t room{at->x, at->y, std::min(at->width > 0 ? at->width : guess.width, window.width), std::min(at->height > 0 ? at->height : guess.height, window.height)};
      room.x = std::clamp(room.x, 0, window.width - room.width);
      room.y = std::clamp(room.y, 0, window.height - room.height);
      found.push_back(vacant_t{home, *at, square, room});
    }
    return found;
  }

  // The homes that hold nothing where the drag is, found again, and shown again if any is
  // somewhere else than it was shown.
  void survey()
  {
    auto found = drag->over ? vacant_in(*drag->over) : std::vector<vacant_t>{};
    if (found == drag->vacant)
      return;
    drag->vacant = std::move(found);
    veil();
    touch_all();
  }

  // Which window the drag is over: the homes there that hold nothing show their squares.
  void hover(runtime_t *runtime)
  {
    if (drag->over == runtime)
      return;
    drag->over = runtime;
    survey();
  }

  // A window has been laid out: what a drag over it shows is where things are now.
  void laid_out(const runtime_t &runtime)
  {
    if (drag && drag->over == &runtime)
      survey();
  }

  // What is under the drag in a runtime's window: the square of a home that holds nothing, or the
  // innermost leaf.
  [[nodiscard]] aim_t find(runtime_t &runtime, point_t position) const
  {
    // The squares of the homes are drawn over everything else, and so come first.
    if (drag->over == &runtime)
    {
      for (const auto &home : drag->vacant)
      {
        if (!home.place->root && home.square.contains(position))
          return aim_t{home.place->shared_from_this(), nullptr, home.room, zone_t::center, home.room, 0};
      }
    }
    aim_t best;
    long best_size = 0;
    const auto *moving = drag->panels.front()->leaf;
    // Whether the leaf would have nothing left: then no side of it is a place for what leaves it.
    const bool all = moving && moving->panels.size() == drag->panels.size();
    const auto within = staying(runtime);
    const auto take_if_smaller = [&](rect_t r, const std::shared_ptr<dock_place_t> &place, std::shared_ptr<dock_tree_t> leaf, zone_t zone)
    {
      const long size = long(r.width) * long(r.height);
      if (best.place && size >= best_size)
        return;
      best = aim_t{place, std::move(leaf), r, zone, {}, 0};
      best_size = size;
    };
    const auto look = [&](const std::shared_ptr<dock_place_t> &place)
    {
      if (place.get() == drag->carried || place->runtime() != &runtime || !place->scope || !place->root)
        return;
      const auto walk = [&](const auto &self, const std::shared_ptr<dock_tree_t> &node) -> void
      {
        if (!node->is_leaf())
        {
          self(self, node->a);
          self(self, node->b);
          return;
        }
        if (!node->scope)
          return;
        const auto r = node->area.bounds();
        if (!r.contains(position))
          return;
        auto zone = zone_at(*node, r, position);
        if (node.get() == moving)
        {
          // Its own leaf: beside the tabs it leaves behind, if it leaves any.
          if (all || zone == zone_t::center)
            zone = zone_t::none;
        }
        else if (holds(within, r))
          return;
        take_if_smaller(r, place, node, zone);
      };
      walk(walk, place->root);
    };
    for (const auto &[key, place] : sites)
      look(place);
    for (const auto &f : floats)
      look(f.place);
    if (!best.leaf || best.zone == zone_t::none)
      return best;
    // The room it would take there: half of a leaf it splits. Beside a dock space it keeps the
    // size it has where it comes from, up to half of what the space has, and the space the rest.
    best.room = room_of(best.area, best.zone);
    if (best.zone != zone_t::center && is_space(*best.leaf))
    {
      const bool sideways = best.zone == zone_t::left || best.zone == zone_t::right;
      const int most = std::max((sideways ? best.area.width : best.area.height) / 2, 1);
      const auto own = moving && moving->scope ? moving->area.laid_out() : rect_t{};
      const int natural = sideways ? own.width : own.height;
      best.length = std::clamp(natural > 0 ? natural : most, std::min(space_least, most), most);
      auto &room = best.room;
      room = best.area;
      if (sideways)
      {
        if (best.zone == zone_t::right)
          room.x += room.width - best.length;
        room.width = best.length;
      }
      else
      {
        if (best.zone == zone_t::bottom)
          room.y += room.height - best.length;
        room.height = best.length;
      }
    }
    return best;
  }

  void aim(aim_t aimed)
  {
    if (aimed == drag->aim)
      return;
    if (drag->aim.place)
      drag->aim.place->touch();
    drag->aim = std::move(aimed);
    if (drag->aim.place)
      drag->aim.place->touch();
    veil();
  }

  // The window that goes with the pointer hangs from it and would hide the squares under it: over
  // a window that shows any it is seen through, where the window system can do that.
  void veil()
  {
    const bool on = bool(drag->aim.place) || !drag->vacant.empty();
    if (!drag->carried || on == drag->veiled)
      return;
    drag->veiled = on;
    see_through(*drag->carried, on);
  }

  static void see_through(dock_place_t &carried, bool on)
  {
    if (carried.window)
      carried.window.set_opacity(on ? carried_opacity : 1.0f);
  }

  drop_action_t dragged(runtime_t &runtime, drop_phase_t phase, point_t position)
  {
    if (!drag)
      return drop_action_t::none;
    if (phase == drop_phase_t::leave)
    {
      // Each window hears of the drag in its own time: the next one may have heard it come
      // before this one hears it go, and what it is aimed at there stands.
      const auto *aimed_in = drag->aim.place ? drag->aim.place->runtime() : nullptr;
      if (!aimed_in || aimed_in == &runtime)
        aim({});
      if (drag->over == &runtime)
        hover(nullptr);
      return drop_action_t::none;
    }
    if (phase != drop_phase_t::drop)
    {
      hover(&runtime);
      aim(find(runtime, position));
      return drag->aim.zone != zone_t::none ? drop_action_t::move : drop_action_t::none;
    }
    // Let go: it goes where it was last aimed, which is what the answer before this was for (G95).
    const auto session = std::move(*drag);
    drag.reset();
    if (session.carried)
      see_through(*session.carried, false);
    const bool placed = land(session, &runtime);
    touch_all();
    return placed ? drop_action_t::move : drop_action_t::none;
  }

  // What was dragged goes where the drag was last aimed, if that is still there: in `in`'s window
  // when the drop is that window's.
  bool land(const drag_t &session, const runtime_t *in)
  {
    const auto &aimed = session.aim;
    if (closing || aimed.zone == zone_t::none || !aimed.place || (in && aimed.place->runtime() != in))
      return false;
    if (aimed.leaf && attached(*aimed.leaf))
    {
      move_all(session.panels, *aimed.place, aimed.leaf.get(), aimed.zone, aimed.length);
      return true;
    }
    if (!aimed.leaf && !aimed.place->root)
    {
      move_all(session.panels, *aimed.place, nullptr, zone_t::center);
      return true;
    }
    return false;
  }

  // The drag is over for the window it began in. A drop that was taken has usually ended it
  // already; but the window it was dropped on hears of the drop in its own time, which may be
  // after this, and then the answer says it was taken and where it was aimed is known. One that
  // was not taken leaves a carried window where it is; what no window went with floats now,
  // where the window system puts it.
  void drag_ended(drop_action_t action)
  {
    if (!drag)
      return;
    const auto session = std::move(*drag);
    drag.reset();
    if (session.carried)
      see_through(*session.carried, false);
    if (action != drop_action_t::none)
      (void)land(session, nullptr);
    else if (!session.carried && !closing && !alone_in_float(session.panels))
    {
      if (auto *place = float_out(session.panels))
        place->window.show();
    }
    touch_all();
  }

  // Everything that looks different while a panel is dragged: the homes that hold nothing have
  // their squares, and its tab is lit.
  void touch_all() const
  {
    for (const auto &[key, place] : sites)
    {
      place->touch();
      place->own->touch();
    }
    for (const auto &f : floats)
      f.place->touch();
  }

  runtime_t &host;
  std::unordered_map<dock_key_t, std::shared_ptr<dock_place_t>, dock_key_hash_t> sites;
  std::uint64_t serials = 0;
  std::vector<float_t> floats;
  std::optional<drag_t> drag;
  // The program is ending: nothing moves any more.
  bool closing = false;
};

// ---- the tab

node_t dock_panel_t::view() const
{
  const auto &t = theme();
  const auto &style = settings.style;
  const bool shown = leaf && leaf->active < leaf->panels.size() && leaf->panels[leaf->active].get() == this;
  const bool moving = manager.drags(*this);
  color_t fill = style.tab;
  if (moving)
    fill = or_theme(style.tab_dragged, t.accent_held);
  else if (shown)
    fill = or_theme(style.tab_shown, t.control);
  else if (tab.hovered())
    fill = or_theme(style.tab_hovered, t.control_hovered);
  text_t label{.text = title(),
               .size = style.text_size > 0 ? style.text_size : t.text_size - 1,
               .color = shown || moving ? or_theme(style.text_shown, t.text) : or_theme(style.text, t.text_muted),
               .font = style.font,
               .style = style.font_style};
  if (style.line_width <= 0)
    return box_t{.color = fill, .radius = style.radius, .events = tab, .padding = style.padding, .children = {std::move(label)}};
  // The line is under the title of every tab, drawn only on the one shown: tabs of one height.
  column_t parts{.align = align_t::stretch};
  parts.children.push_back(box_t{.color = clear, .padding = style.padding, .children = {std::move(label)}});
  parts.children.push_back(box_t{.size = {0, style.line_width}, .color = shown ? or_theme(style.line, t.accent) : clear});
  return box_t{.color = fill, .radius = style.radius, .events = tab, .children = {std::move(parts)}};
}

behaviour_t dock_panel_t::behave(scope_t &scope_)
{
  mounted_t mounted{scope, scope_};
  // The panel is the component: it lives for as long as this runs.
  const auto self = shared_from_this();
  auto drags = subscribe<drag_event_t>(tab);
  point_t pressed;
  bool armed = false;
  // Past the distance that makes it a drag, and so far along its own strip.
  bool sliding = false;
  while (auto event = co_await drags)
  {
    if (event->phase == drag_phase_t::begin)
    {
      pressed = event->position;
      armed = event->clicks < 2;
      sliding = false;
      manager.activate(*this);
      if (event->clicks == 2)
        manager.toggle(self);
    }
    else if (event->phase == drag_phase_t::move && armed)
    {
      if (!sliding && std::hypot(event->position.x - pressed.x, event->position.y - pressed.y) < drag_distance)
        continue;
      // Among other tabs it first changes places with them; out of the strip its panel leaves.
      if (leaf && leaf->panels.size() > 1 && leaf->strip.bounds().contains(event->position))
      {
        sliding = true;
        manager.reorder(*this, event->position.x);
        continue;
      }
      armed = false;
      // Held where it was pressed in its tab, which will be the first of the strip it leaves in.
      const auto at = tab.bounds();
      manager.begin_drag({self}, scope_, event->position, {pressed.x - at.x, pressed.y - at.y});
    }
    else if (event->phase == drag_phase_t::end)
      armed = false;
  }
}

// ---- a leaf or a split

node_t dock_tree_t::view() const
{
  const auto &t = theme();
  if (!is_leaf())
  {
    // Two panes that divide the room by `ratio`, each cutting what it holds to its share.
    const auto pane = [](const input_source_t &events, const std::shared_ptr<dock_tree_t> &side, float share)
    {
      return box_t{.color = clear, .events = events, .grow = share, .align_x = align_t::stretch, .align_y = align_t::stretch, .clip = true, .children = {vui::mount(side)}};
    };
    const bool lit = divider.hovered() || divider.held();
    box_t bar{.size = horizontal ? extent_t{divider_width, 0} : extent_t{0, divider_width},
              .color = lit ? t.accent : t.border,
              .events = divider,
              .cursor = horizontal ? cursor_t::resize_horizontal : cursor_t::resize_vertical};
    const float share = std::clamp(ratio, 0.05f, 0.95f);
    // Beside a dock space: one pane as long as it was made, cut to that, and the other the rest.
    const auto kept = [&](const input_source_t &events, const std::shared_ptr<dock_tree_t> &side)
    {
      return box_t{.size = horizontal ? extent_t{length, 0} : extent_t{0, length},
                   .color = clear,
                   .events = events,
                   .align_x = align_t::stretch,
                   .align_y = align_t::stretch,
                   .clip = true,
                   .children = {vui::mount(side)}};
    };
    std::vector<node_t> sides;
    sides.push_back(length > 0 && length_of_a ? kept(pane_a, a) : pane(pane_a, a, length > 0 ? 1 : share));
    sides.push_back(std::move(bar));
    sides.push_back(length > 0 && !length_of_a ? kept(pane_b, b) : pane(pane_b, b, length > 0 ? 1 : 1 - share));
    if (horizontal)
      return row_t{.align = align_t::stretch, .children = std::move(sides), .shares = true};
    return column_t{.align = align_t::stretch, .children = std::move(sides), .shares = true};
  }
  row_t tabs;
  for (const auto &panel : panels)
    tabs.children.push_back(vui::mount(panel));
  column_t whole{.align = align_t::stretch};
  // The strip is the title bar of what the leaf shows, and looks as that panel asks. A dock space
  // has none: it is no panel, and nothing takes it anywhere.
  if (!dock_manager_t::is_space(*this))
  {
    const color_t behind = active < panels.size() ? or_theme(panels[active]->settings.style.strip, t.field) : t.field;
    whole.children.push_back(box_t{.color = behind, .events = strip, .align_x = align_t::start, .align_y = align_t::end, .children = {std::move(tabs)}});
  }
  box_t content{.color = clear, .grow = 1, .align_x = align_t::stretch, .align_y = align_t::stretch};
  if (active < panels.size())
    content.children.push_back(panels[active]->declared);
  whole.children.push_back(std::move(content));
  if (panels.size() > 1)
  {
    // The tabs that are not shown stay mounted, far out of sight and cut to nothing: a panel's
    // behaviours run whether it is looked at or not.
    box_t hidden{.size = {1, 1}, .color = clear, .align_x = align_t::start, .align_y = align_t::start, .clip = true};
    for (std::size_t i = 0; i < panels.size(); ++i)
    {
      if (i != active)
        hidden.children.push_back(panels[i]->declared);
    }
    whole.children.push_back(at_t{.x = -100000, .y = -100000, .children = {std::move(hidden)}});
  }
  return box_t{.color = clear, .events = area, .align_x = align_t::stretch, .align_y = align_t::stretch, .children = {std::move(whole)}};
}

behaviour_t dock_tree_t::behave(scope_t &scope_)
{
  mounted_t mounted{scope, scope_};
  const auto self = shared_from_this();
  if (is_leaf())
  {
    // The strip beside its tabs takes all of them along, as one.
    auto pulls = subscribe<drag_event_t>(strip);
    point_t pressed;
    bool armed = false;
    while (auto event = co_await pulls)
    {
      if (event->phase == drag_phase_t::begin)
      {
        pressed = event->position;
        armed = true;
      }
      else if (event->phase == drag_phase_t::move && armed)
      {
        if (std::hypot(event->position.x - pressed.x, event->position.y - pressed.y) < drag_distance)
          continue;
        armed = false;
        const auto at = strip.bounds();
        manager.begin_drag(panels, scope_, event->position, {pressed.x - at.x, pressed.y - at.y});
      }
      else if (event->phase == drag_phase_t::end)
        armed = false;
    }
    co_return;
  }
  auto drags = subscribe<drag_event_t>(divider);
  // Where on the divider it was taken hold of, so that it does not jump to the pointer.
  double grab = 0;
  while (auto event = co_await drags)
  {
    const auto first = pane_a.laid_out();
    const auto second = pane_b.laid_out();
    const double start = horizontal ? first.x : first.y;
    const double before = horizontal ? first.width : first.height;
    const double both = before + (horizontal ? second.width : second.height);
    const double at = horizontal ? event->position.x : event->position.y;
    if (event->phase == drag_phase_t::begin)
      grab = at - (start + before);
    else if (event->phase != drag_phase_t::move || both <= 0)
      continue;
    else if (length > 0)
    {
      // The pane that keeps its length is given another; the other still has the rest.
      const double least = std::min(double(space_least), both / 2);
      const double first_now = std::clamp(at - grab - start, least, both - least);
      length = int(std::lround(length_of_a ? first_now : both - first_now));
    }
    else
      ratio = float(std::clamp((at - grab - start) / both, 0.05, 0.95));
  }
}

// ---- a site or a floating window

node_t dock_place_t::view() const
{
  if (site && own && props.dock)
  {
    // The parent's latest word on its child: passed on to wherever the panel is shown.
    const bool changed = props.props != own->declared.props || props.scale != own->declared.scale || !(*props.dock == own->settings);
    own->declared = without_dock(props);
    own->settings = *props.dock;
    if (changed)
    {
      own->touch();
      if (own->leaf)
        own->leaf->touch();
    }
  }
  box_t whole{.color = clear, .events = area, .align_x = align_t::stretch, .align_y = align_t::stretch, .clip = !site};
  if (root)
    whole.children.push_back(vui::mount(root));
  if (!manager.drag)
    return whole;
  const auto &aim = manager.drag->aim;
  if (root && aim.place.get() == this && aim.leaf)
  {
    // Where the dragged panel would go, and the squares it is aimed at, over everything here.
    const auto origin = area.laid_out();
    const auto from = [&](rect_t r) { return rect_t{r.x - origin.x, r.y - origin.y, r.width, r.height}; };
    whole.children.push_back(vui::mount(overlay, {.area = from(aim.area), .zone = aim.zone, .room = from(aim.room), .middle = !dock_manager_t::is_space(*aim.leaf)}).on_top());
  }
  else if (!root)
  {
    // A home that holds nothing takes no room, dragged over or not. Its square is drawn over the
    // window, from where the layout last had this home, and the room it stands for once the drag
    // is aimed at it.
    const auto &vacant = manager.drag->vacant;
    const auto here = std::find_if(vacant.begin(), vacant.end(), [&](const auto &home) { return home.place == this; });
    if (here != vacant.end())
    {
      const auto from = [&](rect_t r) { return rect_t{r.x - here->at.x, r.y - here->at.y, r.width, r.height}; };
      whole.children.push_back(vui::mount(overlay, {.zone = aim.place.get() == this ? zone_t::center : zone_t::none, .room = from(here->room), .home = from(here->square)}).on_top());
    }
  }
  return whole;
}

node_t dock_overlay_t::view() const
{
  const auto &t = theme();
  at_t over;
  const auto add = [&](rect_t r, box_t box)
  {
    box.size = {r.width, r.height};
    over.children.push_back(at_t{.x = float(r.x), .y = float(r.y), .children = {std::move(box)}});
  };
  if (props.zone != zone_t::none)
    add(props.room, box_t{.color = color_t{t.accent.r, t.accent.g, t.accent.b, 0.25f}, .border_width = 1, .border_color = t.accent});
  const auto square = [&](rect_t r, zone_t zone)
  {
    const bool hot = props.zone == zone;
    // In each square a picture of what it does: the half of it on that side, or all of it.
    const int inset = std::max(2, r.width / 7);
    extent_t part{r.width - 2 * inset, r.height - 2 * inset};
    align_t across = align_t::center;
    align_t down = align_t::center;
    if (zone == zone_t::left || zone == zone_t::right)
    {
      part.width /= 2;
      across = zone == zone_t::left ? align_t::start : align_t::end;
    }
    else if (zone == zone_t::top || zone == zone_t::bottom)
    {
      part.height /= 2;
      down = zone == zone_t::top ? align_t::start : align_t::end;
    }
    add(r, box_t{.color = hot ? t.accent : t.menu,
                 .radius = 4,
                 .border_width = 1,
                 .border_color = hot ? t.accent_hovered : t.border_hovered,
                 .padding = inset,
                 .align_x = across,
                 .align_y = down,
                 .children = {box_t{.size = part, .color = hot ? t.text : t.text_muted, .radius = 2}}});
  };
  if (props.home)
  {
    square(*props.home, zone_t::center);
    return over;
  }
  const auto targets = targets_in(props.area);
  if (props.middle)
    square(targets.center, zone_t::center);
  square(targets.left, zone_t::left);
  square(targets.right, zone_t::right);
  square(targets.top, zone_t::top);
  square(targets.bottom, zone_t::bottom);
  return over;
}

behaviour_t dock_place_t::behave(scope_t &scope_)
{
  // Gone with the behaviour, which ends when the place is taken out of its view: for a site, its
  // parent has stopped mounting the child.
  struct here_t
  {
    dock_place_t &place;
    scope_t &scope;
    ~here_t()
    {
      if (place.scope != &scope)
        return;
      place.scope = nullptr;
      if (place.site)
        place.manager.site_gone(place);
    }
  } here{*this, scope_};
  scope = &scope_;
  const auto self = shared_from_this();
  auto never = subscribe<press_event_t>(idle);
  while (co_await never)
  {
  }
}

// ---- the manager, for the runtime

std::shared_ptr<dock_manager_t> make_dock_manager(runtime_t &host)
{
  return std::make_shared<dock_manager_t>(host);
}

mount_t dock_site(dock_manager_t &manager, const mount_t &declared)
{
  return manager.site(declared);
}

bool dock_carries(const drag_data_t &data) noexcept
{
  return std::any_cast<dock_payload_t>(&data.object) != nullptr;
}

drop_action_t dock_dragged(dock_manager_t &manager, runtime_t &runtime, drop_phase_t phase, point_t position)
{
  return manager.dragged(runtime, phase, position);
}

void dock_drag_ended(dock_manager_t &manager, runtime_t &runtime, drop_action_t action)
{
  (void)runtime;
  manager.drag_ended(action);
}

void dock_laid_out(dock_manager_t &manager, runtime_t &runtime)
{
  manager.laid_out(runtime);
}

namespace
{
dock_place_t *site_at(const dock_manager_t &manager, const void *component) noexcept
{
  for (const auto &[key, site] : manager.sites)
  {
    if (site.get() == component)
      return site.get();
  }
  return nullptr;
}
} // namespace

bool dock_holds_strays(const dock_manager_t &manager, const void *component)
{
  const auto *site = manager.closing ? nullptr : site_at(manager, component);
  if (!site)
    return false;
  const auto held = dock_manager_t::panels_of(site->root.get());
  return std::any_of(held.begin(), held.end(), [&](const auto &panel) { return panel != site->own; });
}

void dock_send_strays_home(dock_manager_t &manager, const void *component)
{
  auto *site = manager.closing ? nullptr : site_at(manager, component);
  if (!site)
    return;
  for (const auto &panel : dock_manager_t::panels_of(site->root.get()))
  {
    if (panel == site->own)
      continue;
    if (panel->home)
      manager.go_home(panel);
    else
      manager.take(*panel);
  }
}

vio::task_t<void> dock_shutdown(std::shared_ptr<dock_manager_t> manager)
{
  manager->closing = true;
  manager->drag.reset();
  for (const auto &f : manager->floats)
    f.place->window.close();
  // By index: nothing is added while closing, and each task is awaited where it stays.
  for (std::size_t i = 0; i < manager->floats.size(); ++i)
    co_await std::move(manager->floats[i].task);
  // What floated is nowhere now: the program may still ask where a panel is on its way out.
  for (const auto &f : manager->floats)
  {
    for (const auto &panel : dock_manager_t::panels_of(f.place->root.get()))
      panel->leaf = nullptr;
  }
  manager->floats.clear();
}

namespace
{
std::shared_ptr<dock_panel_t> panel_of(runtime_t &runtime, void *component, node_t (*view)(const void *)) noexcept
{
  auto *manager = runtime_dock(runtime);
  if (!manager)
    return nullptr;
  const auto it = manager->sites.find(dock_key_t{component, view});
  return it == manager->sites.end() ? nullptr : it->second->own;
}
} // namespace

std::vector<dock_panel_info_t> dock_panels(runtime_t &runtime)
{
  std::vector<dock_panel_info_t> all;
  auto *manager = runtime_dock(runtime);
  if (!manager)
    return all;
  for (const auto &[key, site] : manager->sites)
  {
    const auto &panel = *site->own;
    dock_panel_info_t info;
    info.component = key.component;
    info.title = panel.title();
    if (panel.leaf)
    {
      auto *place = panel.leaf->place;
      info.home = place == site.get();
      info.floating = !place->site;
      if (auto *shown_in = place->runtime())
        info.window = &runtime_window(*shown_in);
    }
    all.push_back(std::move(info));
  }
  return all;
}

std::vector<dock_panel_info_t> dock_panels(scope_t &scope)
{
  return dock_panels(detail::scope_runtime(scope));
}
} // namespace vui::internal

// What vui/ui/ui.h declares for vui::docked, vui::undock and vui::redock.
namespace vui::detail
{
docked_t docked(internal::runtime_t &runtime, void *component, node_t (*view)(const void *)) noexcept
{
  const auto panel = internal::panel_of(runtime, component, view);
  if (!panel || !panel->leaf)
    return docked_t::none;
  const auto *place = panel->leaf->place;
  if (!place->site)
    return docked_t::floating;
  return place == panel->home ? docked_t::home : docked_t::elsewhere;
}

bool undock(internal::runtime_t &runtime, void *component, node_t (*view)(const void *))
{
  const auto panel = internal::panel_of(runtime, component, view);
  if (!panel || !panel->leaf || !panel->leaf->place->site || panel->manager.drag || panel->settings.space)
    return false;
  auto *place = panel->manager.float_out(panel);
  if (place)
    place->window.show();
  return place != nullptr;
}

void redock(internal::runtime_t &runtime, void *component, node_t (*view)(const void *))
{
  const auto panel = internal::panel_of(runtime, component, view);
  if (panel && panel->leaf && !panel->manager.drag && !panel->manager.closing)
    panel->manager.go_home(panel);
}
} // namespace vui::detail
