// Live headless Vulkan regression tests; no renderer / OpenGL involved.
// Run in separate processes with XYO_TEST_VULKAN=1, then additionally
// XYO_GPU_VK_RECORDS=1 for the legacy allocation/pipeline comparison.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>
#include "core/rng.hpp"
#include "engine/runtime.hpp"
#include "gpu/gpu_isa.hpp"
#include "gpu/gpu_vulkan.hpp"
#include "load/sb3.hpp"
#include "model/target.hpp"
#include "model/variable.hpp"
#if defined(XYO_JIT)
#include "jit/jit.hpp"
extern "C" int32_t xyo_gpu_repeat(xyo::JitCtx*, const void*, double);
#endif

namespace {
using namespace xyo;
int checks = 0, failures = 0;
#define VCHECK(c) do { ++checks; if (!(c)) { ++failures; \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
uint32_t bits(float f) {
    uint32_t u; std::memcpy(&u, &f, sizeof(u)); return u;
}
void op(std::vector<uint32_t>& c, uint32_t opcode, uint32_t arg = 0) {
    c.push_back(opcode); c.push_back(arg);
}
void push(std::vector<uint32_t>& c, float f) { op(c, gpu::OP_PUSH, bits(f)); }

// Explicit independent oracle: each lane writes its index and red pen
// (width 3, transparency 25), then a point and two lines. A move after
// penUp changes position but must NOT increment the stroke count.
std::vector<uint32_t> fixture() {
    std::vector<uint32_t> c;
    op(c, gpu::OP_PENUP);
    op(c, gpu::OP_ITER); op(c, gpu::OP_STOREVM, 0);
    push(c, 3); op(c, gpu::OP_PENSIZE);
    push(c, 16711680); op(c, gpu::OP_PENCOLN);
    push(c, 25); op(c, gpu::OP_PENCOLP, 3);
    op(c, gpu::OP_ITER); push(c, 7); op(c, gpu::OP_GOTOXY);
    op(c, gpu::OP_PENDOWN);
    op(c, gpu::OP_ITER); push(c, 8); op(c, gpu::OP_GOTOXY);
    push(c, 1); op(c, gpu::OP_CHANGEY);
    op(c, gpu::OP_PENUP);
    op(c, gpu::OP_ITER); push(c, 2); op(c, gpu::OP_ADD);
    op(c, gpu::OP_SETX);
    op(c, gpu::OP_HALT);
    return c;
}
gpu::ExecRequest request(const std::vector<uint32_t>& code, uint32_t lanes,
                         uint32_t maxPerLane = 32) {
    static const uint32_t wbSlot = 0;
    gpu::ExecRequest r;
    r.code = code.data(); r.codeLen = code.size();
    r.lanes = lanes; r.maxPerLane = maxPerLane;
    r.nSlots = 1; r.nWb = 1; r.wbSlots = &wbSlot;
    r.fenceL = r.fenceB = -1e30f;
    r.fenceR = r.fenceT = 1e30f;
    return r;
}
void checkLanes(const gpu::ExecRequest& r) {
    VCHECK(r.executed); VCHECK(!r.overflow);
    VCHECK(r.nRecords == r.lanes * 3u);
    VCHECK(r.laneOut != nullptr);
    if (!r.laneOut) return;
    const uint32_t stride = gpu::laneOutStride(1);
    const uint32_t flags = 1u | 2u | 4u | 16u |
        gpu::kLaneFlagX | gpu::kLaneFlagY | gpu::kLaneFlagSize |
        gpu::kLaneFlagHue | gpu::kLaneFlagSat |
        gpu::kLaneFlagBri | gpu::kLaneFlagTransp;
    bool allMatch = true;
    for (uint32_t lane = 0; lane < r.lanes; ++lane) {
        const double* p = r.laneOut + size_t(lane) * stride;
        if (uint32_t(p[0]) != flags || p[1] != double(lane + 2) || p[2] != 9 ||
            p[3] != 3 || p[4] != 0 || p[5] != 100 || p[6] != 100 ||
            p[7] != 25 || uint32_t(p[8]) != 1u || p[9] != double(lane) ||
            p[10] != 50) {
            std::printf("Vulkan lane oracle mismatch at lane %u\n", lane);
            allMatch = false; break;
        }
    }
    VCHECK(allMatch);
}
// Verify all seven carried-initialization parameters independently of the
// body. A move produces no stroke in lane0 (up), one in every other lane
// (penDownAll), and does not modify any of the carried pen attributes.
void carriedInitializationCase() {
    std::vector<uint32_t> code;
    push(code, 4); push(code, 5); op(code, gpu::OP_GOTOXY);
    op(code, gpu::OP_HALT);
    auto r = request(code, 65);
    r.startX = 1; r.startY = 2;
    r.penDown = false; r.penDownAll = true;
    r.penSize = 3;
    r.penHSV[0] = 10; r.penHSV[1] = 20;
    r.penHSV[2] = 30; r.penHSV[3] = 40;
    r.endAttrMask = 31;
    r.endAttr[0] = 6; r.endAttr[1] = 50; r.endAttr[2] = 60;
    r.endAttr[3] = 70; r.endAttr[4] = 80;
    const bool ok = gpu::vulkanExecParallel(r);
    VCHECK(ok);
    if (!ok) return;
    VCHECK(r.executed); VCHECK(!r.overflow);
    VCHECK(r.nRecords == 64);
    VCHECK(r.laneOut != nullptr);
    if (!r.laneOut) return;
    bool allMatch = true;
    for (uint32_t lane = 0; lane < r.lanes; ++lane) {
        const double* p = r.laneOut + size_t(lane) * gpu::laneOutStride(1);
        const uint32_t flags = 1u | gpu::kLaneFlagX | gpu::kLaneFlagY |
                               (lane ? 8u : 0u);
        if (uint32_t(p[0]) != flags || p[1] != 4 || p[2] != 5 ||
            p[3] != (lane ? 6 : 3) || p[4] != (lane ? 50 : 10) ||
            p[5] != (lane ? 60 : 20) || p[6] != (lane ? 70 : 30) ||
            p[7] != (lane ? 80 : 40) || uint32_t(p[8]) != 0 || p[9] != 0) {
            std::printf("Vulkan carried initialization mismatch at lane %u\n", lane);
            allMatch = false; break;
        }
    }
    VCHECK(allMatch);
}

// f64 VM math precision and constant-table execution.
void mathPrecisionCase() {
    using namespace xyo::gpu;
    std::vector<uint32_t> code;
    std::vector<double> constants;
    auto pushd = [&](double v) {
        constants.push_back(v);
        op(code, OP_PUSH64, uint32_t(constants.size() - 1));
    };
    // slot i, wb i: var[i] = expression
    auto emitStore = [&](uint32_t slot, uint32_t wb) {
        op(code, OP_STOREVM, slot | (wb << 16));
    };
    op(code, OP_ITER); emitStore(0, 0);
    pushd(0.1); pushd(0.2); op(code, OP_ADD); emitStore(1, 1);
    pushd(30.0); op(code, OP_MATH, M_SIN); emitStore(2, 2);
    pushd(60.0); op(code, OP_MATH, M_COS); emitStore(3, 3);
    pushd(45.0); op(code, OP_MATH, M_TAN); emitStore(4, 4);
    pushd(0.5); op(code, OP_MATH, M_ASIN); emitStore(5, 5);
    pushd(0.5); op(code, OP_MATH, M_ACOS); emitStore(6, 6);
    pushd(1.0); op(code, OP_MATH, M_ATAN); emitStore(7, 7);
    pushd(2.0); op(code, OP_MATH, M_LN); emitStore(8, 8);
    pushd(100.0); op(code, OP_MATH, M_LOG); emitStore(9, 9);
    pushd(1.0); op(code, OP_MATH, M_EXP); emitStore(10, 10);
    pushd(2.0); op(code, OP_MATH, M_EXP10); emitStore(11, 11);
    op(code, OP_HALT);

    constexpr uint32_t n = 12;
    uint32_t slots[n];
    for (uint32_t i = 0; i < n; ++i) slots[i] = i;
    ExecRequest r;
    r.code = code.data(); r.codeLen = code.size();
    r.constants = constants.data();
    r.nConstants = uint32_t(constants.size());
    r.nSlots = n; r.nWb = n; r.wbSlots = slots;
    r.lanes = 1; r.maxPerLane = 32;
    r.fenceL = r.fenceB = -1e30;
    r.fenceR = r.fenceT = 1e30;
    const bool ok = vulkanExecParallel(r);
    VCHECK(ok);
    if (!ok) return;
    VCHECK(r.executed); VCHECK(!r.overflow);
    if (!r.laneOut) return;
    const uint32_t stride = laneOutStride(n);
    const uint32_t mw = (n + 31) / 32;
    const double* p = r.laneOut + 8 + mw;   // wb values
    (void)stride;
    VCHECK(p[0] == 0.0);
    VCHECK(p[1] == 0.1 + 0.2);               // exact binary64 sum
    VCHECK(p[1] != double(float(0.1f) + float(0.2f)));
    VCHECK(std::fabs(p[2] - 0.5) < 1e-12);
    VCHECK(std::fabs(p[3] - 0.5) < 1e-12);
    VCHECK(std::fabs(p[4] - 1.0) < 1e-12);
    VCHECK(std::fabs(p[5] - 30.0) < 1e-9);
    VCHECK(std::fabs(p[6] - 60.0) < 1e-9);
    VCHECK(std::fabs(p[7] - 45.0) < 1e-9);
    VCHECK(std::fabs(p[8] - std::log(2.0)) < 1e-13);
    VCHECK(std::fabs(p[9] - 2.0) < 1e-12);
    VCHECK(std::fabs(p[10] - std::exp(1.0)) < 1e-12);
    VCHECK(std::fabs(p[11] - 100.0) < 1e-9);
}


// Motion blocks: direction wrap, turn, move-steps position and writeback.
void motionCase() {
    using namespace xyo::gpu;
    std::vector<uint32_t> c;
    // direction 0, move 10 -> (0, 10); store direction in wb 0/1
    push(c, 0.0f); op(c, OP_SETDIR);
    push(c, 10.0f); op(c, OP_MOVESTEPS);
    op(c, OP_DIR); op(c, OP_STOREVM, 0u | (0u << 16));
    push(c, 90.0f); op(c, OP_TURNRIGHT);
    op(c, OP_DIR); op(c, OP_STOREVM, 1u | (1u << 16));
    op(c, OP_HALT);
    const uint32_t wbSlots[2] = {0u, 1u};
    ExecRequest r;
    r.code = c.data(); r.codeLen = c.size();
    r.nSlots = 2; r.nWb = 2; r.wbSlots = wbSlots;
    r.lanes = 4; r.maxPerLane = 8;
    r.startX = 0; r.startY = 0; r.startDirection = 90;
    r.fenceL = r.fenceB = -1e30;
    r.fenceR = r.fenceT = 1e30;
    const bool ok = vulkanExecParallel(r);
    VCHECK(ok);
    if (!ok) return;
    VCHECK(r.executed); VCHECK(!r.overflow);
    VCHECK(r.nRecords == 0);
    if (!r.laneOut) return;
    const uint32_t stride = laneOutStride(2);
    bool all = true;
    for (uint32_t lane = 0; lane < r.lanes; ++lane) {
        const double* p = r.laneOut + size_t(lane) * stride;
        const uint32_t f = uint32_t(p[0]);
        const double x = p[1], y = p[2];
        const double d = p[laneOutDirectionOffset(2)];
        const double d0 = p[8 + 1 + 0];   // wb 0 (mw=1)
        const double d1 = p[8 + 1 + 1];   // wb 1
        if (!(f & (1u << 6)) || !(f & (1u << 7)) ||
            !(f & kLaneFlagDirection) ||
            std::fabs(x) > 1e-12 || std::fabs(y - 10.0) > 1e-12 ||
            std::fabs(d - 90.0) > 1e-12 ||
            std::fabs(d0) > 1e-12 || std::fabs(d1 - 90.0) > 1e-12) {
            std::printf("Vulkan motion mismatch at lane %u\n", lane);
            all = false; break;
        }
    }
    VCHECK(all);
}



// Private lane-local list: deleteall + append/item per lane, final state from
// the last lane written to privateOut.
void privateListCase() {
    using namespace xyo::gpu;
    std::vector<uint32_t> c;
    op(c, OP_LIST_DELETEALL, 0);
    op(c, OP_ITER); push(c, 1.0f); op(c, OP_ADD); op(c, OP_STOREV, 0);
    op(c, OP_LOADV, 0); op(c, OP_LIST_APPEND, 0);
    push(c, 1.0f); op(c, OP_LIST_ITEM, 0);
    op(c, OP_STOREVM, 1u | (0u << 16));
    op(c, OP_HALT);
    std::vector<double> priv(size_t(kPrivateListCap + 1), 0.0);
    const uint32_t offs[2] = {0, 0};
    const uint32_t wbSlot = 1;
    const uint32_t prRead = 0, prWrite = 0;
    ExecRequest r;
    r.code = c.data(); r.codeLen = c.size();
    r.nSlots = 2; r.nWb = 1; r.wbSlots = &wbSlot;
    r.nReadLists = 1; r.nWriteLists = 1;
    r.listOffsets = offs; r.nListItems = 0;
    r.nPrivateLists = 1;
    r.privateReadIdx = &prRead; r.privateWriteIdx = &prWrite;
    r.privateOut = priv.data();
    r.lanes = 4; r.maxPerLane = 8;
    r.fenceL = r.fenceB = -1e30; r.fenceR = r.fenceT = 1e30;
    const bool ok = vulkanExecParallel(r);
    VCHECK(ok);
    if (!ok) return;
    VCHECK(r.executed && !r.overflow && r.laneOut);
    if (!r.laneOut) return;
    const uint32_t stride = laneOutStride(1, 0);
    bool all = true;
    for (uint32_t lane = 0; lane < r.lanes; ++lane) {
        const double* p = r.laneOut + size_t(lane) * stride;
        if (p[9] != double(lane + 1)) { all = false; break; }
    }
    VCHECK(all);
    VCHECK(priv[0] == 1.0);
    VCHECK(priv[1] == 4.0);
}

// Snapshot-RW: each lane reads and replaces a lane-unique index, then reads
// the replaced value back.
void snapshotListCase() {
    using namespace xyo::gpu;
    std::vector<uint32_t> c;
    op(c, OP_ITER); push(c, 1.0f); op(c, OP_ADD);
    op(c, OP_STOREV, 0);
    op(c, OP_LOADV, 0);
    op(c, OP_LOADV, 0); op(c, OP_LIST_ITEM, 0);
    push(c, 1.0f); op(c, OP_ADD);
    op(c, OP_LIST_REPLACE, 0);
    op(c, OP_LOADV, 0); op(c, OP_LIST_ITEM, 0);
    op(c, OP_STOREVM, 1u | (0u << 16));
    op(c, OP_HALT);
    const double items[3] = {10, 20, 30};
    const uint32_t offs[2] = {0, 3};
    const uint32_t wbSlot = 1;
    const uint32_t sr = 0, sw = 0;
    ExecRequest r;
    r.code = c.data(); r.codeLen = c.size();
    r.nSlots = 2; r.nWb = 1; r.wbSlots = &wbSlot;
    r.listItems = items; r.nListItems = 3;
    r.nReadLists = 1; r.nWriteLists = 1; r.listOffsets = offs;
    r.maxListEvents = 1;
    r.nSnapshotRW = 1;
    r.snapshotRWReadIdx = &sr; r.snapshotRWWriteIdx = &sw;
    r.lanes = 3; r.maxPerLane = 8;
    r.fenceL = r.fenceB = -1e30; r.fenceR = r.fenceT = 1e30;
    const bool ok = vulkanExecParallel(r);
    VCHECK(ok);
    if (!ok) return;
    VCHECK(r.executed && !r.overflow && r.laneOut);
    if (!r.laneOut) return;
    const uint32_t stride = laneOutStride(1, 1);
    const uint32_t listCountOff = laneOutListCountOffset(1);
    const uint32_t eventsOff = laneOutListEventsOffset(1);
    bool all = true;
    for (uint32_t lane = 0; lane < r.lanes; ++lane) {
        const double* p = r.laneOut + size_t(lane) * stride;
        const double expected = items[lane] + 1.0;
        if (p[9] != expected || p[listCountOff] != 1 ||
            p[eventsOff] != 1.0 || p[eventsOff + 1] != 0.0 ||
            p[eventsOff + 2] != double(lane + 1) ||
            p[eventsOff + 3] != expected) {
            all = false; break;
        }
    }
    VCHECK(all);
}

// Guarded slot is initialized from its snapshot; first read before write sets
// the per-lane read-before-write mask in the flags high bits.
void guardedSlotCase() {
    using namespace xyo::gpu;
    std::vector<uint32_t> c;
    op(c, OP_LOADV, 0);
    push(c, 1.0f); op(c, OP_ADD);
    op(c, OP_STOREVM, 0u | (0u << 16));
    op(c, OP_HALT);
    const double globals[1] = {5.0};
    const uint32_t wbSlot = 0;
    const uint32_t gSlot = 0, gGlob = 0;
    ExecRequest r;
    r.code = c.data(); r.codeLen = c.size();
    r.nSlots = 1; r.nWb = 1; r.wbSlots = &wbSlot;
    r.nGlobals = 1; r.globals = globals;
    r.nGuardedSlots = 1;
    r.guardedSlotIdx = &gSlot; r.guardedSlotGlobal = &gGlob;
    r.lanes = 2; r.maxPerLane = 8;
    r.fenceL = r.fenceB = -1e30; r.fenceR = r.fenceT = 1e30;
    const bool ok = vulkanExecParallel(r);
    VCHECK(ok);
    if (!ok) return;
    VCHECK(r.executed && !r.overflow && r.laneOut);
    if (!r.laneOut) return;
    const uint32_t stride = laneOutStride(1, 0);
    bool all = true;
    for (uint32_t lane = 0; lane < r.lanes; ++lane) {
        const double* p = r.laneOut + size_t(lane) * stride;
        const uint32_t flags = uint32_t(p[0]);
        if (((flags >> 16) & 1u) != 1u || p[9] != 6.0) {
            all = false; break;
        }
    }
    VCHECK(all);
}

// List reporters (length/item/index/contains) and append event output.
void listCase() {
    using namespace xyo::gpu;
    std::vector<uint32_t> c;
    auto store = [&](uint32_t slot, uint32_t wb) {
        op(c, OP_STOREVM, slot | (wb << 16));
    };
    op(c, OP_LIST_LEN, 0); store(0, 0);
    push(c, 2.0f); op(c, OP_LIST_ITEM, 0); store(1, 1);
    push(c, 20.0f); op(c, OP_LIST_INDEXOF, 0); store(2, 2);
    push(c, 20.0f); op(c, OP_LIST_CONTAINS, 0); store(3, 3);
    push(c, 9.0f); op(c, OP_LIST_ITEM, 0); store(4, 4);   // out of range -> 0
    push(c, 99.0f); op(c, OP_LIST_CONTAINS, 0); store(5, 5);
    op(c, OP_ITER); push(c, 100.0f); op(c, OP_ADD);
    op(c, OP_LIST_APPEND, 0);
    op(c, OP_HALT);
    const double items[3] = {10, 20, 30};
    const uint32_t offs[2] = {0, 3};
    uint32_t wbSlots[6] = {0, 1, 2, 3, 4, 5};
    ExecRequest r;
    r.code = c.data(); r.codeLen = c.size();
    r.nSlots = 6; r.nWb = 6; r.wbSlots = wbSlots;
    r.listItems = items; r.nListItems = 3;
    r.nReadLists = 1; r.listOffsets = offs;
    r.maxListEvents = 1; r.nWriteLists = 1;
    r.lanes = 4; r.maxPerLane = 8;
    r.fenceL = r.fenceB = -1e30;
    r.fenceR = r.fenceT = 1e30;
    const bool ok = vulkanExecParallel(r);
    VCHECK(ok);
    if (!ok) return;
    VCHECK(r.executed); VCHECK(!r.overflow);
    if (!r.laneOut) return;
    const uint32_t stride = laneOutStride(6, 1);
    const uint32_t wbOff = 8 + 1;
    const uint32_t listCountOff = laneOutListCountOffset(6);
    const uint32_t listEventsOff = laneOutListEventsOffset(6);
    bool all = true;
    for (uint32_t lane = 0; lane < r.lanes; ++lane) {
        const double* p = r.laneOut + size_t(lane) * stride;
        if (p[wbOff + 0] != 3 || p[wbOff + 1] != 20 ||
            p[wbOff + 2] != 2 || p[wbOff + 3] != 1 ||
            p[wbOff + 4] != 0 || p[wbOff + 5] != 0 ||
            p[listCountOff] != 1 || p[listEventsOff] != 0 ||
            p[listEventsOff + 1] != 0 || p[listEventsOff + 2] != 0 ||
            p[listEventsOff + 3] != double(lane + 100)) {
            std::printf("Vulkan list mismatch at lane %u\n", lane);
            all = false; break;
        }
    }
    VCHECK(all);
}

void rawCases(bool records) {
    carriedInitializationCase();
    mathPrecisionCase();
    motionCase();
    listCase();
    privateListCase();
    snapshotListCase();
    guardedSlotCase();
    const auto code = fixture();
    auto small = request(code, 65); // partially filled final workgroup
    const bool smallOk = gpu::vulkanExecParallel(small);
    VCHECK(smallOk);
    if (smallOk) checkLanes(small);
    auto overflow = request(code, 16, 2); // three strokes exceed capacity
    VCHECK(!gpu::vulkanExecParallel(overflow));
    VCHECK(!overflow.executed); VCHECK(overflow.laneOut == nullptr);
    VCHECK(overflow.overflow);
    // Nonterminating bytecode: instruction guard must remain active even
    // when record writes have been compiled away.
    const std::vector<uint32_t> loop{gpu::OP_JMP, 0};
    auto guarded = request(loop, 16);
    VCHECK(!gpu::vulkanExecParallel(guarded));
    VCHECK(!guarded.executed); VCHECK(guarded.laneOut == nullptr);
    VCHECK(guarded.overflow);
    auto large = request(code, 1000000);
    // 1M * 32 * 48 = 1.536 GB theoretical records (>512 MiB).
    // Default headless must not allocate this; legacy must reject it.
    const bool largeOk = gpu::vulkanExecParallel(large);
    VCHECK(largeOk == !records);
    if (largeOk) checkLanes(large);
    else { VCHECK(!large.executed); VCHECK(large.laneOut == nullptr); }
}
#if defined(XYO_JIT)
void runtimeCases() {
    Runtime rt;
    static const char* project = R"JSON({"targets":[
      {"isStage":true,"name":"Stage","variables":{},"lists":{},
       "broadcasts":{},"blocks":{},"comments":{},"costumes":[],"sounds":[],
       "currentCostume":0,"volume":100,"layerOrder":0},
      {"isStage":false,"name":"S","variables":{"v":["v",123]},"lists":{"ll":["L",[]],"lm":["M",[]],"lp":["LP",[]],"lw":["LW",[]]},
       "broadcasts":{},"blocks":{},"comments":{},"costumes":[],"sounds":[],
       "currentCostume":0,"x":11,"y":12,"size":100,"direction":90,
       "rotationStyle":"all around","visible":true,"layerOrder":1}],
      "monitors":[],"extensions":["pen"],
      "meta":{"semver":"3.0.0","vm":"0.0.0","agent":""}})JSON";
    const auto loaded = loadSb3(rt, project, nullptr);
    VCHECK(loaded.ok);
    if (!loaded.ok) return;
    Target* sp = nullptr;
    for (Target* t : rt.targets) if (!t->isStage) { sp = t; break; }
    VCHECK(sp != nullptr);
    if (!sp) return;
    Variable* v = sp->lookupVariableById("v");
    VCHECK(v != nullptr);
    if (!v) return;
    sp->penState = std::make_unique<PenState>();
    sp->penState->penSize = 9; sp->penState->color = 55;
    sp->penState->shade = 33; sp->penState->penDown = true;
    const PenState before = *sp->penState;
    JitCtx ctx{};
    ctx.runtime = &rt; ctx.target = sp; ctx.isWarp = 1;
    gpu::Program p;
    p.code = fixture(); p.nSlots = 1; p.hasPenOps = true;
    p.wbVars.push_back({"v", u"v", 0, 0}); p.maxPerLane = 2;
    auto unchanged = [&] {
        VCHECK(sp->x == 11 && sp->y == 12);
        VCHECK(v->value.asNumberUnchecked() == 123);
        VCHECK(sp->penState->penSize == before.penSize);
        VCHECK(sp->penState->color == before.color);
        VCHECK(sp->penState->saturation == before.saturation);
        VCHECK(sp->penState->brightness == before.brightness);
        VCHECK(sp->penState->transparency == before.transparency);
        VCHECK(sp->penState->colorDirty == before.colorDirty);
        VCHECK(sp->penState->lastSetColor == before.lastSetColor);
        VCHECK(std::memcmp(sp->penState->rgba, before.rgba,
                           sizeof(before.rgba)) == 0);
        VCHECK(sp->penState->shade == before.shade);
        VCHECK(sp->penState->penDown == before.penDown);
        VCHECK(sp->onTargetMoved == nullptr);
    };
    Rng saved = Rng::global();
    const uint32_t next = saved.next();
    VCHECK(xyo_gpu_repeat(&ctx, &p, 16) == 0); unchanged();
    Rng after = Rng::global(); VCHECK(after.next() == next);
    p.code = {gpu::OP_JMP, 0}; p.maxPerLane = 32;
    VCHECK(xyo_gpu_repeat(&ctx, &p, 16) == 0); unchanged();
    after = Rng::global(); VCHECK(after.next() == next);
    p.code = fixture();
    VCHECK(xyo_gpu_repeat(&ctx, &p, 65) == 1);
    VCHECK(sp->x == 66 && sp->y == 9);
    VCHECK(v->value.asNumberUnchecked() == 64);
    VCHECK(sp->penState->penSize == 3);
    VCHECK(sp->penState->color == 0);
    VCHECK(sp->penState->saturation == 100);
    VCHECK(sp->penState->brightness == 100);
    VCHECK(sp->penState->transparency == 25);
    VCHECK(sp->penState->shade == 50);
    VCHECK(!sp->penState->penDown);

    // List offload: append values in lane order, then snapshot-read a list
    // and append into a second list.
    Variable* vl = sp->lookupVariableById("ll");
    Variable* vm = sp->lookupVariableById("lm");
    VCHECK(vl != nullptr && vl->list != nullptr);
    VCHECK(vm != nullptr && vm->list != nullptr);
    if (vl && vl->list && vm && vm->list) {
        std::vector<uint32_t> c1;
        op(c1, gpu::OP_ITER); push(c1, 1.0f); op(c1, gpu::OP_ADD);
        op(c1, gpu::OP_LIST_APPEND, 0); op(c1, gpu::OP_HALT);
        gpu::Program lp;
        lp.code = c1; lp.maxPerLane = 32; lp.maxListEvents = 1;
        lp.writeLists.push_back({"ll", u"L"});
        VCHECK(xyo_gpu_repeat(&ctx, &lp, 4) == 1);
        VCHECK(vl->list->len == 4u);
        for (uint32_t i = 0; i < vl->list->len && i < 4u; ++i)
            VCHECK(vl->list->get0(i).asNumberUnchecked() == double(i + 1));

        std::vector<uint32_t> c2;
        push(c2, 1.0f); op(c2, gpu::OP_LIST_ITEM, 0);
        op(c2, gpu::OP_LIST_APPEND, 0); op(c2, gpu::OP_HALT);
        gpu::Program rp;
        rp.code = c2; rp.maxPerLane = 32; rp.maxListEvents = 1;
        rp.readLists.push_back({"ll", u"L"});
        rp.writeLists.push_back({"lm", u"M"});
        VCHECK(xyo_gpu_repeat(&ctx, &rp, 3) == 1);
        VCHECK(vm->list->len == 3u);
        for (uint32_t i = 0; i < vm->list->len; ++i)
            VCHECK(vm->list->get0(i).asNumberUnchecked() == 1.0);

        // Same list read+append must be rejected (no partial dispatch).
        gpu::Program bad;
        bad.code = c2; bad.maxPerLane = 32; bad.maxListEvents = 1;
        bad.readLists.push_back({"ll", u"L"});
        bad.writeLists.push_back({"ll", u"L"});
        VCHECK(xyo_gpu_repeat(&ctx, &bad, 3) == 0);
        VCHECK(vl->list->len == 4u);

        auto dispatchWrite = [&](std::vector<uint32_t> code,
                                 uint32_t lanes) {
            gpu::Program wp;
            wp.code = std::move(code); wp.maxPerLane = 32;
            wp.maxListEvents = 1;
            wp.writeLists.push_back({"ll", u"L"});
            return xyo_gpu_repeat(&ctx, &wp, lanes);
        };
        // replace item 2 with ITER+10 over 3 lanes -> last lane wins
        {
            std::vector<uint32_t> c3;
            push(c3, 2.0f); op(c3, gpu::OP_ITER); push(c3, 10.0f);
            op(c3, gpu::OP_ADD); op(c3, gpu::OP_LIST_REPLACE, 0);
            op(c3, gpu::OP_HALT);
            VCHECK(dispatchWrite(std::move(c3), 3) == 1);
            VCHECK(vl->list->len == 4u);
            if (vl->list->len == 4u)
                VCHECK(vl->list->get0(1).asNumberUnchecked() == 12.0);
        }
        // insert at 1 over 2 lanes -> lane0 then lane1 at the front
        {
            std::vector<uint32_t> c4;
            push(c4, 1.0f); op(c4, gpu::OP_ITER); push(c4, 20.0f);
            op(c4, gpu::OP_ADD); op(c4, gpu::OP_LIST_INSERT, 0);
            op(c4, gpu::OP_HALT);
            VCHECK(dispatchWrite(std::move(c4), 2) == 1);
            VCHECK(vl->list->len == 6u);
            if (vl->list->len == 6u) {
                VCHECK(vl->list->get0(0).asNumberUnchecked() == 21.0);
                VCHECK(vl->list->get0(1).asNumberUnchecked() == 20.0);
            }
        }
        // delete item 1 twice -> removes 21 then 20
        {
            std::vector<uint32_t> c5;
            push(c5, 1.0f); op(c5, gpu::OP_LIST_DELETE, 0);
            op(c5, gpu::OP_HALT);
            VCHECK(dispatchWrite(std::move(c5), 2) == 1);
            VCHECK(vl->list->len == 4u);
            if (vl->list->len == 4u)
                VCHECK(vl->list->get0(0).asNumberUnchecked() == 1.0);
        }
        // delete all
        {
            std::vector<uint32_t> c6;
            op(c6, gpu::OP_LIST_DELETEALL, 0); op(c6, gpu::OP_HALT);
            VCHECK(dispatchWrite(std::move(c6), 2) == 1);
            VCHECK(vl->list->len == 0u);
        }
    }

    // Snapshot-RW runtime path: lane-unique replace events are applied in
    // lane order after validation; duplicate indices reject without commit.
    Variable* lw = sp->lookupVariableById("lw");
    VCHECK(lw != nullptr && lw->list != nullptr);
    if (lw && lw->list) {
        std::vector<uint32_t> ci;
        push(ci, 10.0f); op(ci, gpu::OP_LIST_APPEND, 0);
        push(ci, 20.0f); op(ci, gpu::OP_LIST_APPEND, 0);
        push(ci, 30.0f); op(ci, gpu::OP_LIST_APPEND, 0);
        op(ci, gpu::OP_HALT);
        gpu::Program ip;
        ip.code = ci; ip.maxPerLane = 32; ip.maxListEvents = 3;
        ip.writeLists.push_back({"lw", u"LW"});
        VCHECK(xyo_gpu_repeat(&ctx, &ip, 1) == 1);
        VCHECK(lw->list->len == 3u);

        std::vector<uint32_t> cs;
        op(cs, gpu::OP_ITER); push(cs, 1.0f); op(cs, gpu::OP_ADD);
        op(cs, gpu::OP_STOREV, 0);
        op(cs, gpu::OP_LOADV, 0);
        op(cs, gpu::OP_LOADV, 0); op(cs, gpu::OP_LIST_ITEM, 0);
        push(cs, 1.0f); op(cs, gpu::OP_ADD);
        op(cs, gpu::OP_LIST_REPLACE, 0);
        op(cs, gpu::OP_HALT);
        gpu::Program srw;
        srw.code = cs; srw.nSlots = 1; srw.maxPerLane = 32;
        srw.maxListEvents = 1;
        srw.readLists.push_back({"lw", u"LW"});
        srw.writeLists.push_back({"lw", u"LW"});
        srw.snapshotRWLists.push_back({0, 0});
        VCHECK(xyo_gpu_repeat(&ctx, &srw, 3) == 1);
        VCHECK(lw->list->len == 3u);
        if (lw->list->len == 3u) {
            VCHECK(lw->list->get0(0).asNumberUnchecked() == 11.0);
            VCHECK(lw->list->get0(1).asNumberUnchecked() == 21.0);
            VCHECK(lw->list->get0(2).asNumberUnchecked() == 31.0);
        }

        std::vector<uint32_t> cd;
        push(cd, 1.0f); push(cd, 5.0f);
        op(cd, gpu::OP_LIST_REPLACE, 0); op(cd, gpu::OP_HALT);
        gpu::Program dup;
        dup.code = cd; dup.maxPerLane = 32; dup.maxListEvents = 1;
        dup.readLists.push_back({"lw", u"LW"});
        dup.writeLists.push_back({"lw", u"LW"});
        dup.snapshotRWLists.push_back({0, 0});
        VCHECK(xyo_gpu_repeat(&ctx, &dup, 3) == 0);
        VCHECK(lw->list->len == 3u);
        if (lw->list->len == 3u)
            VCHECK(lw->list->get0(0).asNumberUnchecked() == 11.0);
    }

    // Private lane-local list runtime path.
    Variable* lp = sp->lookupVariableById("lp");
    VCHECK(lp != nullptr && lp->list != nullptr);
    if (lp && lp->list) {
        std::vector<uint32_t> cp;
        op(cp, gpu::OP_LIST_DELETEALL, 0);
        op(cp, gpu::OP_ITER); push(cp, 1.0f); op(cp, gpu::OP_ADD);
        op(cp, gpu::OP_LIST_APPEND, 0);
        op(cp, gpu::OP_HALT);
        gpu::Program priv;
        priv.code = cp; priv.maxPerLane = 32; priv.maxListEvents = 1;
        priv.readLists.push_back({"lp", u"LP"});
        priv.writeLists.push_back({"lp", u"LP"});
        priv.privateLists.push_back({0, 0});
        VCHECK(xyo_gpu_repeat(&ctx, &priv, 4) == 1);
        VCHECK(lp->list->len == 1u);
        if (lp->list->len == 1u)
            VCHECK(lp->list->get0(0).asNumberUnchecked() == 4.0);
    }

    // Guarded slot runtime boundary invariance check.
    {
        const double vBefore = v->value.asNumberUnchecked();
        std::vector<uint32_t> cg;
        op(cg, gpu::OP_LOADV, 0);
        op(cg, gpu::OP_PUSH, 0);        // +0.0 -> final equals snapshot
        op(cg, gpu::OP_ADD);
        op(cg, gpu::OP_STOREVM, 0u | (0u << 16));
        op(cg, gpu::OP_HALT);
        gpu::Program gp;
        gp.code = cg; gp.nSlots = 1; gp.maxPerLane = 32;
        gp.globals.push_back({"v", u"v"});
        gp.wbVars.push_back({"v", u"v", 0, 0});
        gp.guardedSlots.push_back({0, 0});
        VCHECK(xyo_gpu_repeat(&ctx, &gp, 3) == 1);
        VCHECK(v->value.asNumberUnchecked() == vBefore);

        std::vector<uint32_t> cm;
        op(cm, gpu::OP_LOADV, 0);
        push(cm, 1.0f);
        op(cm, gpu::OP_ADD);
        op(cm, gpu::OP_STOREVM, 0u | (0u << 16));
        op(cm, gpu::OP_HALT);
        gpu::Program gm;
        gm.code = cm; gm.nSlots = 1; gm.maxPerLane = 32;
        gm.globals.push_back({"v", u"v"});
        gm.wbVars.push_back({"v", u"v", 0, 0});
        gm.guardedSlots.push_back({0, 0});
        VCHECK(xyo_gpu_repeat(&ctx, &gm, 3) == 0);
        VCHECK(v->value.asNumberUnchecked() == vBefore);
    }
}
#endif
} // namespace
int test_vulkan_headless() {
    const char* live = std::getenv("XYO_TEST_VULKAN");
    if (!live || std::strcmp(live, "1") != 0) {
        std::printf("SKIP headless Vulkan (set XYO_TEST_VULKAN=1)\n"); return 0;
    }
    checks = failures = 0;
    // Explicit live opt-in must fail, not silently skip, if unsupported.
    const bool supported = xyo::gpu::vulkanExecSupported();
    VCHECK(supported);
    if (supported) {
        const char* mode = std::getenv("XYO_GPU_VK_RECORDS");
        rawCases(mode != nullptr); // match the executor's presence-based switch
#if defined(XYO_JIT)
        runtimeCases();
#else
        std::printf("SKIP Vulkan JIT-helper cases (XYO_JIT disabled)\n");
#endif
    }
    std::printf("headless Vulkan: %d checks, %d failures\n", checks, failures);
    return failures;
}
