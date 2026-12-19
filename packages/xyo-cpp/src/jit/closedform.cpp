// xyo-cpp: closedform.cpp — SAIKYO 閉形式ループの検出器。
//
// matpow の affine 解析で落ちた `control_repeat` のうち、本体が
// 「整数リテラル・変数の + - * · ^定数」だけで書けているものを
// SAIKYO の flow DSL テキストへ降ろして証明させる。
// 証明できるのは「全中間値が binary64 厳密整数」なので、変数×変数や
// 累乗を含んでも f64 逐次実行と bit 一致する。
//
// 型の契約は matpow と共有する: postSrc で「最後に代入された値が
// 数値か初期値の型を引き継ぐか」を追跡し、文字列初期値が算術で
// 消えない限り逐次と同じ型を保つ。
#include "closedform.hpp"

#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

#include "../core/cast.hpp"
#include "../core/sstr.hpp"
#include "../core/value.hpp"
#include "../model/blocks.hpp"
#include "saikyo_bridge.hpp"

namespace xyo::jit {
namespace {

constexpr const char* kVarNames = "xyzw";

struct Analyzer {
    Blocks& blocks;
    ClosedFormPlan plan;
    std::unordered_map<std::string, int> index;   // var id -> x,y,z[,w]
    std::string why;
    /// TIMES に使う w の添字（-1 = TIMES は定数）。
    int wIndex = -1;

    int k() const { return int(plan.vars.size()); }
    bool bad(const std::string& msg) {
        if (why.empty()) why = msg;
        return false;
    }

    int varIndex(const BlockField& f) {
        if (f.id.empty()) return -1;
        auto it = index.find(f.id);
        if (it != index.end()) return it->second;
        if (int(plan.vars.size()) >= kClosedFormMaxVars) return -1;
        const int i = int(plan.vars.size());
        index.emplace(f.id, i);
        plan.vars.push_back(&f);
        plan.written.push_back(0);
        plan.postSrc.push_back(int32_t(i));
        return i;
    }

    const Block* inputBlock(const BlockInput& in) {
        const std::string& id = !in.block.empty() ? in.block : in.shadow;
        if (id.empty()) return nullptr;
        return blocks.getBlock(id);
    }

    // --- pass 0: 変数収集 -----------------------------------------------

    void collectReporter(const Block* b) {
        if (!b) return;
        if (b->opcode == "data_variable") {
            auto it = b->fields.find("VARIABLE");
            if (it != b->fields.end()) (void)varIndex(it->second);
        }
        for (const auto& [name, in] : b->inputs.items) {
            (void)name;
            collectReporter(inputBlock(in));
        }
    }
    void collectInputs(const Block* b) {
        if (!b) return;
        for (const auto& [name, in] : b->inputs.items) {
            (void)name;
            collectReporter(inputBlock(in));
        }
    }
    void collectChain(const Block* head) {
        for (const Block* s = head; s;) {
            const std::string& op = s->opcode;
            if (op == "data_setvariableto" ||
                op == "data_changevariableby") {
                auto it = s->fields.find("VARIABLE");
                if (it != s->fields.end()) (void)varIndex(it->second);
            }
            collectInputs(s);
            for (const auto& [name, in] : s->inputs.items) {
                if (name.rfind("SUBSTACK", 0) != 0) continue;
                if (const Block* sh = blocks.getBlock(in.block))
                    collectChain(sh);
            }
            if (!s->next.empty()) s = blocks.getBlock(s->next);
            else s = nullptr;
        }
    }

    // --- pass 1: DSL テキストへの降下 -------------------------------------

    /// 整数リテラル（shadow フィールド）から DSL 定数を作る。
    bool litInt(const Block* b, int64_t& out) {
        const std::string& op = b->opcode;
        const char* field = nullptr;
        if (op == "math_number" || op == "math_integer" ||
            op == "math_whole_number" || op == "math_positive_number" ||
            op == "math_angle")
            field = "NUM";
        else if (op == "text")
            field = "TEXT";
        else
            return bad("non-literal: " + op);
        auto it = b->fields.find(field);
        if (it == b->fields.end()) return bad("literal w/o field");
        const double d = cast::toNumber(it->second.value);
        if (!std::isfinite(d) || d != std::floor(d) ||
            d > 4.5e15 || d < -4.5e15 || (d == 0 && std::signbit(d)))
            return bad("non-integer literal");
        out = int64_t(d);
        return true;
    }

