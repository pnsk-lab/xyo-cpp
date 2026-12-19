// xyo-cpp: インタプリタ経路の SAIKYO 閉形式ループ（ctlRepeat の
// tryInterpClosedForm）のテスト。
//   - JIT を off にしたインタプリタだけで、warp 中の多項式 repeat が
//     閉形式で直接評価され、最終値が逐次シミュレーションと一致する
//   - 非整数初期値など証明ドメイン外は逐次フォールバック（結果は一致）
//   - 非 warp 手続きでは適用しない（他スレッドからの中間状態観測を変えない）
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "core/cast.hpp"
#include "core/value.hpp"
#include "engine/runtime.hpp"
#include "jit/jit.hpp"
#include "jit/saikyo_bridge.hpp"
#include "load/sb3.hpp"
#include "load/zip.hpp"
#include "model/blocks.hpp"
#include "model/target.hpp"

using namespace xyo;

static int g_checks = 0, g_fail = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_fail; \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_EQ(a, b) do { ++g_checks; \
    if (!((a) == (b))) { ++g_fail; \
    std::printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, \
                #a, #b, (long long)(a), (long long)(b)); } } while (0)

extern "C" int64_t xyo_saikyo_interp_runs;
extern "C" int64_t xyo_saikyo_interp_rejects;

namespace {

/// warp 手続き run() 内に repeat(N 定数) { change y by x*x; change x by 1 }
/// を置いたプロジェクト。変数 x,y はスプライトローカル。
std::string makeProject(const std::string& times, const char* warp,
                        const std::string& xInit = "0",
                        const std::string& yInit = "0");
namespace {
std::string substituteAll(std::string s, const std::string& marker,
                          const std::string& repl) {
    for (size_t pos = 0; (pos = s.find(marker, pos)) != std::string::npos;)
        s.replace(pos, marker.size(), repl);
    return s;
}
}
std::string makeProjectImpl(const std::string& times, const char* warp) {
    const std::string tpl = R"QQ({"targets": [
    {"isStage": true, "name": "Stage", "variables": {}, "lists": {},
     "broadcasts": {}, "blocks": {}, "comments": {}, "costumes": [],
     "sounds": [], "currentCostume": 0, "volume": 100, "layerOrder": 0},
    {"isStage": false, "name": "S", "layerOrder": 1,
     "variables": {"vx": ["x", 0], "vy": ["y", 0]},
     "lists": {}, "broadcasts": {},
     "blocks": {
       "hat": {"opcode": "event_whenflagclicked", "next": "call",
               "parent": null, "inputs": {}, "fields": {},
               "topLevel": true, "shadow": false, "x": 0, "y": 0},
       "call": {"opcode": "procedures_call", "next": null, "parent": "hat",
                "inputs": {}, "fields": {},
                "topLevel": false, "shadow": false,
                "mutation": {"tagName": "mutation", "children": [],
                             "proccode": "run", "argumentids": "[]",
                             "argumentnames": "[]",
                             "argumentdefaults": "[]", "warp": "@WARP@"}},
       "def": {"opcode": "procedures_definition", "next": "loop",
               "parent": null, "inputs": {"custom_block": [1, "proto"]},
               "fields": {}, "topLevel": true, "shadow": false, "x": 0, "y": 400},
       "proto": {"opcode": "procedures_prototype", "next": null, "parent": "def",
                 "inputs": {}, "fields": {},
                 "topLevel": false, "shadow": true,
                 "mutation": {"tagName": "mutation", "children": [],
                              "proccode": "run",
                              "argumentids": "[]",
                              "argumentnames": "[]",
                              "argumentdefaults": "[]", "warp": "@WARP@"}},
       "loop": {"opcode": "control_repeat", "next": null, "parent": "def",
                "inputs": {"TIMES": [1, [4, "@TIMES@"]],
                           "SUBSTACK": [2, "body0"]},
                "fields": {}, "topLevel": false, "shadow": false},
       "body0": {"opcode": "data_changevariableby",
                 "next": "body1", "parent": "loop",
                 "inputs": {"VALUE": [3, "mul", [4, "0"]]},
                 "fields": {"VARIABLE": ["y", "vy"]},
                 "topLevel": false, "shadow": false},
       "body1": {"opcode": "data_changevariableby",
                 "next": null, "parent": "body0",
                 "inputs": {"VALUE": [1, [4, "1"]]},
                 "fields": {"VARIABLE": ["x", "vx"]},
                 "topLevel": false, "shadow": false},
       "mul": {"opcode": "operator_multiply", "next": null, "parent": "body0",
               "inputs": {"NUM1": [3, "xr", [4, "0"]],
                          "NUM2": [3, "xr2", [4, "0"]]},
               "fields": {},
               "topLevel": false, "shadow": false},
       "xr": {"opcode": "data_variable", "next": null,
              "parent": "mul", "inputs": {},
              "fields": {"VARIABLE": ["x", "vx"]},
              "topLevel": false, "shadow": false},
       "xr2": {"opcode": "data_variable", "next": null,
               "parent": "mul", "inputs": {},
               "fields": {"VARIABLE": ["x", "vx"]},
               "topLevel": false, "shadow": false}
     },
     "comments": {}, "costumes": [], "sounds": [], "currentCostume": 0,
     "volume": 100, "visible": true, "x": 0, "y": 0, "size": 100,
     "direction": 90, "draggable": false, "rotationStyle": "all around"}
  ],
  "monitors": [], "extensions": [], "meta": {"semver": "3.0.0"}
})QQ";
    return substituteAll(substituteAll(tpl, "@WARP@", warp), "@TIMES@", times);
}

