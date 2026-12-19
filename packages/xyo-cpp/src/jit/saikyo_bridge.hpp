// xyo-cpp: Project SAIKYO 解析ライブラリへの no-exception ブリッジ。
//
// SAIKYO（monorepo の packages/saikyo-fp）は例外を使うため `-fexceptions` で別ライブラリ
// としてコンパイルされる（CMake の saikyo_bridge）。このヘッダは例外を
// 伝えない C++ API を公開し、すべての失敗は std::optional / エラー文字列で
// 返る。ホスト側（-fno-exceptions）から安全に呼べる。
//
// XYO_SAIKYO 未定義のビルドでは available()==false で全関数が即座に
// 「未対応」を返す（実装は CMake で切替）。
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace xyo { struct Value; }

namespace xyo::jit::saikyo {

/// ライブラリがリンクされているか。OFF ビルドでは常に false。
bool available();

/// SAIKYO の flow DSL は変数を x,y,z,w の 4 つに限定する。
inline constexpr int kMaxVars = 4;

/// 入力変数の整数範囲（binary64 の厳密整数、+0 のみ）。lo<=hi で
/// |値| <= 2^53 以内であること。未使用変数は lo==hi==0 で良い。
struct InputBox {
    int64_t lo = 0;
    int64_t hi = 0;
};

/// 多項式ループ証明の結果。`proved` のとき `evaluate` で閉形式の
/// 参照評価（数値）が取れる。失敗理由は reason に入る。
struct LoopProof {
    bool proved = false;
    std::string reason;
};

/// `source` は SAIKYO flow DSL のプログラム本文。例:
///   "for i in 0..w {y=y+x*x; x=x+1;} return y;"
/// 入力は variables x,y,z,w の順に `inputs[i]` の整数箱で与える。
/// 解析には SAIKYO の polynomial invariants（離散 Bernstein + 証明）
/// を使う。証明できなければ proved=false（反証ではなく UNKNOWN）。
std::optional<LoopProof> analyzePolynomialLoop(const std::string& source,
                                             const std::vector<InputBox>& inputs);

/// evaluate の引数は variables x,y,z,w の具体的な整数初期値。
/// 証明済み証明書に対してのみ有効。返り値は IEEE binary64。
std::optional<double> evaluatePolynomialLoop(const std::string& source,
                                             const std::vector<InputBox>& inputs,
                                             const std::vector<int64_t>& point);

// --- 証明書のシリアライズ / JIT ランタイム -------------------------------
//
// polynomial invariants の Certificate を JIT 定数グローバルへ埋め込める
// バイト列へ落とす。評価は `xyo_saikyo_eval`（C ABI、例外を越えない）が
// 初期値と反復回数の証明ドメインを再検査してから行う — ドメイン外では
// 必ず「逐次へ」を返し、間違った加速はしない。

struct Cert {
    /// 直列化済み証明書（生成元の Arena/Program とは独立に生存する）。
    std::vector<uint8_t> blob;
    /// cert.inputs[i]（x,y,z,w 順）。実行時ガードが同じ契約を検査する。
    std::vector<InputBox> inputs;
    uint64_t maxIterations = 0;
    bool proved = false;
    std::string reason;
};

/// `source` を解析して、証明できた場合に評価用 blob を返す。
/// `result` は flow DSL の返り値（例 "y"）。失敗は proved=false で
/// reason に理由が入る。
std::optional<Cert> certifyPolynomialLoop(const std::string& source,
                                          const std::vector<InputBox>& inputs);

/// JIT ランタイム helper（kRtSymbols 登録用）。
///   blob/blobLen : Cert::blob の中身（定数グローバル）
///   vars[i]      : 状態変数 x,y,z の Value*（x=0,y=1,z=2。最大 3 個。
///                  w は反復回数の upper として使うので状態変数には使わない）
///   wSlot        : bound（loop upper）に使う状態変数の添字、-1 = TIMES が
///                  定数（count 式に代入される変数は vars から読む）
///   trip         : 実行反復回数（emit 側で floor(n+0.5) に確定済み）
///   written[i]   : 書き戻す変数フラグ（0/1）
///   postSrc[i]   : matpow と同じ型写像（-1=算術、j=初期値 j の型を引き継ぐ）
///   out[i]       : 結果の f64（ret==1 のとき有効）
/// 戻り値: 0=逐次フォールバック、1=out 有効、2=0 反復（書き込み無し）。
extern "C" int xyo_saikyo_eval(void* ctx, const uint8_t* blob,
                               int64_t blobLen,
                               const xyo::Value* const* vars, int64_t k,
                               int64_t wSlot, int64_t trip,
                               const uint8_t* written, const int32_t* postSrc,
                               double* out);

} // namespace xyo::jit::saikyo
