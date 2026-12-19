// xyo-cpp: xyo dialect (src/mlir 自前 SSA IR) → x86-64 機械語の直接 lowering。
// LLVM 非依存。正しさ優先: SSA 値はすべてスタックスロット住み、
// 計算は rax/rcx/rdx と xmm0/xmm1 をスクラッチとして使う。
#pragma once

#include <cstdint>
#include <string>

#include "exec_mem.hpp"
#include "aot_emit.hpp"

namespace xyo::mlir {
class Module;
struct Block;
struct Op;
struct Region;
struct Value;
struct Type;
} // namespace xyo::mlir

namespace xyo::native {

struct NativeLowered {
    bool ok = false;
    void* entry = nullptr;   // void (JitCtx*)
    bool mayYield = false;
    /// 意味論的 yield（協調的 warp 予算点ではない）が存在するか。
    bool voluntaryYield = false;
    /// Native stackless coroutine (entry function eligible): entry is the
    /// first activation and resume entry; these wrappers implement the
    /// CompiledScript coroutine contract (void (*)(void*) handle).
    bool coro = false;
    void* coroResume = nullptr;
    void* coroDone = nullptr;
    void* coroDestroy = nullptr;
    std::string error;
    /// 生成コードが参照する文字列リソース（id は NUL 終端 UTF-8、
    /// name は NUL 終端 UTF-16）。entry 実行時まで生存させる必要がある。
    std::vector<std::string> ids;
    std::vector<std::u16string> names;
};

/// `source` の関数 `entryName`（void(JitCtx*) 形）だけを機械語化する。
/// 手続き（xyo.call）や未対応 op を含む場合は ok=false で返す。
/// 生成コードは `mem` 内に置かれる（呼出し側が所有・finalize する）。
/// aotBuild/aotOut が非 null のとき AOT モード: 生コードと relocation
/// 記録を aotOut へ出し、ExecMem へのコピーは行わない。
NativeLowered lowerNative(mlir::Module& source, const std::string& entryName,
                          ExecMem& mem, AotBuild* aotBuild = nullptr,
                          AotScriptOut* aotOut = nullptr,
                          uint32_t aotTargetIndex = 0);

} // namespace xyo::native
