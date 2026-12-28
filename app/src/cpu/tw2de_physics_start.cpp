// TW2 Switch 2 (2026-12-25): new game crashed in sub_825CA858.
//
// The physics object is CPhysicsDanglesWorld. Its constructor sub_825CA250
// creates the worker with sub_82F81BC8 and suspended flag 0, then writes the
// real vtables, then stores the owner at +0x70. The worker thread proc
// sub_82F8D4D8 calls subobject vtable +4, which is sub_825CA858. That function
// loads the owner from [this+76] and calls owner vtable +8. The allocation is
// zeroed, and guest address 0 is readable, so a worker that runs before the
// owner store sees a null owner, a null vtable, and a null method. The fatal
// call is guest address 0 at lr 0x825CA8B4.
//
// The other users of sub_82F81BC8 create the thread suspended and resume it
// with sub_82F81A10 after construction. The physics create path already
// resumes that thread after the constructor returns. This hook waits until
// the owner pointer and owner vtable +8 are present, then runs the original
// function. The wait is on the physics worker, not the thread that starts
// a new game.
#include <rex/system/guest_fold.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include <chrono>
#include <cstdint>
#include <thread>

#if defined(__SWITCH__)
#include <rex/switch_boot_log.h>
#endif

namespace {
uint32_t Be32(const uint8_t *base, uint32_t va) {
  return va ? __builtin_bswap32(*reinterpret_cast<const uint32_t *>(rex::memory::GuestHookPtr(base, va))) : 0;
}

bool OwnerReady(const uint8_t *base, uint32_t self) {
  if (!self)
    return false;
  const uint32_t owner = Be32(base, self + 76);
  if (!owner)
    return false;
  const uint32_t vtable = Be32(base, owner);
  if (vtable < 0x82000000u || vtable >= 0x84000000u)
    return false;
  return Be32(base, vtable + 8) != 0;
}
}  // namespace

REX_EXTERN(__imp__sub_825CA858);

extern "C" REX_FUNC(sub_825CA858) {
  const uint32_t self = ctx.r3.u32;
  if (!OwnerReady(base, self)) {
    const auto t0 = std::chrono::steady_clock::now();
    while (!OwnerReady(base, self) &&
           std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5)) {
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    static bool logged = false;
    if (!logged) {
      logged = true;
      const uint32_t owner = self ? Be32(base, self + 76) : 0;
      const uint32_t vtable = owner ? Be32(base, owner) : 0;
      const uint32_t method = vtable ? Be32(base, vtable + 8) : 0;
      REXLOG_INFO("[physics] sub_825CA858 waited for owner {:08X} vtable {:08X} method {:08X} ready {}",
                  owner, vtable, method, OwnerReady(base, self) ? 1 : 0);
#if defined(__SWITCH__)
      RexSwitchBootLogf("physics owner wait self=%08X owner=%08X vtable=%08X method=%08X ready=%d", self, owner,
                        vtable, method, OwnerReady(base, self) ? 1 : 0);
#endif
    }
  }
  __imp__sub_825CA858(ctx, base);
}
