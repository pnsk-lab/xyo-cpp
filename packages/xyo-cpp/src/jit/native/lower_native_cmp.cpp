// xyo-cpp: native lowering — 比較（lt/gt/eq・cmp.f/.i/.guarded・int_exact_ok）。
// lower_native.cpp からの機械的分割（意味論は変更しない）。
#include "lower_native_internal.hpp"

namespace xyo::native_detail {

// xyo.int_exact_ok の意味論（lower_llvm.cpp 3815 付近）をそのまま写した
// 入口ガード。Value bits が正確な整数（nonneg 時 0<=v<=2^30、それ以外
// |v|<=2^30、-0.0 除外）なら 1。数値文字列は numState==1 のときだけ通す。
int32_t intExactOk(uint64_t bits, int32_t nonNeg) {
    using namespace xyo;
    const bool isNum = static_cast<int64_t>(bits) <
                       static_cast<int64_t>(val::kNan);
    double f;
    if (isNum) {
        std::memcpy(&f, &bits, 8);
    } else {
        bool eligible = false;
        if ((bits >> 48) == (val::kTagStr >> 48)) {
            SStr* s = reinterpret_cast<SStr*>(bits & val::kPtrMask);
            if (s) {
                if (s->loadNumState() == 0)
                    (void)cast::parseNumberStringUncached(s);
                eligible = s->loadNumState() == 1;
            }
        }
        if (!eligible) return 0;
        f = xyo_to_num(bits);
    }
    if (std::isnan(f)) return 0;
    // -0.0 は i32 輸送で +0 になるため除外。
    uint64_t fbits;
    std::memcpy(&fbits, &f, 8);
    if (fbits == 0x8000000000000000ull) return 0;
    constexpr double kBound = 1073741824.0;
    if (nonNeg) {
        if (!(f >= 0.0 && f <= kBound)) return 0;
    } else {
        if (!(std::fabs(f) <= kBound)) return 0;
    }
    if (std::trunc(f) != f) return 0;
    return 1;
}

} // namespace xyo::native_detail

