// xyo-cpp: native lowering — 変換と論理（const・to_num/from_num/int/bool/select）.
// lower_native.cpp からの機械的分割（意味論は変更しない）。
#include "lower_native_internal.hpp"

namespace xyo::native {

bool Lowerer::emitConvOp(mlir::Op& op) {
    const std::string& n = op.name;
    if (n == "xyo.const") {
        emitConstBits(op, Reg::rax);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.const.f64") {
        const mlir::Attr* a = op.attr("d");
        double d = 0.0;
        if (a) {
            if (a->isDouble()) d = a->d;
            else if (a->isInt()) d = static_cast<double>(a->i);
        }
        loadDConst(Xmm::xmm0, d);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.const.i") {
        e().movImm(Reg::rax, op.attrInt("v"));
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.to_num") {
        // 定数は toNumber をコンパイル時に畳む（数値定数・数値文字列・
        // 非数値文字列の NaN まで constNum が同じ値を返す）。
        double dc = 0.0;
        if (!op.operands.empty() && constNum(op.operands[0], &dc)) {
            loadDConst(Xmm::xmm0, dc);
            storeResult(op.result(0));
            return true;
        }
        // fast: 数値 bits が静的に証明できるならタグ検査ごと省略して
        // ビット写像だけ（from_int / 数値 const / 数値リストの item）。
        if (boxedNumericBitsGuaranteed(op.operands[0])) {
            ldI(op.operands[0], Reg::rax);
            e().movqToXmm(Xmm::xmm0, Reg::rax);
            storeResult(op.result(0));
            return true;
        }
        // fast: 素の double は bitcast するだけ。タグ付きのみ helper。
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        ldI(op.operands[0], Reg::rax);
        e().movImm64(Reg::rcx, kNumBitsLimit);
        e().cmpRR(Reg::rax, Reg::rcx);
        e().jcc(Cond::ge, slow);
        e().movqToXmm(Xmm::xmm0, Reg::rax);
        e().jmp(done);
        e().bind(slow);
        e().movRR(Reg::rdi, Reg::rax);
        callSym((void*)&xyo_to_num);
        e().bind(done);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.from_num" || n == "xyo.box.f") {
        // numCanonical と同じ: 生 NaN → kNan、それ以外は bitcast。
        // 入力が非 NaN と静的に証明できるなら NaN 検査ごと省く。
        ldD(op.operands[0], Xmm::xmm0);
        if (f64IsNonNan(op.operands[0]))
            e().movqFromXmm(Reg::rax, Xmm::xmm0);
        else
            boxXmm0ToRax();
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.from_int") {
        loadIntNorm(op.operands[0], Reg::rax);
        e().cvtsi2sd(Xmm::xmm0, Reg::rax);
        // !xyo.value 結果は素の double ビットを整数レジスタ経由で
        // スロットへ置く（LLVM は bitcast(SIToFP) と同じ）。
        e().movqFromXmm(Reg::rax, Xmm::xmm0);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.to_int") {
        // 素の double は直接 cvtt。タグ付きは toNumber 経由だが、数値
        // 文字列は numCache 直読みをインライン化する（sieve の flags は
        // 数値文字列要素を to_int するため）。
        const mlir::Value& in = op.operands[0];
        const mlir::Value out = op.result(0);
        if (in.type == mlir::Type::f64()) {
            ldD(in, Xmm::xmm0);
            if (!f64IsNonNan(in)) healXmm(Xmm::xmm0);
        } else {
            ldI(in, Reg::rax);
            Emitter::Label done = e().newLabel();
            emitToNumFromBits(done);
            e().bind(done);
        }
        if (out.type == mlir::Type::i32()) {
            e().cvttsd2si32(Reg::rax, Xmm::xmm0);
            e().movsxd(Reg::rax, Reg::rax);
        } else {
            e().cvttsd2si(Reg::rax, Xmm::xmm0);
        }
        stI(out, Reg::rax);
        return true;
    }
    if (n == "xyo.truthy") {
        ldI(op.operands[0], Reg::rdi);
        callSym((void*)&xyo_truthy);
        e().movsxd(Reg::rax, Reg::rax);
        e().testRR(Reg::rax, Reg::rax);
        e().setcc(Cond::ne, Reg::rax);
        e().movzx8to64(Reg::rax, Reg::rax);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.boolval") {
        ldI(op.operands[0], Reg::rcx);
        e().movImm64(Reg::rdx, static_cast<int64_t>(val::kFalse));
        e().movImm64(Reg::rax, static_cast<int64_t>(val::kTrue));
        e().testRR(Reg::rcx, Reg::rcx);
        e().cmovcc(Cond::e, Reg::rax, Reg::rdx);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.and" || n == "xyo.or" || n == "xyo.band" ||
        n == "xyo.bor") {
        // !xyo.value オペランドのときは truthy 強制 (bits!=0 && bits!=kFalse)。
        // 第1項は退避（第2項の loadBool が rax を使うため）。
        const int32_t t0 = allocSlot();
        if (op.operands[0].type == mlir::Type::boolean()) {
            ldI(op.operands[0], Reg::rax);
        } else {
            loadBool(op.operands[0]);
        }
        e().movRM(Reg::rbp, t0, Reg::rax);
        if (op.operands[1].type == mlir::Type::boolean()) {
            ldI(op.operands[1], Reg::rcx);
        } else {
            loadBool(op.operands[1]);
            e().movRR(Reg::rcx, Reg::rax);
        }
        e().movMR(Reg::rax, Reg::rbp, t0);
        if (n == "xyo.and" || n == "xyo.band")
            e().andRR(Reg::rax, Reg::rcx);
        else
            e().orRR(Reg::rax, Reg::rcx);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.not" || n == "xyo.bnot") {
        if (op.operands[0].type == mlir::Type::boolean()) {
            ldI(op.operands[0], Reg::rax);
            e().xorImm(Reg::rax, 1);
        } else {
            // LLVM と同じ強制変換: bits != 0 かつ bits != kFalse なら真。
            loadBool(op.operands[0]);
            e().xorImm(Reg::rax, 1);
        }
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.select") {
        // 条件は別スロットへ正規化してから評価。
        loadBool(op.operands[0]);
        const int32_t condTmp = allocSlot();
        e().movRM(Reg::rbp, condTmp, Reg::rax);
        ldI(op.operands[1], Reg::rcx); // true 値
        ldI(op.operands[2], Reg::rdx); // false 値
        e().movMR(Reg::rax, Reg::rbp, condTmp);
        e().testRR(Reg::rax, Reg::rax);
        e().cmovcc(Cond::ne, Reg::rdx, Reg::rcx);
        e().movRR(Reg::rax, Reg::rdx);
        storeResult(op.result(0));
        return true;
    }
    return false;
}

} // namespace xyo::native

