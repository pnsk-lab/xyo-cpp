// xyo-cpp: vendored Project SAIKYO 解析ブリッジのテスト。
//   - available() の報告
//   - 証明可能なループ（x の二乗和）: proved + evaluate が逐次シミュレーションと一致
//   - 証明不能なループ（係数範囲外）: proved=false（UNKNOWN であり反証ではない）
//   - 不正入力（変数個数超過・非整数範囲・構文エラー）が例外を伝えず nullopt を返す
#include <cstdio>
#include <vector>

#include "core/value.hpp"
#include "jit/saikyo_bridge.hpp"

static int g_checks = 0, g_fail = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_fail; \
    std::printf("saikyo FAIL %d: %s\n", __LINE__, #cond); } } while (0)

int test_saikyo_main() {
    using xyo::jit::saikyo::InputBox;

#ifdef XYO_SAIKYO
    CHECK(xyo::jit::saikyo::available());

    // y = Σ_{i<w} x*x, x = x+1 — 離散 Bernstein で閉形式が証明できる。
    const char* squares = "for i in 0..w {y=y+x*x; x=x+1;} return y;";
    auto proof = xyo::jit::saikyo::analyzePolynomialLoop(
        squares, {InputBox{0, 0}, InputBox{0, 0}, InputBox{0, 0},
                  InputBox{0, 300000}});
    CHECK(proof.has_value());
    CHECK(proof && proof->proved);

    // 証明済み証明書の参照評価は素朴なシミュレーションと一致する。
    double expected = 8999955000050000.0; // Σ_{x<300000} x*x
    auto v = xyo::jit::saikyo::evaluatePolynomialLoop(
        squares, {InputBox{0, 0}, InputBox{0, 0}, InputBox{0, 0},
                  InputBox{0, 300000}},
        {0, 0, 0, 300000});
    CHECK(v.has_value());
    CHECK(v && *v == expected);

    // 中間値が 2^53 を超える範囲では証明しない（丸めなし実行を保証できない）。
    auto big = xyo::jit::saikyo::analyzePolynomialLoop(
        squares, {InputBox{0, 0}, InputBox{0, 0}, InputBox{0, 0},
                  InputBox{0, 1000000}});
    CHECK(big.has_value());
    CHECK(big && !big->proved);

    // 入力箱の範囲外の点は評価を拒否する。
    auto outOfRange = xyo::jit::saikyo::evaluatePolynomialLoop(
        squares, {InputBox{0, 0}, InputBox{0, 0}, InputBox{0, 0},
                  InputBox{0, 300000}},
        {0, 0, 0, 300001});
    CHECK(!outOfRange.has_value());

    // 例外を投げる入力（範囲逆転・構文エラー・変数超過）も外へ伝えない。
    auto bad1 = xyo::jit::saikyo::analyzePolynomialLoop(
        squares, {InputBox{5, 0}});
    CHECK(!bad1.has_value()); // lo>hi は box の例外 → nullopt
    auto bad2 = xyo::jit::saikyo::analyzePolynomialLoop(
        "for i in 0..w {", {InputBox{0, 0}});
    CHECK(bad2.has_value());
    CHECK(bad2 && !bad2->proved);
    auto bad3 = xyo::jit::saikyo::analyzePolynomialLoop(
        squares, std::vector<InputBox>(xyo::jit::saikyo::kMaxVars + 1,
                                       InputBox{0, 0}));
    CHECK(!bad3.has_value());

    // --- シリアライズ + 実行時評価（xyo_saikyo_eval） --------------------
    // JIT 経路が使う blob 往復: 証明書をバイト列へ落とし、実行時ガード付き
    // 評価で逐次と同じ値を取る。
    {
        auto cert = xyo::jit::saikyo::certifyPolynomialLoop(
            squares, {InputBox{-256, 256}, InputBox{-256, 256},
                      InputBox{0, 0}, InputBox{0, 16383}});
        CHECK(cert.has_value());
        CHECK(cert && cert->proved);
        CHECK(cert && !cert->blob.empty());
        if (cert && cert->proved) {
            const double expected = 1465612886015.0;  // Σ_{x<16383} x*x
            // 状態変数 x,y（slot 0,1）と bound w（slot 3）。z（slot 2）は
            // 未使用だが vars の添字が x,y,z,w 固定なのでダミーを置く。
            xyo::Value vx = xyo::Value::num(0), vy = xyo::Value::num(0),
                       vz = xyo::Value::num(0), vw = xyo::Value::num(16383);
            const xyo::Value* vars[4] = {&vx, &vy, &vz, &vw};
            const uint8_t writ[4] = {0, 1, 0, 0};
            const int32_t post[4] = {0, -1, 2, 3};
            double out[1] = {0};
            int ret = xyo::jit::saikyo::xyo_saikyo_eval(
                nullptr, cert->blob.data(), int64_t(cert->blob.size()),
                vars, 4, /*wSlot=*/3, /*trip=*/16383, writ, post, out);
            CHECK(ret == 1);
            CHECK(out[0] == expected);

            // 反復 0 は書き込み無しの 2。
            ret = xyo::jit::saikyo::xyo_saikyo_eval(
                nullptr, cert->blob.data(), int64_t(cert->blob.size()),
                vars, 4, 3, 0, writ, post, out);
            CHECK(ret == 2);

            // count 式（= w）と一致しない trip は拒否。
            ret = xyo::jit::saikyo::xyo_saikyo_eval(
                nullptr, cert->blob.data(), int64_t(cert->blob.size()),
                vars, 4, 3, 299999, writ, post, out);
            CHECK(ret == 0);

            // 証明ドメイン外の初期値は逐次へ（x の初期値が箱の外）。
            xyo::Value vx2 = xyo::Value::num(4.6e15);
            const xyo::Value* vars2[4] = {&vx2, &vy, &vz, &vw};
            ret = xyo::jit::saikyo::xyo_saikyo_eval(
                nullptr, cert->blob.data(), int64_t(cert->blob.size()),
                vars2, 4, 3, 16383, writ, post, out);
            CHECK(ret == 0);

            // 非整数初期値も拒否。
            xyo::Value vx3 = xyo::Value::num(0.5);
            const xyo::Value* vars3[4] = {&vx3, &vy, &vz, &vw};
            ret = xyo::jit::saikyo::xyo_saikyo_eval(
                nullptr, cert->blob.data(), int64_t(cert->blob.size()),
                vars3, 4, 3, 16383, writ, post, out);
            CHECK(ret == 0);

            // 切り詰められた blob は拒否。
            ret = xyo::jit::saikyo::xyo_saikyo_eval(
                nullptr, cert->blob.data(), 16,
                vars, 4, 3, 16383, writ, post, out);
            CHECK(ret == 0);
        }
    }
#else
    CHECK(!xyo::jit::saikyo::available());
    auto r = xyo::jit::saikyo::analyzePolynomialLoop(
        "for i in 0..w {y=y+1;} return y;", {InputBox{0, 0}});
    CHECK(!r.has_value());
#endif

    std::printf("saikyo: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail;
}
