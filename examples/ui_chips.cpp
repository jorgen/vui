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

// A stress test after Qt's 40,000-chip graphics view demo, five times over: 200,000 chips, each one
// movable and editable. Scroll to zoom about the pointer, drag the background to pan, drag a chip to
// move it, click one to select it and bring it to the top, and type to change its label (Backspace deletes, Escape lets go).
// Zoomed in, chips show a die and pins, then a label.
//
// The chips are plain data in 400 tiles of 500. Each tile is a component whose props are a zoom
// step and a version its chips bump when they change. It is mounted lazy, so the toolkit runs its
// view only while the tile is in view and lets go of what it made once it is well out of it; and
// scaled from its step to the actual zoom, which the GPU applies. So panning builds the tiles that
// come into view and nothing else, zooming rebuilds the tiles in view only when it crosses a step,
// and moving or editing a chip rebuilds its tile alone. A tile in view holds its own chunk, which
// panning only moves.
//
// `vui_ui_chips --bench` drives it through five workloads and prints what each frame cost.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <vio/event_loop.h>
#include <vui/vui.h>
#include <vui/ui/ui.h>
#include <vio/operation/sleep.h>
#include <vio/run.h>

using namespace std::chrono_literals;

namespace
{
constexpr int columns = 500;
constexpr int rows = 400;
constexpr int tile_columns = 25;
constexpr int tile_rows = 20;
constexpr int tiles_across = columns / tile_columns;
constexpr int tiles_down = rows / tile_rows;
// Scene units: a chip is 10 by 7 at zoom 1, on a 12 by 9 pitch.
constexpr float chip_w = 10;
constexpr float chip_h = 7;
constexpr float pitch_x = 12;
constexpr float pitch_y = 9;
constexpr float tile_w = tile_columns * pitch_x;
constexpr float tile_h = tile_rows * pitch_y;
// A chip belongs to the tile its middle is in, so one that was moved can hang over its tile's edge
// by half a chip. A tile's box is that much larger all round: every chip of a tile is inside it.
constexpr float hang_x = chip_w / 2;
constexpr float hang_y = chip_h / 2;

constexpr vui::color_t background{0.1f, 0.1f, 0.12f, 1};
constexpr vui::color_t ink{0.92f, 0.92f, 0.95f, 1};
constexpr vui::color_t grey{0.6f, 0.6f, 0.65f, 1};
constexpr vui::color_t selected_border{1, 0.85f, 0.2f, 1};

struct chip_t
{
  float x = 0;
  float y = 0;
  std::uint32_t id = 0;
  vui::color_t color;
  std::string label; // empty: "#id"
};

vui::color_t hue(float h, float v)
{
  const float r = std::clamp(std::abs(h * 6 - 3) - 1, 0.0f, 1.0f);
  const float g = std::clamp(2 - std::abs(h * 6 - 2), 0.0f, 1.0f);
  const float b = std::clamp(2 - std::abs(h * 6 - 4), 0.0f, 1.0f);
  return {0.15f + r * v, 0.15f + g * v, 0.15f + b * v, 1};
}

// Darker, for a chip's outline and die.
vui::color_t shade(vui::color_t c, float f)
{
  return {c.r * f, c.g * f, c.b * f, 1};
}

// ---------------------------------------------------------------------------------------------
// Frame statistics, gathered from run_config_t::on_stats.

struct sample_t
{
  double interval_ms = 0;
  double views_ms = 0;
  double layout_ms = 0;
  double list_ms = 0;
  double render_ms = 0;
  std::size_t prims = 0;
  std::size_t views_run = 0;
  // Prims the renderer was sent, of those drawn (G114).
  std::size_t sent = 0;
};

struct stats_t
{
  std::deque<sample_t> recent;
  std::vector<sample_t> *recording = nullptr;
  // The frames drawn since the program started.
  std::size_t drawn = 0;

