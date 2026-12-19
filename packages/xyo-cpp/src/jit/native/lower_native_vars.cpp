// xyo-cpp: native lowering — 変数アクセス（getvar/setvar・ストア転送）.
// lower_native.cpp からの機械的分割（意味論は変更しない）。
#include <cstdlib>
#include "lower_native_internal.hpp"
#include "../../core/jsnum.hpp"

namespace xyo::native {

// 数値として完全に等価な表現なら boxed 数値へ正規化する。数値はそのまま
// （最頻路・分岐のみ）。文字列は数値化でき、かつ Scratch の正準表記
// （jsnum::toString16）と完全一致する場合だけ数値へ置き換える。この
// とき型以外の Scratch 上の観測意味論（比較・算術・文字列化）は不変。
extern "C" uint64_t xyo_native_canonical_number(uint64_t bits) {
    Value v{bits};
    if (v.isNumber()) return bits;
    if (!v.isString()) return bits;
    SStr* s = v.asStrPtr();
    if (!s) return bits;  // 空文字列は数値比較では非数値
    const double d = cast::toNumber(v);
    if (d != d) return bits;
    const std::u16string canon = jsnum::toString16(d);
    if (canon.size() != s->len) return bits;
    for (size_t i = 0; i < canon.size(); ++i)
        if (canon[i] != s->unitAt(static_cast<uint32_t>(i))) return bits;
    return Value::num(d).bits;
}

bool Lowerer::emitVarOp(mlir::Op& op) {
    const std::string& n = op.name;
    if (n == "xyo.getvar") {
        const uint32_t idx = slotFor(std::string(op.attrStr("id")),
                                     std::string(op.attrStr("name")), false);
        // ストア転送: 同一直線区間で直近に書いた SSA 値が分かっていれば
        // 変数メモリの再読を省く。forward 値は「書いたときの bits と
        // 完全に同一」なので意味論は不変。
        if (vfwDebugEnv())
            std::fprintf(stderr, "[vfw] getvar %.*s entries=%zu hit=%d\n",
                         static_cast<int>(op.attrStr("name").size()),
                         op.attrStr("name").data(), varFw.size(),
                         int(varFw.count(idx)));
        static const bool vfwOff = [] {
            const char* v = std::getenv("XYO_NATIVE_NOVFW");
            return v && v[0] == '1';
        }();
        auto it = vfwOff ? varFw.end() : varFw.find(idx);
        if (it != varFw.end()) {
            const mlir::Value& fv = it->second;
            if (fv.valid() && fv.type == mlir::Type::value()) {
                ldI(fv, Reg::rax);
                storeResult(op.result(0));
                return true;
            }
            // f64 shadow しか無いときはビットを movq 経由で復元できる
            // が、書き込み側は box 済み bits を持っていることが多いので
            // 保守的にフォワードしない。
        }
        loadVarPtr(idx, Reg::r8);
        e().movMR(Reg::rax, Reg::r8,
                  static_cast<int32_t>(offsetof(Variable, value)));
        // load した値も転送ソースになり得る（getvar; getvar の連鎖）。
        if (!op.resultTypes.empty()) varFw[idx] = op.result(0);
        storeResult(op.result(0));
        return true;
    }
    if (n == "xyo.setvar") {
        const uint32_t idx = slotFor(std::string(op.attrStr("id")),
                                     std::string(op.attrStr("name")), false);
        loadVarPtr(idx, Reg::r8);
        ldI(op.operands[0], Reg::rax);
        e().movRM(Reg::r8, static_cast<int32_t>(offsetof(Variable, value)),
                  Reg::rax);
        // 実行時の変数解決は id 不在時に name へフォールバックするため、
        // 別スロットが同じ Variable を指し得る（例: ("g","local") と
        // ("vl","local") が同一の local 変数へ解決される）。転送キャッシュ
        // はスロットではなく実 Variable に束縛されるので、この書込みで
        // 他スロットの転送は全て破棄する。同一スロットへの書戻し転送だけ
        // 残す（value 型オペランドのみ safe: i32/i64 は ldI が箱化する）。
        varFw.clear();
        if (!op.operands.empty() &&
            op.operands[0].type == mlir::Type::value()) {
            varFw[idx] = op.operands[0];
            if (vfwDebugEnv())
                std::fprintf(stderr, "[vfw] setvar %.*s -> fwd\n",
                             static_cast<int>(op.attrStr("name").size()),
                             op.attrStr("name").data());
        } else {
            if (vfwDebugEnv())
                std::fprintf(stderr, "[vfw] setvar %.*s (non-value type)\n",
                             static_cast<int>(op.attrStr("name").size()),
                             op.attrStr("name").data());
        }
        return true;
    }
    return false;
}

} // namespace xyo::native

