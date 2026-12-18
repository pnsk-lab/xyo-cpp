// xyo-cpp: XYO_JIT=OFF ビルド用スタブ。
// JitEngine の空実装と C ABI ヘルパの未使用スタブを提供し、
// jit 非依存コード側（runtime/thread/sequencer）に ifdef を散らさない。
// compile は常に失敗扱い（nullptr）なので生成コード経路には到達しない。
#include "jit.hpp"
#include "../core/cast.hpp"

namespace xyo {

// Impl は jit.cpp の実体を必要としない — ここでは空定義で十分
struct JitEngine::Impl {};

JitEngine::JitEngine() : impl_(std::make_unique<Impl>()) {}
JitEngine::~JitEngine() = default;

const CompiledScript* JitEngine::compile(Thread&, Runtime&, Sequencer&,
                                       const Block*) {
    return nullptr;
}
bool JitEngine::decideCompile(Thread&, const Block*) {
    return false;
}
bool JitEngine::tryAttachNumeric(Thread&, const Block*) {
    return false;
}
void JitEngine::pollAsync() {}
void JitEngine::prefetchWarpBroadcasts(Runtime&) {}
const CompiledScript* JitEngine::readyScript(
        const Block*, const Blocks*) const {
    return nullptr;
}
void JitEngine::noteInterpBlocks(const void*, uint64_t) {}
bool JitEngine::scriptStats(const void*, ScriptStats*) const { return false; }
uint8_t JitEngine::scanScriptLoop(Blocks&, const Block*, uint32_t*) {
    return 1;
}
bool JitEngine::scanScriptForever(Blocks&, const Block*) { return false; }
const AccessSet* JitEngine::accessFor(const Thread&, Runtime&) {
    return nullptr;
}
bool JitEngine::prepareAotWorker(const CompiledScript&) const {
    return false; // No native AOT worker execution without JIT support.
}
void JitEngine::invalidate() {}
bool JitEngine::ok() const { return false; }
// Mega dispatch / broadcast receivers are LLVM-only. Keep the no-JIT and
// Emscripten builds linkable when the scheduler WIP calls them.
void JitEngine::installMegaDispatch(Runtime&) {}
void JitEngine::installMegaBroadcastReceivers(
    Runtime&, const std::vector<Thread*>&) {}

} // namespace xyo

// 生成コードからのみ呼ばれる C ABI — no-JIT では到達しないが
// 参照が残る箇所（compat 層等）のためにシンボルだけ提供する。
//
// xyo_lt is also used by the scheduler's opt-in
// XYO_JIT_MEGA_FAST_VAR_PAIR_JOIN path. That block is compiled in every
// build, so an interpreter-only build must still resolve the symbol with
// exactly Scratch's comparison semantics. Compiled JIT builds keep using
// the cached fast path in rt.cpp.
extern "C" int32_t xyo_lt(uint64_t a, uint64_t b) {
    xyo::Value va;
    va.bits = a;
    xyo::Value vb;
    vb.bits = b;
    return xyo::cast::compare(va, vb) < 0 ? 1 : 0;
}
extern "C" void xyo_yield(xyo::JitCtx*) {}
// Procedure-coroutine frames exist only in generated JIT code; no-JIT
// builds never create them, but sequencer.cpp references the symbols.
extern "C" void xyo_coro_clear_frames(xyo::JitCtx*) {}
extern "C" void xyo_coro_scan_frames(xyo::JitCtx*, xyo::Gc&) {}
extern "C" xyo::Variable* xyo_jitVar(xyo::JitCtx*, const char*,
                                   const char16_t*, int) {
    return nullptr;
}
extern "C" void xyo_varslot_init(xyo::JitCtx*, uint64_t, const char*,
                                 const char16_t*, int32_t) {}
extern "C" xyo::Variable* xyo_varslot_checked(
    xyo::JitCtx*, uint64_t, const char*, const char16_t*, int32_t) {
    return nullptr;
}
