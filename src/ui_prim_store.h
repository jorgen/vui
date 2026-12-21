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

#pragma once

// Where a renderer keeps a display list's prims between frames (G114). A frame names the chunks it
// draws, each with an id that stands for its prims for good; the store gives every chunk a range of
// one buffer that outlives the frame, and says which ranges have to be written: those of chunks it
// does not hold. So what is sent to the GPU each frame follows what changed, not what is drawn.
//
// It knows nothing of any graphics API. A renderer asks it for a plan each frame, makes the buffer
// the plan asks for, copies the plan's writes into it, and draws each run from where the plan puts
// it.
//
// A range is never written while a frame that draws from it may still be running: a chunk that
// changed has another id and so another range, and a range that is let go of is given out again
// only once every frame that drew from it is known to have finished. A renderer whose API orders a
// write after the draws recorded before it (Direct3D 11, GL) has nothing to wait for; one that
// writes through mapped memory (Direct3D 12, Vulkan) says, with each plan, which of the earlier
// ones the GPU is done with.

#include <cstdint>
#include <map>
#include <span>
#include <unordered_map>
#include <vector>

#include "vui/ui/ui.h"

namespace vui::ui::detail
{
class prim_store_t
{
public:
  // Prims to copy into the buffer, starting at prim `first`.
  struct write_t
  {
    std::uint32_t first = 0;
    std::span<const prim_t> prims;
  };
  // What one display list needs of the buffer.
  struct plan_t
  {
    // Counted from 1: which plan this is. What a renderer later reports as finished.
    std::uint64_t frame = 0;
    // The buffer holds this many prims. `fresh` says it is another buffer than the last plan's:
    // nothing is carried over, every chunk this list draws is among the writes, and frames that
    // have not finished still draw from the old one.
    std::uint32_t capacity = 0;
    bool fresh = false;
    std::vector<write_t> writes;
    // For each of the list's runs, the prim in the buffer its first is, or `not_drawn`.
    std::vector<std::uint32_t> firsts;
    // The prims in `writes`.
    std::size_t sent = 0;
  };
  // A run that names prims the list does not have.
  static constexpr std::uint32_t not_drawn = 0xFFFFFFFFu;
  // The most prims a buffer is asked to hold: 1.25 GB of them. A list that needs more draws nothing.
  static constexpr std::uint32_t max_capacity = 1u << 24;

  // The plan for `list`. `completed` is the last plan whose frame has finished on the GPU, or was
  // never drawn: ranges it and the plans before it were the last to draw from may be written again.
  const plan_t &plan(const display_list_t &list, std::uint64_t completed);
  // For a renderer that never writes under a draw: every plan before this one counts as finished.
  const plan_t &plan(const display_list_t &list)
  {
    return plan(list, _plan.frame);
  }
  // The last plan made, 0 before the first.
  [[nodiscard]] std::uint64_t frame() const noexcept
  {
    return _plan.frame;
  }
  // The buffer is gone, or could not be made: the next plan is for a fresh one.
  void forget() noexcept
  {
    _capacity = 0;
  }

private:
  struct held_t
  {
    std::uint32_t first = 0;
    std::uint32_t count = 0;
    // The last plan that drew from it.
    std::uint64_t used = 0;
  };

  bool place(const display_list_t &list, std::uint64_t completed);
  void renew(const display_list_t &list);
  [[nodiscard]] std::uint32_t take(std::uint32_t count, std::uint64_t completed);
  [[nodiscard]] std::uint32_t take_free(std::uint32_t count);
  void give_back(std::uint32_t first, std::uint32_t count);
  void let_go(const held_t &range);

  plan_t _plan;
  std::uint32_t _capacity = 0;
  // Chunks in the buffer, by id.
  std::unordered_map<std::uint64_t, held_t> _held;
  // Free ranges, by where they start; neighbours are joined.
  std::map<std::uint32_t, std::uint32_t> _free;
  // Let go of, and free once the last plan that drew from them has finished.
  std::vector<held_t> _waiting;
  // Where each of the list's chunks is, the list's own prims first.
  std::vector<std::uint32_t> _bases;
  // What this plan holds only for itself: the list's own prims, and chunks with no id.
  std::vector<held_t> _passing;
};
} // namespace vui::ui::detail
