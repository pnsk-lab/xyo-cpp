// xyo-cpp: native lowering — yield 制御（loop/warp yield・stop・wait 系）.
// lower_native.cpp からの機械的分割（意味論は変更しない）。
#include <cstdlib>
#include "lower_native_internal.hpp"
#include "native_coro.hpp"

namespace xyo::native {

// ---------------- yield 系 ----------------

namespace {

// GC soft budget（RT-001 実験、既定 off）が構成されているか。
// rt.cpp の nativeGcSoftBudgetBytes と同じ env 判定 — opaque なランタイム
// 状態（bytesAllocated）を伴うため、構成時は due 検査をインライン化せず
// xyo_warp_yield_due へ丸ごと任せる（budget の見落としは絶対に起こさない）。
bool gcSoftBudgetConfigured() {
    static const bool on = [] {
        const char* roots = std::getenv("XYO_RT_REQUIRE_GENERATED_SSA_ROOTS");
        const char* text = std::getenv("XYO_RT_GC_SOFT_BUDGET_MB");
        if (!roots || roots[0] != '1' || !text || !*text) return false;
        char* end = nullptr;
        const unsigned long long parsed = std::strtoull(text, &end, 10);
        return end && !*end && parsed >= 1 && parsed <= 1024;
    }();
    return on;
}

// lower_llvm.cpp emitWarpDueCheck と同じ共有時計インライン化を使うか
// （XYO_JIT_WARP_CLOCK=0 で無効。既定有効）。
bool sharedWarpClockEnabled() {
    static const bool on = [] {
        const char* env = std::getenv("XYO_JIT_WARP_CLOCK");
        return !env || env[0] != '0';
    }();
    return on;
}

} // namespace

// warp 中の due 検査（呼出し側で isWarp!=0 は確認済み）を emit する。
// 期限超過なら handBB、そうでなければ noHand へ分岐する。
// lower_llvm.cpp:2285-2358 emitWarpDueCheck の移植:
//   sampledWarpClockUs / sampledWarpDeadlineUs（watchdog スレッドが
//   1ms ごとに書く共有時計、sequencer.cpp:4126-4145 で配線）を
//   atomic 2 ロード + i64 符号付き比較で機械語にインライン emit し、
//   ポインタが null（watchdog 未配線）なら xyo_warp_yield_due へ退く。
// x86-64 では整列 64bit ロードが自然に atomic なので monotonic ロードは
// 通常ロードのまま（LLVM の Monotonic も x86 では同じ命令に下りる）。
// GC soft budget が構成されているときはインライン検査では GC を見られ
// ないため、常に opaque ヘルパ経路を使う（その構成は実験用で既定 off）。
void emitWarpDueCheckNative(Lowerer& l, Emitter::Label handBB,
                            Emitter::Label noHand) {
    Emitter& e = l.e();
    const bool useInline =
        sharedWarpClockEnabled() && !gcSoftBudgetConfigured();
    if (!useInline) {
        e.movRR(Reg::rdi, Reg::rbx);
        l.callSym((void*)&xyo_warp_yield_due);
        e.movsxd(Reg::rax, Reg::rax);
        e.testRR(Reg::rax, Reg::rax);
        e.jcc(Cond::ne, handBB);
        e.jmp(noHand);
        return;
    }
    Emitter::Label sampled = e.newLabel();
    Emitter::Label fallback = e.newLabel();
    e.movMR(Reg::rax, Reg::rbx,
            static_cast<int32_t>(offsetof(JitCtx, sampledWarpClockUs)));
    e.testRR(Reg::rax, Reg::rax);
    e.jcc(Cond::ne, sampled);
    // fallback: watchdog 未配線のときだけ opaque ヘルパへ。
    e.bind(fallback);
    e.movRR(Reg::rdi, Reg::rbx);
    l.callSym((void*)&xyo_warp_yield_due);
    e.movsxd(Reg::rax, Reg::rax);
    e.testRR(Reg::rax, Reg::rax);
    e.jcc(Cond::ne, handBB);
    e.jmp(noHand);
    // sampled: rcx = *clockPtr、rdx = *deadlinePtr（配線は対で行われる
    // 前提 — LLVM 版と同じ）。clock > deadline（符号付き）なら期限切れ。
    e.bind(sampled);
    e.movMR(Reg::rcx, Reg::rax, 0);
    e.movMR(Reg::rdx, Reg::rbx,
            static_cast<int32_t>(offsetof(JitCtx, sampledWarpDeadlineUs)));
    e.movMR(Reg::rdx, Reg::rdx, 0);
    e.cmpRR(Reg::rcx, Reg::rdx);
    e.jcc(Cond::g, handBB);
    e.jmp(noHand);
}


void Lowerer::emitCoroSuspend(Emitter::Label resume) {
    // この関数の own handle は frame の self slot に保持する。entry は
    // 初回先頭で確保済み。手続きフレームは初回 suspend まで遅延確保する
    // （suspend しない呼出しは handle も heap 確保も不要）。
    e().movMR(Reg::rax, Reg::rbp, coroSelfSlot);
    if (!coroIsEntry) {
        Emitter::Label haveHandle = e().newLabel();
        e().testRR(Reg::rax, Reg::rax);
        e().jcc(Cond::ne, haveHandle);
        // lazy create (child frame): rdi=ctx, rsi=total, rdx=frame, rcx=0
        e().movRR(Reg::rdi, Reg::rbx);
        e().movImm32signext(
            Reg::rsi,
            static_cast<int32_t>(NativeCoroFrame::totalBytes(coroFrameBytes)));
        e().movImm32signext(Reg::rdx,
                            static_cast<int32_t>(coroFrameBytes));
        e().movImm32signext(Reg::rcx, 0);
        callSym((void*)&xyo_native_coro_create);
        Emitter::Label made = e().newLabel();
        e().testRR(Reg::rax, Reg::rax);
        e().jcc(Cond::ne, made);
        // OOM: mark stopped and return through the normal epilogue so the
        // caller's stopped check stops the script instead of using garbage.
        e().movImm32signext(Reg::rcx, 1);
        e().movRM32(Reg::rbx,
                    static_cast<int32_t>(offsetof(JitCtx, stopped)),
                    Reg::rcx);
        e().jmp(ret());
        e().bind(made);
        e().movRM(Reg::rbp, coroSelfSlot, Reg::rax);
        e().bind(haveHandle);
    }
    // resume 先（この suspend 列の直後に bind されるラベル）を RIP 相対で保存。
    e().leaLabel(Reg::rcx, resume);
    e().movRM(Reg::rax,
              static_cast<int32_t>(NativeCoroFrame::kResumeOff), Reg::rcx);
    // 実効レジスタ（callee-saved）を保存。使うものだけ。
    if (coroHasRegions) {
        e().movRM(Reg::rax, static_cast<int32_t>(NativeCoroFrame::kR12Off),
                  Reg::r12);
        e().movRM(Reg::rax, static_cast<int32_t>(NativeCoroFrame::kR13Off),
                  Reg::r13);
        e().movRM(Reg::rax, static_cast<int32_t>(NativeCoroFrame::kR14Off),
                  Reg::r14);
    }
    if (coroUsesR15)
        e().movRM(Reg::rax, static_cast<int32_t>(NativeCoroFrame::kR15Off),
                  Reg::r15);
    // 局所フレーム [rsp, rsp + frameBytes) を handle の frame 領域へ複写。
    // スロットは rbp 相対だが frame 先頭（rsp）からの相対位置は不変なので、
    // 再開時の新しいスタックフレームへ同じバイト列を戻せばよい。
    e().lea(Reg::rdi, Reg::rax,
            static_cast<int32_t>(NativeCoroFrame::kFrameOff));
    e().movRR(Reg::rsi, Reg::rsp);
    e().movImm32signext(Reg::rcx,
                        static_cast<int32_t>(coroFrameBytes / 8));
    e().repMovsq();
    // 呼出し元（親の call サイトまたは scheduler）へ、どの handle が
    // suspend したかを伝える。rax は repMovsq で壊れない。
    e().movRM(Reg::rbx,
              static_cast<int32_t>(offsetof(JitCtx, nativeCoroSuspended)),
              Reg::rax);
    // 再開後は caller-saved の GPR/XMM が未定義（slot と callee-saved は
    // 復元済み）。Emitter のシンボリックタグを破棄しないと直後の
    // xaReloadAll() やスロット再読込が「既にレジスタにある」と誤認して
    // 省略され、再開直後に陳腐化したレジスタを読む。
    e().clobberCoroResume();
    // done を立てない epilogue で呼出し元へ戻る。
    e().jmp(coroSuspendRet);
}

void Lowerer::emitLoopYield(mlir::Op& op) {
    mayYield = true;
    // warp 属性は「静的に warp 手続き内で生成された」ことだけを表す。
    // 非 warp 手続きも warp 文脈から呼ばれれば実行時 isWarp=1 で走る
    // （warpMode は継承。LLVM lowering / legacy codegen も実行時 isWarp で
    //  分岐する）。静的な attr だけで毎反復 yield に固定してはいけない。
    if (op.attrInt("warp") == 0) voluntaryYield = true;
    // チャンク展開の 63 コピーでは検査もカウンタ更新もしない
    // （最終コピーが +64 で一度だけ検査する。位相不変）。
    if (warpChunkSuppress) return;
    // warp: 64 反復ごとにだけ検査する。非 warp ループも実行時 isWarp が
    // 0 なら毎反復 yield（xyo_loop_yield / legacy と同じ）、isWarp!=0 なら
    // warp 文脈なので 64 反復に 1 回の due 検査だけにする。
    e().addImm(Reg::r15, warpChunkStep);
    Emitter::Label handBB = e().newLabel();
    Emitter::Label done = e().newLabel();
    // warp 手続き定義（warpFn）のループは prologue で isWarp=1 にするため
    // 実行時も必ず 1。それ以外の関数（entry / 非 warp 手続き）は実行時
    // isWarp で非 warp 毎反復 yield と warp due 検査を分ける。
    if (!warpFn || op.attrInt("warp") == 0) {
        e().movMR32(Reg::rax, Reg::rbx,
                    static_cast<int32_t>(offsetof(JitCtx, isWarp)));
        e().testRR(Reg::rax, Reg::rax);
        e().jcc(Cond::e, handBB);
    }
    e().testImm(Reg::r15, 63);
    e().jcc(Cond::ne, done);
    emitWarpDueCheckNative(*this, handBB, done);
    e().bind(handBB);
    if (coroFn) {
        // stackless coroutine: Fiber 切替の代わりにフレームを heap へ
        // スナップショットして scheduler へ return する。再開時はここから。
        Emitter::Label resume = e().newLabel();
        emitCoroSuspend(resume);
        e().bind(resume);
        // call をまたいだ直後と同じ状態に戻す（xmm 割付の再ロード）。
        xaReloadAll();
    } else {
        e().movRR(Reg::rdi, Reg::rbx);
        callSym((void*)&xyo_yield);
    }
    if (!funcListHdr.empty()) reloadFuncListHdr();
    e().bind(done);
}

void Lowerer::emitWarpYield(mlir::Op& op) {
    // 意味: 昇格した変数群を実メモリへ spill し、64 回に 1 回の検査で
    // 本当に譲るときだけ spill→xyo_yield→reload する。譲らない経路では
    // 結果 = オペランドそのまま（pass-through）。
    const std::string vars(op.attrStr("vars"));
    std::vector<std::pair<std::string, std::string>> namePairs;
    size_t pos = 0;
    while (!vars.empty()) {
        const size_t end = vars.find('\x1e', pos);
        const std::string entry =
            vars.substr(pos, end == std::string::npos ? std::string::npos
                                                      : end - pos);
        const size_t sep = entry.find('\x1f');
        if (sep == std::string::npos) {
            failOp(op, "malformed vars");
            return;
        }
        namePairs.emplace_back(entry.substr(0, sep), entry.substr(sep + 1));
        if (end == std::string::npos) break;
        pos = end + 1;
    }
    mayYield = true;
    // wmask: ループ内で実際に書き込む変数だけを handoff 時に spill する。
    // 読取専用で運搬している変数を古い値で書き戻すと、yield 中に他スクリプトが
    // 更新した値を潰してしまう（LLVM lowering と同じ契約）。
    std::vector<char> writeMask(namePairs.size(), 1);
    if (op.hasAttr("wmask")) {
        const std::string wm(op.attrStr("wmask"));
        for (size_t i = 0; i < wm.size() && i < writeMask.size(); ++i)
            writeMask[i] = wm[i] == '1';
    }
    std::string kinds(op.attrStr("kinds"));
    std::vector<char> kind(namePairs.size(), 'b');
    bool kindsOk = kinds.size() == namePairs.size();
    for (size_t i = 0; kindsOk && i < namePairs.size(); ++i) {
        if (kinds[i] != 'i' && kinds[i] != 'd' && kinds[i] != 'b')
            kindsOk = false;
        else
            kind[i] = kinds[i];
    }
    if (!kindsOk) {
        bool allInt = namePairs.size() == op.operands.size() &&
                      !op.operands.empty();
        for (const mlir::Value& v : op.operands)
            if (v.type != mlir::Type::i32() && v.type != mlir::Type::i64()) allInt = false;
        const bool dOnlyLegacy =
            !allInt && namePairs.size() == op.operands.size();
        for (size_t i = 0; i < namePairs.size(); ++i)
            kind[i] = allInt ? 'i' : (dOnlyLegacy ? 'd' : 'b');
    }
    size_t oi = 0;
    std::vector<uint32_t> varSlotIdx(namePairs.size(), 0);
    bool arityBad = false;
    for (size_t i = 0; i < namePairs.size(); ++i) {
        varSlotIdx[i] =
            slotFor(namePairs[i].first, namePairs[i].second, false);
        const size_t need = kind[i] == 'b' ? 2 : 1;
        if (oi + need > op.operands.size()) arityBad = true;
        oi += need;
    }
    if (arityBad || oi != op.operands.size()) {
        failOp(op, "kinds mismatch");
        return;
    }
    // pass-through 意味論: 結果 SSA は operand と同じ値になる（ハンドオフ
    // 時のみ reload で上書き）。結果と operand でスロットを共有させると
    // noHand 経路のコピーが消える（handoff は共有スロットへ reload を
    // 書き、operand はその時点で死んでいる）。スロットが正でない operand
    // （pin/LSA/ga は reg が正）や LSA 割付された結果は対象外。
    if (op.resultTypes.size() == op.operands.size()) {
        for (size_t i = 0; i < op.operands.size(); ++i) {
            const mlir::Value& src = op.operands[i];
            const mlir::Value& dst = op.result(static_cast<uint32_t>(i));
            if (!src.valid() || !dst.valid()) continue;
            if (!slotWritableValue(src)) continue;
            bool la = false;
            lsaXmmOf(dst, &la);
            if (la) continue;
            bool lg = false;
            lsaGprOf(dst, &lg);
            if (lg) continue;
            slots[keyOf(dst)] = slotOf(src);
        }
    }
    // pass-through 共有スロットの結果のうち、operand と結果が同じ xa
    // レジスタに割付済みなら、slot write-through で xa は常に正しい。
    // done 後の xaReloadResults で同じ slot を再ロードするのを省く。
    std::set<Key> skipXaReload;
    if (op.resultTypes.size() == op.operands.size()) {
        for (size_t i = 0; i < op.operands.size(); ++i) {
            const mlir::Value& src = op.operands[i];
            const mlir::Value& dst = op.result(static_cast<uint32_t>(i));
            if (!src.valid() || !dst.valid()) continue;
            bool dx = false, sx = false;
            Xmm dr = xaRegOf(dst, &dx);
            Xmm sr = xaRegOf(src, &sx);
            if (dx && sx && dr == sr &&
                slotOf(dst) == slotOf(src))
                skipXaReload.insert(keyOf(dst));
        }
    }
    // チャンク展開の 63 コピー: 検査・spill/reload を emit せず、純粋な
    // pass-through にする（noHand 経路と同じコピー。カウンタは最終
    // コピーが +64 で進めるので位相不変）。warp 中は検査タイミングが
    // ずれるだけで観測動作は変わらない。
    if (warpChunkSuppress) {
        std::vector<CopyItem> items;
        const size_t n = op.resultTypes.size() < op.operands.size()
                             ? op.resultTypes.size()
                             : op.operands.size();
        for (size_t i = 0; i < n; ++i)
            items.push_back({slotOf(op.operands[i]),
                             slotOf(op.result(static_cast<uint32_t>(i)))});
        edgeCopy(items);
        xaReloadResults(op, &skipXaReload);
        return;
    }
    // 64 反復ごとの検査。
    e().addImm(Reg::r15, warpChunkStep);
    e().testImm(Reg::r15, 63);
    Emitter::Label dueBB = e().newLabel();
    Emitter::Label noHand = e().newLabel();
    Emitter::Label handBB = e().newLabel();
    Emitter::Label done = e().newLabel();
    // hot path（63/64）は 1 分岐で noHand へ（余分な jmp を踏ませない）。
    e().jcc(Cond::ne, noHand);
    // due: isWarp==0 なら必ずハンドオフ、warp なら due 判定
    // （共有時計のインライン読み、null なら xyo_warp_yield_due へ退く）。
    e().bind(dueBB);
    e().movMR32(Reg::rax, Reg::rbx,
                static_cast<int32_t>(offsetof(JitCtx, isWarp)));
    e().testRR(Reg::rax, Reg::rax);
    e().jcc(Cond::e, handBB);
    emitWarpDueCheckNative(*this, handBB, noHand);
    // ---- ハンドオフ: spill → yield → reload ----
    e().bind(handBB);
    oi = 0;
    for (size_t i = 0; i < namePairs.size(); ++i) {
        if (!writeMask[i]) {
            oi += kind[i] == 'b' ? 2 : 1;
            continue;
        }
        loadVarPtr(varSlotIdx[i], Reg::r8);
        if (kind[i] == 'i') {
            const mlir::Value& v = op.operands[oi++];
            loadIntNorm(v, Reg::rax);
            e().cvtsi2sd(Xmm::xmm0, Reg::rax);
            e().movqFromXmm(Reg::rax, Xmm::xmm0);
        } else if (kind[i] == 'd') {
            ldD(op.operands[oi++], Xmm::xmm0);
            boxXmm0ToRax();
        } else {
            ldI(op.operands[oi++], Reg::rax);
            ++oi; // f64 影は spill では使わない（bits が正）
        }
        e().movRM(Reg::r8, static_cast<int32_t>(offsetof(Variable, value)),
                  Reg::rax);
    }
    if (coroFn) {
        Emitter::Label resume = e().newLabel();
        emitCoroSuspend(resume);
        e().bind(resume);
        xaReloadAll();
    } else {
        e().movRR(Reg::rdi, Reg::rbx);
        callSym((void*)&xyo_yield);
    }
    if (!funcListHdr.empty()) reloadFuncListHdr();
    // reload → 結果スロットへ。call をまたぐ値はすべてスロット経由。
    size_t ri = 0;
    for (size_t i = 0; i < namePairs.size(); ++i) {
        loadVarPtr(varSlotIdx[i], Reg::r8);
        e().movMR(Reg::rax, Reg::r8,
                  static_cast<int32_t>(offsetof(Variable, value)));
        const int32_t bitsTmp = allocSlot();
        e().movRM(Reg::rbp, bitsTmp, Reg::rax); // reloaded bits を退避
        if (kind[i] == 'i') {
            const mlir::Value& out = op.result(ri++);
            // fast path: 素の double（符号付きで kNan 未満）なら直接 cvtt。
            e().movImm64(Reg::rcx, kNumBitsLimit);
            e().cmpRR(Reg::rax, Reg::rcx);
            Emitter::Label slow = e().newLabel();
            Emitter::Label conv = e().newLabel();
            e().jcc(Cond::ge, slow);
            e().movqToXmm(Xmm::xmm0, Reg::rax);
            e().jmp(conv);
            e().bind(slow);
            e().movMR(Reg::rdi, Reg::rbp, bitsTmp);
            callSym((void*)&xyo_to_num); // xmm0 = toNumber(bits)
            e().bind(conv);
            if (out.type == mlir::Type::i32()) {
                e().cvttsd2si32(Reg::rax, Xmm::xmm0);
                e().movsxd(Reg::rax, Reg::rax);
            } else {
                e().cvttsd2si(Reg::rax, Xmm::xmm0);
            }
            stI(out, Reg::rax);
            continue;
        }
        // 'd' / 'b' は to_num で reload する。
        e().movMR(Reg::rdi, Reg::rbp, bitsTmp);
        callSym((void*)&xyo_to_num);
        if (kind[i] == 'b') {
            const mlir::Value& outBits = op.result(ri++);
            const mlir::Value& outD = op.result(ri++);
            stD(outD, Xmm::xmm0);
            e().movMR(Reg::rax, Reg::rbp, bitsTmp);
            stI(outBits, Reg::rax);
        } else {
            const mlir::Value& outD = op.result(ri++);
            stD(outD, Xmm::xmm0);
        }
    }
    e().jmp(done);
    // ---- 非ハンドオフ: pass-through ----
    e().bind(noHand);
    {
        std::vector<CopyItem> items;
        const size_t n = op.resultTypes.size() < op.operands.size()
                             ? op.resultTypes.size()
                             : op.operands.size();
        for (size_t i = 0; i < n; ++i)
            items.push_back({slotOf(op.operands[i]),
                             slotOf(op.result(static_cast<uint32_t>(i)))});
        edgeCopy(items);
    }
    e().jmp(done);
    e().bind(done);
    // pass-through コピーはメモリ直書き（f64 影もスロットへ書かれる）。
    xaReloadResults(op, &skipXaReload);
}

void Lowerer::emitStop(mlir::Op& op) {
    const std::string kind(op.attrStr("kind"));
    if (kind == "all" || kind == "script") {
        e().movRR(Reg::rdi, Reg::rbx);
        callSym(kind == "all" ? (void*)&xyo_stop_all_begin
                              : (void*)&xyo_stop_script_begin);
        e().jmp(ret());
        return;
    }
    if (kind == "clone") {
        mayYield = true;
        voluntaryYield = true;
        e().movRR(Reg::rdi, Reg::rbx);
        callSym((void*)&xyo_ctl_deleteclone_begin);
        if (!funcListHdr.empty()) reloadFuncListHdr();
        e().movsxd(Reg::rax, Reg::rax);
        e().testRR(Reg::rax, Reg::rax);
        Emitter::Label cont = e().newLabel();
        e().jcc(Cond::e, cont);
        e().jmp(ret());
        e().bind(cont);
        return;
    }
    failOp(op, "unknown stop kind");
}

// ---------------- wait_until / broadcast and wait ----------------


void Lowerer::emitWaitUntil(mlir::Op& op) {
    if (op.regions.size() != 1 || !op.region(0)->entry()) {
        failOp(op, "malformed xyo.wait_until");
        return;
    }
    mayYield = true;
    voluntaryYield = true;
    mlir::Block* condBlk = op.region(0)->entry();
    mlir::Op* term = condBlk->lastOp();
    if (!term || term->name != "xyo.condition" || term->operands.empty()) {
        failOp(op, "xyo.wait_until must end with xyo.condition");
        return;
    }
    // begin は無く、条件を評価して false の間 yield し続けるだけ
    // （LLVM lowering の非 event 経路と同じ形）。
    Emitter::Label head = e().newLabel();
    Emitter::Label done = e().newLabel();
    e().bind(head);
    lowerBlock(*condBlk);
    if (!error.empty()) return;
    loadBool(term->operands[0]);
    e().testRR(Reg::rax, Reg::rax);
    e().jcc(Cond::ne, done);
    // xyo_wait_should_yield が非 0 のときだけ実際に譲る。
    e().movRR(Reg::rdi, Reg::rbx);
    callSym((void*)&xyo_wait_should_yield);
    e().movsxd(Reg::rax, Reg::rax);
    e().testRR(Reg::rax, Reg::rax);
    Emitter::Label skip = e().newLabel();
    e().jcc(Cond::e, skip);
    if (coroFn) {
        Emitter::Label resume = e().newLabel();
        emitCoroSuspend(resume);
        e().bind(resume);
        xaReloadAll();
    } else {
        e().movRR(Reg::rdi, Reg::rbx);
        callSym((void*)&xyo_yield);
    }
    if (!funcListHdr.empty()) reloadFuncListHdr();
    e().bind(skip);
    e().jmp(head);
    e().bind(done);
}

void Lowerer::emitBcastWait(mlir::Op& op) {
    if (op.operands.size() != 1) {
        failOp(op, "xyo.bcastwait needs 1 operand");
        return;
    }
    mayYield = true;
    voluntaryYield = true;
    ldI(op.operands[0], Reg::rsi);
    e().movRR(Reg::rdi, Reg::rbx);
    callSym((void*)&xyo_bcastwait_begin_v);
    if (!funcListHdr.empty()) reloadFuncListHdr();
    // step: 0 = 完了、1 = yield して再試行、2 = ビジーポーリング。
    Emitter::Label head = e().newLabel();
    Emitter::Label yieldBB = e().newLabel();
    Emitter::Label done = e().newLabel();
    e().bind(head);
    e().movRR(Reg::rdi, Reg::rbx);
    callSym((void*)&xyo_bcastwait_step);
    if (!funcListHdr.empty()) reloadFuncListHdr();
    e().movsxd(Reg::rax, Reg::rax);
    e().testRR(Reg::rax, Reg::rax);
    e().jcc(Cond::e, done);
    e().cmpImm(Reg::rax, 1);
    e().jcc(Cond::e, yieldBB);
    e().jmp(head);
    e().bind(yieldBB);
    if (coroFn) {
        Emitter::Label resume = e().newLabel();
        emitCoroSuspend(resume);
        e().bind(resume);
        xaReloadAll();
    } else {
        e().movRR(Reg::rdi, Reg::rbx);
        callSym((void*)&xyo_yield);
    }
    if (!funcListHdr.empty()) reloadFuncListHdr();
    e().jmp(head);
    e().bind(done);
}

// xyo.wait（begin/poll/yield ループ）を emit する。op が xyo.wait でなければ false。

bool Lowerer::emitWaitOp(mlir::Op& op) {
    const std::string& n = op.name;
    if (n == "xyo.wait") {
        mayYield = true;
        voluntaryYield = true;
        loadF64Healed(op.operands[0], Xmm::xmm0);
        e().movRR(Reg::rdi, Reg::rbx);
        callSym((void*)&xyo_wait_begin);
        if (!funcListHdr.empty()) reloadFuncListHdr();
        Emitter::Label head = e().newLabel();
        Emitter::Label done = e().newLabel();
        Emitter::Label yieldBB = e().newLabel();
        e().bind(head);
        e().movRR(Reg::rdi, Reg::rbx);
        callSym((void*)&xyo_wait_poll);
        if (!funcListHdr.empty()) reloadFuncListHdr();
        e().movsxd(Reg::rax, Reg::rax);
        e().testRR(Reg::rax, Reg::rax);
        e().jcc(Cond::e, done);
        e().cmpImm(Reg::rax, 1);
        e().jcc(Cond::e, yieldBB);
        e().jmp(head);
        e().bind(yieldBB);
        if (coroFn) {
            Emitter::Label resume = e().newLabel();
            emitCoroSuspend(resume);
            e().bind(resume);
            xaReloadAll();
        } else {
            e().movRR(Reg::rdi, Reg::rbx);
            callSym((void*)&xyo_yield);
        }
        if (!funcListHdr.empty()) reloadFuncListHdr();
        e().jmp(head);
        e().bind(done);
        return true;
    }
    return false;
}

// xyo.empty_repeat を emit する。

bool Lowerer::emitEmptyRepeatOp(mlir::Op& op) {
    const std::string& n = op.name;
    if (n == "xyo.empty_repeat") {
        if (op.operands.empty()) {
            failOp(op, "empty_repeat needs count");
            return true;
        }
        if (coroFn) {
            mayYield = true;
            ldI(op.operands[0], Reg::rdi);
            callSym((void*)&xyo_to_num);       // xmm0 = count as double
            e().movRR(Reg::rdi, Reg::rbx);
            callSym((void*)&xyo_empty_repeat_begin);
            if (!funcListHdr.empty()) reloadFuncListHdr();
            Emitter::Label head = e().newLabel();
            Emitter::Label done = e().newLabel();
            e().bind(head);
            e().movRR(Reg::rdi, Reg::rbx);
            callSym((void*)&xyo_empty_repeat_step);
            if (!funcListHdr.empty()) reloadFuncListHdr();
            e().testRR(Reg::rax, Reg::rax);
            e().jcc(Cond::e, done);
            {
                Emitter::Label resume = e().newLabel();
                emitCoroSuspend(resume);
                e().bind(resume);
                xaReloadAll();
            }
            if (!funcListHdr.empty()) reloadFuncListHdr();
            e().jmp(head);
            e().bind(done);
            return true;
        }
        mayYield = true;
        ldI(op.operands[0], Reg::rdi);
        callSym((void*)&xyo_to_num);
        e().movRR(Reg::rdi, Reg::rbx);
        callSym((void*)&xyo_empty_repeat_warp);
        if (!funcListHdr.empty()) reloadFuncListHdr();
        return true;
    }
    return false;
}

} // namespace xyo::native

