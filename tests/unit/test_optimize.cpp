// xyo-cpp: `xyo optimize`（最強静的オプティマイザ）のテスト。
//   - 非再帰 0 引数手続きのインライン化
//   - 引数リテラル付き手続きのインライン化（argument_reporter 差し替え）
//   - ループ展開（control_repeat の定数回）
//   - リテラル演算式の定数畳み込み
//   - 再帰手続きはインライン化しない
//   - 書き換え前後で実行結果が一致する
#include <cstdio>
#include <string>
#include <vector>

#include "core/cast.hpp"
#include "core/json.hpp"
#include "core/sstr.hpp"
#include "engine/runtime.hpp"
#include "load/sb3.hpp"
#include "load/sb3_rewrite.hpp"
#include "load/zip.hpp"
#include "model/target.hpp"
#include "model/variable.hpp"

using namespace xyo;

static int g_checks = 0, g_fail = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_fail; \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

namespace {

std::string blockJson(const std::string& opcode, const std::string& next,
                      const std::string& parent, const std::string& inputs,
                      const std::string& fields, bool topLevel = false) {
    std::string s = "{\"opcode\": \"" + opcode + "\", \"next\": ";
    s += next.empty() ? "null" : "\"" + next + "\"";
    s += ", \"parent\": ";
    s += parent.empty() ? "null" : "\"" + parent + "\"";
    s += ", \"inputs\": " + (inputs.empty() ? std::string("{}") : inputs) +
         ", \"fields\": {" + fields + "}, \"topLevel\": " +
         (topLevel ? "true" : "false") + ", \"shadow\": false";
    if (topLevel) s += ", \"x\": 0, \"y\": 0";
    s += "}";
    return s;
}

std::string protoMutation(const std::string& proccode,
                          const std::string& argIds = "[]",
                          const std::string& argNames = "[]",
                          const std::string& warp = "false") {
    return std::string("{\"tagName\": \"mutation\", \"children\": [], "
        "\"proccode\": \"") + proccode + "\", \"argumentids\": \"" + argIds +
        "\", \"argumentnames\": \"" + argNames +
        "\", \"argumentdefaults\": \"" +
        (argNames == "[]" ? std::string("[]") : std::string("[\\\"\\\"]")) +
        "\", \"warp\": \"" + warp + "\"}";
}

std::string project(const std::string& blocks, const std::string& vars = "",
                    const std::string& lists = "") {
    return "{\"targets\": ["
        "{\"isStage\": true, \"name\": \"Stage\", \"variables\": {},"
        " \"lists\": {}, \"broadcasts\": {}, \"blocks\": {},"
        " \"comments\": {}, \"costumes\": [], \"sounds\": [],"
        " \"currentCostume\": 0, \"volume\": 100, \"layerOrder\": 0},"
        "{\"isStage\": false, \"name\": \"S\", \"layerOrder\": 1,"
        " \"variables\": {" + vars + "}, \"lists\": {" + lists + "},"
        " \"broadcasts\": {}, \"blocks\": {" + blocks + "},"
        " \"comments\": {}, \"costumes\": [], \"sounds\": [],"
        " \"currentCostume\": 0, \"volume\": 100, \"visible\": true,"
        " \"x\": 0, \"y\": 0, \"size\": 100, \"direction\": 90,"
        " \"draggable\": false, \"rotationStyle\": \"all around\"}],"
        " \"monitors\": [], \"extensions\": [],"
        " \"meta\": {\"semver\": \"3.0.0\"}}";
}

std::vector<uint8_t> makeSb3(const std::string& json) {
    ZipWriter zw;
    zw.addFile("project.json",
               std::vector<uint8_t>(json.begin(), json.end()));
    return zw.finish();
}

std::string runAndGetOut(const std::vector<uint8_t>& sb3) {
    Runtime rt;
    Sb3LoadResult lr = loadSb3File(rt, sb3.data(), sb3.size());
    if (!lr.ok) return "<load error>";
    rt.greenFlag();
    rt.runUntilDone(10000);
    Target* sp = rt.getSpriteTargetByName(u"S");
    if (!sp) return "<no sprite>";
    Variable* v = sp->lookupVariableById("vout");
    return v ? SStr::toUtf8(cast::toString(v->value)) : "<no var>";
}

std::string extractJson(const std::vector<uint8_t>& sb3) {
    ZipReader zr;
    if (!ZipReader::open(sb3.data(), sb3.size(), zr)) return "";
    const ZipEntry* e = zr.find("project.json");
    if (!e) return "";
    std::vector<uint8_t> out;
    if (!zr.extract(*e, out)) return "";
    return std::string(out.begin(), out.end());
}

bool hasBlock(const std::string& json, const std::string& id,
              const std::string& opcode) {
    JsonValue root = jsonParse(json);
    for (const JsonValue& t : root.get("targets").asArray()) {
        for (const auto& [bid, b] : t.get("blocks").asObject()) {
            (void)b;
            if (bid == id) return true;
        }
    }
    (void)opcode;
    return false;
}

size_t countOpcode(const std::string& json, const std::string& opcode) {
    JsonValue root = jsonParse(json);
    size_t n = 0;
    for (const JsonValue& t : root.get("targets").asArray())
        for (const auto& [bid, b] : t.get("blocks").asObject()) {
            (void)bid;
            if (b.get("opcode").asString() == opcode) ++n;
        }
    return n;
}

Sb3RewriteResult optimize(const std::vector<uint8_t>& sb3,
                          Sb3RewriteOptions opt) {
    opt.inlineProcedures = true;
    opt.unrollLoops = true;
    opt.foldConstants = true;
    opt.optimizeRecurrences = true;
    opt.minify = false;
    return rewriteSb3(sb3.data(), sb3.size(), opt);
}

const char* kVarsOut = "\"vout\": [\"out\", 0]";

}  // namespace

