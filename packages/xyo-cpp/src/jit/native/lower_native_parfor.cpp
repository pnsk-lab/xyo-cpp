// xyo-cpp: native lowering — parfor（callsite ゲート・本体関数・pfctr/pfwrite）.
// lower_native.cpp からの機械的分割（意味論は変更しない）。
#include <cstdlib>
#include "lower_native_internal.hpp"

namespace xyo::native {

// ---------------- 並列 append ループ（parfor） ----------------


extern "C" int puts(const char*);

void Lowerer::emitParForTry(mlir::Op& op) {
    auto pit = sh->parforIndex.find(&op);

    const bool supported =
        pit != sh->parforIndex.end() &&
        pfBodyLabels && pit->second < pfBodyLabels->size() &&
        pit->second < sh->parforInvalid.size() &&
        !sh->parforInvalid[pit->second];
    if (!supported) {
        e().xorRR(Reg::rax, Reg::rax);
        storeResult(op.result(0));
        return;
    }
    const uint32_t pfIdx = pit->second;
    const double delta = op.attr("delta") ? op.attr("delta")->asDouble(1.0)
                                          : 1.0;
    // "id\x1fname\x1eid\x1fname..." を分解する。区切りは id/name
    // の間もペアの間も同じ \x1e なので、トークンにばらして 2 個ずつ
    // (id, name) として読む（単一リストで id 中に \x1e が無い限り
    // どちらの解釈でも同じ結果になる）。
    std::vector<std::pair<std::string, std::string>> lists;
    {
        std::string raw(op.attrStr("lists"));
        std::vector<std::string> tokens;
        size_t pos = 0;
        while (pos <= raw.size()) {
            const size_t sep = raw.find('\x1e', pos);
            std::string tok = raw.substr(
                pos, sep == std::string::npos ? std::string::npos
                                              : sep - pos);
            if (!tok.empty()) tokens.push_back(std::move(tok));
            if (sep == std::string::npos) break;
            pos = sep + 1;
        }
        for (size_t t = 0; t + 1 < tokens.size(); t += 2)
            lists.emplace_back(tokens[t], tokens[t + 1]);
    }
    const size_t k = lists.size();
    if (k == 0 || k > 16) {
        e().xorRR(Reg::rax, Reg::rax);
        storeResult(op.result(0));
        return;
    }

    // ---- フレーム上の一時領域（probe/real で同一順に確保する）----
    // n(double), trip(i64), initF(double)
    const int32_t nSlot = allocSlot();
    const int32_t tripSlot = allocSlot();
    const int32_t initSlot = allocSlot();
    // listsArr/basesArr: 連続スロット。allocSlot は nextOff -= 8 なので
    // 先頭確保が arr[0]、arr[j] は arrBase - j*8 に来る。
    const int32_t listsArrBase = allocSlot();
    for (size_t j = 1; j < k; ++j) allocSlot();
    const int32_t basesArrBase = allocSlot();
    for (size_t j = 1; j < k; ++j) allocSlot();

    const bool pfDbg = std::getenv("XYO_NATIVE_PFDEBUG") != nullptr;
    Emitter::Label failBB = e().newLabel();
    Emitter::Label prepBB = e().newLabel();
    Emitter::Label mergeBB = e().newLabel();
    Emitter::Label okBB = e().newLabel();

    // ---- n = to_num(operand) を double としてスロットへ ----
    ldI(op.operands[0], Reg::rdi);
    callSym((void*)&xyo_to_num);          // xmm0 = n
    e().movsdStore(Reg::rbp, nSlot, Xmm::xmm0);

    // ---- ゲート: isWarp != 0 ----
    if (pfDbg) {
        emitCStrPtr(Reg::rdi, "pf: enter");
        callSym((void*)&puts);
    }
    Emitter::Label failIsWarp = pfDbg ? e().newLabel() : failBB;
    Emitter::Label failRange = pfDbg ? e().newLabel() : failBB;
    Emitter::Label failRange2 = pfDbg ? e().newLabel() : failBB;
    Emitter::Label failTrip = pfDbg ? e().newLabel() : failBB;
    Emitter::Label failNull = pfDbg ? e().newLabel() : failBB;
    e().movMR32(Reg::rax, Reg::rbx,
                static_cast<int32_t>(offsetof(JitCtx, isWarp)));
    e().testRR(Reg::rax, Reg::rax);
    e().jcc(Cond::e, failIsWarp);

    // ---- ゲート: 0.5 <= n <= 9e15（NaN も落とす）----
    e().movsdLoad(Xmm::xmm0, Reg::rbp, nSlot);
    {
        const double half = 0.5;
        int64_t hb;
        std::memcpy(&hb, &half, 8);
        e().movImm64(Reg::rax, hb);
        e().movqToXmm(Xmm::xmm1, Reg::rax);
    }
    e().ucomisd(Xmm::xmm0, Xmm::xmm1);     // n vs 0.5
    e().jcc(Cond::b, failRange);           // n < 0.5 or NaN → fallback
    {
        const double lim = 9.0e15;
        int64_t lb;
        std::memcpy(&lb, &lim, 8);
        e().movImm64(Reg::rax, lb);
        e().movqToXmm(Xmm::xmm1, Reg::rax);
    }
    e().ucomisd(Xmm::xmm0, Xmm::xmm1);     // n vs 9e15
    e().jcc(Cond::a, failRange2);          // n > 9e15 → fallback

    // ---- trip = (i64)(n + 0.5)（切り捨て。n は非負なので floor と同値）、
    //      parForMinTrip 未満なら fallback ----
    {
        const double half = 0.5;
        int64_t hb;
        std::memcpy(&hb, &half, 8);
        e().movImm64(Reg::rax, hb);
        e().movqToXmm(Xmm::xmm1, Reg::rax);
    }
    e().movsdLoad(Xmm::xmm0, Reg::rbp, nSlot);
    e().addsd(Xmm::xmm0, Xmm::xmm1);
    e().cvttsd2si(Reg::rax, Xmm::xmm0);    // rax = trip
    e().movRM(Reg::rbp, tripSlot, Reg::rax);
    static const int64_t parForMinTrip = [] {
        const char* s = std::getenv("XYO_PARFOR_MIN");
        int64_t r = s ? std::strtoll(s, nullptr, 10) : 512;
        return r > 0 ? r : int64_t(512);
    }();
    e().cmpImm(Reg::rax, static_cast<int32_t>(parForMinTrip));
    e().jcc(Cond::l, failTrip);

    // ---- リスト non-null 検査 + Variable::list の配列へのロード ----
    for (size_t i = 0; i < k; ++i) {
        const uint32_t idx = slotFor(lists[i].first, lists[i].second, true);
        loadVarPtr(idx, Reg::rax);         // rax = Variable*（rax 破壊）
        e().movMR(Reg::rcx, Reg::rax,
                  static_cast<int32_t>(offsetof(Variable, list)));
        e().testRR(Reg::rcx, Reg::rcx);
        e().jcc(Cond::e, failNull);
        e().movRM(Reg::rbp,
                  static_cast<int32_t>(listsArrBase - int32_t(i) * 8),
                  Reg::rcx);
    }
    e().jmp(prepBB);

    // ---- prep: bases[k] = list->len、initF = to_num(counter) ----
    e().bind(prepBB);
    for (size_t i = 0; i < k; ++i) {
        e().movMR(Reg::rax, Reg::rbp,
                  static_cast<int32_t>(listsArrBase - int32_t(i) * 8));
        e().movMR32(Reg::rax, Reg::rax,
                    static_cast<int32_t>(offsetof(SList, len)));
        e().movRM(Reg::rbp,
                  static_cast<int32_t>(basesArrBase - int32_t(i) * 8),
                  Reg::rax);
    }
    {
        const uint32_t cidx = slotFor(std::string(op.attrStr("counter")),
                                      std::string(op.attrStr("cname")),
                                      false);
        loadVarPtr(cidx, Reg::rax);
        e().movMR(Reg::rdi, Reg::rax,
                  static_cast<int32_t>(offsetof(Variable, value)));
        callSym((void*)&xyo_to_num);       // xmm0 = init
        e().movsdStore(Reg::rbp, initSlot, Xmm::xmm0);
    }

    // ---- xyo_par_for(ctx, trip, init, delta, listsArr, basesArr, k, body)
    // SysV 引数: rdi rsi rdx rcx r8 r9 [stack]、double は xmm0/xmm1 ----
    e().movRR(Reg::rdi, Reg::rbx);
    e().movMR(Reg::rsi, Reg::rbp, tripSlot);
    e().movsdLoad(Xmm::xmm0, Reg::rbp, initSlot);
    {
        int64_t db;
        std::memcpy(&db, &delta, 8);
        e().movImm64(Reg::rax, db);
        e().movqToXmm(Xmm::xmm1, Reg::rax);
    }
    e().lea(Reg::rdx, Reg::rbp, listsArrBase);
    e().lea(Reg::rcx, Reg::rbp, basesArrBase);
    e().movImm64(Reg::r8, static_cast<int64_t>(k));
    e().leaLabel(Reg::r9, (*pfBodyLabels)[pfIdx]);
    // 8 番目の引数 body はスタック。rsp は現在 16 アラインなので
    // 8 バイトのパディングを入れてから push する（call 時点で
    // rsp ≡ 0 mod 16 を維持するため）。
    e().subImm(Reg::rsp, 8);
    e().push(Reg::r9);
    callSym((void*)&xyo_par_for);
    if (!funcListHdr.empty()) reloadFuncListHdr();
    e().addImm(Reg::rsp, 16);
    // ok != 0 ならカウンタ書き戻し、そうでなければ逐次へ。
    if (pfDbg) {
        Emitter::Label callOk = e().newLabel();
        e().testRR(Reg::rax, Reg::rax);
        e().jcc(Cond::ne, callOk);
        emitCStrPtr(Reg::rdi, "pf: ret 0");
        callSym((void*)&puts);
        e().jmp(failBB);
        e().bind(callOk);
        emitCStrPtr(Reg::rdi, "pf: ret 1");
        callSym((void*)&puts);
    } else {
        e().testRR(Reg::rax, Reg::rax);
        e().jcc(Cond::e, failBB);
    }

    // ---- カウンタの書き戻し: init + trip*delta（整数域で厳密）----
    e().movsdLoad(Xmm::xmm0, Reg::rbp, initSlot);
    e().movMR(Reg::rax, Reg::rbp, tripSlot);
    e().cvtsi2sd(Xmm::xmm1, Reg::rax);
    {
        int64_t db;
        std::memcpy(&db, &delta, 8);
        e().movImm64(Reg::rax, db);
        e().movqToXmm(Xmm::xmm2, Reg::rax);
    }
    e().mulsd(Xmm::xmm1, Xmm::xmm2);
    e().addsd(Xmm::xmm0, Xmm::xmm1);
    e().movqFromXmm(Reg::rcx, Xmm::xmm0);
    {
        const uint32_t cidx = slotFor(std::string(op.attrStr("counter")),
                                      std::string(op.attrStr("cname")),
                                      false);
        loadVarPtr(cidx, Reg::rax);
        e().movRM(Reg::rax, static_cast<int32_t>(offsetof(Variable, value)),
                  Reg::rcx);
    }
    e().bind(okBB);
    e().movImm32signext(Reg::rax, 1);
    e().movRM(Reg::rbp, slotOf(op.result(0)), Reg::rax);
    e().jmp(mergeBB);

    if (pfDbg) {
        auto dbgPuts = [&](Emitter::Label lbl, const char* tag) {
            e().bind(lbl);
            emitCStrPtr(Reg::rdi, tag);
            callSym((void*)&puts);
            e().jmp(failBB);
        };
        dbgPuts(failIsWarp, "pf-gate: isWarp=0");
        dbgPuts(failRange, "pf-gate: n<0.5");
        dbgPuts(failRange2, "pf-gate: n>9e15");
        dbgPuts(failTrip, "pf-gate: trip<min");
        dbgPuts(failNull, "pf-gate: null list");
    }
    e().bind(failBB);
    e().xorRR(Reg::rax, Reg::rax);
    e().movRM(Reg::rbp, slotOf(op.result(0)), Reg::rax);

    e().bind(mergeBB);
}

// xyo.parfor.try / pfctr / pfwrite（parfor 関連 op の emit）。

bool Lowerer::emitPfOps(mlir::Op& op) {
    const std::string& n = op.name;
    if (n == "xyo.parfor.try") {
        emitParForTry(op);
        return true;
    }
    if (n == "xyo.pfctr") {
        // ワーカーの反復ローカルカウンタ（f64 cv）を canonical bits へ。
        // cv は整数かつ |cv| < 2^53 なので boxing は素の double のまま
        // （NaN にはならない）。
        if (!pfBody) {
            failOp(op, "pfctr outside parfor body");
            return true;
        }
        e().movRR(Reg::rax, Reg::r15);   // pinned cv bits
        stI(op.result(0), Reg::rax);
        return true;
    }
    if (n == "xyo.pfwrite") {
        // 並列 append の 1 スロット書き込み:
        //   lists[slot]->items[bases[slot] + iter] = item
        // len は xyo_par_for が並列領域の前に確定済み（worker は触れない）。
        if (!pfBody) {
            failOp(op, "pfwrite outside parfor body");
            return true;
        }
        const int64_t slot = op.attrInt("slot");
        loadAsBits(op.operands[0]);        // rax = item bits
        e().movMR(Reg::r10, Reg::r13, static_cast<int32_t>(slot * 8));
        e().movMR(Reg::r11, Reg::r14, static_cast<int32_t>(slot * 8));
        e().movRR(Reg::rcx, Reg::r12);     // iter
        e().addRR(Reg::rcx, Reg::r11);     // rcx = base + iter
        e().movMR(Reg::rdx, Reg::r10,
                  static_cast<int32_t>(offsetof(SList, items)));
        e().shlImm(Reg::rcx, 3);           // index * 8
        e().addRR(Reg::rdx, Reg::rcx);     // rdx = items + idx*8
        e().movRM(Reg::rdx, 0, Reg::rax);
        return true;
    }
    return false;
}

// ---------------- parfor 本体関数 ----------------


bool emitParForBody(Emitter& e, Shared& sh, mlir::Region* region,
                    std::string* error) {
    if (!region || region->blocks.empty()) {
        *error = "parfor body: empty region";
        return false;
    }
    // ---- 本体の受理条件 ----
    // 反復カウンタ cv は pinned レジスタ（r15）で供給する。region op
    // （ループ/if）は反復内 cv をメモリ経由にせず使う複雑な形になり
    // 得るのと、yield/loop_yield はワーカー内で譲れないので、
    // analyzeParFor が生成する形（pfctr/pfwrite + 純粋な算術だけの
    // 平坦本体）に限定する。
    for (auto& blk : region->blocks) {
        for (mlir::Op* op : blk->ops) {
            if (!op->regions.empty()) {
                *error = "parfor body: region op";
                return false;
            }
            const std::string& on = op->name;
            if (on == "xyo.loop_yield" || on == "xyo.warp_yield" ||
                on == "xyo.stop" || on == "xyo.wait" ||
                on == "xyo.bcastwait" || on == "xyo.procret" ||
                on == "xyo.call" || on == "xyo.compat.call" ||
                on == "xyo.compat.get") {
                *error = "parfor body: " + on;
                return false;
            }
        }
    }

    Lowerer l;
    l.ep = &e;
    l.sh = &sh;
    l.pfBody = true;

    // ---- prologue ----
    // pinned: rbx = ctx, r12 = iter, r13 = lists, r14 = bases,
    //         r15 = cv bits（f64 cv の raw bits）
    // pfBody では yield カウンタを一切触らない（本体は yield しない）。
    e.push(Reg::rbp);
    e.movRR(Reg::rbp, Reg::rsp);
    e.push(Reg::rbx);
    e.push(Reg::r12);
    e.push(Reg::r13);
    e.push(Reg::r14);
    e.push(Reg::r15);
    e.subImm(Reg::rsp, 1024);
    const size_t framePatchPos = e.offset() - 4;
    e.movRR(Reg::rbx, Reg::rdi);   // rbx = ctx
    e.movRR(Reg::r12, Reg::rsi);   // r12 = iter
    e.movRR(Reg::r13, Reg::rdx);   // r13 = lists
    e.movRR(Reg::r14, Reg::rcx);   // r14 = bases
    e.movqFromXmm(Reg::r15, Xmm::xmm0);  // r15 = cv bits

    // ---- 本体。xyo.yield / xyo.condition 終端は譲らないので無視 ----
    for (auto& blk : region->blocks) {
        for (mlir::Op* op : blk->ops) {
            if (op->name == "xyo.yield" || op->name == "xyo.condition" ||
                op->name == "func.return")
                continue;
            l.emitOp(*op);
            if (!l.error.empty()) break;
        }
        if (!l.error.empty()) break;
    }
    if (!l.error.empty()) {
        *error = std::move(l.error);
        return false;
    }

    // ---- epilogue ----
    e.bind(l.ret());
    e.lea(Reg::rsp, Reg::rbp, -40);
    e.pop(Reg::r15);
    e.pop(Reg::r14);
    e.pop(Reg::r13);
    e.pop(Reg::r12);
    e.pop(Reg::rbx);
    e.pop(Reg::rbp);
    e.ret();

    const int32_t used = -l.minOff;
    int32_t frame = static_cast<int32_t>((used + 15) & ~15) + 8;
    e.patchU32(framePatchPos, static_cast<uint32_t>(frame));
    return true;
}

} // namespace xyo::native