std::string makeProject(const std::string& times, const char* warp,
                        const std::string& xInit, const std::string& yInit) {
    (void)xInit;
    (void)yInit;
    return makeProjectImpl(times, warp);
}

std::vector<uint8_t> zipWithProject(const std::string& json) {
    ZipWriter zw;
    zw.addFile("project.json",
               std::vector<uint8_t>(json.begin(), json.end()));
    return zw.finish();
}

struct RunResult {
    bool ok = false;
    double x = 0, y = 0;
    int64_t runs = 0, rejects = 0;
};

RunResult runProject(const std::string& times, const char* warp,
                     const std::string& xInit = "0",
                     const std::string& yInit = "0") {
    const int64_t runsBefore = xyo_saikyo_interp_runs;
    const int64_t rejBefore = xyo_saikyo_interp_rejects;
    std::string proj = makeProject(times, warp, xInit, yInit);
    // matpow と同じく初期値は JSON 内の ", 0]" を文字列置換で入れる
    // （raw string の内容に ")QQ" が紛れ込むのを避ける）。
    for (const auto& [id, json] :
         std::vector<std::pair<std::string, std::string>>{
             {"vx", xInit}, {"vy", yInit}}) {
        const std::string marker = "\"" + id + "\": [";
        const size_t begin = proj.find(marker);
        if (begin == std::string::npos) continue;
        const size_t comma = proj.find(", 0]", begin);
        if (comma == std::string::npos) continue;
        proj.replace(comma, 4, ", " + json + "]");
    }
    const auto sb3 = zipWithProject(proj);
    Runtime rt;
    RunResult res;
    Sb3LoadResult lr = loadSb3File(rt, sb3.data(), sb3.size());
    CHECK(lr.ok);
    if (!lr.ok) return res;
    rt.greenFlag();
    rt.runUntilDone(10000);
    Target* sp = rt.getSpriteTargetByName(u"S");
    CHECK(sp != nullptr);
    if (!sp) return res;
    auto getNum = [&](const char* id) -> double {
        Variable* v = sp->lookupVariableById(id);
        return v ? cast::toNumber(v->value) : -999.0;
    };
    res.x = getNum("vx");
    res.y = getNum("vy");
    res.runs = xyo_saikyo_interp_runs - runsBefore;
    res.rejects = xyo_saikyo_interp_rejects - rejBefore;
    res.ok = true;
    return res;
}

}  // namespace

int test_saikyo_interp_main() {
#ifdef XYO_SAIKYO
    // インタプリタ専用に JIT を切る（warp 手続きの JIT コンパイルを防ぐ）。
    // 後続テストのため終了時に戻す。
    const JitMode savedMode = jitMode();
    struct Restore { JitMode m; ~Restore() { setJitMode(m); } } restore{savedMode};
    setJitMode(JitMode::Off);

    // repeat(1000) { y += x*x; x += 1 }（x=0,y=0 開始）
    // → y = Σ_{x<1000} x² = 332833500、x = 1000。
    {
        RunResult r = runProject("1000", "true");
        CHECK(r.ok);
        double x = 0, y = 0;
        for (int i = 0; i < 1000; ++i) { y += x * x; x += 1; }
        CHECK_EQ(r.x, x);
        CHECK_EQ(r.y, y);
        CHECK(r.y == 332833500.0);
        if (xyo::jit::saikyo::available()) {
            CHECK(r.runs >= 1);      // インタプリタで閉形式が走った
            CHECK_EQ(r.rejects, 0);
        }
    }

    // 非整数初期値 x = 0.5 → 証明ドメイン外で逐次フォールバック。
    // 逐次結果: y = Σ x²（x = 0.5,1.5,...）, x = 4.5。
    {
        RunResult r = runProject("4", "true", "0.5");
        CHECK(r.ok);
        double x = 0.5, y = 0;
        for (int i = 0; i < 4; ++i) { y += x * x; x += 1; }
        CHECK(r.x == x);
        CHECK(r.y == y);
        CHECK_EQ(r.runs, 0);
    }

    // TIMES = 0 → 書き込み無し（変数は初期値のまま）。
    {
        RunResult r = runProject("0", "true", "3", "7");
        CHECK(r.ok);
        CHECK_EQ(r.x, 3.0);
        CHECK_EQ(r.y, 7.0);
    }

    // 非 warp 手続きでは閉形式を適用しない（中間状態は他スレッドに
    // 見え得るので逐次意味論を保つ）。結果自体は一致する。
    {
        RunResult r = runProject("100", "false");
        CHECK(r.ok);
        double x = 0, y = 0;
        for (int i = 0; i < 100; ++i) { y += x * x; x += 1; }
        CHECK(r.x == x);
        CHECK(r.y == y);
        CHECK_EQ(r.runs, 0);
    }
#else
    std::printf("test_saikyo_interp: skipped (saikyo not built)\n");
#endif
    std::printf("test_saikyo_interp: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail;
}
