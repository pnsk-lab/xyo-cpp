// xyo-cpp: Project SAIKYO 解析ライブラリへの no-exception ブリッジ実装。
//
// この翻訳単位だけは例外を有効にしてコンパイルされる（CMakeLists で
// saikyo_bridge ライブラリに分離）。SAIKYO の API が投げるすべての例外は
// ここで catch して `std::nullopt` / エラー文字列へ変換する。
#include "saikyo_bridge.hpp"

#include <array>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <map>

#include "../core/cast.hpp"
#include "../core/sstr.hpp"
#include "../core/value.hpp"

#include "saikyo_api.hpp"

namespace xyo::jit::saikyo {

bool available() { return true; }

namespace {

/// x,y,z,w の順に入力箱を SAIKYO の DomainFact へ変換する。
/// 範囲外や順序不正なら nullopt。
std::optional<::saikyo::analysis::Inputs> toInputs(
        const std::vector<InputBox>& inputs) {
    if (inputs.size() > size_t(kMaxVars)) return std::nullopt;
    ::saikyo::analysis::Inputs in = ::saikyo::analysis::integer_inputs(0, 0);
    try {
        for (size_t i = 0; i < inputs.size(); ++i) {
            in[i] = ::saikyo::analysis::box(inputs[i].lo, inputs[i].hi);
        }
    } catch (const std::exception&) {
        return std::nullopt;
    }
    return in;
}

} // namespace

std::optional<LoopProof> analyzePolynomialLoop(
        const std::string& source,
        const std::vector<InputBox>& inputs) {
    auto in = toInputs(inputs);
    if (!in) return std::nullopt;
    try {
        auto program = ::saikyo::flow::parse(source);
        auto cert = ::saikyo::api::analyze_polynomial_loop(program, *in);
        LoopProof out;
        out.proved = cert.proved;
        out.reason = cert.reason;
        return out;
    } catch (const std::exception& e) {
        LoopProof out;
        out.reason = e.what();
        return out;
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<double> evaluatePolynomialLoop(
        const std::string& source,
        const std::vector<InputBox>& inputs,
        const std::vector<int64_t>& point) {
    auto in = toInputs(inputs);
    if (!in || point.size() > size_t(kMaxVars)) return std::nullopt;
    try {
        auto program = ::saikyo::flow::parse(source);
        auto cert = ::saikyo::api::analyze_polynomial_loop(program, *in);
        if (!cert.proved) return std::nullopt;
        std::array<double, ::saikyo::vars> p{};
        for (size_t i = 0; i < point.size(); ++i)
            p[i] = static_cast<double>(point[i]);
        return ::saikyo::invariants::evaluate(cert, p);
    } catch (const std::exception&) {
        return std::nullopt;
    } catch (...) {
        return std::nullopt;
    }
}

// --- 証明書の直列化 -------------------------------------------------------
//
// blob 形式（LE・厳密にセルフコンテインド、型は全て固定幅）:
//   u32 magic 'SKYC' / u32 version(1)
//   u32 nInputs (=4: x,y,z,w) / u32 nOutputs
//   u64 maxIterations
//   per input i: i64 range.lo, i64 range.hi, i64 cong.residue, i64 cong.modulus
//   count Poly: u32 nTerms, per term: u8 exps[nInputs], u32 pad, i128 coeff
//   per output: u32 varIndex（0..2: x,y,z のどの状態変数か）+ Newton:
//               u32 nNewt, per j: Poly（count と同形式）
// i128 は符号拡張された (u64 lo, u64 hi) 2語で保持。復元側は必ず i128 へ
// 戻してから係数評価する。

namespace {

using I128 = ::saikyo::I;

struct Writer {
    std::vector<uint8_t>& out;
    void u32(uint32_t v) {
        for (int i = 0; i < 4; ++i) out.push_back(uint8_t(v >> (8 * i)));
    }
    void u8(uint8_t v) { out.push_back(v); }
    void u64(uint64_t v) {
        for (int i = 0; i < 8; ++i) out.push_back(uint8_t(v >> (8 * i)));
    }
    void i64(int64_t v) { u64(uint64_t(v)); }
    void i128(I128 v) {
        uint64_t lo = uint64_t(v);
        uint64_t hi = uint64_t(I128(v >> 64));
        u64(lo);
        u64(hi);
    }
};

void writePoly(Writer& w, const ::saikyo::invariants::Poly& p) {
    w.u32(uint32_t(p.size()));
    for (const auto& [mon, coeff] : p) {
        for (int i = 0; i < 4; ++i) w.u8(mon[size_t(i)]);
        for (int i = 4; i < 8; ++i) w.u8(0);   // pad to 8 bytes of exps
        w.i128(coeff);
    }
}

} // namespace

std::optional<Cert> certifyPolynomialLoop(const std::string& source,
                                          const std::vector<InputBox>& inputs) {
    auto in = toInputs(inputs);
    if (!in) return std::nullopt;
    try {
        auto program = ::saikyo::flow::parse(source);
        auto cert = ::saikyo::api::analyze_polynomial_loop(program, *in);
        Cert c;
        c.reason = cert.reason;
        if (!cert.proved) return c;
        c.proved = true;
        c.maxIterations = cert.max_iterations;
        c.inputs.resize(inputs.size());
        for (size_t i = 0; i < inputs.size(); ++i)
            c.inputs[i] = inputs[i];
        // 反映後の refined inputs をそのまま記録（実行時ガードが使う）。
        c.inputs.clear();
        for (size_t i = 0; i < inputs.size(); ++i) {
            const auto& f = cert.inputs[i];
            if (f.range.lo < INT64_MIN || f.range.hi > INT64_MAX ||
                f.congruence.residue < INT64_MIN ||
                f.congruence.residue > INT64_MAX ||
                f.congruence.modulus > I128(INT64_MAX))
                return std::nullopt;
            c.inputs.push_back({int64_t(f.range.lo), int64_t(f.range.hi)});
        }
        Writer w{c.blob};
        w.u32(0x4b594353u /* 'SKYC' */);
        w.u32(1u);
        w.u32(4u);                    // x,y,z,w の 4 入力固定
        w.u32(1u);                    // 単一出力（result 式）
        w.u64(cert.max_iterations);
        for (size_t i = 0; i < 4; ++i) {
            const auto& f = cert.inputs[i];
            w.i64(int64_t(f.range.lo));
            w.i64(int64_t(f.range.hi));
            w.i64(int64_t(f.congruence.residue));
            w.i64(int64_t(f.congruence.modulus));
        }
        writePoly(w, cert.count);
        // 単一の返り値に対応する Newton を 1 本だけ保持する。
        // varIndex は擬似フィールドとして 0xff を使う（呼び出し側が
        // 複数変数を扱う場合は変数ごとに別 blob を生成する）。
        w.u32(0xffu);
        w.u32(uint32_t(cert.output.size()));
        for (const auto& p : cert.output) writePoly(w, p);
        return c;
    } catch (const std::exception&) {
        return std::nullopt;
    } catch (...) {
        return std::nullopt;
    }
}

// --- blob の復元 + 実行時評価 ----------------------------------------------
namespace {

struct Reader {
    const uint8_t* p;
    const uint8_t* end;
    bool ok() const { return p <= end; }
    uint8_t u8() {
        if (p >= end) { bad(); return 0; }
        return *p++;
    }
    uint32_t u32() {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v |= uint32_t(u8()) << (8 * i);
        return v;
    }
    uint64_t u64() {
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v |= uint64_t(u8()) << (8 * i);
        return v;
    }
    int64_t i64() { return int64_t(u64()); }
    I128 i128() {
        uint64_t lo = u64(), hi = u64();
        return (I128(hi) << 64) | I128(lo);
    }
    void bad() { p = end + 1; }
};

/// 復元した入力ドメイン（range + congruence）。
struct DomainFact {
    int64_t lo, hi, residue, modulus;
    bool contains(int64_t v) const {
        if (v < lo || v > hi) return false;
        if (modulus == 0) return v == residue;
        __int128 r = __int128(v) - residue;
        __int128 m = modulus;
        __int128 q = r % m;
        if (q < 0) q += m;
        return q == 0;
    }
};

/// Poly = {mon[4] -> coeff}（評価のみ、復元後は map で保持）。
using Mon = std::array<uint8_t, 4>;
using Poly = std::map<Mon, I128>;

bool readPoly(Reader& r, Poly& p) {
    const uint32_t n = r.u32();
    if (n > 4096 || !r.ok()) return false;
    for (uint32_t t = 0; t < n; ++t) {
        Mon m{};
        for (int i = 0; i < 4; ++i) m[size_t(i)] = r.u8();
        for (int i = 0; i < 4; ++i) (void)r.u8();  // pad
        I128 c = r.i128();
        if (!r.ok()) return false;
        p[m] = c;
    }
    return true;
}

/// 証明の安全性: 全係数評価を i128 で行い、各中間値は
/// |v| < 2^53（証明ドメインの契約）でなければ失敗。
bool evalPoly(const Poly& p, const std::array<I128, 4>& v, I128& out) {
    I128 r = 0;
    for (const auto& [mon, coeff] : p) {
        I128 c = coeff;
        for (int i = 0; i < 4; ++i) {
            const unsigned e = mon[size_t(i)];
            if (!e) continue;
            I128 b = v[size_t(i)];
            I128 acc = 1;
            for (unsigned j = 0; j < e; ++j) {
                acc *= b;
                if (acc < -(I128(1) << 60) || acc > (I128(1) << 60))
                    return false;
            }
            c *= acc;
            if (c < -(I128(1) << 60) || c > (I128(1) << 60)) return false;
        }
        r += c;
        if (r < -(I128(1) << 60) || r > (I128(1) << 60)) return false;
    }
    out = r;
    return true;
}

I128 chooseI(uint64_t n, unsigned j) {
    if (j > n) return 0;
    I128 c = 1;
    for (unsigned k = 1; k <= j; ++k) {
        c *= I128(n - k + 1);
        c /= I128(k);
    }
    return c;
}

} // namespace

extern "C" int xyo_saikyo_eval(void* /*ctx*/, const uint8_t* blob,
                               int64_t blobLen,
                               const xyo::Value* const* vars, int64_t k,
                               int64_t wSlot, int64_t trip,
                               const uint8_t* written,
                               const int32_t* postSrc, double* out) {
    if (!blob || blobLen < 16 || !vars || !written || !postSrc || !out ||
        k <= 0 || k > 4 || wSlot < -1 || wSlot >= k || trip < 0)
        return 0;
    Reader r{blob, blob + blobLen};
    if (r.u32() != 0x4b594353u || r.u32() != 1u) return 0;
    const uint32_t nIn = r.u32();
    const uint32_t nOut = r.u32();
    if (nIn != 4 || nOut != 1) return 0;
    const uint64_t maxIter = r.u64();
    DomainFact dom[4];
    for (int i = 0; i < 4; ++i) {
        dom[i].lo = r.i64();
        dom[i].hi = r.i64();
        dom[i].residue = r.i64();
        dom[i].modulus = r.i64();
        if (dom[i].lo > dom[i].hi || dom[i].modulus < 0) return 0;
    }
    Poly count;
    if (!readPoly(r, count)) return 0;
    const uint32_t varIndex = r.u32();
    const uint32_t nNewt = r.u32();
    if (nNewt > 32 || !r.ok()) return 0;
    std::vector<Poly> newton;
    newton.reserve(nNewt);
    for (uint32_t j = 0; j < nNewt; ++j) {
        Poly p;
        if (!readPoly(r, p)) return 0;
        newton.push_back(std::move(p));
    }
    if (r.p != r.end) return 0;   // trailing data は拒否

    // 反復回数 = 0 なら書き込み無しで即 return。
    if (trip <= 0) return 2;

    // 入力値の証明ドメイン検査（数値・有限・整数・-0 拒否・domain 内）。
    // 文字列初期値は matpow と同じく整数文字列のみ受け、最終反復後の型
    // 整合（postSrc の不動点写像）で「書き戻す値が文字列のまま残る」
    // ケースを除く。
    std::array<I128, 4> v{};
    v[0] = v[1] = v[2] = v[3] = 0;
    std::array<char, 4> stringInit{};
    for (int64_t i = 0; i < k; ++i) {
        const xyo::Value* sv = vars[i];
        if (!sv || sv->isNaN()) return 0;
        double val = 0;
        if (sv->isNumber()) {
            val = sv->asNumberUnchecked();
        } else if (sv->isString() && sv->asStrPtr()) {
            if (std::isnan(xyo::cast::toNumberOrNaN(*sv))) return 0;
            val = xyo::cast::toNumber(*sv);
            stringInit[size_t(i)] = 1;
        } else {
            return 0;
        }
        if (!std::isfinite(val) || val != std::floor(val)) return 0;
        if (val == 0.0 && std::signbit(val)) return 0;
        if (val > 4.5e15 || val < -4.5e15) return 0;
        const int64_t iv = int64_t(val);
        if (!dom[size_t(i)].contains(iv)) return 0;
        v[size_t(i)] = I128(iv);
    }

    // 型の整合（matpow と同じ）: postSrc の型写像 T を trip 回合成し、
    // 書き戻し対象 v が最後に文字列初期値の型を引き継ぐなら拒否する。
    // T は単調なので k+1 ステップで不動点。
    {
        std::array<int32_t, 4> cur{};
        for (int64_t i = 0; i < k; ++i) cur[size_t(i)] = int32_t(i);
        const int64_t steps = trip < k + 1 ? trip : k + 1;
        for (int64_t st = 0; st < steps; ++st) {
            std::array<int32_t, 4> next{};
            for (int64_t i = 0; i < k; ++i) {
                const int32_t t2 = postSrc[size_t(i)];
                next[size_t(i)] =
                    t2 < 0 ? int32_t(-1)
                    : t2 < k ? cur[size_t(t2)] : int32_t(-1);
            }
            cur = next;
        }
        for (int64_t i = 0; i < k; ++i) {
            if (!written[size_t(i)]) continue;
            const int32_t src = cur[size_t(i)];
            if (src >= 0 && src < k && stringInit[size_t(src)]) return 0;
        }
    }
    // bound 変数（wSlot >= 0）は upper として使われるので非負を要求
    // （負の upper は 0 反復に潰れ、証明ドメインからも外す）。
    if (wSlot >= 0 && v[size_t(wSlot)] < 0) return 0;

    // count 多項式で反復回数を再検査（証明は n = count(v) について成立）。
    I128 cval = 0;
    if (!evalPoly(count, v, cval)) return 0;
    if (cval < 0 || uint64_t(cval) > maxIter || I128(trip) != cval) return 0;

    // Newton 出力: result = Σ_j output[j]·C(n,j)。
    I128 res = 0;
    for (size_t j = 0; j < newton.size(); ++j) {
        I128 pj = 0;
        if (!evalPoly(newton[j], v, pj)) return 0;
        const I128 b = chooseI(uint64_t(trip), unsigned(j));
        pj *= b;
        if (pj < -(I128(1) << 60) || pj > (I128(1) << 60)) return 0;
        res += pj;
        if (res < -(I128(1) << 60) || res > (I128(1) << 60)) return 0;
    }
    if (res < -(I128(1) << 53) || res > (I128(1) << 53)) return 0;
    out[0] = double(int64_t(res));
    if (std::getenv("XYO_SAIKYO_DEBUG"))
        std::fprintf(stderr, "xyo-saikyo: closed form trip=%lld out=%.0f\n",
                     (long long)trip, out[0]);
    (void)varIndex;
    return 1;
}

} // namespace xyo::jit::saikyo
