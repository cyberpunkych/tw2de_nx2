// tw2de (2026-12-28): the hooks of tw2de_native_visibility.h.
// Switch 2: tw2de_native_visibility off gives the game's own walks back. A call whose own arguments cross a fold
// boundary goes to the game's walk too.
#include <atomic>
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/once.h>
#include <rex/system/xmemory.h>

#include "tw2de_native_visibility.h"

REXCVAR_DEFINE_BOOL(tw2de_native_visibility, true, "Game/Enhancements",
                    "The scene renderer's two visibility walks (sub_82EC3A20, sub_82EC3DA0) as native code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(__aarch64__)
REX_EXTERN(sub_82EC5158);
REX_EXTERN(sub_82EC3968);
REX_EXTERN(__imp__sub_82EC3A20);
REX_EXTERN(__imp__sub_82EC3DA0);

namespace {
bool On() {
  static std::atomic<int8_t> on_once_{-1};
  return rex::OnceFlag(on_once_, [&] { return bool(REXCVAR_GET(tw2de_native_visibility) && rex::ppc::g_flush_mode_fixed); });
}
// [a, a + n) in one piece of the folded arena.
bool Whole(uint32_t a, uint64_t n) {
  const uint64_t end = a + n;
  if (end > 0x100000000ull) return false;
  if (!n || end <= 0x7F000000ull) return true;
  static constexpr uint64_t kBounds[] = {0x7F000000ull, 0x80000000ull, 0x90000000ull, 0xA0000000ull,
                                         0xC0000000ull, 0xE0000000ull};
  for (uint64_t k : kBounds)
    if (a < k && end > k) return false;
  return true;
}
struct Game {
  uint8_t *base;
  PPCContext &ctx;
  void Object(uint32_t out, uint32_t object, uint32_t parameter) {
    ctx.r3.u64 = tw2de::visibility::Read(base, out);
    ctx.r4.u64 = object;
    ctx.r5.u64 = parameter;
    sub_82EC5158(ctx, base);
  }
  void Subtree(uint32_t node, uint32_t out, uint32_t parameter) {
    ctx.r3.u64 = node;
    ctx.r4.u64 = out;
    ctx.r5.u64 = parameter;
    sub_82EC3968(ctx, base);
  }
  void Write(uint32_t va, uint32_t v) {
    v = __builtin_bswap32(v);
    std::memcpy(rex::memory::GuestHookPtr(base, va), &v, 4);
    rex::memory::MarkStoreCardsAt(base, va, 4);
  }
};
}  // namespace

extern "C" REX_FUNC(sub_82EC3A20) {
  const uint32_t node = ctx.r3.u32, tree = ctx.r4.u32, out = ctx.r5.u32, box = ctx.r6.u32, index = ctx.r7.u32;
  if (!On() || !Whole(node, 48) || !Whole(tree, 24) || !Whole(out, 8) || !Whole(box, 20)) {
    __imp__sub_82EC3A20(ctx, base);
    return;
  }
  Game h{base, ctx};
  tw2de::visibility::WalkTree(h, node, tree, out, tw2de::visibility::ReadBox(base, box), index);
}
extern "C" REX_FUNC(sub_82EC3DA0) {
  const uint32_t node = ctx.r3.u32, volumes = ctx.r4.u32, count = ctx.r5.u32, out = ctx.r6.u32, box = ctx.r7.u32;
  if (!On() || !count || count > 16 || !Whole(node, 48) || !Whole(volumes, uint64_t(count) * 8) || !Whole(out, 8) ||
      !Whole(box, 20)) {
    __imp__sub_82EC3DA0(ctx, base);
    return;
  }
  Game h{base, ctx};
  tw2de::visibility::WalkVolumes(h, node, volumes, count, out, tw2de::visibility::ReadBox(base, box));
}
#endif  // __aarch64__