    /// reporter 式を flow DSL 式テキストへ降ろす。
    /// 受けるのは整数リテラル・data_variable・+ - * · ^(整数 0..32)。
    bool expr(const Block* b, std::string& out) {
        if (!b) return bad("missing reporter");
        const std::string& op = b->opcode;
        if (op == "math_number" || op == "math_integer" ||
            op == "math_whole_number" || op == "math_positive_number" ||
            op == "math_angle" || op == "text") {
            int64_t v = 0;
            if (!litInt(b, v)) return false;
            out = std::to_string(v);
            return true;
        }
        if (op == "data_variable") {
            auto it = b->fields.find("VARIABLE");
            if (it == b->fields.end()) return bad("variable w/o field");
            const int i = varIndex(it->second);
            if (i < 0 || i == wIndex) return bad("unregistered or bound variable");
            out.assign(1, kVarNames[size_t(i)]);
            return true;
        }
        if (op == "operator_add" || op == "operator_subtract" ||
            op == "operator_multiply") {
            std::string a, e;
            const BlockInput* i1 = b->inputs.find("NUM1");
            const BlockInput* i2 = b->inputs.find("NUM2");
            if (!i1 || !i2) return bad("arith missing operand");
            if (!expr(inputBlock(*i1), a) || !expr(inputBlock(*i2), e))
                return false;
            const char s = op == "operator_add"       ? '+'
                          : op == "operator_subtract" ? '-'
                                                      : '*';
            out = "(" + a + s + e + ")";
            return true;
        }
        if (op == "operator_mathop") {
            auto fit = b->fields.find("OPERATOR");
            if (fit == b->fields.end()) return bad("mathop w/o OPERATOR");
            const std::string fn =
                fit->second.value.isString() && fit->second.value.asStrPtr()
                    ? SStr::toUtf8(fit->second.value.asStrPtr()->view())
                    : std::string();
            if (fn != "floor" && fn != "ceiling" && fn != "round")
                return bad("non-polynomial mathop: " + fn);
            const BlockInput* in = b->inputs.find("NUM");
            if (!in) return bad("mathop w/o NUM");
            return expr(inputBlock(*in), out);
        }
        if (op == "operator_power" || op == "operator_pow") {
            // a^<整数 0..32> のみ受理（flow DSL の power と同じ）。
            const BlockInput* i1 = b->inputs.find("NUM1");
            const BlockInput* i2 = b->inputs.find("NUM2");
            if (!i1 || !i2) return bad("power missing operand");
            const Block* e = inputBlock(*i2);
            int64_t ex = 0;
            if (!e || !litInt(e, ex) || ex < 0 || ex > 32)
                return bad("non-constant exponent");
            std::string a;
            if (!expr(inputBlock(*i1), a)) return false;
            out = "(" + a + "^" + std::to_string(ex) + ")";
            return true;
        }
        return bad("non-polynomial op: " + op);
    }

    // --- TIMES の決定 ----------------------------------------------------

    /// TIMES が整数定数なら true・値を out へ。変数ならその添字を
    /// wIndex に入れて true（upper 式はその変数のレターになる）。
    /// それ以外は false。
    bool timesInput(const Block* loop, int64_t& outConst) {
        const BlockInput* tin = loop->inputs.find("TIMES");
        if (!tin) return bad("missing TIMES");
        const Block* tb = inputBlock(*tin);
        if (!tb) return bad("empty TIMES");
        const std::string& op = tb->opcode;
        if (op == "data_variable") {
            auto it = tb->fields.find("VARIABLE");
            if (it == tb->fields.end()) return bad("TIMES variable w/o field");
            const int i = varIndex(it->second);
            if (i < 0) return bad("unregistered TIMES variable");
            wIndex = i;   // upper = kVarNames[wIndex]
            return true;
        }
        if (!litInt(tb, outConst)) return bad("TIMES not integer/variable");
        return true;
    }

    // --- 本体の文を DSL テキストへ -----------------------------------------

