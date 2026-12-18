// xyo-cpp: wasm JIT のホストブリッジ（Phase C）。
//
// ランタイム（wasm）が生成した wasm モジュールを JS 側で instantiate し、
// その entry を呼ぶための橋。実装は src/wasm/host_bridge.cpp（EM_JS）。
// ネイティブビルドでは未対応（instantiate は -1 を返す）。
#pragma once

#include <cstdint>
#include <vector>

namespace xyo::wasm {

/// 生成した wasm バイト列を JS で instantiate し、ハンドルを返す。
/// imports は env.memory（ランタイムの線形メモリ）と env.h（ヘルパ
/// ディスパッチャ）。失敗時は -1。
// A synchronous host optimizer may rewrite the module before instantiation.
// Build-time capture only: retain emitted bytes until the exporter serializes
// a HotCode tree. Normal execution does not retain an extra binary copy.
void beginAotCapture();
void endAotCapture();
const std::vector<uint8_t>& aotCapturedBytes(int handle);
bool hasHostOptimizer();
int instantiate(const void* bytes, int len, bool optimizeWithHost = false);

/// 生成モジュールの entry `f(ctxPtr)` を呼ぶ。handle が無効なら何もしない。
int invoke(int handle, int ctxPtr);
// Execute a shared CFG function f(slotsPtr, framePtr) -> i64 status.
// Returns UINT64_MAX on a JS trap/invalid handle, never a valid status.
uint64_t invokeNumeric(int handle, int slotsPtr, int framePtr);
void release(int handle);

} // namespace xyo::wasm

/// ブリッジとエンコーダの自己テスト。EMSCRIPTEN でのみ実処理を行い、
/// ネイティブでは 0 を返す（ビルド・テストの互換のため）。
extern "C" int xyo_wasm_selftest();
