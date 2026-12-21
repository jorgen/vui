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

#include "ui_prim_store.h"

#include <algorithm>
#include <iterator>

namespace vui::ui::detail
{
const prim_store_t::plan_t &prim_store_t::plan(const display_list_t &list, std::uint64_t completed)
{
  ++_plan.frame;
  _plan.fresh = false;
  // What the plans up to `completed` were the last to draw from is free again.
  std::erase_if(_waiting,
                [&](const held_t &range)
                {
                  if (range.used > completed)
                    return false;
                  give_back(range.first, range.count);
                  return true;
                });
  // Too little room, even without what has not been drawn for a while: another buffer, and
  // everything this list draws into it.
  if (_capacity == 0 || !place(list, completed))
  {
    renew(list);
    if (!place(list, completed))
    {
      // More prims than a buffer can be asked to hold. Nothing is drawn rather than something wrong.
      _plan.writes.clear();
      _bases.assign(list.chunks.size() + 1, not_drawn);
    }
  }
  for (const auto &range : _passing)
    let_go(range);
  _passing.clear();

  _plan.capacity = _capacity;
  _plan.sent = 0;
  for (const auto &write : _plan.writes)
    _plan.sent += write.prims.size();
  _plan.firsts.assign(list.runs.size(), not_drawn);
  for (std::size_t i = 0; i < list.runs.size(); ++i)
  {
    const auto &run = list.runs[i];
    if (run.count == 0 || run.chunk > list.chunks.size() || _bases[run.chunk] == not_drawn)
      continue;
    const std::size_t size = run.chunk == 0 ? list.prims.size() : list.chunks[run.chunk - 1].prims.size();
    if (std::uint64_t(run.first) + run.count <= size)
      _plan.firsts[i] = _bases[run.chunk] + run.first;
  }
  return _plan;
}

// A range for everything `list` draws, held from before or taken now. False if one could not be had.
bool prim_store_t::place(const display_list_t &list, std::uint64_t completed)
{
  _plan.writes.clear();
  _passing.clear();
  _bases.assign(list.chunks.size() + 1, not_drawn);
  // What is held first, so that making room for the rest lets go of none of it.
  for (std::size_t i = 0; i < list.chunks.size(); ++i)
  {
    const auto &chunk = list.chunks[i];
    if (chunk.prims.size() >= not_drawn)
      return false;
    if (chunk.id == 0 || chunk.prims.empty())
      continue;
    if (const auto it = _held.find(chunk.id); it != _held.end() && it->second.count == chunk.prims.size())
    {
      it->second.used = _plan.frame;
      _bases[i + 1] = it->second.first;
    }
  }
  const auto take_for = [&](std::span<const prim_t> prims, std::uint32_t &first)
  {
    first = take(std::uint32_t(prims.size()), completed);
    if (first == not_drawn)
      return false;
    _plan.writes.push_back({first, prims});
    return true;
  };
  if (!list.prims.empty())
  {
    if (list.prims.size() >= not_drawn || !take_for(list.prims, _bases[0]))
      return false;
    _passing.push_back({_bases[0], std::uint32_t(list.prims.size()), _plan.frame});
  }
  for (std::size_t i = 0; i < list.chunks.size(); ++i)
  {
    const auto &chunk = list.chunks[i];
    if (chunk.prims.empty() || _bases[i + 1] != not_drawn)
      continue;
    const auto count = std::uint32_t(chunk.prims.size());
    if (chunk.id != 0)
    {
      if (const auto it = _held.find(chunk.id); it != _held.end())
      {
        // Named twice in one list: the range the first was given.
        if (it->second.count == count)
        {
          _bases[i + 1] = it->second.first;
          continue;
        }
        // An id stands for the same prims for good; one that comes back another length is taken
        // for what it now is.
        let_go(it->second);
        _held.erase(it);
      }
    }
    if (!take_for(chunk.prims, _bases[i + 1]))
      return false;
    if (chunk.id != 0)
      _held[chunk.id] = {_bases[i + 1], count, _plan.frame};
    else
      _passing.push_back({_bases[i + 1], count, _plan.frame});
  }
  return true;
}

// Another buffer, with room beside what this list draws: what changes needs somewhere to go while
// what it replaces is still being drawn from. Half as much again to begin with. A buffer that was
// too small is doubled, until it is four times what is drawn: enough for a list whose every chunk
// changes every frame, with three frames in flight. One that large which still had no room had
// its room in pieces, and its prims are packed together again in one of the same size.
void prim_store_t::renew(const display_list_t &list)
{
  std::uint64_t needed = list.prims.size();
  for (const auto &chunk : list.chunks)
    needed += chunk.prims.size();
  std::uint64_t capacity = 1024;
  while (capacity < needed + needed / 2 && capacity < max_capacity)
    capacity *= 2;
  if (_capacity != 0 && capacity <= _capacity)
    capacity = _capacity < needed * 4 && _capacity < max_capacity ? std::uint64_t(_capacity) * 2 : _capacity;
  _capacity = std::uint32_t(capacity);
  _held.clear();
  _waiting.clear();
  _passing.clear();
  _free.clear();
  _free.emplace(0u, _capacity);
  _plan.fresh = true;
}

std::uint32_t prim_store_t::take(std::uint32_t count, std::uint64_t completed)
{
  if (const std::uint32_t first = take_free(count); first != not_drawn)
    return first;
  // What this plan does not draw, and no unfinished frame does, makes room: chunks that are gone,
  // or out of view.
  bool freed = false;
  for (auto it = _held.begin(); it != _held.end();)
  {
    if (it->second.used < _plan.frame && it->second.used <= completed)
    {
      give_back(it->second.first, it->second.count);
      it = _held.erase(it);
      freed = true;
    }
    else
      ++it;
  }
  return freed ? take_free(count) : not_drawn;
}

// The first free range that is long enough.
std::uint32_t prim_store_t::take_free(std::uint32_t count)
{
  for (auto it = _free.begin(); it != _free.end(); ++it)
  {
    if (it->second < count)
      continue;
    const std::uint32_t first = it->first;
    const std::uint32_t left = it->second - count;
    _free.erase(it);
    if (left > 0)
      _free.emplace(first + count, left);
    return first;
  }
  return not_drawn;
}

void prim_store_t::give_back(std::uint32_t first, std::uint32_t count)
{
  auto next = _free.lower_bound(first);
  if (next != _free.begin())
  {
    const auto before = std::prev(next);
    if (before->first + before->second == first)
    {
      first = before->first;
      count += before->second;
      _free.erase(before);
    }
  }
  if (next != _free.end() && first + count == next->first)
  {
    count += next->second;
    _free.erase(next);
  }
  _free.emplace(first, count);
}

// Free once every frame that drew from it has finished: at the next plan at the earliest.
void prim_store_t::let_go(const held_t &range)
{
  _waiting.push_back(range);
}
} // namespace vui::ui::detail
