// xyo-cpp: GPU 並列 VM の AVX2 CPU executor テスト。
// shader と同じ lane/writeback レイアウトを使い、straight-line numeric
// program の最終ライタ規則と xyo_gpu_repeat 経由の変数書き戻しを検査する。
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "core/cast.hpp"
#include "core/slist.hpp"
#include "engine/runtime.hpp"
#include "gpu/gpu_cpu_simd.hpp"
#include "gpu/gpu_isa.hpp"
#include "jit/jit.hpp"
#include "model/target.hpp"
#include "model/variable.hpp"

using namespace xyo;

static int g_checks = 0, g_fail = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_fail; \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

extern "C" int32_t xyo_gpu_repeat(JitCtx*, const void*, double);

namespace {

bool hostAvx2() {
#if (defined(__x86_64__) || defined(_M_X64)) && defined(__GNUC__)
    return __builtin_cpu_supports("avx2");
#else
    return false;
#endif
}

void op(std::vector<uint32_t>& code, gpu::Op opcode, uint32_t arg = 0) {
    code.push_back(opcode);
    code.push_back(arg);
}

void pushF(std::vector<uint32_t>& code, float value) {
    code.push_back(gpu::OP_PUSH);
    code.push_back(std::bit_cast<uint32_t>(value));
}

gpu::Program arithmeticProgram() {
    gpu::Program p;
    op(p.code, gpu::OP_ITER);
    pushF(p.code, 2.0f);
    op(p.code, gpu::OP_MUL);
    op(p.code, gpu::OP_LOADG, 0);
    op(p.code, gpu::OP_ADD);
    op(p.code, gpu::OP_STOREVM, 0 | (0u << 16));
    op(p.code, gpu::OP_ITER);
    op(p.code, gpu::OP_PUSH64, 0);
    op(p.code, gpu::OP_MOD);
    pushF(p.code, 2.0f);
    op(p.code, gpu::OP_SUB);
    op(p.code, gpu::OP_STOREVM, 1 | (1u << 16));
    op(p.code, gpu::OP_HALT);
    p.nSlots = 2;
    p.globals.push_back({"g", u"g"});
    p.constants.push_back(5.0);
    p.wbVars.push_back({"a", u"a", 0, 0});
    p.wbVars.push_back({"b", u"b", 1, 1});
    return p;
}

int testDirectExecutor() {
    if (!hostAvx2()) {
        std::printf("gpu-cpu-simd: AVX2 unavailable; direct checks skipped\n");
        return 0;
    }
    gpu::Program p = arithmeticProgram();
    CHECK(gpu::cpuSimdProgramSupported(p));

    double globals[] = {3.0};
    uint32_t wbSlots[] = {0, 1};
    gpu::ExecRequest req;
    req.code = p.code.data();
    req.codeLen = p.code.size();
    req.globals = globals;
    req.nGlobals = 1;
    req.constants = p.constants.data();
    req.nConstants = 1;
    req.nSlots = p.nSlots;
    req.lanes = 13;
    req.nWb = 2;
    req.wbSlots = wbSlots;
    req.baseSeed = 123;
    CHECK(gpu::cpuSimdExecParallel(req));
    CHECK(req.executed);
    CHECK(req.laneOut != nullptr);
    if (!req.executed || !req.laneOut) return g_fail;

    const uint32_t stride = gpu::laneOutStride(req.nWb, 0);
    const double* last = req.laneOut + size_t(req.lanes - 1) * stride;
    CHECK(req.laneStateOnlyFinal);           // 中間レーンは走査しない
    CHECK(last[8] == 3.0);                   // wb0/wb1 両方を書いた
    CHECK(last[9] == 27.0);                  // lane12: 12*2+3
    CHECK(last[10] == 0.0);                  // lane12: 12%5-2
    CHECK(last[gpu::laneOutDirectionOffset(2)] == 90.0);

    // 読み取り前定義の無い LOADV は shader の guarded fallback と同様に
    // 実行を採用しない（副作用はまだ writeback されていない）。
    gpu::Program bad = arithmeticProgram();
    bad.code.insert(bad.code.begin(), {gpu::OP_LOADV, 1, gpu::OP_NEG, 0,
                                       gpu::OP_STOREV, 1});
    gpu::ExecRequest badReq = req;
    badReq.code = bad.code.data();
    badReq.codeLen = bad.code.size();
    badReq.executed = false;
    badReq.laneOut = nullptr;
    CHECK(!gpu::cpuSimdExecParallel(badReq));
    CHECK(!badReq.executed);

    // 分岐を含む program は v1 の CPU SIMD subset 対象外。
    gpu::Program branch = arithmeticProgram();
    op(branch.code, gpu::OP_JMP, 0);
    CHECK(!gpu::cpuSimdProgramSupported(branch));
    branch = arithmeticProgram();
    branch.hasPenOps = true;
    CHECK(!gpu::cpuSimdProgramSupported(branch));
    return g_fail;
}

int testRandomLanes() {
    if (!hostAvx2()) return 0;
    gpu::Program p;
    pushF(p.code, 1.0f);
    pushF(p.code, 10.0f);
    op(p.code, gpu::OP_RAND);
    op(p.code, gpu::OP_STOREVM, 0);
    op(p.code, gpu::OP_HALT);
    p.nSlots = 1;
    p.wbVars.push_back({"r", u"r", 0, 0});
    CHECK(gpu::cpuSimdProgramSupported(p));

    uint32_t wbSlots[] = {0};
    gpu::ExecRequest req;
    req.code = p.code.data();
    req.codeLen = p.code.size();
    req.nSlots = 1;
    req.lanes = 9;
    req.nWb = 1;
    req.wbSlots = wbSlots;
    req.baseSeed = 77;
    CHECK(gpu::cpuSimdExecParallel(req));
    if (!req.executed) return g_fail;
    const uint32_t stride = gpu::laneOutStride(1, 0);
    const double* last = req.laneOut + size_t(req.lanes - 1) * stride;
    const double firstValue = last[9];
    CHECK(firstValue >= 1.0 && firstValue <= 10.0);
    CHECK(firstValue == std::floor(firstValue));

    req.executed = false;
    req.laneOut = nullptr;
    CHECK(gpu::cpuSimdExecParallel(req));
    const double* last2 = req.laneOut + size_t(req.lanes - 1) * stride;
    CHECK(last2[9] == firstValue);           // 同一 seed では lane 系列が決定的
    return g_fail;
}

gpu::Program listProgram() {
    gpu::Program p;
    op(p.code, gpu::OP_ITER);
    pushF(p.code, 1.0f);
    op(p.code, gpu::OP_ADD);
    op(p.code, gpu::OP_LIST_ITEM, 0);       // read[(iter+1)-1]
    pushF(p.code, 2.0f);
    op(p.code, gpu::OP_MUL);
    op(p.code, gpu::OP_LIST_APPEND, 0);     // write append value
    op(p.code, gpu::OP_HALT);
    p.readLists.push_back({"rin", u"rin"});
    p.writeLists.push_back({"wout", u"wout"});
    p.maxListEvents = 1;
    return p;
}

void fillListRequest(gpu::ExecRequest& req, gpu::Program& p,
                     const double* items, const uint32_t* offsets,
                     uint32_t nItems, uint32_t lanes) {
    req.code = p.code.data();
    req.codeLen = p.code.size();
    req.listItems = items;
    req.nListItems = nItems;
    req.nReadLists = 1;
    req.listOffsets = offsets;
    req.maxListEvents = 1;
    req.nWriteLists = 1;
    req.lanes = lanes;
}

int testListExecutor() {
    if (!hostAvx2()) return 0;
    gpu::Program p = listProgram();
    CHECK(gpu::cpuSimdProgramSupported(p));
    double items[17];
    for (int i = 0; i < 17; ++i) items[i] = 10.0 * (i + 1);
    const uint32_t offsets[] = {0, 17};
    gpu::ExecRequest req;
    fillListRequest(req, p, items, offsets, 17, 17);
    CHECK(gpu::cpuSimdExecParallel(req));
    CHECK(req.executed);
    if (!req.executed) return g_fail;
    CHECK(req.compactListEvents);
    CHECK(req.compactListEventStride == 1);
    CHECK(req.compactListEventData != nullptr);
    for (uint32_t lane = 0; lane < 17; ++lane)
        CHECK(req.compactListEventData[lane] == 20.0 * (lane + 1));

    Runtime rt;
    Sprite sprite{&rt};
    Target target{&rt, &sprite};
    target.variables.emplace(
        "rin", Variable::create("rin", u"rin", Variable::kListType, false));
    target.variables.emplace(
        "wout", Variable::create("wout", u"wout", Variable::kListType, false));
    Variable* rv = target.lookupVariableById("rin");
    Variable* wv = target.lookupVariableById("wout");
    CHECK(rv && rv->list && wv && wv->list);
    if (!rv || !rv->list || !wv || !wv->list) return g_fail;
    for (int i = 0; i < 17; ++i)
        rv->list->push(Value::num(10.0 * (i + 1)));
    JitCtx ctx{};
    ctx.runtime = &rt;
    ctx.target = &target;
    ctx.isWarp = 1;
    const int32_t got = xyo_gpu_repeat(&ctx, &p, 17.0);
    CHECK(got == 1);
    CHECK(wv->list->len == 17);
    if (wv->list->len == 17)
        for (uint32_t i = 0; i < 17; ++i)
            CHECK(wv->list->get0(i).asNumberUnchecked() == 20.0 * (i + 1));
    return g_fail;
}


void makeWriteTarget(Runtime& rt, Target& target, const char* name,
                     std::initializer_list<double> values) {
    target.variables.emplace(
        name, Variable::create(name, u"w", Variable::kListType, false));
    Variable* var = target.lookupVariableById(name);
    for (double v : values) var->list->push(Value::num(v));
}

bool runWriteProgram(gpu::Program& p, Runtime& rt, Target& target,
                     double lanes) {
    JitCtx ctx{};
    ctx.runtime = &rt;
    ctx.target = &target;
    ctx.isWarp = 1;
    return xyo_gpu_repeat(&ctx, &p, lanes) == 1;
}

gpu::Program laneIndexValueWriteProgram(gpu::Op writeOp) {
    gpu::Program p;
    pushF(p.code, 1.0f);                    // index = 1
    if (writeOp != gpu::OP_LIST_DELETE &&
        writeOp != gpu::OP_LIST_DELETEALL) {
        op(p.code, gpu::OP_ITER);
        pushF(p.code, 1.0f);
        op(p.code, gpu::OP_ADD);
        pushF(p.code, 10.0f);
        op(p.code, gpu::OP_MUL);            // value = (lane + 1) * 10
    }
    op(p.code, writeOp, 0);
    op(p.code, gpu::OP_HALT);
    p.writeLists.push_back({"w", u"w"});
    p.maxListEvents = 1;
    return p;
}

int testCompactListWrites() {
    if (!hostAvx2()) return 0;
    {
        Runtime rt;
        Sprite sprite{&rt};
        Target target{&rt, &sprite};
        makeWriteTarget(rt, target, "w", {100, 200, 300});
        Variable* var = target.lookupVariableById("w");
        gpu::Program p = laneIndexValueWriteProgram(gpu::OP_LIST_REPLACE);
        CHECK(gpu::cpuSimdProgramSupported(p));
        CHECK(runWriteProgram(p, rt, target, 16));
        CHECK(var->list->len == 3);
        if (var->list->len == 3) {
            CHECK(var->list->get0(0).asNumberUnchecked() == 160.0);
            CHECK(var->list->get0(1).asNumberUnchecked() == 200.0);
            CHECK(var->list->get0(2).asNumberUnchecked() == 300.0);
        }
    }
    {
        Runtime rt;
        Sprite sprite{&rt};
        Target target{&rt, &sprite};
        makeWriteTarget(rt, target, "w", {100, 200, 300});
        Variable* var = target.lookupVariableById("w");
        gpu::Program p = laneIndexValueWriteProgram(gpu::OP_LIST_INSERT);
        CHECK(runWriteProgram(p, rt, target, 16));
        CHECK(var->list->len == 19);
        if (var->list->len == 19) {
            CHECK(var->list->get0(0).asNumberUnchecked() == 160.0);
            CHECK(var->list->get0(1).asNumberUnchecked() == 150.0);
            CHECK(var->list->get0(15).asNumberUnchecked() == 10.0);
            CHECK(var->list->get0(16).asNumberUnchecked() == 100.0);
        }
    }
    {
        Runtime rt;
        Sprite sprite{&rt};
        Target target{&rt, &sprite};
        makeWriteTarget(rt, target, "w",
                        {10, 20, 30, 40, 50, 60, 70, 80, 90, 100,
                         110, 120, 130, 140, 150, 160, 170, 180, 190, 200});
        Variable* var = target.lookupVariableById("w");
        gpu::Program p = laneIndexValueWriteProgram(gpu::OP_LIST_DELETE);
        CHECK(runWriteProgram(p, rt, target, 16));
        CHECK(var->list->len == 4);
        if (var->list->len == 4) {
            CHECK(var->list->get0(0).asNumberUnchecked() == 170.0);
            CHECK(var->list->get0(3).asNumberUnchecked() == 200.0);
        }
    }
    {
        Runtime rt;
        Sprite sprite{&rt};
        Target target{&rt, &sprite};
        makeWriteTarget(rt, target, "w", {100, 200, 300});
        Variable* var = target.lookupVariableById("w");
        gpu::Program p;
        op(p.code, gpu::OP_LIST_DELETEALL, 0);
        op(p.code, gpu::OP_HALT);
        p.writeLists.push_back({"w", u"w"});
        p.maxListEvents = 1;
        CHECK(gpu::cpuSimdProgramSupported(p));
        CHECK(runWriteProgram(p, rt, target, 16));
        CHECK(var->list->len == 0);
    }
    return g_fail;
}


int testMultipleAppendOrdering() {
    if (!hostAvx2()) return 0;
    Runtime rt;
    Sprite sprite{&rt};
    Target target{&rt, &sprite};
    makeWriteTarget(rt, target, "w", {});
    target.variables.emplace(
        "w2", Variable::create("w2", u"w2", Variable::kListType, false));
    Variable* w0 = target.lookupVariableById("w");
    Variable* w1 = target.lookupVariableById("w2");
    CHECK(w0 && w0->list && w1 && w1->list);
    if (!w0 || !w0->list || !w1 || !w1->list) return g_fail;

    gpu::Program p;
    op(p.code, gpu::OP_ITER);
    pushF(p.code, 1.0f);
    op(p.code, gpu::OP_ADD);
    op(p.code, gpu::OP_LIST_APPEND, 0);
    op(p.code, gpu::OP_ITER);
    pushF(p.code, 1.0f);
    op(p.code, gpu::OP_ADD);
    pushF(p.code, 10.0f);
    op(p.code, gpu::OP_MUL);
    op(p.code, gpu::OP_LIST_APPEND, 1);
    op(p.code, gpu::OP_HALT);
    p.writeLists.push_back({"w", u"w"});
    p.writeLists.push_back({"w2", u"w2"});
    p.maxListEvents = 2;
    CHECK(gpu::cpuSimdProgramSupported(p));
    CHECK(runWriteProgram(p, rt, target, 16));
    CHECK(w0->list->len == 16);
    CHECK(w1->list->len == 16);
    if (w0->list->len == 16 && w1->list->len == 16) {
        for (uint32_t i = 0; i < 16; ++i) {
            CHECK(w0->list->get0(i).asNumberUnchecked() == double(i + 1));
            CHECK(w1->list->get0(i).asNumberUnchecked() == 10.0 * (i + 1));
        }
    }
    return g_fail;
}

int testAppendListLimit() {
    if (!hostAvx2()) return 0;
    Runtime rt;
    Sprite sprite{&rt};
    Target target{&rt, &sprite};
    makeWriteTarget(rt, target, "w", {0});
    Variable* var = target.lookupVariableById("w");
    gpu::Program p;
    op(p.code, gpu::OP_ITER);
    pushF(p.code, 1.0f);
    op(p.code, gpu::OP_ADD);
    op(p.code, gpu::OP_LIST_APPEND, 0);
    op(p.code, gpu::OP_HALT);
    p.writeLists.push_back({"w", u"w"});
    p.maxListEvents = 1;
    CHECK(gpu::cpuSimdProgramSupported(p));

    const uint32_t oldLimit = xyo_list_limit;
    xyo_list_limit = 3;
    const bool ok = runWriteProgram(p, rt, target, 16);
    xyo_list_limit = oldLimit;
    CHECK(ok);
    CHECK(var->list->len == 3);
    if (var->list->len == 3) {
        CHECK(var->list->get0(1).asNumberUnchecked() == 1.0);
        CHECK(var->list->get0(2).asNumberUnchecked() == 2.0);
    }
    return g_fail;
}

int testRuntimeWriteback() {
    if (!hostAvx2()) return 0;
    Runtime rt;
    Sprite sprite{&rt};
    Target target{&rt, &sprite};
    target.variables.emplace(
        "v", Variable::create("v", u"v", Variable::kScalarType, false));
    Variable* var = target.lookupVariableById("v");
    CHECK(var != nullptr);
    if (!var) return g_fail;
    var->value = Value::num(0.0);

    gpu::Program p;
    op(p.code, gpu::OP_ITER);
    pushF(p.code, 1.0f);
    op(p.code, gpu::OP_ADD);
    op(p.code, gpu::OP_STOREVM, 0);
    op(p.code, gpu::OP_HALT);
    p.nSlots = 1;
    p.wbVars.push_back({"v", u"v", 0, 0});
    CHECK(gpu::cpuSimdProgramSupported(p));

    JitCtx ctx{};
    ctx.runtime = &rt;
    ctx.target = &target;
    ctx.isWarp = 1;
    const int32_t got = xyo_gpu_repeat(&ctx, &p, 17.0);
    CHECK(got == 1);
    CHECK(var->value.asNumberUnchecked() == 17.0);

    const bool hadEnv = std::getenv("XYO_GPU_AVX") != nullptr;
    const std::string oldEnv = hadEnv ? std::getenv("XYO_GPU_AVX") : "";
    setenv("XYO_GPU_AVX", "0", 1);
    CHECK(!gpu::cpuSimdProgramSupported(p));
    if (hadEnv) setenv("XYO_GPU_AVX", oldEnv.c_str(), 1);
    else unsetenv("XYO_GPU_AVX");
    return g_fail;
}

} // namespace

int test_gpu_cpu_simd_main() {
    const int before = g_fail;
    testDirectExecutor();
    testRandomLanes();
    testListExecutor();
    testCompactListWrites();
    testMultipleAppendOrdering();
    testAppendListLimit();
    testRuntimeWriteback();
    std::printf("gpu-cpu-simd: %d checks, %d failures\n",
                g_checks, g_fail - before);
    return g_fail - before;
}
