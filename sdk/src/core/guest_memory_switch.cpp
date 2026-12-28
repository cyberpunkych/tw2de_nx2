/* See guest_memory_switch.h. Switch 2 keeps one heap arena and translates
 * guest addresses in software. No process-memory or code-memory syscall is
 * issued: the game policy ends the process on those calls, and svcMapMemory
 * can only move pages into the stack region.
 */

#if defined(__SWITCH__)

#include "guest_memory_switch.h"

#include <malloc.h>
#include <string.h>

#include <rex/switch_boot_log.h>
#include <rex/system/guest_fold.h>

#include <atomic>
#include <mutex>

namespace {

constexpr size_t kArenaAlign = 0x1000;

extern "C" size_t g_rex_switch_heap_bytes;
extern "C" uint32_t g_rex_switch_heap_grow_result;
extern "C" uint32_t g_rex_switch_heap_override;
#if defined(__SWITCH2__)
extern "C" uint64_t heapGetTotalSize(void);
extern "C" uint64_t heapGetFreeSize(void);
#endif

struct State {
  uint8_t* base = nullptr;
  size_t arena_size = 0;
  size_t logical_size = 0;
  uint32_t last_result = 0;
  std::mutex mutex;
};

State& S() {
  static State state;
  return state;
}

std::atomic<uint8_t*> g_base_fast{nullptr};
std::atomic<size_t> g_size_fast{0};

bool FoldedRange(uint64_t window_address, size_t length, uint8_t** host_out, uint64_t* offset_out) {
  State& s = S();
  if (!s.base || window_address < reinterpret_cast<uint64_t>(s.base)) {
    return false;
  }
  const uint64_t raw = window_address - reinterpret_cast<uint64_t>(s.base);
  if (raw >= s.logical_size) {
    return false;
  }
  const uint64_t folded = rex::memory::GuestFoldHostOffset(raw);
  if (folded > s.arena_size || length > s.arena_size - folded) {
    return false;
  }
  if (host_out) {
    *host_out = s.base + folded;
  }
  if (offset_out) {
    *offset_out = folded;
  }
  return true;
}

}  // namespace

