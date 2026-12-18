// xyo-cpp: closedform.hpp — Project SAIKYO の polynomial invariants による
// 非線形ループの閉形式（closed form）特殊化の検出器。
//
//   repeat <n>
//     set <v> to <多項式式>     （変数×変数・変数^定数を含んでもよい）
//     change <v> by <多項式式>
//
// matpow が扱えない「変数×変数」を含む純粋多項式ループを SAIKYO の
// 証明器（離散 Bernstein + integer 範囲証明）に渡し、証明できた
// 変数だけ Newton 級数の参照評価で直接最終値へ置き換える。
//
// 安全性の構造は matpow と同じ:
//   * コンパイル時: SAIKYO が「全反復の全中間値が binary64 厳密整数」
//     を証明したときだけプランを作る。UNKNOWN は不採用（反証ではない）。
//   * 実行時: 初期値が証明ドメイン（整数・範囲・合同式・+0 のみ）に
//     入るかを検査し、外れれば逐次ループへフォールバックする。
//
// 受理条件（v1、保守側）:
//   * 本体は data_setvariableto / data_changevariableby のみ
//     （内側ループ・分岐・手続き・リスト・センシング・乱数は拒否）。
//   * RHS は整数リテラル・data_variable・+ - * · ^(整数定数) のみ。
//   * TIMES は整数定数、または data_variable 1 つ（w へマップ）。
//   * 状態変数は最大 4（w を使うなら 3）。SAIKO の変数は x,y,z,w。
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace xyo {

struct Block;
struct BlockField;
struct Blocks;

namespace jit {

/// 状態変数の上限（SAIKYO は x,y,z,w の 4 変数。w は loop upper 用）。
inline constexpr int kClosedFormMaxVars = 4;

struct ClosedFormPlan {
    const Block* loop = nullptr;
    /// 状態変数（VARIABLE フィールド、x,y,z[,w] 順）。
    std::vector<const BlockField*> vars;
    /// 本体が実際に書き込む変数。
    std::vector<char> written;
    /// matpow と同じ型写像（-1 = 算術、j = 初期値 j の型を引き継ぐ）。
    std::vector<int32_t> postSrc;
    /// TIMES が変数のとき、その変数の状態添字（w への書き込みは拒否）。
    int32_t boundVar = -1;
    /// TIMES が整数定数のときの値（boundVar < 0 のとき有効）。
    int64_t constTimes = 0;
    /// 書き戻す変数ごとの証明書 blob（index は vars の添字、
    /// 未書き込みは空）。emit は blob を定数グローバルに埋め込む。
    std::vector<std::vector<uint8_t>> blobs;
};

/// `loop` が SAIKYO で閉形式化できる `control_repeat` なら plan を返す。
/// 不可なら nullopt と理由（why 非 null のとき）。
/// XYO_SAIKYO 未ビルド・`XYO_SAIKYO=0` では必ず拒否。
std::optional<ClosedFormPlan> analyzeClosedForm(Blocks& blocks,
                                              const Block* loop,
                                              std::string* why);

}  // namespace jit
}  // namespace xyo
