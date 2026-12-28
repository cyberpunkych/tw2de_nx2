#pragma once

#include <cstdint>

#include <rex/platform.h>

// Switch 2 cannot map one backing at several guest addresses. The Xbox 360
// mirrors stay coherent by translating the guest address onto one host copy.
//
// Host layout of that copy, relative to the arena base:
//   0x00000000  virtual 4 KB and 64 KB heaps, through 0x7EFFFFFF
//   0x80000000  XEX bytes, also seen at 0x90000000
//   0xA0000000  physical bytes, also seen at 0x7F000000, 0xC0000000,
//               0xE0000000 (shifted by 0x1000) and raw physical 0x100000000
// The arena is 0xC0001000 bytes so the shifted E window's last page fits.

namespace rex::memory {

#if REX_PLATFORM_SWITCH
inline constexpr uint64_t kGuestFoldArenaSize = 0xC0001000ull;
inline constexpr uint64_t kGuestLogicalWindowSize = 0x120000000ull;
inline constexpr uint32_t kGuestPhysicalHostOffset = 0xA0000000u;

inline uint32_t GuestFoldOffset(uint32_t guest_address) noexcept {
  if (guest_address >= 0xE0000000u) {
    return guest_address - 0x40000000u + 0x1000u;
  }
  if (guest_address >= 0xC0000000u) {
    return guest_address - 0x20000000u;
  }
  if (guest_address >= 0xA0000000u) {
    return guest_address;
  }
  if (guest_address >= 0x90000000u) {
    return guest_address - 0x10000000u;
  }
  if (guest_address >= 0x80000000u) {
    return guest_address;
  }
  if (guest_address >= 0x7F000000u) {
    return guest_address + 0x21000000u;
  }
  return guest_address;
}

// A host offset from the arena base, including the raw physical view that sits
// at 0x100000000 in the logical 4.5 GB window.
inline uint64_t GuestFoldHostOffset(uint64_t window_offset) noexcept {
  if (window_offset >= 0x100000000ull && window_offset < kGuestLogicalWindowSize) {
    return uint64_t(kGuestPhysicalHostOffset) + (window_offset - 0x100000000ull);
  }
  if (window_offset <= 0xFFFFFFFFull) {
    return GuestFoldOffset(static_cast<uint32_t>(window_offset));
  }
  return window_offset;
}
#endif

// Const-preserving translation for native hooks.
inline uint8_t* GuestHookPtr(uint8_t* base, uint32_t guest_address) noexcept {
#if REX_PLATFORM_SWITCH
  return base + GuestFoldOffset(guest_address);
#else
  return base + guest_address;
#endif
}
inline const uint8_t* GuestHookPtr(const uint8_t* base, uint32_t guest_address) noexcept {
#if REX_PLATFORM_SWITCH
  return base + GuestFoldOffset(guest_address);
#else
  return base + guest_address;
#endif
}

}  // namespace rex::memory