extern "C" {

uint8_t* RexGmInit(size_t size) {
  State& s = S();
  std::lock_guard<std::mutex> lock(s.mutex);
  if (s.base) {
    return s.base;
  }

  const size_t logical = size ? size : static_cast<size_t>(rex::memory::kGuestLogicalWindowSize);
  const size_t arena = static_cast<size_t>(rex::memory::kGuestFoldArenaSize);
#if defined(__SWITCH2__)
  RexSwitchBootLogf(
      "RexGmInit: heap override=%u bytes=0x%zx grow=0x%x total=0x%llx free=0x%llx",
      g_rex_switch_heap_override, g_rex_switch_heap_bytes, g_rex_switch_heap_grow_result,
      static_cast<unsigned long long>(heapGetTotalSize()),
      static_cast<unsigned long long>(heapGetFreeSize()));
#endif
  RexSwitchBootLogf("RexGmInit: software arena alloc start size=0x%zx align=0x%zx", arena,
                    kArenaAlign);
  void* mem = memalign(kArenaAlign, arena);
  RexSwitchBootLogf("RexGmInit: software arena alloc result=%p size=0x%zx", mem, arena);
  if (!mem) {
    s.last_result = REX_GM_ERR_NOMEM;
    return nullptr;
  }
  RexSwitchBootLog("RexGmInit: software arena zero start");
  memset(mem, 0, arena);
  RexSwitchBootLog("RexGmInit: software arena zero done");

  s.base = static_cast<uint8_t*>(mem);
  s.arena_size = arena;
  s.logical_size = logical;
  s.last_result = 0;
  g_size_fast.store(logical, std::memory_order_release);
  g_base_fast.store(s.base, std::memory_order_release);
  return s.base;
}

void RexGmShutdown(void) {
  State& s = S();
  std::lock_guard<std::mutex> lock(s.mutex);
  free(s.base);
  s.base = nullptr;
  s.arena_size = 0;
  s.logical_size = 0;
  g_base_fast.store(nullptr, std::memory_order_release);
  g_size_fast.store(0, std::memory_order_release);
}

uint8_t* RexGmBase(void) { return g_base_fast.load(std::memory_order_acquire); }

size_t RexGmSize(void) { return g_size_fast.load(std::memory_order_acquire); }

bool RexGmWindowToOffset(uint64_t window_address, size_t* offset_out) {
  uint64_t folded = 0;
  if (!FoldedRange(window_address, 1, nullptr, &folded)) {
    return false;
  }
  if (offset_out) {
    *offset_out = static_cast<size_t>(folded);
  }
  return true;
}

size_t RexGmCommittedBytes(void) {
  State& s = S();
  std::lock_guard<std::mutex> lock(s.mutex);
  return s.arena_size;
}

size_t RexGmChunkCount(void) {
  return RexGmBase() ? 1 : 0;
}

size_t RexGmMappedBytes(void) { return RexGmCommittedBytes(); }

int RexGmProtectionMode(void) { return 0; }

uint32_t RexGmLastResult(void) {
  State& s = S();
  std::lock_guard<std::mutex> lock(s.mutex);
  return s.last_result;
}

bool RexGmAddView(uint8_t* base, size_t offset, size_t length) {
  (void)offset;
  State& s = S();
  std::lock_guard<std::mutex> lock(s.mutex);
  if (!s.base || !base) {
    return false;
  }
  const uint64_t raw = reinterpret_cast<uint64_t>(base) - reinterpret_cast<uint64_t>(s.base);
  if (reinterpret_cast<uint64_t>(base) < reinterpret_cast<uint64_t>(s.base) || raw >= s.logical_size ||
      length > s.logical_size - raw) {
    s.last_result = REX_GM_ERR_NOCODEVA;
    return false;
  }
  return true;
}

bool RexGmCommit(size_t offset, size_t length, RexGmAccess access) {
  (void)access;
  if (length == 0) {
    return true;
  }
  State& s = S();
  std::lock_guard<std::mutex> lock(s.mutex);
  const size_t folded = static_cast<size_t>(rex::memory::GuestFoldHostOffset(offset));
  if (!s.base || folded > s.arena_size || length > s.arena_size - folded) {
    s.last_result = REX_GM_ERR_NOMEM;
    static unsigned failures = 0;  // Protected by s.mutex.
    if (failures < 8) {
      ++failures;
      RexSwitchBootLogf("RexGmCommit: software arena commit failed offset=0x%zx folded=0x%zx size=0x%zx",
                        offset, folded, length);
    }
    return false;
  }
  return true;
}

bool RexGmFaultIn(uint64_t window_address) {
  (void)window_address;
  return false;
}

bool RexGmDecommit(size_t offset, size_t length) {
  (void)offset;
  (void)length;
  return RexGmBase() != nullptr;
}

bool RexGmProtect(uint8_t* address, size_t length, RexGmAccess access, RexGmAccess* out_old) {
  (void)length;
  (void)access;
  if (out_old) {
    *out_old = REX_GM_WRITE;
  }
  return FoldedRange(reinterpret_cast<uint64_t>(address), length ? length : 1, nullptr, nullptr);
}

bool RexGmQueryProtect(uint8_t* address, size_t* length, RexGmAccess* out_access) {
  if (!FoldedRange(reinterpret_cast<uint64_t>(address), 1, nullptr, nullptr)) {
    return false;
  }
  if (length) {
    *length = 0x1000;
  }
  if (out_access) {
    *out_access = REX_GM_WRITE;
  }
  return true;
}

void* RexGmShadowFor(uint64_t window_address) {
  uint8_t* host = nullptr;
  if (!FoldedRange(window_address, 1, &host, nullptr)) {
    return nullptr;
  }
  return host;
}

bool RexGmShadowFrom(size_t from, size_t* offset_out, uint8_t** shadow_out, size_t* length_out) {
  State& s = S();
  std::lock_guard<std::mutex> lock(s.mutex);
  if (!s.base) {
    return false;
  }
  const uint64_t folded = rex::memory::GuestFoldHostOffset(from);
  if (folded >= s.arena_size) {
    return false;
  }
  if (offset_out) {
    *offset_out = static_cast<size_t>(folded);
  }
  if (shadow_out) {
    *shadow_out = s.base + folded;
  }
  if (length_out) {
    *length_out = s.arena_size - static_cast<size_t>(folded);
  }
  return true;
}

bool RexGmMapAllViews(size_t offset) {
  (void)offset;
  return RexGmBase() != nullptr;
}

uint8_t* RexGmContiguousShadow(size_t offset, size_t length) {
  uint8_t* host = nullptr;
  State& s = S();
  if (!s.base) {
    return nullptr;
  }
  const uint64_t window = reinterpret_cast<uint64_t>(s.base) + offset;
  if (!FoldedRange(window, length ? length : 1, &host, nullptr)) {
    return nullptr;
  }
  return host;
}

bool RexGmPremapViews(size_t offset, size_t length, size_t* mapped_out) {
  (void)offset;
  if (mapped_out) {
    *mapped_out = length;
  }
  return RexGmBase() != nullptr;
}

bool RexGmPin(size_t offset, size_t length, bool pin) {
  (void)offset;
  (void)length;
  (void)pin;
  return RexGmBase() != nullptr;
}

bool RexGmIsPinned(uint64_t window_address) {
  (void)window_address;
  return false;
}

}  // extern "C"

#endif  // __SWITCH__
