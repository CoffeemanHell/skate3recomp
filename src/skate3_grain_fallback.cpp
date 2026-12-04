// Fix for a render-thread hang (infinite loop in sub_828ECAB0).
//
// Each skater's audio manager has a 28-slot grain table, loaded by
// sub_824C5058 / sub_824C5BF8: slots 0..13 hold the hard grains
// (asphalt_rough, concrete_rough, ...), slots 14..27 the matching *_soft.grain
// set. The retail data has no *_soft.grain files (audio/grains.big holds only
// the hard ones), so slots 14..27 stay NULL.
//
// sub_824C8370 picks the soft set when the variant flag sub_824B23C8 returns 1,
// which happens for an NPC skater's audio node while that skater is within
// 30 units of the listener (sub_824F8E18 / sub_824F8EF8). On the next surface
// change sub_824C5CA8 builds a layout object from the NULL slot:
// sub_828EC040 reads its fields from guest page 0 (zeros) and the segment
// loop sub_828ECAB0 never places a segment, spinning forever.
//
// Why the console never takes this path is unknown (no reference to compare
// against), so the fix maps a NULL soft slot to its hard counterpart.

#include "generated/skate3_init.h"

#include <atomic>
#include <cstdint>
#include <cstring>

#include <rex/cvar.h>
#include <rex/logging.h>

REXCVAR_DEFINE_BOOL(skate3_fallback_layout_null, true, "Skate 3",
                    "When the alternate resource slot (index 14..27) picked by "
                    "sub_824C8370 is NULL, use the matching base slot "
                    "(index - 14) instead. Prevents the render-thread hang.")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(skate3_fix_layout_null, false, "Skate 3",
                    "Safety net: skip the segment-layout loop (sub_828ECAB0) "
                    "for objects whose data pointer is NULL, instead of "
                    "spinning forever.")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

namespace {

constexpr uint32_t kObjDataPtr = 0x30;
// The alternate (soft) slot for a type is always its base slot + 14.
constexpr uint32_t kAltSetOffset = 14;
constexpr uint32_t kTableSlots = 28;
// Resource hash returned for each base slot, learned from valid lookups.
std::atomic<uint64_t> g_base_hash[kAltSetOffset] = {};
std::atomic<uint32_t> g_fallbacks{0};

inline uint32_t LoadGuestU32(uint8_t* base, uint32_t addr) {
  uint32_t raw;
  std::memcpy(&raw, base + addr, 4);
  return __builtin_bswap32(raw);
}

inline void StoreGuestU32(uint8_t* base, uint32_t addr, uint32_t value) {
  value = __builtin_bswap32(value);
  std::memcpy(base + addr, &value, 4);
}

}  // namespace

// Resource index lookup: r3 = manager, r4 = type, r5 = &index, r6 = &aux.
// The caller then reads the data pointer at manager + (index + 10) * 4.
extern "C" REX_FUNC(sub_824C8370) {
  const uint32_t mgr = ctx.r3.u32;
  const uint32_t type = ctx.r4.u32;
  const uint32_t index_ptr = ctx.r5.u32;
  const uint32_t aux_ptr = ctx.r6.u32;
  __imp__sub_824C8370(ctx, base);
  const uint32_t idx = LoadGuestU32(base, index_ptr);
  if (idx < kAltSetOffset) {
    g_base_hash[idx].store(ctx.r3.u64, std::memory_order_relaxed);
    return;
  }
  if (idx >= kTableSlots || !REXCVAR_GET(skate3_fallback_layout_null) ||
      LoadGuestU32(base, mgr + (idx + 10) * 4) != 0) {
    return;
  }
  const uint32_t base_idx = idx - kAltSetOffset;
  if (LoadGuestU32(base, mgr + (base_idx + 10) * 4) == 0) {
    return;
  }
  StoreGuestU32(base, index_ptr, base_idx);
  StoreGuestU32(base, aux_ptr, LoadGuestU32(base, aux_ptr) - kAltSetOffset);
  const uint64_t hash = g_base_hash[base_idx].load(std::memory_order_relaxed);
  if (hash != 0) {
    ctx.r3.u64 = hash;
  }
  const uint32_t n = g_fallbacks.fetch_add(1, std::memory_order_relaxed);
  if (n < 16) {
    REXLOG_INFO(
        "grain-fallback#{}: mgr={:08X} type={} soft slot {} is NULL, using "
        "hard slot {}{}",
        n, mgr, type, idx, base_idx, hash != 0 ? "" : " (hash unknown)");
  }
}

// Segment-layout loop: r3 = object. Spins forever when the object's data
// pointer is NULL (all layout fields read as zero).
extern "C" REX_FUNC(sub_828ECAB0) {
  if (REXCVAR_GET(skate3_fix_layout_null) &&
      LoadGuestU32(base, ctx.r3.u32 + kObjDataPtr) == 0) {
    REXLOG_WARN("grain-fallback: skipped layout of NULL-data obj={:08X}", ctx.r3.u32);
    return;
  }
  __imp__sub_828ECAB0(ctx, base);
}
