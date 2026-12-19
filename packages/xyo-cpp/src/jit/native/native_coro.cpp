// xyo-cpp: native stackless coroutine frame allocation helpers.
//
// The scheduler owns the coroutine lifecycle for LLVM's switched coroutines
// (CompiledScript::coroResume/coroDone/coroDestroy, JitCtx::coroHandle/
// coroFrame/coroFrameSize, conservative GC scanning of the heap frame while
// suspended, and JitCtx::coroFrames for child procedure frames).  The
// native backend reuses the same contract:
//
//  * the entry/root frame is allocated eagerly on first activation and
//    published in JitCtx::coroHandle/coroFrame/coroFrameSize;
//  * a procedure frame is allocated lazily on its first suspension (calls
//    that complete without suspending pay no allocation) and registered in
//    JitCtx::coroFrames so the scheduler GC root provider scans it while the
//    procedure is suspended;
//  * the call site resumes/destroys child frames itself through the generated
//    resume wrapper and xyo_native_coro_destroy.
#include "native_coro.hpp"

#include <cstdlib>
#include <cstring>

#include "../jit.hpp"

extern "C" void xyo_coro_push_frame(xyo::JitCtx* c, void* handle,
                                    uint64_t size);
extern "C" void xyo_coro_pop_frame(xyo::JitCtx* c, void* handle);

extern "C" void* xyo_native_coro_create(xyo::JitCtx* c, uint32_t totalBytes,
                                        uint32_t frameBytes, uint32_t flags) {
    using xyo::native::NativeCoroFrame;
    if (!c || totalBytes < NativeCoroFrame::totalBytes(frameBytes))
        return nullptr;
    auto* h = static_cast<uint8_t*>(std::calloc(1, totalBytes));
    if (!h) return nullptr;
    std::memcpy(h + NativeCoroFrame::kCtxOff, &c, sizeof(c));
    if (flags & 1u) {
        c->coroHandle = h;
        c->coroFrame = h;
        c->coroFrameSize = totalBytes;
    } else {
        xyo_coro_push_frame(c, h, totalBytes);
    }
    return h;
}

extern "C" void xyo_native_coro_destroy(void* handle) {
    using xyo::native::NativeCoroFrame;
    if (!handle) return;
    auto* bytes = static_cast<uint8_t*>(handle);
    xyo::JitCtx* c = nullptr;
    std::memcpy(&c, bytes + NativeCoroFrame::kCtxOff, sizeof(c));
    if (c) {
        // Child frames are registered in JitCtx::coroFrames while suspended.
        // Pop before freeing (or no-op when the node was already detached by
        // xyo_coro_clear_frames / this is the root handle).
        xyo_coro_pop_frame(c, handle);
        if (c->coroHandle == handle) c->coroHandle = nullptr;
        if (c->coroFrame == handle) {
            c->coroFrame = nullptr;
            c->coroFrameSize = 0;
        }
    }
    std::free(handle);
}
