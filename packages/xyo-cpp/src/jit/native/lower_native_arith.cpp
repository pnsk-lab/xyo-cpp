// xyo-cpp: native lowering — 算術（boxed/.f/.i fast path・mod・round・mathop）.
// lower_native.cpp からの機械的分割（意味論は変更しない）。
#include "lower_native_internal.hpp"

namespace xyo::native {

bool Lowerer::emitArithOp(mlir::Op& op) {
    const std::string& n = op.name;
    if (n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul" ||
        n == "xyo.div" || n == "xyo.mod") {
        void* sym = n == "xyo.add" ? (void*)&xyo_add
                  : n == "xyo.sub" ? (void*)&xyo_sub
                  : n == "xyo.mul" ? (void*)&xyo_mul
                  : n == "xyo.div" ? (void*)&xyo_div
                                   : (void*)&xyo_mod;
        if (n != "xyo.mod") {
            double id0 = 0.0, id1 = 0.0;
            const bool isC0 = constNum(op.operands[0], &id0);
            const bool isC1 = constNum(op.operands[1], &id1);
            // 1.0 倍・1.0 除算は非 NaN 数値ならビット同一。
            if ((n == "xyo.mul" || n == "xyo.div") && isC1 &&
                id1 == 1.0 && strongNonNanProof(op.operands[0])) {
                ldI(op.operands[0], Reg::rax);
                storeResult(op.result(0));
                return true;
            }
            if (n == "xyo.mul" && isC0 && id0 == 1.0 &&
                strongNonNanProof(op.operands[1])) {
                ldI(op.operands[1], Reg::rax);
                storeResult(op.result(0));
                return true;
            }
            double cd0 = id0, cd1 = id1;
            if (isC0 && isC1) {
                double r = 0.0;
                if (n == "xyo.add") r = cd0 + cd1;
                else if (n == "xyo.sub") r = cd0 - cd1;
                else if (n == "xyo.mul") r = cd0 * cd1;
                else r = cd0 / cd1;
                if (!std::isnan(r)) {
                    uint64_t bits = 0;
                    std::memcpy(&bits, &r, 8);
                    e().movImm64(Reg::rax,
                                 static_cast<int64_t>(bits));
                    storeResult(op.result(0));
                    return true;
                }
            }
        }
        if (n == "xyo.mod") {
            // guarded 融合: mod(floor(div(x, K)), M) が K=2^k (k>=0),
            // M=2^m (1<=M<=2^52) のとき、0 < x < 2^52 の素の数値なら
            // (trunc(x) >> k) & (M-1) で bit-for-bit 同じ。ガード失敗時は
            // 既存の汎用 mod 経路へフォールバックする。
            Emitter::Label fusedDone = e().newLabel();
            bool fused = false;
            Lowerer::ModFloorDivMatch m;
            if (matchModFloorDiv(op, &m)) {
                fused = true;
                Emitter::Label generic = e().newLabel();
                // 0 < x < 2^52 だけを融合する。正の有限 double のビット
                // 表現は単調なので、(bits-1) の符号なし比較で
                // 0/負/NaN/タグ/Inf/2^52 以上を一括で弾ける。
                ldBitsConst(m.x, Reg::rax);
                e().movRR(Reg::rdx, Reg::rax);
                e().subImm(Reg::rdx, 1);
                e().movImm64(Reg::rcx,
                             static_cast<int64_t>(0x4330000000000000ull));
                e().cmpRR(Reg::rdx, Reg::rcx);
                e().jcc(Cond::ae, generic);
                e().movqToXmm(Xmm::xmm0, Reg::rax);
                e().cvttsd2si(Reg::rax, Xmm::xmm0);
                if (m.shift > 0) e().sarImm(Reg::rax, m.shift);
                if (m.mask <= 0x7fffffffULL) {
                    if (m.mask != 0)
                        e().andImm(Reg::rax,
                                   static_cast<int32_t>(m.mask));
                } else {
                    e().movImm64(Reg::rdx,
                                 static_cast<int64_t>(m.mask));
                    e().andRR(Reg::rax, Reg::rdx);
                }
                e().cvtsi2sd(Xmm::xmm0, Reg::rax);
                e().movqFromXmm(Reg::rax, Xmm::xmm0);
                storeResult(op.result(0));
                e().jmp(fusedDone);
                e().bind(generic);
                // div/floor が elide されている場合、冷たい generic 経路で
                // floor(div(x,K)) を helper により再構成して mod 汎用
                // コードへ渡す（x の型・符号・範囲は何でも正しく扱う）。
                if (m.mathOp && elidedOps.count(m.mathOp)) {
                    ldBitsConst(m.x, Reg::rax);
                    e().movRR(Reg::rdi, Reg::rax);
                    uint64_t kbits = 0;
                    std::memcpy(&kbits, &m.kd, 8);
                    e().movImm64(Reg::rsi,
                                 static_cast<int64_t>(kbits));
                    callSym((void*)&xyo_div);
                    e().movRR(Reg::rdi, Reg::rax);
                    callSym((void*)&xyo_to_num);
                    e().roundsd(Xmm::xmm0, Xmm::xmm0, 1);
                    e().movqFromXmm(Reg::rax, Xmm::xmm0);
                    e().movRM(Reg::rbp, slotOf(op.operands[0]), Reg::rax);
                }
            }
            double dc = 0.0;
            const bool hasConst = constNum(op.operands[1], &dc);
            bool constIntPath = false;
            if (hasConst) {
                const bool smallInt =
                    dc >= 1.0 && dc <= 2147483647.0 && std::floor(dc) == dc;
                // 2 冪定数（2^32 など）も emitModConstF64 の f64 正確経路
                // で idiv なしに畳める（sha256 の mod 連打）。
                const double ad = std::fabs(dc);
                const bool pow2 = std::isfinite(dc) && ad >= 1.0 &&
                                  isPow2Const(ad);
                constIntPath = smallInt || pow2;
            }
            // fast: 両辺が素の double → 整数インライン mod（定数小整数は
            // i32/and 版、それ以外は i64 srem 実行時版）。タグ付きまたは
            // 非整数/範囲外/ゼロ除数は helper（bits は r8/r9 で生存）。
            Emitter::Label helperBB = e().newLabel();
            Emitter::Label done = e().newLabel();
            double d0 = 0.0, d1 = 0.0;
            const bool c0 = constNum(op.operands[0], &d0);
            const bool c1 = constNum(op.operands[1], &d1);
            // ldBitsConst は数値文字列定数も数値 bits へ畳むので、その
            // 定数はタグ検査不要（sha256 の mod 連打で毎回 2 検査が消える）。
            const bool g0 = boxedNumericBitsGuaranteed(op.operands[0]) || c0 ||
                            strongNonNanProof(op.operands[0]);
            const bool g1 = boxedNumericBitsGuaranteed(op.operands[1]) || c1 ||
                            strongNonNanProof(op.operands[1]);
            ldBitsConst(op.operands[0], Reg::rax);
            ldBitsConst(op.operands[1], Reg::r9);
            // helper は元の被除数 bits を必要とする。タグ検査で helperBB へ
            // 分岐する前に必ず r8 へ退避する（inline mod は rax を壊す）。
            e().movRR(Reg::r8, Reg::rax);
            if (!g0 || !g1) {
                e().movImm64(Reg::rcx, kNumBitsLimit);
                if (!g0) {
                    e().cmpRR(Reg::rax, Reg::rcx);
                    e().jcc(Cond::ge, helperBB);
                }
                if (!g1) {
                    e().cmpRR(Reg::r9, Reg::rcx);
                    e().jcc(Cond::ge, helperBB);
                }
            }
            e().movqToXmm(Xmm::xmm0, Reg::rax);
            if (constIntPath) {
                bool intKnown = false;
                if (op.operands[0].op &&
                    op.operands[0].op->name == "xyo.mathop") {
                    const int64_t fn = op.operands[0].op->attrInt("op");
                    if ((fn == 1 || fn == 2) &&
                        strongNonNanProof(op.operands[0]))
                        intKnown = true;
                }
                emitModConstF64(dc, helperBB, intKnown);
            } else {
                e().movqToXmm(Xmm::xmm1, Reg::r9);
                emitModIntRuntime(helperBB);
            }
            boxResultToRax(op.result(0));
            e().jmp(done);
            e().bind(helperBB);
            {
                // Convert boxed operands inline (cached numeric strings hit
                // their numCache), then use the integer mod fast path before
                // falling back to fmod-based xyo_mod with converted bits.
                const int32_t tmpSlot = allocSlot();
                ldI(op.operands[0], Reg::rax);
                {
                    Emitter::Label cvDone = e().newLabel();
                    emitToNumFromBits(cvDone);
                    e().bind(cvDone);
                }
                healXmm(Xmm::xmm0);
                e().movsdStore(Reg::rbp, tmpSlot, Xmm::xmm0);
                ldI(op.operands[1], Reg::rax);
                {
                    Emitter::Label cvDone = e().newLabel();
                    emitToNumFromBits(cvDone);
                    e().bind(cvDone);
                }
                healXmm(Xmm::xmm0);
                e().movsdRR(Xmm::xmm1, Xmm::xmm0);
                e().movsdLoad(Xmm::xmm0, Reg::rbp, tmpSlot);
                Emitter::Label fmodSlow = e().newLabel();
                emitModIntRuntime(fmodSlow);
                boxResultToRax(op.result(0));
                e().jmp(done);
                e().bind(fmodSlow);
                e().movqFromXmm(Reg::rdi, Xmm::xmm0);
                e().movqFromXmm(Reg::rsi, Xmm::xmm1);
                callSym((void*)&xyo_mod);
                normalizeSlowRax(op.result(0));
            }
            e().bind(done);
            storeResult(op.result(0));
            if (fused) e().bind(fusedDone);
            return true;
        }
        Emitter::Label slow = e().newLabel();
        Emitter::Label done = e().newLabel();
        // オペランド bits を r8/r9 へ退避してからタグ検査。数値定数は
        // コンパイル時に畳んで素の double 即値へする（sha256 の文字列
        // 数値リテラルが slow 落ちしないように）。
        double d0 = 0.0, d1 = 0.0;
        const bool c0 = constNum(op.operands[0], &d0);
        const bool c1 = constNum(op.operands[1], &d1);
        // 第 1 オペランドは rax に置く。直前の boxed 算術の結果が rax に
        // 残っている場合、Emitter のシンボリック追跡でスロット load が
        // srem を省ける（p10 の div→floor→mod→mul→add 連鎖）。
        ldBitsConst(op.operands[0], Reg::rax);
        ldBitsConst(op.operands[1], Reg::r9);
        // 数値文字列定数は ldBitsConst が既に数値 bits へ畳んでいるため
        // タグ検査不要。
        const bool g0 = boxedNumericBitsGuaranteed(op.operands[0]) || c0 ||
                        strongNonNanProof(op.operands[0]);
        const bool g1 = boxedNumericBitsGuaranteed(op.operands[1]) || c1 ||
                        strongNonNanProof(op.operands[1]);
        if (!g0 || !g1) {
            e().movImm64(Reg::rcx, kNumBitsLimit);
            if (!g0) {
                e().cmpRR(Reg::rax, Reg::rcx);
                e().jcc(Cond::ge, slow);
            }
            if (!g1) {
                e().cmpRR(Reg::r9, Reg::rcx);
                e().jcc(Cond::ge, slow);
            }
        }
        // fast: xmm0/xmm1 に bitcast して SSE 演算。2 冪定数での除算は
        // 逆数（正確な 2 冪）の乗算と bit 単位で一致するので divsd の
        // 高レイテンシを避ける（sha256 の /256, /65536 等）。
        e().movqToXmm(Xmm::xmm0, Reg::rax);
        bool pow2DivDone = false;
        if (n == "xyo.div" && c1) {
            const double ad = std::fabs(d1);
            const double inv = d1 != 0.0 ? 1.0 / d1 : 0.0;
            if (ad >= 1.0 && isPow2Const(ad) && std::isfinite(inv)) {
                loadDConst(Xmm::xmm1, inv);
                e().mulsd(Xmm::xmm0, Xmm::xmm1);
                pow2DivDone = true;
            }
        }
        if (!pow2DivDone) {
            e().movqToXmm(Xmm::xmm1, Reg::r9);
            if (n == "xyo.add") e().addsd(Xmm::xmm0, Xmm::xmm1);
            else if (n == "xyo.sub") e().subsd(Xmm::xmm0, Xmm::xmm1);
            else if (n == "xyo.mul") e().mulsd(Xmm::xmm0, Xmm::xmm1);
            else e().divsd(Xmm::xmm0, Xmm::xmm1);
        }
        // 有限非零定数での除算は NaN を作らない（toNumber(NaN)=0 も
        // あり、分子が NaN/非数でも 0/const になる）。box の NaN 分岐を
        // 省いてビットをそのまま返す。
        const bool divConstNonNan = n == "xyo.div" && c1 &&
                                    std::isfinite(d1) && d1 != 0.0;
        // 非 NaN 数値と有限非零定数の mul/add/sub は NaN を作らない
        // （Inf±finite=Inf, Inf*finite=Inf）。box の NaN 正規化を省く。
        bool nonNanImmune = false;
        if (n == "xyo.mul" || n == "xyo.add" || n == "xyo.sub") {
            auto finiteNonzero = [&](const mlir::Value& v) {
                double d = 0.0;
                return constNum(v, &d) && std::isfinite(d) && d != 0.0;
            };
            if ((finiteNonzero(op.operands[0]) &&
                 strongNonNanProof(op.operands[1])) ||
                (finiteNonzero(op.operands[1]) &&
                 strongNonNanProof(op.operands[0])))
                nonNanImmune = true;
        }
        if (divConstNonNan || nonNanImmune)
            e().movqFromXmm(Reg::rax, Xmm::xmm0);
        else
            boxResultToRax(op.result(0));
        e().jmp(done);
        e().bind(slow);
        // Generic boxed operands: inline toNumber (including the cached
        // numeric-string path) and the same SSE op instead of a helper call.
        // The intermediate is kept in a stack slot because the second
        // conversion may call xyo_to_num (clobbers caller-saved xmm regs).
        {
            const int32_t tmpSlot = allocSlot();
            ldI(op.operands[0], Reg::rax);
            {
                Emitter::Label cvDone = e().newLabel();
                emitToNumFromBits(cvDone);
                e().bind(cvDone);
            }
            healXmm(Xmm::xmm0);
            e().movsdStore(Reg::rbp, tmpSlot, Xmm::xmm0);
            ldI(op.operands[1], Reg::rax);
            {
                Emitter::Label cvDone = e().newLabel();
                emitToNumFromBits(cvDone);
                e().bind(cvDone);
            }
            healXmm(Xmm::xmm0);
            e().movsdRR(Xmm::xmm1, Xmm::xmm0);
            e().movsdLoad(Xmm::xmm0, Reg::rbp, tmpSlot);
            if (n == "xyo.add") e().addsd(Xmm::xmm0, Xmm::xmm1);
            else if (n == "xyo.sub") e().subsd(Xmm::xmm0, Xmm::xmm1);
            else if (n == "xyo.mul") e().mulsd(Xmm::xmm0, Xmm::xmm1);
            else e().divsd(Xmm::xmm0, Xmm::xmm1);
            boxResultToRax(op.result(0));
            e().jmp(done);
        }
        e().bind(done);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.add.f" || n == "xyo.sub.f" || n == "xyo.mul.f" ||
        n == "xyo.div.f") {
        loadF64Healed(op.operands[0], Xmm::xmm0);
        double d1 = 0.0;
        const bool c1 = constNum(op.operands[1], &d1);
        const double ad = std::fabs(d1);
        const double inv = d1 != 0.0 ? 1.0 / d1 : 0.0;
        if (n == "xyo.div.f" && c1 && ad >= 1.0 && isPow2Const(ad) &&
            std::isfinite(inv)) {
            loadDConst(Xmm::xmm1, inv);
            e().mulsd(Xmm::xmm0, Xmm::xmm1);
            storeResult(op.result(0));
            return true;
        }
        loadF64Healed(op.operands[1], Xmm::xmm1);
        if (n == "xyo.add.f") e().addsd(Xmm::xmm0, Xmm::xmm1);
        else if (n == "xyo.sub.f") e().subsd(Xmm::xmm0, Xmm::xmm1);
        else if (n == "xyo.mul.f") e().mulsd(Xmm::xmm0, Xmm::xmm1);
        else e().divsd(Xmm::xmm0, Xmm::xmm1);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.mod.f") {
        {
            // fast: 定数除数が小整数/2 冪なら emitModConstF64（x - d*trunc
            // または整数 srem/and）で畳む。それ以外は実行時整数 mod。
            // 前提から外れた実行時入力は helper（canonical box → xyo_mod）。
            Emitter::Label helperBB = e().newLabel();
            Emitter::Label done = e().newLabel();
            double dc = 0.0;
            bool constFast = false;
            if (constNum(op.operands[1], &dc)) {
                const bool smallInt =
                    dc >= 1.0 && dc <= 2147483647.0 && std::floor(dc) == dc;
                const double ad = std::fabs(dc);
                const bool pow2 = std::isfinite(dc) && ad >= 1.0 &&
                                  isPow2Const(ad);
                constFast = smallInt || pow2;
            }
            loadF64Healed(op.operands[0], Xmm::xmm0);
            if (constFast) {
                emitModConstF64(dc, helperBB,
                                f64IsIntegerValued(op.operands[0]));
            } else {
                loadF64Healed(op.operands[1], Xmm::xmm1);
                emitModIntRuntime(helperBB);
            }
            e().jmp(done);
            e().bind(helperBB);
            loadF64Healed(op.operands[0], Xmm::xmm0);
            boxXmm0ToRax();
            e().movRR(Reg::rdi, Reg::rax);
            loadF64Healed(op.operands[1], Xmm::xmm0);
            boxXmm0ToRax();
            e().movRR(Reg::rsi, Reg::rax);
            callSym((void*)&xyo_mod);
            e().movqToXmm(Xmm::xmm0, Reg::rax);
            e().bind(done);
            storeResult(op.result(0));
            return true;
        }
        // 実行時整数 fast path が上位で必ず return するため、
        // ここには到達しない。
    }
    if (n == "xyo.round" || n == "xyo.round.f") {
        // Convert inline (cached strings / plain numbers) then expand jsRound
        // exactly: floor(x+0.5) with the small-value and ±0 edge cases.
        if (n == "xyo.round") {
            ldI(op.operands[0], Reg::rax);
            Emitter::Label cvDone = e().newLabel();
            emitToNumFromBits(cvDone);
            e().bind(cvDone);
            healXmm(Xmm::xmm0);
        } else {
            loadF64Healed(op.operands[0], Xmm::xmm0);
        }
        Emitter::Label done = e().newLabel();
        Emitter::Label pos = e().newLabel();
        Emitter::Label checkLarge = e().newLabel();
        e().ucomisd(Xmm::xmm0, Xmm::xmm0);
        e().jcc(Cond::p, done);          // NaN (healed for value path)
        e().xorpdZero(Xmm::xmm1);
        e().ucomisd(Xmm::xmm0, Xmm::xmm1);
        e().jcc(Cond::e, done);          // ±0 preserve sign
        e().jcc(Cond::a, pos);           // x > 0
        // x < 0
        loadDConst(Xmm::xmm1, -0.5);
        e().ucomisd(Xmm::xmm0, Xmm::xmm1);
        e().jcc(Cond::b, checkLarge);    // x < -0.5
        loadDConst(Xmm::xmm0, -0.0);     // -0.5 <= x < 0 -> -0
        e().jmp(done);
        e().bind(pos);
        loadDConst(Xmm::xmm1, 0.5);
        e().ucomisd(Xmm::xmm0, Xmm::xmm1);
        e().jcc(Cond::ae, checkLarge);   // x >= 0.5
        e().xorpdZero(Xmm::xmm0);        // 0 < x < 0.5 -> +0
        e().jmp(done);
        e().bind(checkLarge);
        loadDConst(Xmm::xmm1, 4503599627370496.0);
        e().ucomisd(Xmm::xmm0, Xmm::xmm1);
        e().jcc(Cond::ae, done);         // >= 2^52 (incl +Inf)
        loadDConst(Xmm::xmm1, -4503599627370496.0);
        e().ucomisd(Xmm::xmm0, Xmm::xmm1);
        e().jcc(Cond::be, done);         // <= -2^52 (incl -Inf)
        loadDConst(Xmm::xmm1, 0.5);
        e().addsd(Xmm::xmm0, Xmm::xmm1);
        e().roundsd(Xmm::xmm0, Xmm::xmm0, 1);
        e().bind(done);
        if (n == "xyo.round") e().movqFromXmm(Reg::rax, Xmm::xmm0);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.mathop" || n == "xyo.mathop.f") {
        static void* const kSyms[14] = {
            (void*)&xyo_math_abs,  (void*)&xyo_math_floor,
            (void*)&xyo_math_ceil, (void*)&xyo_math_sqrt,
            (void*)&xyo_math_sin,  (void*)&xyo_math_cos,
            (void*)&xyo_math_tan,  (void*)&xyo_math_asin,
            (void*)&xyo_math_acos, (void*)&xyo_math_atan,
            (void*)&xyo_math_ln,   (void*)&xyo_math_log,
            (void*)&xyo_math_exp,  (void*)&xyo_math_pow10};
        const int64_t fn = op.attrInt("op");
        if (fn < 0 || fn >= 14) {
            failOp(op, "bad mathop index");
            return true;
        }
        // abs/floor/ceil/sqrt は IEEE 演算と厳密に一致するので SSE
        // インライン（lower_llvm.cpp が intrinsic に落とすのと同じ）。
        if (fn <= 3) {
            const bool inNonNan =
                strongNonNanProof(op.operands[0]);
            if (n == "xyo.mathop") {
                ldI(op.operands[0], Reg::rax);
                if (inNonNan) {
                    // 既に素の非 NaN 数値ビットと証明済み: tag 検査と
                    // to_num slow path を省略して bitcast だけ。
                    e().movqToXmm(Xmm::xmm0, Reg::rax);
                } else {
                    e().movImm64(Reg::rcx, kNumBitsLimit);
                    e().cmpRR(Reg::rax, Reg::rcx);
                    Emitter::Label slowN = e().newLabel();
                    Emitter::Label haveX = e().newLabel();
                    e().jcc(Cond::ge, slowN);
                    e().movqToXmm(Xmm::xmm0, Reg::rax);
                    e().jmp(haveX);
                    e().bind(slowN);
                    e().movRR(Reg::rdi, Reg::rax);
                    callSym((void*)&xyo_to_num);
                    e().bind(haveX);
                }
            } else {
                loadF64Healed(op.operands[0], Xmm::xmm0);
            }
            if (fn == 0) {
                // fabs: 符号ビットを落とす（GPR 経由のビット操作）。
                e().movqFromXmm(Reg::rax, Xmm::xmm0);
                e().shlImm(Reg::rax, 1);
                e().shrImm(Reg::rax, 1);
                e().movqToXmm(Xmm::xmm0, Reg::rax);
            } else if (fn == 1) {
                e().roundsd(Xmm::xmm0, Xmm::xmm0, 1); // floor
            } else if (fn == 2) {
                e().roundsd(Xmm::xmm0, Xmm::xmm0, 2); // ceil
            } else {
                e().sqrtsd(Xmm::xmm0, Xmm::xmm0);
            }
            if (n == "xyo.mathop") {
                // floor/ceil/abs は入力変換（tag slow の to_number は
                // NaN→0）後は必ず非 NaN 数値なので直接 bits 化できる。
                // sqrt は負数で NaN になり得るため box/normalize する。
                if (fn <= 2)
                    e().movqFromXmm(Reg::rax, Xmm::xmm0);
                else
                    boxResultToRax(op.result(0));
            }
            storeResult(op.result(0));
            return true;
        }
        if (n == "xyo.mathop") {
            ldI(op.operands[0], Reg::rdi);
            callSym((void*)&xyo_to_num);
        } else {
            loadF64Healed(op.operands[0], Xmm::xmm0);
        }
        e().movRR(Reg::rdi, Reg::rbx);
        callSym(kSyms[fn]);
        if (n == "xyo.mathop") {
            if (isNonNanNormalizedResult(op.result(0))) {
                Emitter::Label ok = e().newLabel();
                e().ucomisd(Xmm::xmm0, Xmm::xmm0);
                e().jcc(Cond::np, ok);
                e().xorpdZero(Xmm::xmm0);
                e().bind(ok);
                e().movqFromXmm(Reg::rax, Xmm::xmm0);
            } else {
                callSym((void*)&xyo_num);
            }
        }
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.add.i" || n == "xyo.sub.i" || n == "xyo.mul.i") {
        // 右オペランドが int32 範囲の const.i なら即値で畳む（ループ
        // カウンタ j+1 等）。
        if ((n == "xyo.add.i" || n == "xyo.sub.i") &&
            op.operands.size() >= 2 && op.operands[1].op &&
            op.operands[1].op->name == "xyo.const.i") {
            const int64_t v = op.operands[1].op->attrInt("v");
            if (v >= -2147483648LL && v <= 2147483647LL) {
                loadIntNorm(op.operands[0], Reg::rax);
                if (n == "xyo.add.i") e().addImm(Reg::rax, static_cast<int32_t>(v));
                else e().subImm(Reg::rax, static_cast<int32_t>(v));
                storeResult(op.result(0));
                return true;
            }
        }
        loadIntNorm(op.operands[0], Reg::rax);
        loadIntNorm(op.operands[1], Reg::rcx);
        if (n == "xyo.add.i") e().addRR(Reg::rax, Reg::rcx);
        else if (n == "xyo.sub.i") e().subRR(Reg::rax, Reg::rcx);
        else e().imulRR(Reg::rax, Reg::rcx);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.div.i" || n == "xyo.mod.i") {
        // subk == -2 の mod.i は promoter の区間証明で非負が保証され、
        // LLVM 側も URem で lowering する。除数が正の 2 冪定数なら
        // 符号なし剰余は bit mask で正確に計算できる（p0 の乱数生成
        // 65536/256 mod の idiv を消す）。
        if (n == "xyo.mod.i" && op.attrInt("subk", -1) == -2 &&
            op.operands.size() >= 2 && op.operands[1].valid() &&
            op.operands[1].op && op.operands[1].op->name == "xyo.const.i") {
            const int64_t cv = op.operands[1].op->attrInt("v");
            if (cv > 0 && cv <= 0x80000000LL &&
                (cv & (cv - 1)) == 0) {
                loadIntNorm(op.operands[0], Reg::rax);
                e().andImm(Reg::rax, static_cast<int32_t>(cv - 1));
                storeResult(op.result(0));
                return true;
            }
        }
        loadIntNorm(op.operands[0], Reg::rax);
        loadIntNorm(op.operands[1], Reg::r8);
        if (n == "xyo.mod.i" && op.attrInt("subk", -1) == -2) {
            // 非負 x の unsigned 剰余（負値は promoter が弾く）。
            // divReg は RDX:RAX / r8 → 商 RAX・剰余 RDX。
            e().xorRR(Reg::rdx, Reg::rdx);
            e().divReg(Reg::r8);
            e().movRR(Reg::rax, Reg::rdx);
            storeResult(op.result(0));
            return true;
        }
        e().cqo();
        e().idivReg(Reg::r8);
        if (n == "xyo.div.i") {
            storeResult(op.result(0));
        } else {
            // Scratch mod は床剰余: srem の負剰余へ除数を足す
            //（LLVM の generic 経路と同じ式）。
            e().movRR(Reg::rax, Reg::rdx);
            Emitter::Label done = e().newLabel();
            e().testRR(Reg::rax, Reg::rax);
            e().jcc(Cond::ge, done);
            e().addRR(Reg::rax, Reg::r8);
            e().bind(done);
            storeResult(op.result(0));
        }
        return true;
    }
    return false;
}

} // namespace xyo::native

