// xyo-cpp: native lowering — 手続き呼出し ABI・compat・direct.
// lower_native.cpp からの機械的分割（意味論は変更しない）。
#include "lower_native_internal.hpp"

namespace xyo::native {

// ---------------- compat ----------------


void Lowerer::emitCompat(mlir::Op& op, bool asValue) {
    const void* bc = reinterpret_cast<const void*>(
        static_cast<uintptr_t>(op.attrInt("bc")));
    if (!bc) {
        failOp(op, "compat without bc");
        return;
    }
    // プリミティブは内部で yield し得る（reporter 評価・wait 系）。
    mayYield = true;
    voluntaryYield = true;
    const std::string names(op.attrStr("args"));
    std::vector<std::string> parts;
    size_t pos = 0;
    while (pos <= names.size() && !names.empty()) {
        const size_t end = names.find('\x1e', pos);
        parts.push_back(names.substr(pos, end == std::string::npos
                                             ? std::string::npos
                                             : end - pos));
        if (end == std::string::npos) break;
        pos = end + 1;
    }
    // AOT: bc は BlockCached slot（bid キー）、引数名はデータ blob へ。
    // 通常 JIT は従来どおり生ポインタを埋め込む。
    const bool aot = aotMode();
    uint32_t bcSym = UINT32_MAX;
    if (aot) {
        bcSym = aotSymForBlockCached(std::string(op.attrStr("bid")));
        if (bcSym == UINT32_MAX) {
            failOp(op, "aot: compat slot intern failed");
            return;
        }
    }
    // 入力を左→右で評価してから xyo_rt_setarg(bc, name, v) で流し込む。
    for (size_t i = 0; i < op.operands.size() && i < parts.size(); ++i) {
        loadAsBits(op.operands[i]);
        e().movRR(Reg::rdx, Reg::rax);
        if (aot) {
            const uint32_t nmSym = aotSymForCStr(parts[i]);
            if (nmSym == UINT32_MAX) {
                failOp(op, "aot: compat name intern failed");
                return;
            }
            emitAotSlotValue(Reg::rdi, bcSym);   // bc = *slotCell (BlockCached*)
            emitAotPtr(Reg::rsi, nmSym);
        } else {
            e().movImm64(Reg::rdi, reinterpret_cast<int64_t>(bc));
            e().movImm64(Reg::rsi,
                         reinterpret_cast<int64_t>(internCStr(parts[i])));
        }
        callSym((void*)&xyo_rt_setarg);
    }
    e().movRR(Reg::rdi, Reg::rbx);
    if (aot) {
        emitAotSlotValue(Reg::rsi, bcSym);   // bc = *slotCell (BlockCached*)
    } else {
        e().movImm64(Reg::rsi, reinterpret_cast<int64_t>(bc));
    }
    callSym((void*)&xyo_rt_compat);
    if (!funcListHdr.empty()) reloadFuncListHdr();
    if (asValue) stI(op.result(0), Reg::rax);
}

// ---------------- 手続き呼出し ----------------


void Lowerer::emitCall(mlir::Op& op) {
    const std::string calleeName(op.attrStr("callee"));
    // ---- lowering 時インライン化 ----
    // 小さな純粋手続きの本体を直接展開する。ABI コスト（引数スロット
    // 受け渡し・call/ret・out スロット・stopped 検査）がまるごと消え、
    // 展開された op 列にはループの xmm/gpr 割付がそのまま効く。
    if (callWillInline(op, sh, static_cast<int>(inlineStack.size())) &&
        sh->mod) {
        mlir::Module::Function* cf = sh->mod->function(calleeName);
        if (cf && cf->body) {
            InlineFrame fr;
            fr.body = cf->body;
            fr.hasRet = !op.resultTypes.empty();
            if (fr.hasRet) fr.retSlot = allocSlot();
            fr.done = e().newLabel();
            // 実引数は SSA 値のまま保持し、callee の xyo.arg をその
            // 値への読み替えにする（spill/copy を両方消す）。operand
            // は call より前に定義されているので支配関係は保たれる。
            fr.argVals.assign(op.operands.begin(), op.operands.end());
            inlineStack.push_back(fr);
            for (mlir::Op* cop : cf->body->ops) {
                if (!error.empty()) break;
                if (cop->name == "func.return") {
                    // インライン中の末尾 return は出口へ（実際は
                    // 適格性条件により末尾以外には出ない）。
                    e().jmp(inlineStack.back().done);
                    continue;
                }
                emitOp(*cop);
            }
            if (!inlineStack.empty()) {
                Emitter::Label done = inlineStack.back().done;
                inlineStack.pop_back();
                e().bind(done);
            }
            if (!error.empty()) return;
            if (fr.hasRet) {
                e().movMR(Reg::rax, Reg::rbp, fr.retSlot);
                stI(op.result(0), Reg::rax);
            }
            return;
        }
    }
    if (!fnLabels || fnLabels->find(calleeName) == fnLabels->end()) {
        failOp(op, "call to unknown function");
        return;
    }
    const Emitter::Label target = fnLabels->at(calleeName);
    const bool reporterCallee = op.attrInt("ret") != 0;
    const bool wantsValue = !op.resultTypes.empty();
    // rec フレームは非 warp 手続きの再帰だけに必要（Scratch は非 warp
    // 再帰で深さごとに yield する — tw-analyze-yields-due-to-direct-
    // recursion が interpreter スタックの検出に依存する）。warp 手続きの
    // 呼出しは原子なので、フレームは観測不能な純粋なオーバーヘッド
    // （fib ベンチで push/pop/yield_due の 3 helper 呼出し/再帰）。
    const bool framed = op.attrInt("rec") != 0 && op.attrInt("defwarp") == 0;

    // ---- 循環呼出しフレーム（builder が coro モードでだけ付ける）----
    // xyo_proc_push_ex(ctx, bid, bc, defwarp, code, depth, 1, 1) のあと
    // rec && xyo_recursion_yield_due(ctx) なら xyo_yield。Fiber 上で動く
    // 通常経路では rec 属性自体が付かないが、付いていても正しく動くよう
    // LLVM lowering と同じ形で emit する。
    if (framed) {
        mayYield = true;
        if (!warpFn) voluntaryYield = true;
        const void* bc = reinterpret_cast<const void*>(
            static_cast<uintptr_t>(op.attrInt("bc")));
        const bool aot = aotMode();
        uint32_t bcSym = UINT32_MAX, bidSym = UINT32_MAX, codeSym = UINT32_MAX;
        if (aot) {
            const std::string bid(op.attrStr("bid"));
            bcSym = aotSymForBlockCached(bid);
            bidSym = aotSymForCStr(bid);
            codeSym = aotSymForCStr(std::string(op.attrStr("code")));
            if (bcSym == UINT32_MAX || bidSym == UINT32_MAX ||
                codeSym == UINT32_MAX) {
                failOp(op, "aot: framed call intern failed");
                return;
            }
        }
        e().movRR(Reg::rdi, Reg::rbx);
        if (aot) {
            emitAotPtr(Reg::rsi, bidSym);
            emitAotSlotValue(Reg::rdx, bcSym);  // op = *slotCell (BlockCached*)
        } else {
            e().movImm64(Reg::rsi, reinterpret_cast<int64_t>(
                         internCStr(std::string(op.attrStr("bid")))));
            e().movImm64(Reg::rdx, reinterpret_cast<int64_t>(bc));
        }
        e().movImm32signext(Reg::rcx,
                            static_cast<int32_t>(op.attrInt("defwarp")));
        if (aot) {
            emitAotPtr(Reg::r8, codeSym);
        } else {
            e().movImm64(Reg::r8, reinterpret_cast<int64_t>(
                         internCStr(std::string(op.attrStr("code")))));
        }
        e().movImm32signext(Reg::r9,
                            static_cast<int32_t>(op.attrInt("depth")));
        // スタック引数 mayRecurse=1, deferYield=1（2 個 = 偶数で rsp は
        // 16 アラインのまま）。逆順に push すると先頭が [rsp] に来る。
        e().movImm32signext(Reg::rax, 1);
        e().push(Reg::rax);   // deferYield（末尾引数）
        e().push(Reg::rax);   // mayRecurse
        callSym((void*)&xyo_proc_push_ex);
        e().addImm(Reg::rsp, 16);
        // eax = recursive?（int32 を符号拡張して保持）
        e().movsxd(Reg::rax, Reg::rax);
        e().movRR(Reg::rcx, Reg::rax);
        e().movRR(Reg::rdi, Reg::rbx);
        const int32_t recTmp = allocSlot();
        e().movRM(Reg::rbp, recTmp, Reg::rcx);
        callSym((void*)&xyo_recursion_yield_due);
        e().movsxd(Reg::rax, Reg::rax);
        e().movMR(Reg::rcx, Reg::rbp, recTmp);
        e().andRR(Reg::rax, Reg::rcx);
        e().testRR(Reg::rax, Reg::rax);
        Emitter::Label callBB = e().newLabel();
        e().jcc(Cond::e, callBB);
        e().movRR(Reg::rdi, Reg::rbx);
        callSym((void*)&xyo_yield);
        if (!funcListHdr.empty()) reloadFuncListHdr();
        e().bind(callBB);
    }

    // ---- 引数の並べ: rdi=ctx, [rsi=予約], a0..aN（レジスタ 6 まで、
    // 残りはスタック）。reporter の戻り値は rax 直返し（out スロット
    // 経由は廃止）だが、callee 側の prologue は引数位置を固定に保つ
    // 必要があるため reporter では引数が rsi から始まるレイアウトは
    // 維持する。----
    static const Reg argRegs[6] = {Reg::rdi, Reg::rsi, Reg::rdx,
                                   Reg::rcx, Reg::r8, Reg::r9};
    const size_t nBase = reporterCallee ? 2 : 1;
    const size_t nTotal = nBase + op.operands.size();
    if (nTotal > 32) {
        failOp(op, "call: too many args");
        return;
    }
    // SSA オペランドは副作用のない読みなので、一時スロットへの退避を
    // 挟まず直接引数レジスタ/スタックへ積む（引数ごとに store+load の
    // 2 メモリ操作を削る）。loadAsBits は rax/xmm0 だけをスクラッチに
    // 使い helper を呼ばないので、rdi=ctx を最後に入れる限り衝突しない。
    const size_t nStack = nTotal > 6 ? nTotal - 6 : 0;
    // アライン用パディング（スタック引数が奇数個のとき）。call 時点で
    // rsp が 16 アラインである必要がある。
    if (nStack % 2 == 1) e().subImm(Reg::rsp, 8);
    // スタック引数は逆順 push（最後が先に）。先頭のスタック引数が
    // 最後に push されて [rsp] に来る。
    for (size_t i = nTotal; i-- > 6;) {
        const size_t opi = i - nBase;
        loadAsBits(op.operands[opi]);
        e().push(Reg::rax);
    }
    // レジスタ引数。rdi=ctx。reporter なら rsi は未使用スロット（旧
    // outptr ABI の名残で 1 レジスタ分空ける — callee prologue が
    // 同じレイアウトで spill するので省略はできない）。
    size_t reg = 1;
    if (reporterCallee) ++reg;
    for (size_t i = 0; i < op.operands.size() && reg < 6; ++i, ++reg) {
        loadAsBits(op.operands[i]);
        e().movRR(argRegs[reg], Reg::rax);
    }
    e().movRR(Reg::rdi, Reg::rbx);
    e().callRel32(target);
    xaReloadAll();
    if (!funcListHdr.empty() && callMayInvalidateListHdr(calleeName))
        reloadFuncListHdr();
    if (nStack % 2 == 1)
        e().addImm(Reg::rsp, static_cast<int32_t>(nStack * 8 + 8));
    else if (nStack)
        e().addImm(Reg::rsp, static_cast<int32_t>(nStack * 8));

    // reporter の戻り値は rax に入っている。stopped 検査で rax を
    // 使うので退避する。framed 呼出しでは proc_pop（helper、caller-
    // saved 全破壊）を挟むのでスロット経由、それ以外は r10。
    const bool keepRet = wantsValue && reporterCallee;
    if (keepRet && framed)
        e().movRM(Reg::rbp, slotOf(op.result(0)), Reg::rax);
    if (framed) {
        e().movRR(Reg::rdi, Reg::rbx);
        callSym((void*)&xyo_proc_pop);
    }
    if (keepRet && framed)
        e().movMR(Reg::r10, Reg::rbp, slotOf(op.result(0)));
    if (keepRet && !framed) e().movRR(Reg::r10, Reg::rax);
    // callee 内の stop all/this script は c->stopped を立てる。
    // LLVM lowering と同じく呼出し後に検査して関数出口へ巻き戻す。
    // callee（と推移的な callee）に stop 系 op が無いと静的に分かる
    // 場合は検査が死んでいるので省略する。
    bool skipStoppedCheck = false;
    if (sh) {
        auto it = sh->noStop.find(calleeName);
        skipStoppedCheck = it != sh->noStop.end() && it->second;
    }
    if (!skipStoppedCheck) {
        e().movMR32(Reg::rax, Reg::rbx,
                    static_cast<int32_t>(offsetof(JitCtx, stopped)));
        e().testRR(Reg::rax, Reg::rax);
        Emitter::Label cont = e().newLabel();
        e().jcc(Cond::e, cont);
        e().jmp(ret());
        e().bind(cont);
    }

    if (wantsValue) {
        if (reporterCallee) {
            if (!keepRet) failOp(op, "internal: reporter result lost");
            if (keepRet) e().movRR(Reg::rax, Reg::r10);
            stI(op.result(0), Reg::rax);
        } else {
            e().movImm64(Reg::rax, static_cast<int64_t>(kUndefinedBits));
            stI(op.result(0), Reg::rax);
        }
    }
}

// xyo.arg（手続き仮引数/インライン実引数の読み出し）。

bool Lowerer::emitArgOp(mlir::Op& op) {
    const std::string& n = op.name;
    if (n == "xyo.arg") {
        const uint32_t ai = static_cast<uint32_t>(op.attrInt("index"));
        if (!inlineStack.empty()) {
            // インライン展開中: 実引数は呼出し側の SSA 値そのもの。
            // f64 実引数のときはビットを movq 経由で受け、結果へ書く
            // （xyo.arg の結果型は !xyo.value のビット運搬）。
            const InlineFrame& fr = inlineStack.back();
            if (static_cast<size_t>(ai) >= fr.argVals.size()) {
                failOp(op, "inline arg index out of range");
                return true;
            }
            const mlir::Value& av = fr.argVals[ai];
            if (!av.valid()) {
                e().movImm64(Reg::rax, static_cast<int64_t>(kUndefinedBits));
            } else if (av.type == mlir::Type::f64()) {
                ldD(av, Xmm::xmm0);
                e().movqFromXmm(Reg::rax, Xmm::xmm0);
            } else if (av.type == mlir::Type::i32() ||
                       av.type == mlir::Type::i64()) {
                // 実 ABI と同じく整数は f64 ビットへ箱化して渡す。
                loadIntNorm(av, Reg::rax);
                e().cvtsi2sd(Xmm::xmm0, Reg::rax);
                e().movqFromXmm(Reg::rax, Xmm::xmm0);
            } else {
                ldI(av, Reg::rax);
            }
            stI(op.result(0), Reg::rax);
            return true;
        }
        const size_t pi = static_cast<size_t>(ai) + argBase;
        if (pi >= paramSlots.size()) {
            failOp(op, "arg index out of range");
            return true;
        }
        // 値は prologue で spill 済みのスロットからコピー。
        e().movMR(Reg::rax, Reg::rbp, paramSlots[pi]);
        stI(op.result(0), Reg::rax);
        return true;
    }
    return false;
}

// xyo.procret（reporter の return / インライン展開中の ret 代入）。

bool Lowerer::emitProcRetOp(mlir::Op& op) {
    const std::string& n = op.name;
    if (n == "xyo.procret") {
        // インライン展開中: 結果値を retSlot へ代入して done へ抜ける。
        // outptr 経由のメモリ受け渡しは消える。
        if (!inlineStack.empty()) {
            InlineFrame& fr = inlineStack.back();
            if (fr.hasRet && !op.operands.empty()) {
                loadAsBits(op.operands[0]);
                e().movRM(Reg::rbp, fr.retSlot, Reg::rax);
            }
            e().jmp(fr.done);
            return true;
        }
        // reporter 手続きの return: 戻り値 bits は rax に載せて epilogue
        // へ。そのまま ret すると rax = 戻り値になるので、呼出し側は
        // out スロットを読まず rax を受け取れる。ABI は codegen 内閉鎖
        // （直接 call だけが caller）なので out スロット経由は廃止。
        if (argBase == 2 && !op.operands.empty()) {
            loadAsBits(op.operands[0]);   // rax = bits
        }
        e().jmp(ret());
        return true;
    }
    return false;
}

// xyo.direct / xyo.direct.get（名前つきランタイム helper 直呼び）。

bool Lowerer::emitDirectOp(mlir::Op& op) {
    const std::string& n = op.name;
    if (n == "xyo.direct" || n == "xyo.direct.get") {
        const std::string sym(op.attrStr("sym"));
        void* addr = sym.empty() ? nullptr : xyo::xyoRtSymbolLookup(sym.c_str());
        if (!addr) {
            failOp(op, "xyo.direct: unknown sym");
            return true;
        }
        if (op.operands.size() > 5) {
            failOp(op, "xyo.direct: too many operands");
            return true;
        }
        if (op.attrInt("yields") != 0) {
            mayYield = true;
            voluntaryYield = true;
        }
        static const Reg argRegs[6] = {Reg::rdi, Reg::rsi, Reg::rdx,
                                       Reg::rcx, Reg::r8, Reg::r9};
        // 全オペランドを先に一時スロットへ（評価順を保ちつつ
        // レジスタ押し込みの clobber を防ぐ）。
        std::vector<int32_t> tmps(op.operands.size());
        for (size_t i = 0; i < op.operands.size(); ++i) {
            tmps[i] = allocSlot();
            ldI(op.operands[i], Reg::rax);
            e().movRM(Reg::rbp, tmps[i], Reg::rax);
        }
        e().movRR(Reg::rdi, Reg::rbx);
        for (size_t i = 0; i < op.operands.size(); ++i) {
            e().movMR(argRegs[i + 1], Reg::rbp, tmps[i]);
        }
        callSym(addr);
        if (!funcListHdr.empty()) reloadFuncListHdr();
        if (n == "xyo.direct.get")
            storeResult(op.result(0));
        return true;
    }
    return false;
}

} // namespace xyo::native