  void add(const vui::frame_stats_t &s)
  {
    const auto ms = [](std::chrono::nanoseconds d) { return double(d.count()) / 1e6; };
    sample_t sample{ms(s.interval), ms(s.views), ms(s.layout), ms(s.display_list), ms(s.render - s.present), s.prims, s.views_run, s.sent};
    // The benchmark asks what a frame cost to work out, whether or not it was drawn.
    if (recording)
      recording->push_back(sample);
    // A frame that showed what the one before it did was worked out and not drawn (G118): it is
    // not a frame anyone saw, and the line of statistics counts what was seen.
    if (!s.presented)
      return;
    ++drawn;
    recent.push_back(sample);
    if (recent.size() > 120)
      recent.pop_front();
  }
};

stats_t stats;

double percentile(std::vector<double> values, double p)
{
  if (values.empty())
    return 0;
  std::sort(values.begin(), values.end());
  return values[std::min(values.size() - 1, std::size_t(p * double(values.size())))];
}

std::string fixed(double value, int decimals)
{
  char text[32];
  std::snprintf(text, sizeof text, "%.*f", decimals, value);
  return text;
}

// ---------------------------------------------------------------------------------------------
// Tiles

// A chip keeps its size, and a box grows to fit what is in it, so a long label shows its tail --
// the end being typed -- cut at a character boundary.
std::string shown(const chip_t &chip)
{
  std::string text = chip.label.empty() ? "#" + std::to_string(chip.id) : chip.label;
  constexpr std::size_t most = 8;
  std::size_t cut = text.size() > most ? text.size() - most : 0;
  while (cut > 0 && cut < text.size() && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
    ++cut;
  return text.substr(cut);
}

constexpr vui::color_t silver{0.78f, 0.78f, 0.82f, 1};
constexpr vui::color_t clear{0, 0, 0, 0};

// One chip at a zoom step, as a DIP package: silver pins along its top and bottom edges, a body in
// the chip's colour with a notch at its left end, a darker die with the label, and -- close up -- a
// model number in one corner and a serial number in the other. Less of it the further out: a plain
// box, then the body's border, then pins and die, then the label, notch and shadow, then the small
// print. Pins are drawn first so the body covers their inner ends.
std::vector<vui::node_t> chip_parts(const chip_t &chip, float z, int w, int h, bool selected)
{
  const float fw = float(w);
  const float fh = float(h);
  const vui::color_t edge = selected ? selected_border : shade(chip.color, 0.5f);
  if (z < 1.6f)
  {
    vui::box_t body{.size = {w, h}, .color = chip.color, .radius = z >= 1 ? 0.06f * fw : 0, .border_width = z >= 1 || selected ? std::max(selected ? 1.0f : 0.5f, 0.05f * fw) : 0, .border_color = edge};
    return {std::move(body)};
  }

  std::vector<vui::node_t> parts;
  // Pins: eight a side, reaching under a third of the gap to the next row, tucked under the body.
  constexpr int pins = 8;
  const int pin_w = std::max(1, int(std::lround(0.045f * fw)));
  const float reach = 0.6f * z;
  const int pin_h = std::max(1, int(std::lround(reach + 0.15f * fh)));
  const float first = 0.1f * fw;
  const float step = (0.8f * fw - float(pin_w)) / float(pins - 1);
  for (int i = 0; i < pins; ++i)
  {
    const float x = first + step * float(i);
    parts.push_back(vui::at_t{.x = x, .y = -reach, .children = {vui::box_t{.size = {pin_w, pin_h}, .color = silver, .radius = 0.3f * float(pin_w)}}});
    parts.push_back(vui::at_t{.x = x, .y = fh - 0.15f * fh, .children = {vui::box_t{.size = {pin_w, pin_h}, .color = silver, .radius = 0.3f * float(pin_w)}}});
  }

  vui::box_t body{.size = {w, h},
                  .color = chip.color,
                  .radius = 0.06f * fw,
                  .border_width = std::max(selected ? 1.5f : 0.5f, (selected ? 0.07f : 0.035f) * fw),
                  .border_color = edge,
                  .align_x = vui::align_t::start,
                  .align_y = vui::align_t::start};
  if (z >= 2.5f)
    body.shadow = {.x = 0, .y = 0.25f * z, .blur = 0.35f * z, .color = {0, 0, 0, 0.55f}};

  // The die, and on it the label.
  vui::box_t die{.size = {int(0.6f * fw), int(0.56f * fh)}, .color = shade(chip.color, 0.45f), .radius = 0.03f * fw, .border_width = std::max(0.5f, 0.015f * fw), .border_color = shade(chip.color, 0.3f)};
  if (z >= 2.5f)
    die.children.push_back(vui::text_t{.text = shown(chip), .size = 1.35f * z, .color = ink});
  body.children.push_back(vui::at_t{.x = 0.2f * fw, .y = 0.22f * fh, .children = {std::move(die)}});

  if (z >= 2.5f)
  {
    // The notch that marks pin 1's end: a half circle let into the body's left edge.
    const float notch = 0.18f * fh;
    body.children.push_back(vui::at_t{.x = -notch / 2, .y = (fh - notch) / 2, .children = {vui::box_t{.size = {int(notch), int(notch)}, .color = shade(chip.color, 0.35f), .radius = notch / 2}}});
  }

  // The small print, close up: in the bands above and below the die.
  if (z >= 5.5f)
  {
    char serial[24];
    std::snprintf(serial, sizeof serial, "S/N %08X", unsigned(chip.id * 2654435761u));
    const vui::color_t print{0.95f, 0.95f, 0.97f, 0.8f};
    const struct
    {
      int x, y;
    } pad{int(0.05f * fw), int(0.03f * fh)};
    body.children.push_back(vui::box_t{.size = {w, h},
                                       .color = clear,
                                       .padding = {pad.x, pad.y},
                                       .align_x = vui::align_t::start,
                                       .align_y = vui::align_t::start,
                                       .children = {vui::text_t{.text = "VC-" + std::to_string(1000 + chip.id % 9000) + "  rev " + std::to_string(1 + chip.id % 7), .size = 0.6f * z, .color = print}}});
    body.children.push_back(
      vui::box_t{.size = {w, h}, .color = clear, .padding = {pad.x, pad.y}, .align_x = vui::align_t::end, .align_y = vui::align_t::end, .children = {vui::text_t{.text = serial, .size = 0.5f * z, .color = print}}});
  }
  parts.push_back(std::move(body));
  return parts;
}

struct tile_t
{
  struct props_t
  {
    float zoom = 1;
    std::uint64_t version = 0;
    std::uint32_t selected = 0; // a chip id, 0 for none (ids start at 1)
    friend bool operator==(const props_t &, const props_t &) = default;
  };
  props_t props;
  std::vector<chip_t> chips;
  float origin_x = 0;
  float origin_y = 0;

  // Its box at a zoom step: the tile and what may hang over it.
  [[nodiscard]] static vui::extent_t box(float z)
  {
    return {int(std::ceil((tile_w + chip_w) * z)), int(std::ceil((tile_h + chip_h) * z))};
  }

  // Mounted lazy: this runs only while the tile is in view.
  vui::node_t view() const
  {
    const float z = props.zoom;
    const int w = std::max(1, int(std::lround(chip_w * z)));
    const int h = std::max(1, int(std::lround(chip_h * z)));
    std::vector<vui::node_t> nodes;
    nodes.reserve(chips.size());
    for (const auto &chip : chips)
    {
      const bool selected = chip.id == props.selected;
      nodes.push_back(vui::at_t{.x = (chip.x - origin_x + hang_x) * z, .y = (chip.y - origin_y + hang_y) * z, .children = chip_parts(chip, z, w, h, selected)});
    }
    return vui::at_t{.children = std::move(nodes)};
  }
};

// ---------------------------------------------------------------------------------------------
// The stats bar: refreshed four times a second, not every frame, or it would keep the frames coming.
// A new text is a frame too, which it leaves out of its count: with nothing else drawn it comes to
// say so, its text stays as it is, and no frame is drawn until something changes.

struct stats_bar_t
{
  std::string text = "...";
  std::string mode;

  vui::node_t view() const
  {
    return vui::box_t{.color = {0.05f, 0.05f, 0.07f, 0.92f},
                      .padding = {12, 6},
                      .align_x = vui::align_t::stretch,
                      .children = {vui::row_t{.gap = 16,
                                              .align = vui::align_t::baseline,
                                              .children = {vui::text_t{.text = "200,000 chips", .size = 15, .color = ink}, vui::text_t{.text = text, .size = 13, .color = grey}, vui::spacer_t{},
                                                           vui::text_t{.text = mode, .size = 13, .color = grey}}}}};
  }

  vui::behaviour_t behave(vui::scope_t &scope)
  {
    auto ticks = vui::every(scope, 250ms);
    // The frames drawn in each of the last four ticks, a second of them. A tick that gave the bar
    // another text drew one frame for that, `own`: when no more than that came, none did.
    std::deque<std::size_t> counts;
    std::size_t seen = stats.drawn;
    std::size_t own = 0;
    std::string cost;
    while (co_await ticks)
    {
      const std::size_t arrived = stats.drawn - seen;
      seen = stats.drawn;
      const std::size_t others = arrived > own ? arrived : 0;
      own = 0;
      counts.push_back(others);
      if (counts.size() > 4)
        counts.pop_front();
      std::size_t in_a_second = 0;
      for (const auto count : counts)
        in_a_second += count;
      in_a_second = in_a_second * 4 / counts.size();
      // What a frame cost is said of the frames that came: with none, what was last said stands.
      if (others > 0)
      {
        double cpu = 0;
        std::size_t prims = 0;
        const std::size_t n = std::min(arrived, stats.recent.size());
        for (std::size_t i = stats.recent.size() - n; i < stats.recent.size(); ++i)
        {
          const auto &s = stats.recent[i];
          cpu += s.views_ms + s.layout_ms + s.list_ms + s.render_ms;
          prims = s.prims;
        }
        cost = "cpu " + fixed(cpu / double(n), 2) + " ms/frame   " + std::to_string(prims) + " prims";
      }
      auto now = (in_a_second > 0 ? std::to_string(in_a_second) + " fps" : std::string("idle")) + (cost.empty() ? "" : "   " + cost);
      if (now != text)
      {
        text = std::move(now);
        own = 1;
      }
    }
  }
};

// ---------------------------------------------------------------------------------------------
// The scene

struct scene_t
{
  std::vector<tile_t> tiles = std::vector<tile_t>(tiles_across * tiles_down);
  std::vector<std::uint64_t> versions = std::vector<std::uint64_t>(tiles_across * tiles_down, 0);
  stats_bar_t bar;
  float zoom = 1;
  float pan_x = 20;
  float pan_y = 40;
  std::uint32_t selected = 0;
  int selected_tile = -1;
  bool bench = false;

  scene_t()
  {
    std::uint32_t id = 1;
    for (int ty = 0; ty < tiles_down; ++ty)
    {
      for (int tx = 0; tx < tiles_across; ++tx)
      {
        auto &tile = tiles[std::size_t(ty * tiles_across + tx)];
        tile.origin_x = float(tx) * tile_w;
        tile.origin_y = float(ty) * tile_h;
        tile.chips.reserve(tile_columns * tile_rows);
      }
    }
    for (int row = 0; row < rows; ++row)
    {
      for (int column = 0; column < columns; ++column)
      {
        chip_t chip;
        chip.x = float(column) * pitch_x;
        chip.y = float(row) * pitch_y;
        chip.id = id++;
        const float u = float(column) / columns;
        const float v = float(row) / rows;
        chip.color = hue(std::fmod(u * 0.8f + v * 0.3f + 0.1f * std::sin(u * 40) * std::cos(v * 30), 1.0f), 0.55f + 0.25f * std::sin(u * 9 + v * 7));
        tiles[std::size_t((row / tile_rows) * tiles_across + column / tile_columns)].chips.push_back(std::move(chip));
      }
    }
  }

  // Tiles are laid out at zoom steps a factor of the square root of two apart, and drawn scaled
  // the rest of the way: zooming rebuilds a tile only when it crosses a step.
  static float layout_zoom(float z)
  {
    return std::exp2(std::round(std::log2(z) * 2) / 2);
  }

  vui::node_t view() const
  {
    const float level = layout_zoom(zoom);
    std::vector<vui::node_t> placed;
    placed.reserve(tiles.size());
    const auto place = [&](std::size_t i)
    {
      const auto &tile = tiles[i];
      const tile_t::props_t props{level, versions[i], int(i) == selected_tile ? selected : 0};
      // Which tiles are in view is the toolkit's to find out: all the scene says is how large one is.
      placed.push_back(vui::at_t{.x = (tile.origin_x - hang_x) * zoom, .y = (tile.origin_y - hang_y) * zoom, .children = {vui::mount(tile, props).lazy(tile_t::box(level)).scaled(zoom / level)}});
    };
    // The selected chip's tile last: the chip is last in its tile, and drawing its tile after the
    // others puts it over the neighbours it overhangs too. Reordering moves chunks, not chips.
    for (std::size_t i = 0; i < tiles.size(); ++i)
    {
      if (int(i) != selected_tile)
        place(i);
    }
    if (selected_tile >= 0)
      place(std::size_t(selected_tile));
    return vui::box_t{.color = background, .align_x = vui::align_t::stretch, .align_y = vui::align_t::start, .children = {vui::at_t{.x = pan_x, .y = pan_y, .children = std::move(placed)}, vui::mount(bar)}};
  }

  // Which tile a scene point falls in, clamped to the grid.
  static int tile_at(float sx, float sy)
  {
    const int tx = std::clamp(int(std::floor(sx / tile_w)), 0, tiles_across - 1);
    const int ty = std::clamp(int(std::floor(sy / tile_h)), 0, tiles_down - 1);
    return ty * tiles_across + tx;
  }

  // The topmost chip under a window point: in the tile it falls in and the ones around it, since a
  // chip near a tile's edge can hang over into its neighbour.
  bool hit(vui::point_t p, int &tile_index, std::size_t &chip_index) const
  {
    const float sx = (float(p.x) - pan_x) / zoom;
    const float sy = (float(p.y) - pan_y) / zoom;
    const int tx = std::clamp(int(std::floor(sx / tile_w)), 0, tiles_across - 1);
    const int ty = std::clamp(int(std::floor(sy / tile_h)), 0, tiles_down - 1);
    // Topmost first, in the reverse of drawing order: the selected chip's tile, which is drawn
    // last, then the rest from the latest drawn.
    const auto search = [&](int index) -> bool
    {
      const auto &chips = tiles[std::size_t(index)].chips;
      for (std::size_t i = chips.size(); i-- > 0;)
      {
        const auto &c = chips[i];
        if (sx >= c.x && sy >= c.y && sx < c.x + chip_w && sy < c.y + chip_h)
        {
          tile_index = index;
          chip_index = i;
          return true;
        }
      }
      return false;
    };
    if (selected_tile >= 0 && std::abs(selected_tile % tiles_across - tx) <= 1 && std::abs(selected_tile / tiles_across - ty) <= 1 && search(selected_tile))
      return true;
    for (int dy = 1; dy >= -1; --dy)
    {
      for (int dx = 1; dx >= -1; --dx)
      {
        const int x = tx + dx;
        const int y = ty + dy;
        if (x < 0 || y < 0 || x >= tiles_across || y >= tiles_down || y * tiles_across + x == selected_tile)
          continue;
        if (search(y * tiles_across + x))
          return true;
      }
    }
    return false;
  }

  chip_t *selected_chip()
  {
    if (selected_tile < 0)
      return nullptr;
    for (auto &chip : tiles[std::size_t(selected_tile)].chips)
    {
      if (chip.id == selected)
        return &chip;
    }
    return nullptr;
  }

  // Move the selected chip to a scene position, and into the tile it now lies in.
  void move_selected(float sx, float sy)
  {
    auto *chip = selected_chip();
    if (!chip)
      return;
    chip->x = sx;
    chip->y = sy;
    ++versions[std::size_t(selected_tile)];
    const int home = tile_at(sx + chip_w / 2, sy + chip_h / 2);
    if (home == selected_tile)
      return;
    auto &from = tiles[std::size_t(selected_tile)].chips;
    auto moved = std::move(*chip);
    from.erase(from.begin() + (chip - from.data()));
    tiles[std::size_t(home)].chips.push_back(std::move(moved));
    selected_tile = home;
    ++versions[std::size_t(home)];
  }

  void edit(std::string_view text, bool backspace)
  {
    auto *chip = selected_chip();
    if (!chip)
      return;
    if (chip->label.empty())
      chip->label = "#" + std::to_string(chip->id);
    if (backspace)
    {
      // Back over one UTF-8 character.
      while (!chip->label.empty() && (static_cast<unsigned char>(chip->label.back()) & 0xC0) == 0x80)
        chip->label.pop_back();
      if (!chip->label.empty())
        chip->label.pop_back();
    }
    else
      chip->label += text;
    ++versions[std::size_t(selected_tile)];
  }

  void zoom_about(vui::point_t p, float to)
  {
    to = std::clamp(to, 0.1f, 24.0f);
    pan_x = float(p.x) - (float(p.x) - pan_x) * to / zoom;
    pan_y = float(p.y) - (float(p.y) - pan_y) * to / zoom;
    zoom = to;
  }

  vui::behaviour_t behave(vui::scope_t &scope)
  {
    if (bench)
    {
      (void)co_await scope.spawn(run_bench(scope));
      co_return;
    }
    // Every event heard wakes the scene, which runs its view again: the pointer's moves are heard
    // only while the button is held, or a pointer crossing the window would run it for nothing.
    auto events = scope.window().subscribe<vui::pointer_button_event_t, vui::scroll_event_t, vui::key_event_t, vui::text_event_t>();
    while (auto event = co_await events)
    {
      if (auto *button = std::get_if<vui::pointer_button_event_t>(&*event))
      {
        if (button->button != vui::pointer_button_t::left || !button->pressed)
          continue;
        const auto p = scope.to_logical(button->position);
        bool chip_held = false;
        float grab_x = 0;
        float grab_y = 0;
        int tile = -1;
        std::size_t index = 0;
        if (hit(p, tile, index))
        {
          // Bring it to the top: last in its tile, and its tile drawn last.
          auto &chips = tiles[std::size_t(tile)].chips;
          if (index + 1 != chips.size())
          {
            auto raised = std::move(chips[index]);
            chips.erase(chips.begin() + std::ptrdiff_t(index));
            chips.push_back(std::move(raised));
          }
          const auto &chip = chips.back();
          if (selected_tile >= 0)
            ++versions[std::size_t(selected_tile)];
          selected = chip.id;
          selected_tile = tile;
          ++versions[std::size_t(tile)];
          grab_x = (float(p.x) - pan_x) / zoom - chip.x;
          grab_y = (float(p.y) - pan_y) / zoom - chip.y;
          chip_held = true;
        }
        // A release that is already here, in the queue behind this press, was not heard by a
        // subscription made now: the button is no longer held, and there is nothing to follow.
        if (!scope.window().impl()->left_held)
          continue;
        auto held = scope.window().subscribe<vui::pointer_move_event_t, vui::pointer_button_event_t>();
        vui::point_t last = p;
        while (auto during = co_await held)
        {
          if (const auto *move = std::get_if<vui::pointer_move_event_t>(&*during))
          {
            const auto to = scope.to_logical(move->position);
            if (chip_held)
              move_selected((float(to.x) - pan_x) / zoom - grab_x, (float(to.y) - pan_y) / zoom - grab_y);
            else
            {
              pan_x += float(to.x - last.x);
              pan_y += float(to.y - last.y);
            }
            last = to;
          }
          else if (const auto &released = std::get<vui::pointer_button_event_t>(*during); released.button == vui::pointer_button_t::left && !released.pressed)
            break;
        }
      }
      else if (auto *scroll = std::get_if<vui::scroll_event_t>(&*event))
        zoom_about(scope.to_logical(scroll->position), zoom * std::pow(1.15f, float(scroll->dy)));
      else if (auto *key = std::get_if<vui::key_event_t>(&*event))
      {
        if (!key->pressed)
          continue;
        if (key->key == vui::key_t::backspace)
          edit({}, true);
        else if (key->key == vui::key_t::escape && selected_tile >= 0)
        {
          ++versions[std::size_t(selected_tile)];
          selected = 0;
          selected_tile = -1;
        }
      }
      else if (auto *text = std::get_if<vui::text_event_t>(&*event))
      {
        if (!text->text.empty() && static_cast<unsigned char>(text->text[0]) >= 0x20)
          edit(text->text, false);
      }
    }
  }

  // ---- the benchmark: five workloads, each for a few seconds, each frame forced by a change.
  struct phase_t
  {
    const char *name;
    std::vector<sample_t> samples;
  };
  std::vector<phase_t> phases;

  vui::job_t<int> run_bench(vui::scope_t &scope)
  {
    auto &loop = scope.loop();
    const auto run_phase = [&](const char *name) -> phase_t &
    {
      phases.push_back({name, {}});
      bar.mode = name;
      return phases.back();
    };
    const auto for_a_while = [&](vui::scope_t &, phase_t &phase, auto step) -> vui::job_t<int>
    {
      // Let the phase's first frame -- which may rebuild everything -- go unrecorded.
      step(0);
      (void)co_await vio::sleep(loop, 100ms, scope.token());
      stats.recording = &phase.samples;
      // A step for every 3 ms that have passed, however often this gets to run. Counting its own
      // turns, it stepped a different number of times from one run to the next, and two runs did
      // not pan or zoom by the same amount (G112).
      const auto start = std::chrono::steady_clock::now();
      int i = 1;
      for (std::chrono::steady_clock::duration elapsed{}; elapsed < 3s; elapsed = std::chrono::steady_clock::now() - start)
      {
        for (const int due = 1 + int(elapsed / 3ms); i <= due; ++i)
          step(i);
        if (!co_await vio::sleep(loop, 1ms, scope.token()))
          break;
      }
      stats.recording = nullptr;
      co_return 0;
    };
    // The viewport is known once a frame has been laid out.
    (void)co_await vio::sleep(loop, 300ms, scope.token());
    const auto viewport = scope.viewport();
    const float fit = std::min(float(viewport.width) / (columns * pitch_x), float(viewport.height - 40) / (rows * pitch_y));

    // 1. Everything in view, panning: no view runs, every chunk moves.
    zoom = fit;
    {
      auto &phase = run_phase("all 200,000 in view, panning");
      co_await scope.spawn(for_a_while(scope, phase, [&](int i) { pan_x = 4 + 4 * std::sin(float(i) * 0.1f); }));
    }
    // 2. Zoomed in to labels, panning: tiles enter and leave the view and are built as they do.
    {
      auto &phase = run_phase("zoomed in (labels), panning");
      zoom = 3.5f;
      co_await scope.spawn(for_a_while(scope, phase,
                                       [&](int i)
                                       {
                                         pan_x = -200 - float(i) * 4;
                                         pan_y = -150 - float(i) * 1.5f;
                                       }));
    }
    // 3. Zooming every frame, all of it in view: every tile rebuilt, every frame.
    {
      auto &phase = run_phase("zooming, all in view");
      co_await scope.spawn(for_a_while(scope, phase,
                                       [&](int i)
                                       {
                                         zoom_about({double(viewport.width) / 2, double(viewport.height) / 2}, fit * (1.0f + 0.15f * std::sin(float(i) * 0.05f)));
                                         pan_x = 4;
                                         pan_y = 40;
                                       }));
    }
    // 4. Dragging one chip, zoomed out: one tile rebuilt a frame.
    {
      zoom = fit;
      pan_x = 4;
      pan_y = 40;
      selected = tiles[210].chips[250].id;
      selected_tile = 210;
      auto &phase = run_phase("dragging a chip, all in view");
      co_await scope.spawn(for_a_while(scope, phase, [&](int i) { move_selected(2400 + 600 * std::sin(float(i) * 0.02f), 1800 + 400 * std::cos(float(i) * 0.02f)); }));
    }
    // 5. Typing into a chip's label, zoomed in.
    {
      zoom = 4;
      auto *chip = selected_chip();
      pan_x = float(viewport.width) / 2 - chip->x * zoom;
      pan_y = float(viewport.height) / 2 - chip->y * zoom;
      auto &phase = run_phase("typing into a label, zoomed in");
      co_await scope.spawn(for_a_while(scope, phase, [&](int i) { edit(i % 12 == 11 ? std::string_view{} : std::string_view{"x"}, i % 12 == 11); }));
    }

    std::printf("\n%-34s %7s %8s %8s %8s %8s %8s %8s %8s %9s %9s\n", "workload", "frames", "fps", "p95 ms", "views", "layout", "list", "render", "cpu", "prims", "sent");
    for (const auto &phase : phases)
    {
      std::vector<double> intervals;
      double views = 0, layout = 0, list = 0, render = 0, sent = 0;
      std::size_t prims = 0;
      for (const auto &s : phase.samples)
      {
        sent += double(s.sent);
        intervals.push_back(s.interval_ms);
        views += s.views_ms;
        layout += s.layout_ms;
        list += s.list_ms;
        render += s.render_ms;
        prims = std::max(prims, s.prims);
      }
      const double n = std::max<double>(1, double(phase.samples.size()));
      const double median = percentile(intervals, 0.5);
      std::printf("%-34s %7zu %8.1f %8.2f %8.2f %8.2f %8.2f %8.2f %8.2f %9zu %9.0f\n", phase.name, phase.samples.size(), median > 0 ? 1000.0 / median : 0.0, percentile(intervals, 0.95), views / n, layout / n, list / n,
                  render / n, (views + layout + list + render) / n, prims, sent / n);
    }
    std::printf("(ms are CPU time per frame on the loop thread, averaged, render without its wait for the display; fps from the median interval; sent is the prims the renderer was sent a frame, averaged)\n");
    std::fflush(stdout);
    scope.window().close();
    co_return 0;
  }
};
} // namespace

int main(int argc, char **argv)
{
  const bool bench = argc > 1 && std::strcmp(argv[1], "--bench") == 0;
  // `--zoom 12` starts that far in, at the middle of the grid.
  const float start_zoom = argc > 2 && std::strcmp(argv[1], "--zoom") == 0 ? float(std::atof(argv[2])) : 0;
  const auto limit = std::chrono::milliseconds(!bench && start_zoom == 0 && argc > 1 ? std::atoi(argv[1]) : 0);
  return vio::run(
    [bench, limit, start_zoom](vio::event_loop_t &loop) -> vio::task_t<int>
    {
      auto display = vui::display_t::open(loop);
      if (!display)
      {
        std::fprintf(stderr, "no display: %s\n", display.error().msg.c_str());
        co_return 1;
      }
      {
        auto window = vui::window_t::create(*display, {.title = "vui: 200,000 chips", .size = {1400, 900}});
        if (!window)
          co_return 1;
        auto closing = [](vui::window_t &window, std::chrono::milliseconds limit) -> vio::task_t<void>
        {
          auto requests = window.subscribe<vui::close_request_t>();
          if (limit.count() > 0)
            (void)co_await vio::sleep(*window.impl()->display.loop, limit);
          else
            co_await requests;
          window.close();
        }(*window, limit);
        auto scene = std::make_unique<scene_t>();
        scene->bench = bench;
        if (start_zoom > 0)
        {
          scene->zoom = std::clamp(start_zoom, 0.1f, 24.0f);
          scene->pan_x = 900 - columns * pitch_x / 2 * scene->zoom;
          scene->pan_y = 500 - rows * pitch_y / 2 * scene->zoom;
        }
        vui::run_config_t config;
        config.on_renderer = [](std::string_view what) { std::fprintf(stderr, "renderer: %.*s\n", int(what.size()), what.data()); };
        config.on_stats = [](const vui::frame_stats_t &s) { stats.add(s); };
        co_await vui::run(*window, *scene, std::move(config));
        if (!bench)
          co_await std::move(closing);
      }
      co_return 0;
    });
}
