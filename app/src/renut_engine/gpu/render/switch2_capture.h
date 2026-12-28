#pragma once

#if defined(__SWITCH2__)

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#include <fmt/format.h>
#include <rex/system/switch2_copy_trace.h>
#include <rex/switch_boot_log.h>

#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/render/textures.h"

namespace renut::gpu::switch2diag {

using Clock = std::chrono::steady_clock;

struct Bone {
  u32 base = 0, size = 0, va = 0, cpu = 0;
  Clock::time_point first{};
  u32 captures = 0;
  bool captured_zero = false;
  bool captured_color = false;
  Clock::time_point checked{};
};

struct State {
  std::mutex mutex;  // bone registry: unlocks arrive on game threads
  std::vector<Bone> bones;
  std::array<u32, 8> trace_counts{};
  std::string dir;
  // Pages that completed memory exports changed, or that the copy kernel wrote.
  std::vector<uint8_t> exported;
  bool any_exported = false;
  bool gameplay = false;
  Clock::time_point gameplay_start{};
};

inline State &S() {
  static State s;
  return s;
}

inline bool Overlap(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) {
  return an && bn && a < b + bn && b < a + an;
}

inline uint64_t Nonzero(const void *data, size_t size) {
  if (!data)
    return 0;
  const auto *p = static_cast<const u8 *>(data);
  uint64_t n = 0;
  for (size_t i = 0; i < size; ++i)
    n += p[i] != 0;
  return n;
}

inline bool AnyNonzero(const void *data, size_t size) {
  if (!data)
    return false;
  const auto *p = static_cast<const u8 *>(data);
  size_t i = 0;
  for (; i + 8 <= size; i += 8) {
    uint64_t v;
    std::memcpy(&v, p + i, 8);
    if (v)
      return true;
  }
  for (; i < size; ++i)
    if (p[i])
      return true;
  return false;
}

inline bool IsBone(const TextureFetch &f) {
  if (!f.IsTexture())
    return false;
  u32 w = 0, h = 0, d = 0;
  f.Size(w, h, d);
  return w == 768 && h == 256 && f.Format() == GpuTextureFormat::Fmt32_32_32_32_Float;
}

// Caller holds S().mutex.
inline Bone *RegisterBoneLocked(const TextureFetch &f, u32 va, u32 cpu) {
  if (!RexSwitch2DiagnosticsEnabled())
    return nullptr;
  auto &s = S();
  const u32 base = (f.BasePage() << 12) & 0x1FFFFFFFu;
  if (!base)
    return nullptr;
  for (Bone &b : s.bones) {
    if (b.base == base) {
      if (cpu)
        b.cpu = cpu;
      return &b;
    }
  }
  if (s.bones.size() >= 4)
    return nullptr;
  Bone b;
  b.base = base;
  b.size = 768u * 256u * 16u;
  b.va = va;
  b.cpu = cpu;
  b.first = Clock::now();
  s.bones.push_back(b);
  rex::switch2trace::Watch(rex::switch2trace::kBones, base, b.size, va);
  RGPU_INFO("[renut] bone trace registered va={:08X} physical={:08X} size={:X} cpu={:08X} frame={}", va, base, b.size,
            cpu, TextureFrameLocked());
  return &s.bones.back();
}

inline void RegisterBone(const TextureFetch &f, u32 va, u32 cpu) {
  if (!RexSwitch2DiagnosticsEnabled())
    return;
  std::lock_guard lock(S().mutex);
  RegisterBoneLocked(f, va, cpu);
}

enum TraceKind : u32 { kUnlock = 0, kResolve = 1, kExport = 2, kUpload = 3, kExportDone = 4 };

// Records a write or upload that overlaps a known bone texture.
inline void Trace(TraceKind kind, const char *what, u32 base, u32 size, const std::string &detail = {}) {
  if (!RexSwitch2DiagnosticsEnabled())
    return;
  auto &s = S();
  std::lock_guard lock(s.mutex);
  base &= 0x1FFFFFFFu;
  for (const Bone &b : s.bones) {
    if (!Overlap(base, size, b.base, b.size))
      continue;
    if (s.trace_counts[kind] >= 80)
      return;
    ++s.trace_counts[kind];
    const u32 lo = std::max(base, b.base);
    const u32 hi = u32(std::min<uint64_t>(uint64_t(base) + size, uint64_t(b.base) + b.size));
    const u32 n = std::min<u32>(hi - lo, 3u << 20);
    const u8 *p = GuestPhysicalPtr<const u8>(lo);
    RGPU_INFO("[renut] bone trace {} frame={} range={:08X}+{:X} bone={:08X} va={:08X} overlap_nonzero={}{}", what,
              TextureFrameLocked(), base, size, b.base, b.va, Nonzero(p, n), detail);
    return;
  }
}

inline void MarkExported(u32 base, u32 size) {
  if (!RexSwitch2DiagnosticsEnabled())
    return;
  auto &s = S();
  base &= 0x1FFFFFFFu;
  if (!size)
    return;
  if (s.exported.empty())
    s.exported.assign(0x20000, 0);
  const uint64_t end = std::min<uint64_t>(uint64_t(base) + size, 0x20000000ull);
  for (uint64_t page = base >> 12; page < (end + 4095) >> 12; ++page)
    s.exported[size_t(page)] = 1;
  s.any_exported = true;
}

inline u32 ExportedPages(u32 base, u32 size) {
  auto &s = S();
  if (!s.any_exported || !size)
    return 0;
  base &= 0x1FFFFFFFu;
  const uint64_t end = std::min<uint64_t>(uint64_t(base) + size, 0x20000000ull);
  u32 n = 0;
  for (uint64_t page = base >> 12; page < (end + 4095) >> 12; ++page)
    n += s.exported[size_t(page)] != 0;
  return n;
}

inline bool Write(const std::filesystem::path &path, const std::string &header, const void *data, size_t size) {
  if (!RexSwitch2DiagnosticsEnabled())
    return false;
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream out(path, std::ios::binary);
  if (!out)
    return false;
  if (!header.empty()) {
    out.write(header.data(), std::streamsize(header.size()));
    out.put('\n');
  }
  if (data && size)
    out.write(static_cast<const char *>(data), std::streamsize(size));
  return bool(out);
}

inline void Note(const std::string &line) {
  if (!RexSwitch2DiagnosticsEnabled())
    return;
  RGPU_INFO("[renut] switch2 diagnostic {}", line);
  auto &s = S();
  if (s.dir.empty())
    return;
  std::ofstream out(std::filesystem::path(s.dir) / "manifest.txt", std::ios::app);
  out << line << '\n';
}

}  // namespace renut::gpu::switch2diag

#endif