    bool stmt(const Block* s, std::string& out) {
        const std::string& op = s->opcode;
        if (op != "data_setvariableto" && op != "data_changevariableby")
            return bad("statement op: " + op);
        auto it = s->fields.find("VARIABLE");
        if (it == s->fields.end()) return bad("set/change without VARIABLE");
        const int j = varIndex(it->second);
        if (j < 0 || j == wIndex) return bad("unregistered or bound variable");
        const BlockInput* vin = s->inputs.find("VALUE");
        if (!vin) return bad("set/change without VALUE");
        std::string e;
        if (!expr(inputBlock(*vin), e)) return false;
        const char vn = kVarNames[size_t(j)];
        if (op == "data_changevariableby") {
            out = std::string(1, vn) + "=" + vn + "+(" + e + ");";
            // change は必ず算術 → 数値確定
            plan.postSrc[size_t(j)] = -1;
        } else {
            out = std::string(1, vn) + "=" + e + ";";
            // 裸のコピー `set v to u` は初期値の型を引き継ぐ。
            int copyOf = -1;
            const Block* rhs = inputBlock(*vin);
            if (rhs && rhs->opcode == "data_variable") {
                auto vit = rhs->fields.find("VARIABLE");
                if (vit != rhs->fields.end()) {
                    const int src = varIndex(vit->second);
                    if (src >= 0 && src != wIndex) copyOf = src;
                }
            }
            plan.postSrc[size_t(j)] =
                copyOf >= 0 ? plan.postSrc[size_t(copyOf)] : int32_t(-1);
        }
        plan.written[size_t(j)] = 1;
        return true;
    }
};

}  // namespace

std::optional<ClosedFormPlan> analyzeClosedForm(Blocks& blocks,
                                              const Block* loop,
                                              std::string* why) {
    auto reject = [&](const std::string& msg) -> std::optional<ClosedFormPlan> {
        if (why) *why = msg;
        return std::nullopt;
    };
#ifdef XYO_SAIKYO
#else
    return reject("saikyo not built");
#endif
    if (std::getenv("XYO_SAIKYO") && std::getenv("XYO_SAIKYO")[0] == '0')
        return reject("XYO_SAIKYO=0");
    if (!saikyo::available()) return reject("saikyo unavailable");
    if (!loop || loop->opcode != "control_repeat")
        return reject("not a counted repeat");
    const BlockInput* sub = loop->inputs.find("SUBSTACK");
    if (!sub || sub->block.empty()) return reject("empty body");
    const Block* head = blocks.getBlock(sub->block);
    if (!head) return reject("body head missing");

    Analyzer an{blocks, {}, {}, {}, -1};
    an.collectChain(head);
    if (an.k() == 0) return reject("no variables");

    // TIMES: 整数定数 or 変数（その変数を bound として扱う）。
    int64_t constTimes = -1;
    if (!an.timesInput(loop, constTimes)) return reject(an.why);
    if (constTimes >= 0 && (constTimes < 0 || constTimes > 4503599627370496LL))
        return reject("TIMES out of certifiable range");

    // 本体を DSL テキストへ。
    std::string body;
    for (const Block* s = head; s;) {
        std::string st;
        if (!an.stmt(s, st)) return reject(an.why);
        body += st;
        if (!s->next.empty()) s = blocks.getBlock(s->next);
        else s = nullptr;
    }

    // 入力箱: SAIKYO は「全中間値が binary64 厳密整数」を証明するので、
    // 全域 ±2^53 では通らない（例: y+=x*x の累積が溢れる）。そこで
    // 状態変数の箱を広い順に絞り、全書き込み変数が証明できた最初の
    // 構成を採用する。証明書は「実際に証明した箱」を記録するので、
    // 実行時ガードはそのまま証明ドメインの検査になる — 広げすぎても
    // 誤判定にはならず、狭いと実行時 reject（逐次へ）が増えるだけ。
    const std::string upper =
        an.wIndex < 0 ? std::to_string(constTimes)
                      : std::string(1, kVarNames[size_t(an.wIndex)]);
    an.plan.loop = loop;
    an.plan.blobs.resize(size_t(an.k()));

    // (状態ビット, boundビット) の候補。bound は定数なら箱が点なので
    // 状態だけを絞る。
    struct Cfg { int stateBits; int boundBits; };
    static const Cfg kCfgs[] = {
        {8, 16}, {12, 16}, {16, 16}, {20, 16},
        {8, 20}, {12, 20}, {16, 20}, {20, 20},
        {24, 20}, {24, 24}, {28, 24}, {32, 24},
    };
    bool proved = false;
    std::string lastReason;
    for (const Cfg& cfg : kCfgs) {
        const int64_t sLim = int64_t(1) << cfg.stateBits;
        std::vector<saikyo::InputBox> inputs(4, saikyo::InputBox{0, 0});
        for (int i = 0; i < an.k(); ++i)
            inputs[size_t(i)] = saikyo::InputBox{-sLim, sLim};
        if (an.wIndex >= 0)
            inputs[size_t(an.wIndex)] =
                saikyo::InputBox{0, (int64_t(1) << cfg.boundBits) - 1};

        bool allOk = true;
        std::vector<std::vector<uint8_t>> blobs(size_t(an.k()));
        for (int i = 0; i < an.k() && allOk; ++i) {
            if (!an.plan.written[size_t(i)]) continue;
            const std::string src = "for i in 0.." + upper + " {" + body +
                                    "} return " +
                                    std::string(1, kVarNames[size_t(i)]) +
                                    ";";
            auto cert = saikyo::certifyPolynomialLoop(src, inputs);
            if (!cert) { allOk = false; lastReason = "analysis failed"; }
            else if (!cert->proved) {
                allOk = false;
                lastReason = cert->reason;
            } else {
                blobs[size_t(i)] = std::move(cert->blob);
            }
        }
        if (allOk) {
            an.plan.blobs = std::move(blobs);
            proved = true;
            break;
        }
    }
    if (!proved)
        return reject(std::string("not certified: ") + lastReason);
    an.plan.constTimes = constTimes < 0 ? 0 : constTimes;
    an.plan.boundVar = an.wIndex;

    if (why) why->clear();
    return an.plan;
}

}  // namespace xyo::jit
