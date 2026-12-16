// Recovery for a known call through a null vtable slot (docs/journal/2026-11-07/surdana-null-jalr.md).
//
// 0x10a980 (the controller's resource-handle update, run for every object of the scene walk) asks the resource cache
// 0x12b640 for the object behind a handle, with the "must exist, do not create" flag. A handle whose resource is not
// resident (after a far teleport the target area has not streamed in) gets null back, and 0x10a980 does not check: it
// reads the object's type pointer at null + 0x18 and calls slot +0x64 of it (JALR at 0x10aa6c, target 0). The code that
// follows the call (0x10aa74) clears the handle field (+0x50 or +0x5c) and leaves, which is exactly what is wanted for
// a resource that is not there, so the call is skipped instead of ending the guest thread.
//
// 0x10a340, the release pass of the same controller (docs/journal/2026-12-03/perf-survey.md), resolves the handles at
// +0x50, +0x5c and +0x78 into +0x44, +0x48 and +0x4c. When the +0x50 handle is empty it never fills +0x44, yet a
// +0x5c or +0x78 target that has gone (null or flagged dead) makes it release +0x44 unchecked (JALR at 0x10a3e4 or
// 0x10a45c, target 0). The code after either call clears +0x44 and releases the other two, which is what is wanted
// when there is no +0x44 object: the call is skipped. Seen once in about a hundred level loads (Wartok Canyons,
// Ravenshold), always with +0x44 null. The +0x48 and +0x4c releases right after (JALR at 0x10a480 and 0x10a4a4) take
// the same path for a gone object and clear their field after the call: 0x10a480 followed a skipped 0x10a45c and ended
// the guest in a co-op Ravenshold load (journal 2026-12-16/real-play-breath-brightness.md), so both are skipped too.
// Pure logic, no guest memory.
#pragma once

#include <cstdint>

namespace drakan_null_call_recovery {

constexpr uint32_t kHandleUpdateCallSite = 0x10aa6cu;  // PAL address of the JALR in 0x10a980
constexpr uint32_t kReleaseFirstCallSite = 0x10a3e4u;  // 0x10a340: +0x5c target gone, +0x44 released
constexpr uint32_t kReleaseLinkedCallSite = 0x10a45cu; // 0x10a340: +0x78 target gone, +0x44 released
constexpr uint32_t kReleaseSecondCallSite = 0x10a480u; // 0x10a340: +0x48 released
constexpr uint32_t kReleaseThirdCallSite = 0x10a4a4u;  // 0x10a340: +0x4c released

// `palSource` is the branch source already converted back to PAL addresses (identity builds only).
inline bool shouldSkip(bool isIndirectCall, uint32_t target, uint32_t palSource) {
    return isIndirectCall && target == 0u &&
           (palSource == kHandleUpdateCallSite || palSource == kReleaseFirstCallSite ||
            palSource == kReleaseLinkedCallSite || palSource == kReleaseSecondCallSite ||
            palSource == kReleaseThirdCallSite);
}

} // namespace drakan_null_call_recovery
