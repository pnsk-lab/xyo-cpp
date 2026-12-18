// xyo-cpp: native lowering — リスト op（fast path を含む）.
// lower_native.cpp からの機械的分割（意味論は変更しない）。
#include "lower_native_internal.hpp"

namespace xyo::native {

// ---------------- リスト ----------------

// boxedNumericBitsGuaranteed() は lower_native_internal.hpp の共有ヘルパ。

// rax の boxed bits を toNumber 意味論で xmm0 へ（done へ合流）。
// 素の double は bitcast、タグ付き数値文字列は SStr の numCache を
// 直接読む（xyo_to_num の hot path をインライン化）。キャッシュ
// 未計算や非文字列タグは xyo_to_num へフォールバックする。
// `slow` は不要（ヘルパ呼出しはこの中で完結）。rax/rcx/rdx/rdi を破壊。
void Lowerer::emitListOp(mlir::Op& op) {
    const std::string& n = op.name;
    // xyo.list.ptr: Variable* をスロット index 経由で引く。
    // 結果は ptr 型だが 8 バイトスロットにそのまま置く。
    if (n == "xyo.list.ptr") {
        // consumer が loadListPtr で直接 Variable* を読む形なら、この
        // op 自体は何も emit しない（use なしも含む）。prologue の
        // 走査で IR から決まる決定論的な判定。
        if (directListPtr.count(&op)) return;
        const uint32_t idx = slotFor(std::string(op.attrStr("id")),
                                     std::string(op.attrStr("name")), true);
        loadVarPtr(idx, Reg::rax);
        stI(op.result(0), Reg::rax);
        return;
    }
    if (op.operands.empty()) {
        failOp(op, "list op without ptr operand");
        return;
    }
    auto callList = [&](void* sym, int nArgs) {
        // nArgs は bits 引数の個数（ptr を除く）。ctx は rdi、ptr は rsi。
        // i32 索引は helper の受け取る boxed 表現へ変換が要る: helper は
        // index を toNumber して解釈するので、素の double のビット
        // （cvtsi2sd 結果）に直す。生の i32 ビットを渡すと巨大な
        // 正の double/負タグとして解釈されて範囲外扱いになる。
        std::vector<const mlir::Value*> vals;
        for (size_t i = 1; i <= static_cast<size_t>(nArgs) &&
             i < op.operands.size(); ++i)
            vals.push_back(&op.operands[i]);
        std::vector<int32_t> tmps(vals.size());
        for (size_t i = 0; i < vals.size(); ++i) {
            tmps[i] = allocSlot();
            if (vals[i]->type == mlir::Type::i32() ||
                vals[i]->type == mlir::Type::i64()) {
                // 整数 SSA → boxed double bits。
                loadIntNorm(*vals[i], Reg::rax);
                e().cvtsi2sd(Xmm::xmm0, Reg::rax);
                e().movqFromXmm(Reg::rax, Xmm::xmm0);
            } else {
                loadAsBits(*vals[i]);
            }
            e().movRM(Reg::rbp, tmps[i], Reg::rax);
        }
        static const Reg argRegs[6] = {Reg::rdi, Reg::rsi, Reg::rdx,
                                       Reg::rcx, Reg::r8, Reg::r9};
        e().movRR(Reg::rdi, Reg::rbx);
        loadListPtr(op.operands[0], Reg::rsi);
        for (size_t i = 0; i < vals.size(); ++i)
            e().movMR(argRegs[2 + i], Reg::rbp, tmps[i]);
        callSym(sym);
    };

    // ---- i32 索引の読み書き inline fast path（lower_llvm.cpp と同型）----
    // fast: list!=null && extra==null && (uint)(idx-1)<len → items[idx-1] 直接。
    // slow では索引を boxed double 化して helper へ（helper が toNumber で
    // 解釈する意味論を保つ）。SList::numericOnly は書き込み値が数値と
    // 証明できるときだけ更新を省略し、それ以外は read+AND+write する。
    const bool typedIdx =
        op.operands.size() >= 2 &&
        (op.operands[1].type == mlir::Type::i32() ||
         op.operands[1].type == mlir::Type::i64());
    if ((n == "xyo.list.item.num.i" || n == "xyo.list.item.i") && typedIdx) {
        constexpr int32_t kVarListOff =
            static_cast<int32_t>(offsetof(xyo::Variable, list));
        constexpr int32_t kLenOff =
            static_cast<int32_t>(offsetof(xyo::SList, len));
        constexpr int32_t kExtraOff =
            static_cast<int32_t>(offsetof(xyo::SList, extra));
        constexpr int32_t kItemsOff =
            static_cast<int32_t>(offsetof(xyo::SList, items));
        // rax: idx(sign-extended) rsi: list rcx: items rdx: bits
        const bool numVariant = n == "xyo.list.item.num.i";
        const ListHdrSlots* hdr = listHdrFor(op.operands[0]);
        loadIntNorm(op.operands[1], Reg::rax);
        Emitter::Label slow = e().newLabel();
        Emitter::Label oob = e().newLabel();
        Emitter::Label done = e().newLabel();
        if (hdr) {
            // numVariant は範囲外を oob に落とすため、header 無効を
            // ここで slow に分ける（非 num は bounds 失敗が slow なので
            // lenSlot=0 だけで足りる）。
            if (numVariant) {
                e().movMR(Reg::rcx, Reg::rbp, hdr->okSlot);
                e().testRR(Reg::rcx, Reg::rcx);
                e().jcc(Cond::z, slow);
            }
        } else {
            loadListData(op.operands[0], Reg::rsi);
            e().testRR(Reg::rsi, Reg::rsi);
            if (numVariant)
                e().jcc(Cond::z, oob);
            else
                e().jcc(Cond::z, slow);
            // extra == null（非 contiguous は slow）
            e().movMR(Reg::rcx, Reg::rsi, kExtraOff);
            e().testRR(Reg::rcx, Reg::rcx);
            e().jcc(Cond::nz, slow);
        }
        // (uint32)(idx-1) < len（両端範囲検査の畳み込み。idx は負でも
        // zero-extended な 32bit として扱われる = 常に範囲外）
        e().movRR(Reg::rcx, Reg::rax);
        e().subImm(Reg::rcx, 1);
        // len は uint32。cmpRR の前に ecx を 32bit 比較したいので
        // 上位をクリアする必要は無い: rcx は idx-1（負は巨大 unsigned）。
        if (hdr)
            e().movMR32(Reg::rdx, Reg::rbp, hdr->lenSlot);
        else
            e().movMR32(Reg::rdx, Reg::rsi, kLenOff);
        e().cmpRR(Reg::rcx, Reg::rdx);
        e().jcc(Cond::ae, numVariant ? oob : slow);
        // fast: items[(idx-1)*8]。範囲検査を通った rcx=idx-1 は
        // 非負かつ len 未満（len は u32）なので上位ビットは 0。
        if (hdr)
            e().movMR(Reg::rdx, Reg::rbp, hdr->itemsSlot);
        else
            e().movMR(Reg::rdx, Reg::rsi, kItemsOff);
        e().movMRIdx(Reg::rax, Reg::rdx, Reg::rcx, 0);
        if (numVariant) {
            // 素の double は bitcast、数値文字列は numCache を直読み。
            // タグ付き非数値は slow（list null/範囲外の再解決）と混ぜず
            // ここで to_num 変換を完結させる（item 再読を省く）。
            emitToNumFromBits(done);
        } else {
            // .i は boxed bits をそのまま結果へ（タグでも boxed のまま）。
            e().jmp(done);
        }
        e().bind(oob);
        if (numVariant) {
            // 範囲外は 0.0（to_num("") と同値）。
            e().xorpdZero(Xmm::xmm0);
            e().jmp(done);
        } else {
            e().movImm64(Reg::rax, static_cast<int64_t>(xyo::val::kEmptyStr));
            e().jmp(done);
        }
        e().bind(slow);
        {
            // helper 経路: idx を boxed double へ変換して xyo_list_item。
            loadIntNorm(op.operands[1], Reg::rcx);
            e().cvtsi2sd(Xmm::xmm0, Reg::rcx);
            e().movqFromXmm(Reg::rdx, Xmm::xmm0);
            e().movRR(Reg::rdi, Reg::rbx);
            loadListPtr(op.operands[0], Reg::rsi);
            callSym((void*)&xyo_list_item);
            if (numVariant) {
                // bits → to_num 意味論は helper 側（xyo_list_item は boxed
                // を返す）。.num はタグ検査せず double として読むので
                // LLVM と同じく xyo_to_num 相当の解釈が要る。
                // LLVM は slow の xyo_list_item 結果を xyo_to_num に通す。
                e().movRR(Reg::rdi, Reg::rax);
                callSym((void*)&xyo_to_num);
                // xmm0 = f64
            } else {
                // rax = boxed bits
            }
        }
        e().bind(done);
        if (numVariant)
            stD(op.result(0), Xmm::xmm0);
        else
            stI(op.result(0), Reg::rax);
        return;
    }
    if (n == "xyo.list.replace.i" && typedIdx && op.operands.size() >= 3) {
        constexpr int32_t kVarListOff =
            static_cast<int32_t>(offsetof(xyo::Variable, list));
        constexpr int32_t kLenOff =
            static_cast<int32_t>(offsetof(xyo::SList, len));
        constexpr int32_t kExtraOff =
            static_cast<int32_t>(offsetof(xyo::SList, extra));
        constexpr int32_t kItemsOff =
            static_cast<int32_t>(offsetof(xyo::SList, items));
        constexpr int32_t kNumOnlyOff =
            static_cast<int32_t>(offsetof(xyo::SList, numericOnly));
        // 値の bits は r9 に保持（スロット退避をやめた。helper 呼出しは
        // slow 経路でしか起きないので r9 は fast path 上で保存される）。
        uint32_t hdrVar = 0;
        const ListHdrSlots* hdr = listHdrFor(op.operands[0], &hdrVar);
        if (!loadBitsConstRaw(op.operands[2], Reg::r9)) {
            loadAsBits(op.operands[2]);
            e().movRR(Reg::r9, Reg::rax);
        }
        loadIntNorm(op.operands[1], Reg::rax);
        e().subImm(Reg::rax, 1);
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        if (!hdr) {
            loadListData(op.operands[0], Reg::rsi);
            e().testRR(Reg::rsi, Reg::rsi);
            e().jcc(Cond::z, slow);
            e().movMR(Reg::rcx, Reg::rsi, kExtraOff);
            e().testRR(Reg::rcx, Reg::rcx);
            e().jcc(Cond::nz, slow);
        }
        if (hdr)
            e().movMR32(Reg::rdx, Reg::rbp, hdr->lenSlot);
        else
            e().movMR32(Reg::rdx, Reg::rsi, kLenOff);
        e().cmpRR(Reg::rax, Reg::rdx);
        e().jcc(Cond::ae, slow);
        // fast store
        if (hdr)
            e().movMR(Reg::rcx, Reg::rbp, hdr->itemsSlot);
        else
            e().movMR(Reg::rcx, Reg::rsi, kItemsOff);
        e().movRMIdx(Reg::rcx, Reg::rax, 0, Reg::r9);
        // numericOnly = numericOnly && (bits signed < kNumBitsLimit)。
        // 数値書き込みが hot なので、false にする cold ブロックへ分岐する。
        if (!boxedNumericBitsGuaranteed(op.operands[2])) {
            if (hdr) {
                auto dit = listDataSlots.find(hdrVar);
                if (dit != listDataSlots.end())
                    e().movMR(Reg::rsi, Reg::rbp, dit->second);
            }
            if (op.operands[2].valid() && op.operands[2].op &&
                op.operands[2].op->name == "xyo.const") {
                // 数値でない定数（文字列/ブール）: numericOnly は必ず false。
                e().movImm(Reg::rax, 0);
                e().movRM8(Reg::rsi, kNumOnlyOff, Reg::rax);
            } else {
                Emitter::Label clearNum = e().newLabel();
                e().movImm64(Reg::rdx, static_cast<int64_t>(kNumBitsLimit));
                e().cmpRR(Reg::r8, Reg::rdx);
                e().jcc(Cond::ge, clearNum);
                e().jmp(done);
                e().bind(clearNum);
                e().movImm(Reg::rax, 0);
                e().movRM8(Reg::rsi, kNumOnlyOff, Reg::rax);
            }
        }
        e().jmp(done);
        e().bind(slow);
        {
            loadIntNorm(op.operands[1], Reg::rax);
            e().cvtsi2sd(Xmm::xmm0, Reg::rax);
            e().movqFromXmm(Reg::rdx, Xmm::xmm0);
            e().movRR(Reg::rcx, Reg::r9);
            e().movRR(Reg::rdi, Reg::rbx);
            loadListPtr(op.operands[0], Reg::rsi);
            callSym((void*)&xyo_list_replace);
        }
        e().bind(done);
        return;
    }
    // ---- 書き込み系（返り値なし）----
    if (n == "xyo.list.add") {
        // lower_llvm.cpp の inline fast path 移植: list!=null &&
        // extra==null && len<cap && 上限内 → items[len] 直書き+len++。
        constexpr int32_t kVarListOff =
            static_cast<int32_t>(offsetof(xyo::Variable, list));
        constexpr int32_t kLenOff =
            static_cast<int32_t>(offsetof(xyo::SList, len));
        constexpr int32_t kCapOff =
            static_cast<int32_t>(offsetof(xyo::SList, cap));
        constexpr int32_t kExtraOff =
            static_cast<int32_t>(offsetof(xyo::SList, extra));
        constexpr int32_t kItemsOff =
            static_cast<int32_t>(offsetof(xyo::SList, items));
        constexpr int32_t kNumOnlyOff =
            static_cast<int32_t>(offsetof(xyo::SList, numericOnly));
        // 書き込み値の bits は r9 に保持（スロット退避不要）。
        if (!loadBitsConstRaw(op.operands[1], Reg::r9)) {
            loadAsBits(op.operands[1]);
            e().movRR(Reg::r9, Reg::rax);
        }
        loadListData(op.operands[0], Reg::rsi);
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        e().testRR(Reg::rsi, Reg::rsi);
        e().jcc(Cond::z, slow);
        e().movMR(Reg::rcx, Reg::rsi, kExtraOff);
        e().testRR(Reg::rcx, Reg::rcx);
        e().jcc(Cond::nz, slow);
        // len < cap かつ（limit==0 または len < limit）。
        e().movMR32(Reg::rcx, Reg::rsi, kLenOff);   // rcx = len (zext)
        e().movMR32(Reg::rdx, Reg::rsi, kCapOff);   // rdx = cap
        e().cmpRR(Reg::rcx, Reg::rdx);
        e().jcc(Cond::ae, slow);
        {
            static const void* kLimitAddr = (const void*)&xyo::xyo_list_limit;
            if (aotMode()) {
                const uint32_t limSym = aotSymForAddr(kLimitAddr);
                if (limSym == UINT32_MAX) {
                    failOp(op, "aot: xyo_list_limit not registered");
                    return;
                }
                emitAotPtr(Reg::rax, limSym);
            } else {
                e().movImm64(Reg::rax, reinterpret_cast<int64_t>(kLimitAddr));
            }
            e().movMR32(Reg::rax, Reg::rax, 0);
            e().testRR(Reg::rax, Reg::rax);
            Emitter::Label noLimit = e().newLabel();
            e().jcc(Cond::e, noLimit);
            e().cmpRR(Reg::rcx, Reg::rax); // len < limit ?
            e().jcc(Cond::ae, slow);
            e().bind(noLimit);
        }
        // fast: items[len] = bits; len += 1; numericOnly &= isNum(bits)
        e().movMR(Reg::rdx, Reg::rsi, kItemsOff);   // rdx = items
        e().movRMIdx(Reg::rdx, Reg::rcx, 0, Reg::r9);
        e().addImm(Reg::rcx, 1);
        e().movRM32(Reg::rsi, kLenOff, Reg::rcx);
        // numericOnly &= (bits signed< kNumBitsLimit)
        if (!boxedNumericBitsGuaranteed(op.operands[1])) {
            if (op.operands[1].valid() && op.operands[1].op &&
                op.operands[1].op->name == "xyo.const") {
                e().movImm(Reg::rax, 0);
                e().movRM8(Reg::rsi, kNumOnlyOff, Reg::rax);
            } else {
                Emitter::Label clearNum = e().newLabel();
                e().movImm64(Reg::rdx, static_cast<int64_t>(kNumBitsLimit));
                e().cmpRR(Reg::r9, Reg::rdx);
                e().jcc(Cond::ge, clearNum);
                e().jmp(done);
                e().bind(clearNum);
                e().movImm(Reg::rax, 0);
                e().movRM8(Reg::rsi, kNumOnlyOff, Reg::rax);
            }
        }
        e().jmp(done);
        e().bind(slow);
        {
            e().movRR(Reg::rdx, Reg::r9);
            e().movRR(Reg::rdi, Reg::rbx);
            loadListPtr(op.operands[0], Reg::rsi);
            callSym((void*)&xyo_list_add);
        }
        e().bind(done);
        return;
    }
    if (n == "xyo.list.delete" && op.operands.size() >= 2) {
        // fast: list!=null && extra==null && 索引が素の double で
        // floor(index)==len（典型的な pop-back）なら len-- と
        // monitorDirty だけで完結。それ以外は helper（全意味論）。
        constexpr int32_t kVarListOff =
            static_cast<int32_t>(offsetof(xyo::Variable, list));
        constexpr int32_t kLenOff =
            static_cast<int32_t>(offsetof(xyo::SList, len));
        constexpr int32_t kExtraOff =
            static_cast<int32_t>(offsetof(xyo::SList, extra));
        constexpr int32_t kMonitorDirtyOff =
            static_cast<int32_t>(offsetof(xyo::SList, monitorDirty));
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        loadListData(op.operands[0], Reg::rsi);
        e().testRR(Reg::rsi, Reg::rsi);
        e().jcc(Cond::z, slow);
        e().movMR(Reg::rcx, Reg::rsi, kExtraOff);
        e().testRR(Reg::rcx, Reg::rcx);
        e().jcc(Cond::nz, slow);
        loadAsBits(op.operands[1]);
        e().movImm64(Reg::rcx, static_cast<int64_t>(kNumBitsLimit));
        e().cmpRR(Reg::rax, Reg::rcx);
        e().jcc(Cond::ge, slow);
        e().movMR32(Reg::rcx, Reg::rsi, kLenOff);
        e().testRR(Reg::rcx, Reg::rcx);
        e().jcc(Cond::e, slow);
        e().movqToXmm(Xmm::xmm0, Reg::rax);
        e().cvtsi2sd(Xmm::xmm1, Reg::rcx);
        e().ucomisd(Xmm::xmm0, Xmm::xmm1);
        e().jcc(Cond::p, slow);
        e().jcc(Cond::ne, slow);
        e().subImm(Reg::rcx, 1);
        e().movRM32(Reg::rsi, kLenOff, Reg::rcx);
        e().movImm(Reg::rdx, 1);
        e().movRM8(Reg::rsi, kMonitorDirtyOff, Reg::rdx);
        e().jmp(done);
        e().bind(slow);
        {
            loadAsBits(op.operands[1]);
            e().movRR(Reg::rdx, Reg::rax);
            e().movRR(Reg::rdi, Reg::rbx);
            loadListPtr(op.operands[0], Reg::rsi);
            callSym((void*)&xyo_list_delete);
        }
        e().bind(done);
        return;
    }
    if (n == "xyo.list.delete") {
        callList((void*)&xyo_list_delete, 1);
        return;
    }
    if (n == "xyo.list.deleteall") {
        callList((void*)&xyo_list_deleteall, 0);
        return;
    }
    if (n == "xyo.list.insert") {
        callList((void*)&xyo_list_insert, 2);
        return;
    }
    if (n == "xyo.list.replace" && op.operands.size() >= 3) {
        // lower_llvm.cpp の inline fast path 移植: trunc(idx)-1 が [0,len)
        // なら items[i] を直接書く。索引が xyo.const / xyo.box.f なら
        // タグ検査をコンパイル時に省く。タグ付き索引・範囲外・extra!=null
        // は helper へ（全意味論）。
        constexpr int32_t kLenOff =
            static_cast<int32_t>(offsetof(xyo::SList, len));
        constexpr int32_t kExtraOff =
            static_cast<int32_t>(offsetof(xyo::SList, extra));
        constexpr int32_t kItemsOff =
            static_cast<int32_t>(offsetof(xyo::SList, items));
        constexpr int32_t kNumOnlyOff =
            static_cast<int32_t>(offsetof(xyo::SList, numericOnly));
        uint32_t hdrVar = 0;
        const ListHdrSlots* hdr = listHdrFor(op.operands[0], &hdrVar);
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        // item bits を r8 に退避（以降の index 変換で rax を使う）。
        if (!loadBitsConstRaw(op.operands[2], Reg::r8)) {
            loadAsBits(op.operands[2]);
            e().movRR(Reg::r8, Reg::rax);
        }
        const bool typedIdx = op.operands[1].type == mlir::Type::i32() ||
                              op.operands[1].type == mlir::Type::i64();
        ListIndexPlan ip;
        if (typedIdx) {
            loadIntNorm(op.operands[1], Reg::rax);
            e().subImm(Reg::rax, 1);
        } else {
            ip = planListIndex(op.operands[1]);
            if (ip.kind == ListIndexPlan::Const) {
                e().movImm64(Reg::rax, static_cast<int64_t>(ip.uoff));
            } else if (ip.kind == ListIndexPlan::BoxF) {
                ldD(*ip.f64v, Xmm::xmm0);
                e().cvttsd2si(Reg::rax, Xmm::xmm0);
                e().subImm(Reg::rax, 1);
            } else if (ip.kind == ListIndexPlan::FromInt) {
                loadIntNorm(*ip.intv, Reg::rax);
                e().subImm(Reg::rax, 1);
            } else {
                loadAsBits(op.operands[1]);
                e().movImm64(Reg::rcx,
                             static_cast<int64_t>(kNumBitsLimit));
                e().cmpRR(Reg::rax, Reg::rcx);
                e().jcc(Cond::ge, slow);   // tagged / NaN
                e().movqToXmm(Xmm::xmm0, Reg::rax);
                e().cvttsd2si(Reg::rax, Xmm::xmm0);
                e().subImm(Reg::rax, 1);
            }
        }
        if (!hdr) {
            loadListData(op.operands[0], Reg::rsi);
            e().testRR(Reg::rsi, Reg::rsi);
            e().jcc(Cond::z, slow);
            e().movMR(Reg::rcx, Reg::rsi, kExtraOff);
            e().testRR(Reg::rcx, Reg::rcx);
            e().jcc(Cond::nz, slow);
        }
        const bool constIdx = ip.kind == ListIndexPlan::Const && !typedIdx;
        if (constIdx) {
            if (hdr)
                e().movMR32(Reg::rcx, Reg::rbp, hdr->lenSlot);
            else
                e().movMR32(Reg::rcx, Reg::rsi, kLenOff);
            if (ip.uoff <= 0x7fffffffULL) {
                e().cmpImm(Reg::rcx, static_cast<int32_t>(ip.uoff));
                e().jcc(Cond::be, slow);
            } else {
                e().movImm64(Reg::rax, static_cast<int64_t>(ip.uoff));
                e().cmpRR(Reg::rax, Reg::rcx);
                e().jcc(Cond::ae, slow);
            }
            if (hdr)
                e().movMR(Reg::rcx, Reg::rbp, hdr->itemsSlot);
            else
                e().movMR(Reg::rcx, Reg::rsi, kItemsOff);
            const uint64_t byteOff = ip.uoff * 8;
            if (byteOff <= 0x7fffffffULL) {
                e().movRM(Reg::rcx, static_cast<int32_t>(byteOff), Reg::r8);
            } else {
                e().movImm64(Reg::rdx, static_cast<int64_t>(ip.uoff));
                e().shlImm(Reg::rdx, 3);
                e().addRR(Reg::rcx, Reg::rdx);
                e().movRM(Reg::rcx, 0, Reg::r8);
            }
        } else {
            if (hdr)
                e().movMR32(Reg::rdx, Reg::rbp, hdr->lenSlot);
            else
                e().movMR32(Reg::rdx, Reg::rsi, kLenOff);
            e().cmpRR(Reg::rax, Reg::rdx);
            e().jcc(Cond::ae, slow);
            if (hdr)
                e().movMR(Reg::rcx, Reg::rbp, hdr->itemsSlot);
            else
                e().movMR(Reg::rcx, Reg::rsi, kItemsOff);
            e().movRMIdx(Reg::rcx, Reg::rax, 0, Reg::r8);
        }
        if (!boxedNumericBitsGuaranteed(op.operands[2])) {
            if (hdr) {
                auto dit = listDataSlots.find(hdrVar);
                if (dit != listDataSlots.end())
                    e().movMR(Reg::rsi, Reg::rbp, dit->second);
            }
            if (op.operands[2].valid() && op.operands[2].op &&
                op.operands[2].op->name == "xyo.const") {
                e().movImm(Reg::rax, 0);
                e().movRM8(Reg::rsi, kNumOnlyOff, Reg::rax);
            } else {
                Emitter::Label clearNum = e().newLabel();
                e().movImm64(Reg::rdx, static_cast<int64_t>(kNumBitsLimit));
                e().cmpRR(Reg::r8, Reg::rdx);
                e().jcc(Cond::ge, clearNum);
                e().jmp(done);
                e().bind(clearNum);
                e().movImm(Reg::rax, 0);
                e().movRM8(Reg::rsi, kNumOnlyOff, Reg::rax);
            }
        }
        e().jmp(done);
        e().bind(slow);
        {
            e().movRR(Reg::rdi, Reg::rbx);
            loadListPtr(op.operands[0], Reg::rsi);
            if (ip.kind == ListIndexPlan::FromInt) {
                loadIntNorm(*ip.intv, Reg::rax);
                e().cvtsi2sd(Xmm::xmm0, Reg::rax);
                e().movqFromXmm(Reg::rdx, Xmm::xmm0);
            } else {
                loadAsBits(op.operands[1]);
                e().movRR(Reg::rdx, Reg::rax);
            }
            loadAsBits(op.operands[2]);
            e().movRR(Reg::rcx, Reg::rax);
            callSym((void*)&xyo_list_replace);
        }
        e().bind(done);
        return;
    }
    if (n == "xyo.list.replace" || n == "xyo.list.replace.i") {
        callList((void*)&xyo_list_replace, 2);
        return;
    }
    // ---- 読み出し系 ----
    if (n == "xyo.list.item" || n == "xyo.list.item.i") {
        // fast: list!=null && extra==null かつ索引が [1,len] なら
        // items[trunc(idx)-1] 直読み。索引が xyo.const ならタグ検査と
        // 変換をコンパイル時に畳み（LLVM indexF と同じ）、xyo.box.f なら
        // 数値影 f64 を直接使って箱化→タグ検査の往復を省く。
        constexpr int32_t kLenOff =
            static_cast<int32_t>(offsetof(xyo::SList, len));
        constexpr int32_t kExtraOff =
            static_cast<int32_t>(offsetof(xyo::SList, extra));
        constexpr int32_t kItemsOff =
            static_cast<int32_t>(offsetof(xyo::SList, items));
        const ListHdrSlots* hdr = listHdrFor(op.operands[0]);
        const bool hasIdx = op.operands.size() > 1;
        const ListIndexPlan ip =
            hasIdx ? planListIndex(op.operands[1]) : ListIndexPlan{};
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        // 同一ブロック内の定数索引 list.item は CSE する（inline 展開
        // された rotr32 が同じ pow2 参照を 2 回読む等）。
        std::string cacheKey;
        if (!listReadCseOff() && n == "xyo.list.item" &&
            ip.kind == ListIndexPlan::Const &&
            op.operands[0].valid() && op.operands[0].op &&
            op.operands[0].op->name == "xyo.list.ptr" &&
            op.resultTypes.size() == 1) {
            const mlir::Op& lp = *op.operands[0].op;
            cacheKey = std::string(lp.attrStr("id"));
            cacheKey += '\x1f';
            cacheKey += std::string(lp.attrStr("name"));
            cacheKey += '\x1e';
            cacheKey += 'i';
            cacheKey += '\x1e';
            cacheKey += std::to_string(ip.uoff);
            auto cit = listReadCache.find(cacheKey);
            if (cit != listReadCache.end()) {
                ldI(cit->second, Reg::rax);
                storeResult(op.result(0));
                return;
            }
        }
        if (!hdr) {
            loadListData(op.operands[0], Reg::rsi);
            e().testRR(Reg::rsi, Reg::rsi);
            e().jcc(Cond::z, slow);
            e().movMR(Reg::rcx, Reg::rsi, kExtraOff);
            e().testRR(Reg::rcx, Reg::rcx);
            e().jcc(Cond::nz, slow);
        }
        // hdr ありの場合 ok=0 は lenSlot=0 なので、下の bounds 検査が
        // 必ず slow へ落ちる（header ok の per-read 検査を省略）。
        if (ip.kind == ListIndexPlan::Const) {
            if (hdr)
                e().movMR32(Reg::rcx, Reg::rbp, hdr->lenSlot);
            else
                e().movMR32(Reg::rcx, Reg::rsi, kLenOff);
            if (ip.uoff <= 0x7fffffffULL) {
                e().cmpImm(Reg::rcx, static_cast<int32_t>(ip.uoff));
                e().jcc(Cond::be, slow);
            } else {
                e().movImm64(Reg::rax, static_cast<int64_t>(ip.uoff));
                e().cmpRR(Reg::rax, Reg::rcx);
                e().jcc(Cond::ae, slow);
            }
            if (hdr)
                e().movMR(Reg::rcx, Reg::rbp, hdr->itemsSlot);
            else
                e().movMR(Reg::rcx, Reg::rsi, kItemsOff);
            const uint64_t byteOff = ip.uoff * 8;
            if (byteOff <= 0x7fffffffULL) {
                e().movMR(Reg::rax, Reg::rcx,
                          static_cast<int32_t>(byteOff));
            } else {
                e().movImm64(Reg::rdx, static_cast<int64_t>(ip.uoff));
                e().shlImm(Reg::rdx, 3);
                e().addRR(Reg::rcx, Reg::rdx);
                e().movMR(Reg::rax, Reg::rcx, 0);
            }
        } else {
            if (ip.kind == ListIndexPlan::BoxF) {
                ldD(*ip.f64v, Xmm::xmm0);
            } else if (ip.kind == ListIndexPlan::FromInt) {
                loadIntNorm(*ip.intv, Reg::rax);
                e().subImm(Reg::rax, 1);
            } else if (hasIdx) {
                loadAsBits(op.operands[1]);
                if (!strongNonNanProof(op.operands[1])) {
                    e().movImm64(Reg::rcx,
                                 static_cast<int64_t>(kNumBitsLimit));
                    e().cmpRR(Reg::rax, Reg::rcx);
                    e().jcc(Cond::ge, slow);
                }
                e().movqToXmm(Xmm::xmm0, Reg::rax);
            } else {
                e().movImm64(Reg::rax, static_cast<int64_t>(val::kNan));
                e().movImm64(Reg::rcx,
                             static_cast<int64_t>(kNumBitsLimit));
                e().cmpRR(Reg::rax, Reg::rcx);
                e().jcc(Cond::ge, slow);
                e().movqToXmm(Xmm::xmm0, Reg::rax);
            }
            if (ip.kind != ListIndexPlan::FromInt) {
                e().cvttsd2si(Reg::rax, Xmm::xmm0);
                e().subImm(Reg::rax, 1);
            }
            if (hdr)
                e().movMR32(Reg::rdx, Reg::rbp, hdr->lenSlot);
            else
                e().movMR32(Reg::rdx, Reg::rsi, kLenOff);
            e().cmpRR(Reg::rax, Reg::rdx);
            e().jcc(Cond::ae, slow);
            if (hdr)
                e().movMR(Reg::rcx, Reg::rbp, hdr->itemsSlot);
            else
                e().movMR(Reg::rcx, Reg::rsi, kItemsOff);
            e().movMRIdx(Reg::rax, Reg::rcx, Reg::rax, 0);
        }
        e().jmp(done);
        e().bind(slow);
        {
            if (ip.kind == ListIndexPlan::FromInt) {
                // from_int は elide されているので i32 から索引 bits を作る。
                loadIntNorm(*ip.intv, Reg::rax);
                e().cvtsi2sd(Xmm::xmm0, Reg::rax);
                e().movqFromXmm(Reg::rdx, Xmm::xmm0);
            } else if (hasIdx) {
                if (ip.kind == ListIndexPlan::BoxF) {
                    // box.f は fast path 用に elide 済み。helper へは
                    // 元の f64 から boxed bits を再構成して渡す。
                    ldD(*ip.f64v, Xmm::xmm0);
                    boxXmm0ToRax();
                } else {
                    loadAsBits(op.operands[1]);
                }
                e().movRR(Reg::rdx, Reg::rax);
            } else {
                e().movImm64(Reg::rdx, static_cast<int64_t>(val::kNan));
            }
            e().movRR(Reg::rdi, Reg::rbx);
            loadListPtr(op.operands[0], Reg::rsi);
            callSym((void*)&xyo_list_item);
        }
        e().bind(done);
        stI(op.result(0), Reg::rax);
        if (!cacheKey.empty() &&
            slotWritableValue(op.result(0)))
            listReadCache[cacheKey] = op.result(0);
        return;
    }
    if (n == "xyo.list.itemnum") {
        callList((void*)&xyo_list_itemnum, 1);
        stI(op.result(0), Reg::rax);
        return;
    }
    if (n == "xyo.list.length") {
        // fast: list!=null なら len を u32→u64→double bitcast（NaN 不可能）。
        // helper は boxed 数値を返すので意味論は同一。
        constexpr int32_t kVarListOff =
            static_cast<int32_t>(offsetof(xyo::Variable, list));
        constexpr int32_t kLenOff =
            static_cast<int32_t>(offsetof(xyo::SList, len));
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        loadListData(op.operands[0], Reg::rsi);
        e().testRR(Reg::rsi, Reg::rsi);
        e().jcc(Cond::z, slow);
        e().movMR32(Reg::rax, Reg::rsi, kLenOff);
        e().cvtsi2sd(Xmm::xmm0, Reg::rax);
        e().movqFromXmm(Reg::rax, Xmm::xmm0);
        e().jmp(done);
        e().bind(slow);
        e().movRR(Reg::rdi, Reg::rbx);
        loadListPtr(op.operands[0], Reg::rsi);
        callSym((void*)&xyo_list_length);
        e().bind(done);
        stI(op.result(0), Reg::rax);
        return;
    }
    if (n == "xyo.list.contains") {
        callList((void*)&xyo_list_contains, 1);
        stI(op.result(0), Reg::rax);
        return;
    }
    if (n == "xyo.list.contents") {
        callList((void*)&xyo_list_contents, 0);
        stI(op.result(0), Reg::rax);
        return;
    }
    // ---- 数値読み（to_num 融合済み）: helper → to_num で f64 ----
    if (n == "xyo.list.item.num" || n == "xyo.list.item.num.i") {
        // fast: list!=null && extra==null かつ索引が [1,len] なら
        // items[trunc(idx)-1] 直読み → 結果が plain なら bitcast。
        // 索引が xyo.const / xyo.box.f ならタグ検査をコンパイル時に省く。
        constexpr int32_t kLenOff =
            static_cast<int32_t>(offsetof(xyo::SList, len));
        constexpr int32_t kExtraOff =
            static_cast<int32_t>(offsetof(xyo::SList, extra));
        constexpr int32_t kItemsOff =
            static_cast<int32_t>(offsetof(xyo::SList, items));
        const ListHdrSlots* hdr = listHdrFor(op.operands[0]);
        const bool hasIdx = op.operands.size() > 1;
        const ListIndexPlan ip =
            hasIdx ? planListIndex(op.operands[1]) : ListIndexPlan{};
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        std::string cacheKey;
        if (!listReadCseOff() && n == "xyo.list.item.num" &&
            ip.kind == ListIndexPlan::Const && op.operands[0].valid() &&
            op.operands[0].op &&
            op.operands[0].op->name == "xyo.list.ptr" &&
            op.resultTypes.size() == 1) {
            const mlir::Op& lp = *op.operands[0].op;
            cacheKey = std::string(lp.attrStr("id"));
            cacheKey += '\x1f';
            cacheKey += std::string(lp.attrStr("name"));
            cacheKey += '\x1e';
            cacheKey += 'n';
            cacheKey += '\x1e';
            cacheKey += std::to_string(ip.uoff);
            auto cit = listReadCache.find(cacheKey);
            if (cit != listReadCache.end()) {
                ldD(cit->second, Xmm::xmm0);
                storeResult(op.result(0));
                return;
            }
        }
        if (!hdr) {
            loadListData(op.operands[0], Reg::rsi);
            e().testRR(Reg::rsi, Reg::rsi);
            e().jcc(Cond::z, slow);
            e().movMR(Reg::rcx, Reg::rsi, kExtraOff);
            e().testRR(Reg::rcx, Reg::rcx);
            e().jcc(Cond::nz, slow);
        }
        // hdr ありの場合 ok=0 は lenSlot=0 なので bounds 失敗 → slow。
        if (ip.kind == ListIndexPlan::Const) {
            if (hdr)
                e().movMR32(Reg::rcx, Reg::rbp, hdr->lenSlot);
            else
                e().movMR32(Reg::rcx, Reg::rsi, kLenOff);
            if (ip.uoff <= 0x7fffffffULL) {
                e().cmpImm(Reg::rcx, static_cast<int32_t>(ip.uoff));
                e().jcc(Cond::be, slow);
            } else {
                e().movImm64(Reg::rax, static_cast<int64_t>(ip.uoff));
                e().cmpRR(Reg::rax, Reg::rcx);
                e().jcc(Cond::ae, slow);
            }
            if (hdr)
                e().movMR(Reg::rcx, Reg::rbp, hdr->itemsSlot);
            else
                e().movMR(Reg::rcx, Reg::rsi, kItemsOff);
            const uint64_t byteOff = ip.uoff * 8;
            if (byteOff <= 0x7fffffffULL) {
                e().movMR(Reg::rax, Reg::rcx,
                          static_cast<int32_t>(byteOff));
            } else {
                e().movImm64(Reg::rdx, static_cast<int64_t>(ip.uoff));
                e().shlImm(Reg::rdx, 3);
                e().addRR(Reg::rcx, Reg::rdx);
                e().movMR(Reg::rax, Reg::rcx, 0);
            }
        } else {
            if (ip.kind == ListIndexPlan::BoxF) {
                ldD(*ip.f64v, Xmm::xmm0);
            } else if (ip.kind == ListIndexPlan::FromInt) {
                loadIntNorm(*ip.intv, Reg::rax);
                e().subImm(Reg::rax, 1);
            } else if (hasIdx) {
                loadAsBits(op.operands[1]);
                if (!strongNonNanProof(op.operands[1])) {
                    e().movImm64(Reg::rcx,
                                 static_cast<int64_t>(kNumBitsLimit));
                    e().cmpRR(Reg::rax, Reg::rcx);
                    e().jcc(Cond::ge, slow);
                }
                e().movqToXmm(Xmm::xmm0, Reg::rax);
            } else {
                e().movImm64(Reg::rax, static_cast<int64_t>(val::kNan));
                e().movImm64(Reg::rcx,
                             static_cast<int64_t>(kNumBitsLimit));
                e().cmpRR(Reg::rax, Reg::rcx);
                e().jcc(Cond::ge, slow);
                e().movqToXmm(Xmm::xmm0, Reg::rax);
            }
            if (ip.kind != ListIndexPlan::FromInt) {
                e().cvttsd2si(Reg::rax, Xmm::xmm0);
                e().subImm(Reg::rax, 1);
            }
            if (hdr)
                e().movMR32(Reg::rdx, Reg::rbp, hdr->lenSlot);
            else
                e().movMR32(Reg::rdx, Reg::rsi, kLenOff);
            e().cmpRR(Reg::rax, Reg::rdx);
            e().jcc(Cond::ae, slow);
            if (hdr)
                e().movMR(Reg::rcx, Reg::rbp, hdr->itemsSlot);
            else
                e().movMR(Reg::rcx, Reg::rsi, kItemsOff);
            e().movMRIdx(Reg::rax, Reg::rcx, Reg::rax, 0);
        }
        // 結果 bits を toNumber 意味論で xmm0 へ（数値文字列は
        // numCache 直読み、未キャッシュは xyo_to_num へ）。
        emitToNumFromBits(done);
        e().bind(slow);
        {
            if (ip.kind == ListIndexPlan::FromInt) {
                loadIntNorm(*ip.intv, Reg::rax);
                e().cvtsi2sd(Xmm::xmm0, Reg::rax);
                e().movqFromXmm(Reg::rdx, Xmm::xmm0);
            } else if (hasIdx) {
                if (ip.kind == ListIndexPlan::BoxF) {
                    // box.f は fast path 用に elide 済み。helper へは
                    // 元の f64 から boxed bits を再構成して渡す。
                    ldD(*ip.f64v, Xmm::xmm0);
                    boxXmm0ToRax();
                } else {
                    loadAsBits(op.operands[1]);
                }
                e().movRR(Reg::rdx, Reg::rax);
            } else {
                e().movImm64(Reg::rdx, static_cast<int64_t>(val::kNan));
            }
            e().movRR(Reg::rdi, Reg::rbx);
            loadListPtr(op.operands[0], Reg::rsi);
            callSym((void*)&xyo_list_item);
            e().movRR(Reg::rdi, Reg::rax);
            callSym((void*)&xyo_to_num);
        }
        e().bind(done);
        stD(op.result(0), Xmm::xmm0);
        if (!cacheKey.empty() &&
            slotWritableValue(op.result(0)))
            listReadCache[cacheKey] = op.result(0);
        return;
    }
    failOp(op, "unsupported list op");
}

} // namespace xyo::native