int test_optimize_main() {
    // --- 0 引数手続きのインライン化 --------------------------------------
    {
        std::string blocks;
        blocks += "\"hat\": " + blockJson("event_whenflagclicked", "call", "",
                                          "", "", true) + ",\n";
        blocks += "\"call\": {\"opcode\": \"procedures_call\", \"next\": null,"
                  " \"parent\": \"hat\", \"inputs\": {}, \"fields\": {},"
                  " \"topLevel\": false, \"shadow\": false, \"mutation\": " +
                  std::string("{\"tagName\": \"mutation\", \"children\": [],"
                  " \"proccode\": \"inc\", \"argumentids\": \"[]\","
                  " \"warp\": \"false\"}}") + ",\n";
        blocks += "\"pdef\": {\"opcode\": \"procedures_definition\","
                  " \"next\": \"add\", \"parent\": null,"
                  " \"inputs\": {\"custom_block\": [1, \"proto\"]},"
                  " \"fields\": {}, \"topLevel\": true, \"shadow\": false,"
                  " \"x\": 0, \"y\": 400},\n";
        blocks += "\"proto\": {\"opcode\": \"procedures_prototype\","
                  " \"next\": null, \"parent\": \"pdef\", \"inputs\": {},"
                  " \"fields\": {}, \"topLevel\": false, \"shadow\": true,"
                  " \"mutation\": " + protoMutation("inc") + "},\n";
        blocks += "\"add\": " + blockJson("data_changevariableby", "", "pdef",
            "{\"VALUE\": [1, [4, \"5\"]]}",
            "\"VARIABLE\": [\"out\", \"vout\"]") + ",\n";
        std::string json = project(blocks, kVarsOut);
        std::string trimmed = json;
        // 末尾カンマ調整
        const std::string bad = ",\n}";
        size_t p;
        while ((p = trimmed.find(bad)) != std::string::npos)
            trimmed.replace(p, bad.size(), "\n}");
        const std::vector<uint8_t> sb3 = makeSb3(trimmed);
        Sb3RewriteOptions opt;
        Sb3RewriteResult r = optimize(sb3, opt);
        CHECK(r.ok);
        CHECK(r.stats.procsInlined == 1);
        const std::string out = extractJson(r.data);
        CHECK(!hasBlock(out, "call", "procedures_call"));
        CHECK(runAndGetOut(sb3) == runAndGetOut(r.data));
        CHECK(runAndGetOut(r.data) == "5");
    }
    // --- 引数付き手続きのインライン化 ------------------------------------
    {
        std::string blocks;
        blocks += "\"hat\": " + blockJson("event_whenflagclicked", "call", "",
                                          "", "", true) + ",\n";
        blocks += "\"call\": {\"opcode\": \"procedures_call\", \"next\": null,"
                  " \"parent\": \"hat\","
                  " \"inputs\": {\"argid\": [1, [4, \"4\"]]},"
                  " \"fields\": {}, \"topLevel\": false, \"shadow\": false,"
                  " \"mutation\": {\"tagName\": \"mutation\","
                  " \"children\": [], \"proccode\": \"addarg\","
                  " \"argumentids\": \"[\\\"argid\\\"]\","
                  " \"warp\": \"false\"}},\n";
        blocks += "\"pdef\": {\"opcode\": \"procedures_definition\","
                  " \"next\": \"set\", \"parent\": null,"
                  " \"inputs\": {\"custom_block\": [1, \"proto\"]},"
                  " \"fields\": {}, \"topLevel\": true, \"shadow\": false,"
                  " \"x\": 0, \"y\": 400},\n";
        blocks += "\"proto\": {\"opcode\": \"procedures_prototype\","
                  " \"next\": null, \"parent\": \"pdef\","
                  " \"inputs\": {\"argid\": [1, \"argrep0\"]},"
                  " \"fields\": {}, \"topLevel\": false, \"shadow\": true,"
                  " \"mutation\": " +
                  protoMutation("addarg", "[\\\"argid\\\"]",
                                "[\\\"x\\\"]") + "},\n";
        blocks += "\"argrep0\": " +
                  blockJson("argument_reporter_string_number", "", "proto",
                            "", "\"VALUE\": [\"x\", null]") + ",\n";
        blocks += "\"set\": " + blockJson("data_setvariableto", "", "pdef",
            "{\"VALUE\": [3, \"add\", [4, \"0\"]]}",
            "\"VARIABLE\": [\"out\", \"vout\"]") + ",\n";
        blocks += "\"add\": " + blockJson("operator_add", "", "set",
            "{\"NUM1\": [3, \"argrep1\", [4, \"0\"]],"
            " \"NUM2\": [1, [4, \"1\"]]}", "") + ",\n";
        blocks += "\"argrep1\": " +
                  blockJson("argument_reporter_string_number", "", "add",
                            "", "\"VALUE\": [\"x\", null]") + "\n";
        std::string json = project(blocks, kVarsOut);
        const std::vector<uint8_t> sb3 = makeSb3(json);
        Sb3RewriteOptions opt;
        Sb3RewriteResult r = optimize(sb3, opt);
        CHECK(r.ok);
        CHECK(r.stats.procsInlined == 1);
        CHECK(runAndGetOut(sb3) == runAndGetOut(r.data));
        CHECK(runAndGetOut(r.data) == "5");
    }
    // --- 定数ループの展開 ------------------------------------------------
    {
        std::string blocks;
        blocks += "\"hat\": " + blockJson("event_whenflagclicked", "rep", "",
                                          "", "", true) + ",\n";
        blocks += "\"rep\": " + blockJson("control_repeat", "", "hat",
            "{\"TIMES\": [1, [6, \"3\"]], \"SUBSTACK\": [2, \"inc\"]}",
            "") + ",\n";
        blocks += "\"inc\": " + blockJson("data_changevariableby", "", "rep",
            "{\"VALUE\": [1, [4, \"1\"]]}",
            "\"VARIABLE\": [\"out\", \"vout\"]") + "\n";
        std::string json = project(blocks, kVarsOut);
        const std::vector<uint8_t> sb3 = makeSb3(json);
        Sb3RewriteOptions opt;
        opt.unrollNonWarp = true;   // トップレベル（非 warp）ループの展開
        Sb3RewriteResult r = optimize(sb3, opt);
        CHECK(r.ok);
        CHECK(r.stats.loopsUnrolled == 1);
        const std::string outJson = extractJson(r.data);
        CHECK(countOpcode(outJson, "control_repeat") == 0);
        CHECK(countOpcode(outJson, "data_changevariableby") == 3);
        CHECK(runAndGetOut(sb3) == runAndGetOut(r.data));
        CHECK(runAndGetOut(r.data) == "3");
    }
    // --- 定数畳み込み ----------------------------------------------------
    {
        std::string blocks;
        blocks += "\"hat\": " + blockJson("event_whenflagclicked", "set", "",
                                          "", "", true) + ",\n";
        blocks += "\"set\": " + blockJson("data_setvariableto", "", "hat",
            "{\"VALUE\": [3, \"mul\", [4, \"0\"]]}",
            "\"VARIABLE\": [\"out\", \"vout\"]") + ",\n";
        blocks += "\"mul\": " + blockJson("operator_multiply", "", "set",
            "{\"NUM1\": [3, \"add\", [4, \"0\"]],"
            " \"NUM2\": [1, [4, \"3\"]]}", "") + ",\n";
        blocks += "\"add\": " + blockJson("operator_add", "", "mul",
            "{\"NUM1\": [1, [4, \"1\"]],"
            " \"NUM2\": [1, [4, \"2\"]]}", "") + "\n";
        std::string json = project(blocks, kVarsOut);
        const std::vector<uint8_t> sb3 = makeSb3(json);
        Sb3RewriteOptions opt;
        Sb3RewriteResult r = optimize(sb3, opt);
        CHECK(r.ok);
        CHECK(r.stats.foldOps >= 2);
        const std::string outJson = extractJson(r.data);
        CHECK(countOpcode(outJson, "operator_multiply") == 0);
        CHECK(countOpcode(outJson, "operator_add") == 0);
        CHECK(runAndGetOut(r.data) == "9");
        CHECK(runAndGetOut(sb3) == runAndGetOut(r.data));
    }
    // --- 再帰手続きはインライン化しない ----------------------------------
    {
        std::string blocks;
        blocks += "\"hat\": " + blockJson("event_whenflagclicked", "call", "",
                                          "", "", true) + ",\n";
        blocks += "\"call\": {\"opcode\": \"procedures_call\", \"next\": null,"
                  " \"parent\": \"hat\", \"inputs\": {}, \"fields\": {},"
                  " \"topLevel\": false, \"shadow\": false, \"mutation\": "
                  "{\"tagName\": \"mutation\", \"children\": [],"
                  " \"proccode\": \"rec\", \"argumentids\": \"[]\","
                  " \"warp\": \"false\"}},\n";
        blocks += "\"pdef\": {\"opcode\": \"procedures_definition\","
                  " \"next\": \"call2\", \"parent\": null,"
                  " \"inputs\": {\"custom_block\": [1, \"proto\"]},"
                  " \"fields\": {}, \"topLevel\": true, \"shadow\": false,"
                  " \"x\": 0, \"y\": 400},\n";
        blocks += "\"proto\": {\"opcode\": \"procedures_prototype\","
                  " \"next\": null, \"parent\": \"pdef\", \"inputs\": {},"
                  " \"fields\": {}, \"topLevel\": false, \"shadow\": true,"
                  " \"mutation\": " + protoMutation("rec") + "},\n";
        blocks += "\"call2\": {\"opcode\": \"procedures_call\", \"next\": null,"
                  " \"parent\": \"pdef\", \"inputs\": {}, \"fields\": {},"
                  " \"topLevel\": false, \"shadow\": false, \"mutation\": "
                  "{\"tagName\": \"mutation\", \"children\": [],"
                  " \"proccode\": \"rec\", \"argumentids\": \"[]\","
                  " \"warp\": \"false\"}}\n";
        std::string json = project(blocks, kVarsOut);
        const std::vector<uint8_t> sb3 = makeSb3(json);
        Sb3RewriteOptions opt;
        Sb3RewriteResult r = optimize(sb3, opt);
        CHECK(r.ok);
        CHECK(r.stats.procsInlined == 0);
    }

    // --- 線形漸化式（fib）の行列累乗化 --------------------------------
    {
        std::string blocks;
        blocks += "\"hat\": " + blockJson("event_whenflagclicked", "call", "",
                                          "", "", true) + ",\n";
        blocks += "\"call\": {\"opcode\": \"procedures_call\", \"next\": null,"
                  " \"parent\": \"hat\", \"inputs\": {}, \"fields\": {},"
                  " \"topLevel\": false, \"shadow\": false, \"mutation\": "
                  "{\"tagName\": \"mutation\", \"children\": [],"
                  " \"proccode\": \"fib\", \"argumentids\": \"[]\","
                  " \"warp\": \"true\"}},\n";
        blocks += "\"pdef\": {\"opcode\": \"procedures_definition\","
                  " \"next\": \"rep\", \"parent\": null,"
                  " \"inputs\": {\"custom_block\": [1, \"proto\"]},"
                  " \"fields\": {}, \"topLevel\": true, \"shadow\": false,"
                  " \"x\": 0, \"y\": 400},\n";
        blocks += "\"proto\": {\"opcode\": \"procedures_prototype\","
                  " \"next\": null, \"parent\": \"pdef\", \"inputs\": {},"
                  " \"fields\": {}, \"topLevel\": false, \"shadow\": true,"
                  " \"mutation\": " + protoMutation("fib", "[]", "[]",
                                                    "true") + "},\n";
        blocks += "\"rep\": " + blockJson("control_repeat", "setout", "pdef",
            "{\"TIMES\": [3, [12, \"n\", \"vn\"], [4, \"0\"]],"
            " \"SUBSTACK\": [2, \"tset\"]}", "") + ",\n";
        blocks += "\"tset\": " + blockJson("data_setvariableto", "aset", "rep",
            "{\"VALUE\": [3, \"sum\", [4, \"0\"]]}",
            "\"VARIABLE\": [\"t\", \"vt\"]") + ",\n";
        blocks += "\"aset\": " + blockJson("data_setvariableto", "bset", "tset",
            "{\"VALUE\": [3, [12, \"b\", \"vb\"], [4, \"0\"]]}",
            "\"VARIABLE\": [\"a\", \"va\"]") + ",\n";
        blocks += "\"bset\": " + blockJson("data_setvariableto", "", "aset",
            "{\"VALUE\": [3, [12, \"t\", \"vt\"], [4, \"0\"]]}",
            "\"VARIABLE\": [\"b\", \"vb\"]") + ",\n";
        blocks += "\"sum\": " + blockJson("operator_add", "", "tset",
            "{\"NUM1\": [3, [12, \"a\", \"va\"], [4, \"0\"]],"
            " \"NUM2\": [3, [12, \"b\", \"vb\"], [4, \"0\"]]}", "") + ",\n";
        blocks += "\"setout\": " + blockJson("data_setvariableto", "", "rep",
            "{\"VALUE\": [3, [12, \"b\", \"vb\"], [4, \"0\"]]}",
            "\"VARIABLE\": [\"out\", \"vout\"]") + "\n";
        const std::string vars =
            "\"vout\": [\"out\", 0], \"va\": [\"a\", 0],"
            " \"vb\": [\"b\", 1], \"vt\": [\"t\", 0], \"vn\": [\"n\", 10]";
        const std::vector<uint8_t> sb3 = makeSb3(project(blocks, vars));
        Sb3RewriteOptions opt;
        Sb3RewriteResult r = optimize(sb3, opt);
        CHECK(r.ok);
        CHECK(r.stats.recurrencesOptimized == 1);
        CHECK(runAndGetOut(r.data) == "89");
        CHECK(runAndGetOut(sb3) == runAndGetOut(r.data));
    }
    // --- 1 変数加算漸化式 x += 3 の O(1) 化 ------------------------------
    {
        auto translationProject = [](const std::string& n,
                                     const std::string& xInit) {
            std::string blocks;
            blocks += "\"hat\": " + blockJson("event_whenflagclicked", "call",
                                              "", "", "", true) + ",\n";
            blocks += "\"call\": {\"opcode\": \"procedures_call\","
                      " \"next\": null, \"parent\": \"hat\", \"inputs\": {},"
                      " \"fields\": {}, \"topLevel\": false,"
                      " \"shadow\": false, \"mutation\": "
                      "{\"tagName\": \"mutation\", \"children\": [],"
                      " \"proccode\": \"inc\", \"argumentids\": \"[]\","
                      " \"warp\": \"true\"}},\n";
            blocks += "\"pdef\": {\"opcode\": \"procedures_definition\","
                      " \"next\": \"rep\", \"parent\": null,"
                      " \"inputs\": {\"custom_block\": [1, \"proto\"]},"
                      " \"fields\": {}, \"topLevel\": true,"
                      " \"shadow\": false, \"x\": 0, \"y\": 400},\n";
            blocks += "\"proto\": {\"opcode\": \"procedures_prototype\","
                      " \"next\": null, \"parent\": \"pdef\", \"inputs\": {},"
                      " \"fields\": {}, \"topLevel\": false,"
                      " \"shadow\": true, \"mutation\": " +
                      protoMutation("inc", "[]", "[]", "true") + "},\n";
            blocks += "\"rep\": " + blockJson("control_repeat", "setout",
                "pdef", "{\"TIMES\": [3, [12, \"n\", \"vn\"], [4, \"0\"]],"
                " \"SUBSTACK\": [2, \"chg\"]}", "") + ",\n";
            blocks += "\"chg\": " + blockJson("data_changevariableby", "",
                "rep", "{\"VALUE\": [1, [4, \"3\"]]}",
                "\"VARIABLE\": [\"x\", \"vx\"]") + ",\n";
            blocks += "\"setout\": " + blockJson("data_setvariableto", "",
                "rep", "{\"VALUE\": [3, [12, \"x\", \"vx\"], [4, \"0\"]]}",
                "\"VARIABLE\": [\"out\", \"vout\"]") + "\n";
            // rep.next = setout は blockJson で指定済み
            const std::string vars =
                "\"vout\": [\"out\", 0], \"vx\": [\"x\", " + xInit +
                "], \"vn\": [\"n\", " + n + "]";
            return makeSb3(project(blocks, vars));
        };
        // 大きな n はガード付き fast path で O(1) に計算される。
        const std::vector<uint8_t> big = translationProject("2000000", "0");
        Sb3RewriteOptions opt;
        Sb3RewriteResult r = optimize(big, opt);
        CHECK(r.ok);
        CHECK(r.stats.recurrencesOptimized == 1);
        CHECK(runAndGetOut(r.data) == "6000000");
        // 非整数初期値はガードに外れて逐次へフォールバックする。
        const std::vector<uint8_t> frac = translationProject("4", "0.5");
        Sb3RewriteResult rf = optimize(frac, opt);
        CHECK(rf.ok);
        CHECK(runAndGetOut(rf.data) == "12.5");
        CHECK(runAndGetOut(frac) == runAndGetOut(rf.data));
        // n=0 は guard (n>=1) に外れて逐次（0 回）へ。
        const std::vector<uint8_t> zero = translationProject("0", "0");
        Sb3RewriteResult rz = optimize(zero, opt);
        CHECK(rz.ok);
        CHECK(runAndGetOut(rz.data) == "0");
    }

    // --- fib mod（定数法・変数法・範囲外フォールバック） -----------------
    {
        auto fibModProject = [](const std::string& modExpr,
                                const std::string& modInit,
                                const std::string& n) {
            std::string blocks;
            blocks += "\"hat\": " + blockJson("event_whenflagclicked", "call",
                                              "", "", "", true) + ",\n";
            blocks += "\"call\": {\"opcode\": \"procedures_call\","
                      " \"next\": null, \"parent\": \"hat\", \"inputs\": {},"
                      " \"fields\": {}, \"topLevel\": false,"
                      " \"shadow\": false, \"mutation\": "
                      "{\"tagName\": \"mutation\", \"children\": [],"
                      " \"proccode\": \"fib\", \"argumentids\": \"[]\","
                      " \"warp\": \"true\"}},\n";
            blocks += "\"pdef\": {\"opcode\": \"procedures_definition\","
                      " \"next\": \"rep\", \"parent\": null,"
                      " \"inputs\": {\"custom_block\": [1, \"proto\"]},"
                      " \"fields\": {}, \"topLevel\": true,"
                      " \"shadow\": false, \"x\": 0, \"y\": 400},\n";
            blocks += "\"proto\": {\"opcode\": \"procedures_prototype\","
                      " \"next\": null, \"parent\": \"pdef\", \"inputs\": {},"
                      " \"fields\": {}, \"topLevel\": false,"
                      " \"shadow\": true, \"mutation\": " +
                      protoMutation("fib", "[]", "[]", "true") + "},\n";
            blocks += "\"rep\": " + blockJson("control_repeat", "setout",
                "pdef", "{\"TIMES\": [3, [12, \"n\", \"vn\"], [4, \"0\"]],"
                " \"SUBSTACK\": [2, \"tset\"]}", "") + ",\n";
            blocks += "\"tset\": " + blockJson("data_setvariableto", "aset",
                "rep", "{\"VALUE\": [3, \"mod\", [4, \"0\"]]}",
                "\"VARIABLE\": [\"t\", \"vt\"]") + ",\n";
            blocks += "\"aset\": " + blockJson("data_setvariableto", "bset",
                "tset", "{\"VALUE\": [3, [12, \"b\", \"vb\"], [4, \"0\"]]}",
                "\"VARIABLE\": [\"a\", \"va\"]") + ",\n";
            blocks += "\"bset\": " + blockJson("data_setvariableto", "", "aset",
                "{\"VALUE\": [3, [12, \"t\", \"vt\"], [4, \"0\"]]}",
                "\"VARIABLE\": [\"b\", \"vb\"]") + ",\n";
            blocks += "\"sum\": " + blockJson("operator_add", "", "tset",
                "{\"NUM1\": [3, [12, \"a\", \"va\"], [4, \"0\"]],"
                " \"NUM2\": [3, [12, \"b\", \"vb\"], [4, \"0\"]]}", "") +
                ",\n";
            blocks += "\"mod\": " + blockJson("operator_mod", "", "tset",
                "{\"NUM1\": [3, \"sum\", [4, \"0\"]], \"NUM2\": " +
                modExpr + "}", "") + ",\n";
            blocks += "\"setout\": " + blockJson("data_setvariableto", "",
                "rep", "{\"VALUE\": [3, [12, \"b\", \"vb\"], [4, \"0\"]]}",
                "\"VARIABLE\": [\"out\", \"vout\"]") + "\n";
            const std::string vars =
                "\"vout\": [\"out\", 0], \"va\": [\"a\", 0],"
                " \"vb\": [\"b\", 1], \"vt\": [\"t\", 0],"
                " \"vn\": [\"n\", " + n + "], \"vm\": [\"m\", " + modInit +
                "]";
            return makeSb3(project(blocks, vars));
        };
        // 定数法: fib(1001) mod 1,000,000 = 403501
        {
            const std::vector<uint8_t> sb3 =
                fibModProject("[1, [4, \"1000000\"]]", "1000000", "1000");
            Sb3RewriteOptions opt;
            Sb3RewriteResult r = optimize(sb3, opt);
            CHECK(r.ok);
            CHECK(r.stats.recurrencesOptimized == 1);
            CHECK(runAndGetOut(r.data) == "403501");
            CHECK(runAndGetOut(sb3) == runAndGetOut(r.data));
        }
        // 変数法 + 巨大 n: fib(1e9+1) mod 1e6 = 937501
        {
            const std::vector<uint8_t> sb3 = fibModProject(
                "[3, [12, \"m\", \"vm\"], [4, \"0\"]]", "1000000",
                "1000000000");
            Sb3RewriteOptions opt;
            Sb3RewriteResult r = optimize(sb3, opt);
            CHECK(r.ok);
            CHECK(r.stats.recurrencesOptimized == 1);
            CHECK(runAndGetOut(r.data) == "937501");
        }
        // 法が 2^26 超は fast path を作らず逐次へ（n=10 で比較）
        {
            const std::vector<uint8_t> sb3 =
                fibModProject("[1, [4, \"100000000\"]]", "100000000", "10");
            Sb3RewriteOptions opt;
            Sb3RewriteResult r = optimize(sb3, opt);
            CHECK(r.ok);
            CHECK(r.stats.recurrencesOptimized == 0);
            CHECK(runAndGetOut(r.data) == runAndGetOut(sb3));
            CHECK(runAndGetOut(r.data) == "89");
        }
    }
    std::printf("optimize: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail;
}