namespace xyo::native {

void Lowerer::emitNumericComparablePair(const mlir::Value& a,
                                                const mlir::Value& b,
                                                Emitter::Label slow,
                                                Emitter::Label done) {
    auto emitSide = [&](const mlir::Value& v, Xmm dst,
                        Emitter::Label next) {
        Emitter::Label strCheck = e().newLabel();
        Emitter::Label hit = e().newLabel();
        ldI(v, Reg::r8);
        e().movImm64(Reg::rcx, static_cast<int64_t>(kNumBitsLimit));
        e().cmpRR(Reg::r8, Reg::rcx);
        e().jcc(Cond::ge, strCheck); // signed: negative doubles are numeric
        e().movqToXmm(dst, Reg::r8);
        e().jmp(next);
        e().bind(strCheck);
        e().movRR(Reg::rax, Reg::r8);
        e().shrImm(Reg::rax, 48);
        e().cmpImm(Reg::rax, static_cast<int32_t>(val::kTagStr >> 48));
        e().jcc(Cond::ne, slow);
        e().movRR(Reg::rax, Reg::r8);
        e().shlImm(Reg::rax, 16);
        e().shrImm(Reg::rax, 16);
        e().testRR(Reg::rax, Reg::rax);
        e().jcc(Cond::e, slow);
        e().movMR32(Reg::rdx, Reg::rax,
                    static_cast<int32_t>(offsetof(SStr, numState)));
        e().cmpImm(Reg::rdx, 1);
        e().jcc(Cond::e, hit);
        e().cmpImm(Reg::rdx, 4);
        e().jcc(Cond::ne, slow);
        e().bind(hit);
        e().movsdLoad(dst, Reg::rax,
                      static_cast<int32_t>(offsetof(SStr, numCache)));
        e().jmp(next);
    };
    Emitter::Label second = e().newLabel();
    emitSide(a, Xmm::xmm0, second);
    e().bind(second);
    emitSide(b, Xmm::xmm1, done);
}

bool Lowerer::emitCmpOp(mlir::Op& op) {
    const std::string& n = op.name;
    if (n == "xyo.lt" || n == "xyo.gt" || n == "xyo.eq") {
        void* sym = n == "xyo.lt" ? (void*)&xyo_lt
                  : n == "xyo.gt" ? (void*)&xyo_gt
                                  : (void*)&xyo_eq;
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        Emitter::Label checkNum = e().newLabel();
        Emitter::Label numericDone = e().newLabel();
        ldBitsConstNumeric(op.operands[0], Reg::r8);
        ldBitsConstNumeric(op.operands[1], Reg::r9);
        e().movImm64(Reg::rcx, kNumBitsLimit);
        e().cmpRR(Reg::r8, Reg::rcx);
        e().jcc(Cond::ae, checkNum);
        e().cmpRR(Reg::r9, Reg::rcx);
        e().jcc(Cond::ae, checkNum);
        // fast: ucomisd。素の double は生 NaN になり得ないので
        // unordered は起きず、フラグは ordered のみ。
        e().movqToXmm(Xmm::xmm0, Reg::r8);
        e().movqToXmm(Xmm::xmm1, Reg::r9);
        e().bind(numericDone);
        e().ucomisd(Xmm::xmm0, Xmm::xmm1);
        if (n == "xyo.lt") e().setcc(Cond::b, Reg::rax);
        else if (n == "xyo.gt") e().setcc(Cond::a, Reg::rax);
        else e().setcc(Cond::e, Reg::rax);
        e().movzx8to64(Reg::rax, Reg::rax);
        e().jmp(done);
        e().bind(checkNum);
        emitNumericComparablePair(op.operands[0], op.operands[1], slow,
                                  numericDone);
        e().bind(slow);
        ldI(op.operands[0], Reg::rdi);
        ldI(op.operands[1], Reg::rsi);
        callSym(sym);
        e().movsxd(Reg::rax, Reg::rax);
        e().testRR(Reg::rax, Reg::rax);
        e().setcc(Cond::ne, Reg::rax);
        e().movzx8to64(Reg::rax, Reg::rax);
        e().bind(done);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.cmp.f") {
        const int64_t pred = op.attrInt("pred");
        if (pred < 0 || pred >= 6) {
            failOp(op, "bad cmp.f predicate");
            return true;
        }
        loadF64Healed(op.operands[0], Xmm::xmm0);
        loadF64Healed(op.operands[1], Xmm::xmm1);
        e().ucomisd(Xmm::xmm0, Xmm::xmm1);
        if (pred == 5) {
            // ONE: ordered なら a!=b は ZF=0 だけでよい（heal 済みなので
            // unordered は起きない。ae&ne では a>b になってしまうバグを修正）。
            e().setcc(Cond::ne, Reg::rax);
            e().movzx8to64(Reg::rax, Reg::rax);
        } else {
            static const Cond kC[5] = {Cond::b, Cond::a, Cond::be, Cond::ae,
                                       Cond::e};
            e().setcc(kC[pred], Reg::rax);
            e().movzx8to64(Reg::rax, Reg::rax);
        }
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.cmp.guarded") {
        const int64_t pred = op.attrInt("pred");
        const bool invCmp = invertedCmpOps.count(&op) != 0;
        auto negCond = [](Cond c) -> Cond {
            switch (c) {
                case Cond::e: return Cond::ne;
                case Cond::ne: return Cond::e;
                case Cond::l: return Cond::ge;
                case Cond::ge: return Cond::l;
                case Cond::le: return Cond::g;
                case Cond::g: return Cond::le;
                case Cond::b: return Cond::ae;
                case Cond::ae: return Cond::b;
                case Cond::be: return Cond::a;
                case Cond::a: return Cond::be;
                case Cond::s: return Cond::ns;
                case Cond::ns: return Cond::s;
                case Cond::p: return Cond::np;
                case Cond::np: return Cond::p;
                default: return c;
            }
        };
        if (pred < 0 || pred >= 6 || op.operands.size() < 4) {
            failOp(op, "bad cmp.guarded");
            return true;
        }
        // 両側ビットが素の double（signed < kNan）かを検査。影の ord
        // 検査は ucomisd の unordered 伝播が担保する（heal 済みの
        // ループ運搬影は常に非 NaN、ガードが責任を持つ範囲は LLVM と
        // 同じ bits 側の検査）。
        auto ilit = cmpIntLenFuse.find(&op);
        if (ilit != cmpIntLenFuse.end()) {
            // from_int(i32) と list.length(u32) の比較は両方とも正確な
            // 整数 double なので、整数比較に特化する（to_num 影・box 化・
            // タグ検査を全部省略。list が null なら length=0）。
            const CmpIntLenFuse& f = ilit->second;
            constexpr int32_t kLenOff =
                static_cast<int32_t>(offsetof(xyo::SList, len));
            Emitter::Label haveLen = e().newLabel();
            loadListData(*f.listPtr, Reg::rsi);
            e().movImm(Reg::rdx, 0);
            e().testRR(Reg::rsi, Reg::rsi);
            e().jcc(Cond::z, haveLen);
            e().movMR32(Reg::rdx, Reg::rsi, kLenOff);
            e().bind(haveLen);
            loadIntNorm(*f.x, Reg::rax);
            if (f.fromLeft)
                e().cmpRR(Reg::rax, Reg::rdx);
            else
                e().cmpRR(Reg::rdx, Reg::rax);
            static const Cond kCI[7] = {Cond::l,  Cond::g,  Cond::le,
                                        Cond::ge, Cond::e,  Cond::ne,
                                        Cond::be};
            e().setcc(invCmp ? negCond(kCI[pred]) : kCI[pred], Reg::rax);
            e().movzx8to64(Reg::rax, Reg::rax);
            storeResult(op.result(0));
            return true;
        }
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        auto fit = cmpFromIntFuse.find(&op);
        if (fit != cmpFromIntFuse.end()) {
            const CmpFromIntFuse& f = fit->second;
            const bool g0 = boxedNumericBitsGuaranteed(op.operands[0]);
            const bool g1 = boxedNumericBitsGuaranteed(op.operands[1]);
            // fast: from_int 側は i32 から直接 cvtsi2sd（box/to_num 不要）。
            if (f.x0) {
                loadIntNorm(*f.x0, Reg::rax);
                e().cvtsi2sd(Xmm::xmm0, Reg::rax);
            }
            if (f.x1) {
                loadIntNorm(*f.x1, Reg::rax);
                e().cvtsi2sd(Xmm::xmm1, Reg::rax);
            }
            if (!g0 || !g1) {
                e().movImm64(Reg::rcx, kNumBitsLimit);
                if (!g0 && !f.x0) {
                    ldBitsConstNumeric(op.operands[0], Reg::rax);
                    e().cmpRR(Reg::rax, Reg::rcx);
                    e().jcc(Cond::ge, slow);
                }
                if (!g1 && !f.x1) {
                    ldBitsConstNumeric(op.operands[1], Reg::rax);
                    e().cmpRR(Reg::rax, Reg::rcx);
                    e().jcc(Cond::ge, slow);
                }
            }
            if (!f.x0) {
                if (f.s0) {
                    ldBitsConstNumeric(op.operands[0], Reg::rax);
                    e().movqToXmm(Xmm::xmm0, Reg::rax);
                } else {
                    loadF64Healed(op.operands[2], Xmm::xmm0);
                }
            }
            if (!f.x1) {
                if (f.s1) {
                    ldBitsConstNumeric(op.operands[1], Reg::rax);
                    e().movqToXmm(Xmm::xmm1, Reg::rax);
                } else {
                    loadF64Healed(op.operands[3], Xmm::xmm1);
                }
            }
            e().ucomisd(Xmm::xmm0, Xmm::xmm1);
            {
                Cond cc;
                if (pred == 5) {
                    cc = Cond::ne;
                } else {
                    static const Cond kC[5] = {Cond::b, Cond::a, Cond::be,
                                               Cond::ae, Cond::e};
                    cc = kC[pred];
                }
                e().setcc(invCmp ? negCond(cc) : cc, Reg::rax);
            }
            e().movzx8to64(Reg::rax, Reg::rax);
            e().jmp(done);
            e().bind(slow);
            void* sym = pred == 0 ? (void*)&xyo_lt
                      : pred == 1 ? (void*)&xyo_gt
                                  : (void*)&xyo_eq;
            if (f.x0) {
                loadIntNorm(*f.x0, Reg::rax);
                e().cvtsi2sd(Xmm::xmm0, Reg::rax);
                e().movqFromXmm(Reg::rdi, Xmm::xmm0);
            } else {
                ldI(op.operands[0], Reg::rdi);
            }
            if (f.x1) {
                loadIntNorm(*f.x1, Reg::rax);
                e().cvtsi2sd(Xmm::xmm0, Reg::rax);
                e().movqFromXmm(Reg::rsi, Xmm::xmm0);
            } else {
                ldI(op.operands[1], Reg::rsi);
            }
            callSym(sym);
            e().movsxd(Reg::rax, Reg::rax);
            e().testRR(Reg::rax, Reg::rax);
            e().setcc(invCmp ? Cond::e : Cond::ne, Reg::rax);
            e().movzx8to64(Reg::rax, Reg::rax);
            e().bind(done);
            storeResult(op.result(0));
            return true;
        }
        {
        const bool g0 = boxedNumericBitsGuaranteed(op.operands[0]);
        const bool g1 = boxedNumericBitsGuaranteed(op.operands[1]);
        const bool fused = fusedShadowCmp.count(&op) != 0;
        Emitter::Label checkNum = e().newLabel();
        Emitter::Label numericDone = e().newLabel();
        if (fused) {
            // 影 to_num は比較専用なので elide 済み。plain bits を直接
            // bitcast して比較する（素の double は非 NaN 前提）。
            ldBitsConstNumeric(op.operands[0], Reg::r8);
            ldBitsConstNumeric(op.operands[1], Reg::r9);
            if (!g0 || !g1) {
                e().movImm64(Reg::rcx, kNumBitsLimit);
                if (!g0) {
                    e().cmpRR(Reg::r8, Reg::rcx);
                    e().jcc(Cond::ge, checkNum);
                }
                if (!g1) {
                    e().cmpRR(Reg::r9, Reg::rcx);
                    e().jcc(Cond::ge, checkNum);
                }
            }
            e().movqToXmm(Xmm::xmm0, Reg::r8);
            e().movqToXmm(Xmm::xmm1, Reg::r9);
        } else {
            if (!g0 || !g1) {
                e().movImm64(Reg::rcx, kNumBitsLimit);
                if (!g0) {
                    ldBitsConstNumeric(op.operands[0], Reg::rax);
                    e().cmpRR(Reg::rax, Reg::rcx);
                    e().jcc(Cond::ge, checkNum);
                }
                if (!g1) {
                    ldBitsConstNumeric(op.operands[1], Reg::rax);
                    e().cmpRR(Reg::rax, Reg::rcx);
                    e().jcc(Cond::ge, checkNum);
                }
            }
            // fast: 影 f64 を直接比較。入力は toNumber 意味で非 NaN。
            loadF64Healed(op.operands[2], Xmm::xmm0);
            loadF64Healed(op.operands[3], Xmm::xmm1);
        }
        e().bind(numericDone);
        e().ucomisd(Xmm::xmm0, Xmm::xmm1);
        {
            Cond cc;
            if (pred == 5) {
                // ordered なら ONE は ne（ZF=0）だけでよい。
                cc = Cond::ne;
            } else {
                static const Cond kC[5] = {Cond::b, Cond::a, Cond::be,
                                           Cond::ae, Cond::e};
                cc = kC[pred];
            }
            e().setcc(invCmp ? negCond(cc) : cc, Reg::rax);
        }
        e().movzx8to64(Reg::rax, Reg::rax);
        e().jmp(done);
        // numeric strings / mixed plain numbers: use the cached numeric
        // value; non-numeric strings still fall through to the helper.
        e().bind(checkNum);
        emitNumericComparablePair(op.operands[0], op.operands[1], slow,
                                  numericDone);
        // slow: bits どうしを helper へ（Scratch 比較の全意味論）。
        e().bind(slow);
        void* sym = pred == 0 ? (void*)&xyo_lt
                  : pred == 1 ? (void*)&xyo_gt
                  : pred == 4 ? (void*)&xyo_eq
                              : nullptr;
        if (!sym) {
            // pred 2/3/5（le/ge/one）は文字列の字句比較を正確に合成
            // できない。生成されるのは 0/1/4 だけの前提なので、それ以外
            // はコンパイル自体を落として interp へ回す（間違った結果を
            // 出すよりは安全）。
            failOp(op, "cmp.guarded: unsupported predicate");
            return true;
        } else {
            ldI(op.operands[0], Reg::rdi);
            ldI(op.operands[1], Reg::rsi);
            callSym(sym);
            e().movsxd(Reg::rax, Reg::rax);
            e().testRR(Reg::rax, Reg::rax);
            e().setcc(invCmp ? Cond::e : Cond::ne, Reg::rax);
            e().movzx8to64(Reg::rax, Reg::rax);
        }
        e().bind(done);
        storeResult(op.result(0));
        return true;
        }
    }
    if (n == "xyo.int_exact_ok") {
        if (op.operands.empty()) {
            failOp(op, "int_exact_ok needs 1 operand");
            return true;
        }
        // fast: 素の double が |f| <= 2^30 の有限整数（-0.0 は不可、
        // nonneg なら f>=0）なら helper を呼ばない。タグ付き/NaN 等は
        // helper へ（string numState の更新も helper に任せる）。
        const bool nonneg = op.attrInt("nonneg") != 0;
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        ldI(op.operands[0], Reg::rdi);
        e().movImm64(Reg::rcx, kNumBitsLimit);
        e().cmpRR(Reg::rdi, Reg::rcx);
        e().jcc(Cond::ge, slow);
        e().movRR(Reg::rax, Reg::rdi);
        e().movqToXmm(Xmm::xmm0, Reg::rax);
        e().ucomisd(Xmm::xmm0, Xmm::xmm0);
        e().jcc(Cond::p, slow);      // NaN
        // -0.0 除外
        e().movImm64(Reg::rcx,
                     static_cast<int64_t>(0x8000000000000000ull));
        e().cmpRR(Reg::rdi, Reg::rcx);
        e().jcc(Cond::e, slow);
        // |f| <= 1073741824.0
        e().movqFromXmm(Reg::rax, Xmm::xmm0);
        e().shlImm(Reg::rax, 1);
        e().shrImm(Reg::rax, 1);
        e().movqToXmm(Xmm::xmm1, Reg::rax);
        loadDConst(Xmm::xmm2, 1073741824.0);
        e().ucomisd(Xmm::xmm1, Xmm::xmm2);
        e().jcc(Cond::a, slow);
        if (nonneg) {
            e().xorpdZero(Xmm::xmm2);
            e().ucomisd(Xmm::xmm0, Xmm::xmm2);
            e().jcc(Cond::b, slow);  // f < 0
        }
        // trunc(f) == f
        e().roundsd(Xmm::xmm1, Xmm::xmm0, 3);
        e().ucomisd(Xmm::xmm1, Xmm::xmm0);
        e().jcc(Cond::p, slow);
        e().jcc(Cond::ne, slow);
        e().movImm(Reg::rax, 1);
        e().jmp(done);
        e().bind(slow);
        e().movImm32signext(Reg::rsi, nonneg ? 1 : 0);
        callSym((void*)&native_detail::intExactOk);
        e().movsxd(Reg::rax, Reg::rax);
        e().testRR(Reg::rax, Reg::rax);
        e().setcc(Cond::ne, Reg::rax);
        e().movzx8to64(Reg::rax, Reg::rax);
        e().bind(done);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.cmp.i") {
        const int64_t pred = op.attrInt("pred");
        if (pred < 0 || pred >= 7) {
            failOp(op, "bad cmp.i predicate");
            return true;
        }
        const bool invCmp = invertedCmpOps.count(&op) != 0;
        auto negCond = [](Cond c) -> Cond {
            switch (c) {
                case Cond::e: return Cond::ne;
                case Cond::ne: return Cond::e;
                case Cond::l: return Cond::ge;
                case Cond::ge: return Cond::l;
                case Cond::le: return Cond::g;
                case Cond::g: return Cond::le;
                case Cond::b: return Cond::ae;
                case Cond::ae: return Cond::b;
                case Cond::be: return Cond::a;
                case Cond::a: return Cond::be;
                default: return c;
            }
        };
        static const Cond kC[7] = {Cond::l,  Cond::g,  Cond::le, Cond::ge,
                                   Cond::e,  Cond::ne, Cond::be};
        if (op.operands.size() >= 2 && op.operands[1].op &&
            op.operands[1].op->name == "xyo.const.i") {
            const int64_t v = op.operands[1].op->attrInt("v");
            if (v >= -2147483648LL && v <= 2147483647LL) {
                loadIntNorm(op.operands[0], Reg::rax);
                e().cmpImm(Reg::rax, static_cast<int32_t>(v));
                e().setcc(invCmp ? negCond(kC[pred]) : kC[pred], Reg::rax);
                e().movzx8to64(Reg::rax, Reg::rax);
                storeResult(op.result(0));
                return true;
            }
        }
        loadIntNorm(op.operands[0], Reg::rax);
        loadIntNorm(op.operands[1], Reg::rcx);
        e().cmpRR(Reg::rax, Reg::rcx);
        e().setcc(invCmp ? negCond(kC[pred]) : kC[pred], Reg::rax);
        e().movzx8to64(Reg::rax, Reg::rax);
        storeResult(op.result(0));
        return true;
    }
    return false;
}

} // namespace xyo::native

