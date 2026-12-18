// xyo-cpp: MLIR 風フロントエンドの入口実装。
//
// 既存の `jitEmitScript` からのフック（**既定で有効**、`XYO_MLIR=0` で
// 無効化）。対応サブセットのスクリプトを
// 「ブロック木 → xyo dialect → pass → LLVM IR」で emit する。
// サブセット外・検証失敗・lowering 失敗では一切 `mod` を変更せず false を
// 返し、既存 codegen がそのまま走る（フォールバックは常に安全側）。
#include "frontend.hpp"

#if defined(XYO_JIT)

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include <llvm/IR/Function.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Transforms/Utils/Cloning.h>

#include "../engine/mega_preset.hpp"
#include "../engine/runtime.hpp"
#include "../core/cast.hpp"
#include "../jit/aot_emit.hpp"
#include "../jit/jit.hpp"
#include "../jit/stackless_coro_lower.hpp"
#include "../core/sstr.hpp"
#include "../model/blocks.hpp"
#include "ir.hpp"
#include "lower_llvm.hpp"
#include "scratch_build.hpp"

namespace xyo::mlir {

// MLIR フロントの共有状態（force/統計/ダンプ/トレース）は
// frontend_analysis.cpp（LLVM 非依存）で定義する。
namespace detail {
extern std::atomic<int> g_force;
extern std::atomic<uint64_t> g_compiled;
extern std::atomic<uint64_t> g_fallback;
extern std::mutex g_dumpMutex;
extern std::string g_lastDump;
bool truthful(const char* s);
void trace(const char* fmt, ...);
} // namespace detail

namespace {
using detail::g_force;
using detail::g_compiled;
using detail::g_fallback;
using detail::g_dumpMutex;
using detail::g_lastDump;
using detail::truthful;
using detail::trace;

std::string scriptLabel(const std::string& topId, const xyo::Block* top) {
    return topId + " (" + (top ? top->opcode : std::string("?")) + ")";
}

} // namespace

// computeIntEligibility/computeNumericTypes は frontend_analysis.cpp
// （LLVM 非依存）で定義。computeIntEligibilityForBackend 等の公開ラッパも
// 同ファイルにある。
void computeIntEligibility(Runtime& runtime, Target* target, Blocks* blocks,
                           Module& m);
void computeNumericTypes(Runtime& runtime, Target* target, Blocks* blocks,
                         Module& m);
bool tryEmitScript(llvm::Module& mod, llvm::LLVMContext& lc,
                   Runtime& runtime, Target* target, Blocks* blocks,
                   const std::string& topBlockId,
                   const std::string& entryName, CompiledScript& out,
                   JitPinned& pinned,
                   std::vector<std::string>& pendingFnNames,
                   std::map<std::string, std::string>& procNameMap,
                   AotEmit* aot) {
    if (!isEnabled()) return false;
    if (!blocks || !target) return false;
    // ブロック数カウント実行（xyo test の assert 等）は既存 codegen が
    // 専用のカウンタを emit するため、ここでは扱わない。
    if (runtime.blockCountEnabled) {
        g_fallback.fetch_add(1, std::memory_order_relaxed);
        trace("skip %s: block counting enabled", topBlockId.c_str());
        return false;
    }
    // Guarded 変数解決（実験）は「使用のたびに owner/世代を検証する」
    // 契約なので、スロットを直接 load するこの経路では扱わない。
    if (const char* guard = std::getenv("XYO_RT_GUARD_NATIVE_VAR_SLOTS");
        guard && guard[0] == '1') {
        g_fallback.fetch_add(1, std::memory_order_relaxed);
        trace("skip %s: guarded native variable slots", topBlockId.c_str());
        return false;
    }
    // stackless coroutine lowering は既存関数の形を前提に書き換えるため、
    // 同時に有効化されているときは既存経路へ譲る。
    if (std::getenv("XYO_JIT_CORO_DIRECT")) {
        g_fallback.fetch_add(1, std::memory_order_relaxed);
        trace("skip %s: XYO_JIT_CORO_DIRECT is set", topBlockId.c_str());
        return false;
    }

    const xyo::Block* top = blocks->getBlock(topBlockId);
    Module m;
    // green flag ハットは実行ごとに全スレッド停止後の単一起動になるため、
    // 同一スクリプト関数の多重実行が無い。入口ガード版の解析が同一関数
    // 内の外書きを許す条件に使う（broadcast/clone 等は多重起動し得る）。
    m.singleSpawn = top && top->opcode == "event_whenflagclicked";
    m.scriptRootId = topBlockId;
    computeIntEligibility(runtime, target, blocks, m);
    const StringPinner pin = [&](const xyo::Value& lit) -> uint64_t {
        // 既存の SStr を pin してポインタ同一性を保つ。非文字列 Value が
        // 渡った場合はビット列をそのまま返す（呼出し側が文字列のみ渡す
        // 前提だが、防御としてそのまま返しておく）。
        if (lit.isString()) {
            SStr* s = lit.asStrPtr();
            if (s) {
                pinned.strings.push_back(s);
                return lit.bits;
            }
            return lit.bits; // kEmptyStr はポインタ不要のシングルトン
        }
        return lit.bits;
    };
    // スタックレス・コルーチン化の候補なら、backend の stackless::lower が
    // 受理できる IR 形状で emit する（legacy codegen の
    // stacklessNormalLoop と同じ判断）。判定は backend と同じ条件に揃える。
    static const bool blockCounting = [] {
        const char* e = std::getenv("XYO_BLOCK_COUNT");
        return e && e[0] == '1';
    }();
    const bool coroCandidate =
        top && !blockCounting && !std::getenv("XYO_JIT_CALLFRAME") &&
        !std::getenv("XYO_PROF") &&
        (stackless::eligible(*blocks, *top) ||
         stackless::generalCandidate(*blocks, *top));
    BuildOptions buildOpts;
    buildOpts.coroMode = coroCandidate;
    buildOpts.target = target;
    std::map<std::string, std::string> procNames;
    const BuildOutcome built = buildScriptFromBlocks(
        m, *blocks, topBlockId, entryName, pin, &procNames, &buildOpts);
    if (!built.ok) {
        g_fallback.fetch_add(1, std::memory_order_relaxed);
        trace("fallback %s: %s", scriptLabel(topBlockId, top).c_str(),
              built.reason.c_str());
        return false;
    }

    // 型推論は IR 構築後に行い、list.ptr に印を付ける（lowering 用）。
    computeNumericTypes(runtime, target, blocks, m);
    std::vector<Diagnostic> errors;
    if (!verify(m, &errors)) {
        g_fallback.fetch_add(1, std::memory_order_relaxed);
        trace("fallback %s: verifier failed (%s)", topBlockId.c_str(),
              errors.empty() ? "?" : errors.front().message.c_str());
        return false;
    }
    PassStats stats;
    runStandardPipeline(m, &stats);
    if (!verify(m, &errors)) {
        g_fallback.fetch_add(1, std::memory_order_relaxed);
        trace("fallback %s: verifier failed after passes (%s)",
              topBlockId.c_str(),
              errors.empty() ? "?" : errors.front().message.c_str());
        if (getenv("XYO_MLIR_INTDBG")) {
            for (auto& e : errors)
                std::fprintf(stderr, "[mlir-int-verify] %s\n", e.message.c_str());
            std::fprintf(stderr, "%s\n", m.print().c_str());
        }
        return false;
    }

    // pass がコンパイル時に作った文字列は JIT が使うので GC から守る。
    for (SStr* s : m.pinnedStrings) pinned.strings.push_back(s);

    const std::string text = m.print();
    if (const char* dump = std::getenv("XYO_MLIR_DUMP"); truthful(dump)) {
        std::lock_guard<std::mutex> lock(g_dumpMutex);
        g_lastDump = text;
        if (std::strcmp(dump, "1") != 0 && std::strcmp(dump, "on") != 0) {
            if (std::FILE* f = std::fopen(dump, "a")) {
                std::fputs(text.c_str(), f);
                std::fputc('\n', f);
                std::fclose(f);
            }
        } else {
            std::fputs(text.c_str(), stderr);
            std::fputc('\n', stderr);
        }
    }

    const LoweredFunction lowered =
        lowerToLLVM(m, mod, lc, entryName, coroCandidate, aot);
    if (!lowered.ok || !lowered.fn || !lowered.error.empty()) {
        g_fallback.fetch_add(1, std::memory_order_relaxed);
        trace("fallback %s: lowering failed (%s)", topBlockId.c_str(),
              lowered.error.c_str());
        return false;
    }
    if (const char* llvmDump = std::getenv("XYO_MLIR_LLVM"); llvmDump) {
        // "1" でモジュール全体、それ以外は関数名の部分一致フィルタ。
        if (llvmDump[0] == '1' && llvmDump[1] == '\0') {
            mod.print(llvm::errs(), nullptr);
        } else if (llvmDump[0] != '\0') {
            const std::string want(llvmDump);
            for (llvm::Function& f : mod)
                if (f.getName().contains(want)) f.print(llvm::errs());
        }
    }
    // 生成した IR が壊れていたら関数ごと取り下げる（モジュールには
    // 触れていないので、既存 codegen が同じ名前で作り直せる）。
    // 手続き関数も検査する — entry だけだと callee 側の不正 IR
    // （typed な icmp/to_num(double) 等）が残り、JIT の O2 パイプライン
    // （IPSCCP 等）内でクラッシュした実績がある。
    {
        std::vector<llvm::Function*> toCheck{lowered.fn};
        for (const auto& [vkey, fname] : procNames)
            if (llvm::Function* f = mod.getFunction(fname))
                toCheck.push_back(f);
        std::string verifyError;
        llvm::Function* bad = nullptr;
        {
            llvm::raw_string_ostream os(verifyError);
            for (llvm::Function* f : toCheck)
                if (llvm::verifyFunction(*f, &os)) { bad = f; break; }
        }
        if (bad) {
            if (std::getenv("XYO_MLIR_LLVM_ERR"))
                bad->print(llvm::errs());
            // 名前は erase の前に控える — eraseFromParent() 後は
            // llvm::Value::getName() が解放済みメモリを読む。
            const std::string badName = bad->getName().str();
            for (llvm::Function* f : toCheck)
                if (f->getParent()) f->eraseFromParent();
            g_fallback.fetch_add(1, std::memory_order_relaxed);
            trace("fallback %s: invalid LLVM function %s (%s)",
                  topBlockId.c_str(), badName.c_str(),
                  verifyError.c_str());
            return false;
        }
    }

    // legacy codegen の inlineSmallProcCalls と同じ小手続きインライン。
    // LLVM のコストモデルは複数呼出しラッパ proc（sha256 の p3..p6 →
    // p9/p10/p11 の 2 段呼出し）を残すので、しきい値内は強制展開する。
    // コルーチン化された再帰グラフは呼出し形状が意味論なので触らない。
    if (!coroCandidate) {
        static const bool inlineProcs = [] {
            const char* e = std::getenv("XYO_MLIR_NOINLINE");
            return !(e && e[0] == '1');
        }();
        if (inlineProcs) {
            unsigned maxInsts = 220;
            if (const char* lim = std::getenv("XYO_JIT_INLINE_LIMIT"))
                maxInsts = unsigned(std::strtoul(lim, nullptr, 10));
            std::unordered_set<llvm::Function*> owned{lowered.fn};
            for (const auto& [vkey, fname] : procNames)
                if (llvm::Function* f = mod.getFunction(fname))
                    owned.insert(f);
            llvm::InlineFunctionInfo ifi;
            for (int iter = 0; iter < 8 && maxInsts; ++iter) {
                bool changed = false;
                std::vector<llvm::CallBase*> sites;
                for (llvm::Function* f : owned) {
                    if (!f || f->empty()) continue;
                    for (llvm::BasicBlock& bb : *f)
                        for (llvm::Instruction& ins : bb)
                            if (auto* cb =
                                    llvm::dyn_cast<llvm::CallBase>(&ins))
                                if (llvm::Function* cg =
                                        cb->getCalledFunction())
                                    if (cg != f && owned.count(cg))
                                        sites.push_back(cb);
                }
                for (llvm::CallBase* cb : sites) {
                    llvm::Function* cg = cb->getCalledFunction();
                    if (!cg || cg->empty()) continue;
                    unsigned n = 0;
                    for (llvm::BasicBlock& bb : *cg)
                        n += unsigned(bb.size());
                    if (n > maxInsts) continue;
                    if (llvm::InlineResult ir =
                            llvm::InlineFunction(*cb, ifi);
                        ir.isSuccess())
                        changed = true;
                }
                if (!changed) break;
            }
        }
    }

    pendingFnNames.push_back(entryName);
    // 手続き関数は backend がシンボル解決して CompiledScript::procedures に
    // 束縛する（vkey は既存 codegen と同じ proccode + "|w"/"|n"）。
    for (const auto& [vkey, fname] : procNames) {
        procNameMap[vkey] = fname;
        pendingFnNames.push_back(fname);
    }
    out.entry = nullptr;  // JIT アドレス解決後に埋める（既存経路と同じ）
    // compat/clone 系ヘルパを emit した場合は既存 codegen と同じく
    // caller スレッド affinity を要求する（worker で走らせない）。
    out.mainThread = lowered.mainThread;
    out.mayYield = lowered.mayYield;
    // 予算 watchdog だけで譲る（warp ループのみ）なら、legacy と同じく
    // 「協調的 yield のみ」として同期バッチに参加できる。
    static const bool coopOn = [] {
        const char* e = std::getenv("XYO_MLIR_NOCOOP");
        return !(e && e[0] == '1');
    }();
    out.cooperativeOnly = coopOn && lowered.mayYield &&
                          !lowered.voluntaryYield;
    out.lazy = false;
    out.shortSync = false;
    out.mlirFrontend = true;
    g_compiled.fetch_add(1, std::memory_order_relaxed);
    trace("emit %s: ops=%zu promoted=%llu loops=%llu yield=%d coop=%d guard=%llu int=%llu cse=%llu",
          scriptLabel(topBlockId, top).c_str(), m.opCount(),
          static_cast<unsigned long long>(stats.promotedVars),
          static_cast<unsigned long long>(stats.promotedLoops),
          int(lowered.mayYield), int(out.cooperativeOnly),
          static_cast<unsigned long long>(stats.guardedLoops),
          static_cast<unsigned long long>(stats.intLoops),
          static_cast<unsigned long long>(stats.cse));
    return true;
}

} // namespace xyo::mlir

#endif // XYO_JIT
