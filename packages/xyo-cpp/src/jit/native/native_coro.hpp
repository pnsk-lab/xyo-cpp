// xyo-cpp: native x86-64 stackless coroutine frame ABI.
//
// The generated functions are suspended/resumed via heap-allocated
// NativeCoroFrame handles instead of a Fiber stack.  Offsets are emitted as
// machine-code immediates in lower_native.cpp / lower_native_yield.cpp, so
// the layout is part of the generated-code ABI.
#pragma once

#include <cstdint>

namespace xyo {
struct JitCtx;
}

namespace xyo::native {

struct NativeCoroFrame {
    // Saved machine resume address (0 while the coroutine has not suspended).
    static constexpr uint32_t kResumeOff = 0;
    // Owning JitCtx*.
    static constexpr uint32_t kCtxOff = 8;
    // Set to 1 by the normal epilogue when the function finishes.
    static constexpr uint32_t kDoneOff = 16;
    // Callee-saved registers the native lowering pins loop values in. Only
    // the registers the function actually uses are saved/restored.
    static constexpr uint32_t kR12Off = 24;
    static constexpr uint32_t kR13Off = 32;
    static constexpr uint32_t kR14Off = 40;
    static constexpr uint32_t kR15Off = 48;
    // Local stack frame bytes copy: [rsp, rsp + frameBytes) of the function.
    // The scheduler/GC scans the whole heap allocation conservatively as a
    // root while the frame is suspended (root handle via coroFrame; child
    // procedure frames via the JitCtx::coroFrames list).
    static constexpr uint32_t kFrameOff = 56;
    static constexpr uint32_t kHeaderBytes = 56;

    static constexpr uint32_t totalBytes(uint32_t frameBytes) {
        return kHeaderBytes + frameBytes;
    }
};

} // namespace xyo::native

extern "C" {
/// Allocate a coroutine frame for `c` (sets ctx in the handle).  `flags`
/// bit 0 = entry/root frame: publish JitCtx::coroHandle/coroFrame/
/// coroFrameSize; otherwise register the frame in JitCtx::coroFrames so GC
/// scans it while suspended.  Returns null on allocation failure.
void* xyo_native_coro_create(xyo::JitCtx* c, uint32_t totalBytes,
                             uint32_t frameBytes, uint32_t flags);
/// Destroy a coroutine handle: unlink it from JitCtx::coroFrames when it is
/// a registered child frame, clear the owning JitCtx root fields when it is
/// the root handle, then free the allocation.  Safe to call on handles
/// whose list node was already removed.
void xyo_native_coro_destroy(void* handle);
}
