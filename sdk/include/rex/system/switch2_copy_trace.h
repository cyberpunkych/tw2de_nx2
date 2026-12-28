#pragma once

#if defined(__SWITCH2__)

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <rex/logging.h>
#include <rex/system/guest_fold.h>
#include <rex/switch_boot_log.h>

// Bounded record of writes into physical guest memory. Writes are remembered before the renderer
// identifies a font, bone texture, minimap or terrain buffer, and reported when that resource appears.
namespace rex::switch2trace {

inline bool Physical(uint32_t guest, uint32_t &physical) {
  if (guest >= 0xE0000000u) {
    physical = guest - 0xE0000000u + 0x1000u;
  } else if (guest >= 0xA0000000u) {
    physical = guest & 0x1FFFFFFFu;
  } else if (guest >= 0x7F000000u && guest < 0x80000000u) {
    physical = guest - 0x7F000000u;
  } else {
    return false;
  }
  return physical < 0x20000000u;
}

inline bool Overlaps(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) {
  return an && bn && a < b + bn && b < a + an;
}

enum Category : uint32_t { kFont, kBones, kMap, kTerrain, kCategories };
inline const char *CategoryName(uint32_t c) {
  static const char *const names[] = {"font", "bones", "map", "terrain"};
  return names[c < kCategories ? c : 0];
}

struct Event {
  uint64_t seq = 0;
  const char *op = "";
  uint32_t dst = 0, src = 0, size = 0, caller = 0;
  uint32_t physical = 0;
  uint8_t sample[8] = {};
  uint8_t sample_size = 0;
};

struct Range {
  uint32_t category = 0, physical = 0, size = 0, resource = 0;
  uint32_t writes = 0, logs = 0;
};

struct State {
  static constexpr uint32_t kRecent = 4096;
  static constexpr uint32_t kLarge = 2048;
  static constexpr uint32_t kBlocks = 0x20000000u / 0x10000u;
  std::mutex mutex;
  uint64_t seq = 0;
  uint32_t recent_next = 0, large_next = 0;
  std::unique_ptr<Event[]> recent;
  std::unique_ptr<Event[]> large;
  // The latest write to each 64 KB block survives eviction from the rings.
  std::unique_ptr<Event[]> blocks;
  std::array<Range, 64> ranges{};
  uint32_t range_count = 0;
  std::array<uint32_t, kCategories> category_count{};
  std::array<std::atomic<uint64_t>, kBlocks / 64> watched{};
};

inline State &S() {
  // Never destroyed: game threads may still copy memory during shutdown.
  static State *s = new State;
  return *s;
}

inline void InitLocked(State &s) {
  if (!s.recent) {
    s.recent.reset(new Event[State::kRecent]);
    s.large.reset(new Event[State::kLarge]);
    s.blocks.reset(new Event[State::kBlocks]);
  }
}

inline void Log(const char *when, const Range &r, const Event &e) {
  std::string bytes;
  for (uint32_t i = 0; i < e.sample_size; ++i)
    bytes += fmt::format("{:02X}", e.sample[i]);
  REXLOG_INFO("[copytrace] {} {} resource={:08X} range={:08X}+{:X} seq={} {} dst={:08X} src={:08X} "
              "size={} physical={:08X} host_offset={:08X} lr={:08X} first_bytes={}",
              when, CategoryName(r.category), r.resource, r.physical, r.size, e.seq, e.op, e.dst, e.src,
              e.size, e.physical, rex::memory::GuestFoldOffset(e.dst), e.caller, bytes);
}

// dst is a guest address. src is a guest address for copies and the fill value for fills.
[[gnu::noinline]] inline void RecordSlow(const char *op, uint8_t *base, uint32_t dst, uint32_t src,
                                         uint32_t size, uint32_t caller, uint32_t physical) {
  State &s = S();
  std::vector<std::pair<Range, Event>> logs;
  {
    std::lock_guard lock(s.mutex);
    InitLocked(s);
    Event e;
    e.seq = ++s.seq;
    e.op = op;
    e.dst = dst;
    e.src = src;
    e.size = size;
    e.caller = caller;
    e.physical = physical;

    bool matched = false;
    for (uint32_t i = 0; i < s.range_count; ++i)
      matched |= Overlaps(physical, size, s.ranges[i].physical, s.ranges[i].size);

    const bool remember = size >= 256;
    if (matched || remember) {
      if (base) {
        e.sample_size = uint8_t(std::min<uint32_t>(size, sizeof(e.sample)));
        std::memcpy(e.sample, base + rex::memory::GuestFoldOffset(dst), e.sample_size);
      }
    }
    if (remember) {
      // Coalesce consecutive repetitions of the same write, such as movie frames.
      auto store = [&](Event *ring, uint32_t capacity, uint32_t &next) {
        Event &last = ring[(next + capacity - 1) % capacity];
        if (last.seq && last.dst == dst && last.src == src && last.size == size && last.caller == caller &&
            std::strcmp(last.op, op) == 0) {
          last = e;
          return;
        }
        ring[next] = e;
        next = (next + 1) % capacity;
      };
      store(s.recent.get(), State::kRecent, s.recent_next);
      if (size >= 4096)
        store(s.large.get(), State::kLarge, s.large_next);
      const uint64_t end = std::min<uint64_t>(uint64_t(physical) + size, 0x20000000ull);
      for (uint32_t b = physical >> 16; b <= uint32_t((end - 1) >> 16); ++b)
        s.blocks[b] = e;
    }
    if (matched) {
      for (uint32_t i = 0; i < s.range_count; ++i) {
        Range &r = s.ranges[i];
        if (!Overlaps(physical, size, r.physical, r.size))
          continue;
        ++r.writes;
        if (r.writes <= 8 || ((r.writes & (r.writes - 1)) == 0 && r.writes <= 4096)) {
          ++r.logs;
          logs.emplace_back(r, e);
        }
      }
    }
  }
  for (const auto &l : logs)
    Log("write", l.first, l.second);
}

inline void Record(const char *op, uint8_t *base, uint32_t dst, uint32_t src, uint32_t size, uint32_t caller = 0) {
  uint32_t physical;
  if (!RexSwitch2DiagnosticsEnabled() || !size || !Physical(dst, physical))
    return;
  // Keep larger writes for resources discovered later. Smaller writes are traced when they hit a known range.
  bool wanted = size >= 256;
  if (!wanted) {
    State &s = S();
    const uint32_t first = physical >> 16;
    const uint32_t last = uint32_t(std::min<uint64_t>(uint64_t(physical) + size, 0x20000000ull) - 1) >> 16;
    for (uint32_t b = first; b <= last && !wanted; ++b)
      wanted = (s.watched[b >> 6].load(std::memory_order_relaxed) >> (b & 63)) & 1;
  }
  if (wanted)
    RecordSlow(op, base, dst, src, size, caller, physical);
}

inline void Watch(Category category, uint32_t physical, uint32_t size, uint32_t resource) {
  if (!RexSwitch2DiagnosticsEnabled())
    return;
  physical &= 0x1FFFFFFFu;
  if (!physical || !size)
    return;
  size = uint32_t(std::min<uint64_t>(size, 0x20000000ull - physical));
  State &s = S();
  std::vector<Event> history;
  Range added;
  {
    std::lock_guard lock(s.mutex);
    for (uint32_t i = 0; i < s.range_count; ++i) {
      const Range &r = s.ranges[i];
      if (r.category == category && r.physical == physical && r.size == size)
        return;
    }
    static constexpr uint32_t limits[kCategories] = {4, 4, 4, 24};
    if (s.range_count >= s.ranges.size() || s.category_count[category] >= limits[category])
      return;
    InitLocked(s);
    added.category = category;
    added.physical = physical;
    added.size = size;
    added.resource = resource;
    s.ranges[s.range_count++] = added;
    ++s.category_count[category];
    for (uint32_t b = physical >> 16; b <= (physical + size - 1) >> 16; ++b)
      s.watched[b >> 6].fetch_or(uint64_t(1) << (b & 63), std::memory_order_relaxed);

    auto consider = [&](const Event &e) {
      if (e.seq && Overlaps(e.physical, e.size, physical, size))
        history.push_back(e);
    };
    for (uint32_t i = 0; i < State::kRecent; ++i)
      consider(s.recent[i]);
    for (uint32_t i = 0; i < State::kLarge; ++i)
      consider(s.large[i]);
    for (uint32_t b = physical >> 16; b <= (physical + size - 1) >> 16; ++b)
      consider(s.blocks[b]);
  }
  std::sort(history.begin(), history.end(), [](const Event &a, const Event &b) { return a.seq < b.seq; });
  history.erase(std::unique(history.begin(), history.end(),
                            [](const Event &a, const Event &b) { return a.seq == b.seq; }),
                history.end());
  REXLOG_INFO("[copytrace] watching {} resource={:08X} range={:08X}+{:X} earlier_writes={}",
              CategoryName(category), resource, physical, size, history.size());
  // Report the earliest and the most recent writes.
  constexpr size_t kFirst = 4, kLast = 8;
  for (size_t i = 0; i < history.size(); ++i) {
    if (history.size() <= kFirst + kLast || i < kFirst || i >= history.size() - kLast)
      Log("earlier", added, history[i]);
  }
}

}  // namespace rex::switch2trace

#endif
