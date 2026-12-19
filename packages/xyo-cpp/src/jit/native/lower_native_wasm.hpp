// xyo-cpp: xyo dialect (src/mlir の自前 SSA IR) → WebAssembly。
// native x86-64 lowering と同じ frontend/pipeline 入力を、ブラウザの
// transactional HotSpot ABI (f(slots)->status) へ下ろす初期実装。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace xyo::mlir {
class Module;
}

namespace xyo::native {

struct NativeWasmLowered {
    bool ok = false;
    std::vector<uint8_t> bytes;
    // wasm::HotCode と同じ scalar slot メタデータ。writableSlots は
    // 0=read-only / 2=exact tagged write。
    std::vector<std::string> slotIds;
    std::vector<uint8_t> writableSlots;
    bool usesStringHost = false;
    std::string error;
};

/// `entryName` の関数を WASM バイナリへ変換する。
/// 対象は scalar variable、exact host conversion/comparison/string helper、
/// boxed/f64/i32 算術、truthiness/select、if、warp 属性付き repeat、および
/// 最適化後 SSA の loop-carried block argument。非 warp loop、手続き呼出し、
/// list/effect/compat op は未対応で ok=false（呼び出し側が interpreter
/// fallback へ戻す）。
NativeWasmLowered lowerNativeWasm(mlir::Module& source,
                                  const std::string& entryName);

} // namespace xyo::native
