// xyo-cpp: GPU 並列 VM の CPU SIMD executor。
//
// compute shader と同じ「1 反復 = 1 レーン」意味論を、AVX2 では 4 レーン
// ずつ binary64 のまま実行する。分岐・ペン・motion・private/snapshot list
// を含まない straight-line numeric/list program に限定し、対象外は従来どおり
// GPU executor または CPU ループへフォールバックする。大きな dispatch は
// レーン帯を複数コアへ分割する。AVX2 が無い host でもバイナリ自体は動く。
#include "gpu_cpu_simd.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#include "../core/jsnum.hpp"
#include "../core/v8math.hpp"
#include "../rt/runtime_helpers.hpp"

#if (defined(__x86_64__) || defined(_M_X64)) && defined(__GNUC__)
#  include <immintrin.h>
#  define XYO_GPU_CPU_AVX2 1
#endif

namespace xyo::gpu {
namespace {

bool avxEnabled() {
    const char* env = std::getenv("XYO_GPU_AVX");
    return (!env || env[0] != '0');
}

bool hostAvx2() {
#ifdef XYO_GPU_CPU_AVX2
    return __builtin_cpu_supports("avx2");
#else
    return false;
#endif
}

bool supportedMath(uint32_t kind) {
    return kind < _M_MAX;
}

bool scanSupported(const uint32_t* code, size_t codeLen, uint32_t nSlots,
                   uint32_t nGlobals, uint32_t nConstants,
                   uint32_t nReadLists = 0, uint32_t nWriteLists = 0,
                   uint32_t* writeOpsOut = nullptr) {
    if (!code || codeLen == 0 || (codeLen & 1u)) return false;
    bool halt = false;
    uint32_t writeOps = 0;
    for (size_t pc = 0; pc + 1 < codeLen; pc += 2) {
        const uint32_t op = code[pc];
        const uint32_t ar = code[pc + 1];
        switch (op) {
        case OP_HALT: halt = true; break;
        case OP_PUSH: case OP_ITER: case OP_LOADV: case OP_STOREV:
        case OP_STOREVM: case OP_LOADG: case OP_POSX: case OP_POSY:
        case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD:
        case OP_LT: case OP_GT: case OP_EQ: case OP_LE: case OP_GE:
        case OP_NEQ: case OP_AND: case OP_OR: case OP_NOT: case OP_NEG:
        case OP_RAND: case OP_PUSH64: case OP_DIR:
        case OP_LIST_LEN: case OP_LIST_ITEM: case OP_LIST_INDEXOF:
        case OP_LIST_CONTAINS:
            break;
        case OP_LIST_APPEND: case OP_LIST_REPLACE: case OP_LIST_INSERT:
        case OP_LIST_DELETE: case OP_LIST_DELETEALL:
            ++writeOps;
            break;
        case OP_MATH:
            if (!supportedMath(ar)) return false;
            break;
        default:
            return false;
        }
        if ((op == OP_LOADV || op == OP_STOREV) && ar >= nSlots)
            return false;
        if (op == OP_STOREVM && (ar & 0xFFFFu) >= nSlots)
            return false;
        if (op == OP_LOADG && ar >= nGlobals) return false;
        if (op == OP_PUSH64 && ar >= nConstants) return false;
        if ((op == OP_LIST_LEN || op == OP_LIST_ITEM ||
             op == OP_LIST_INDEXOF || op == OP_LIST_CONTAINS) &&
            ar >= nReadLists)
            return false;
        if ((op == OP_LIST_APPEND || op == OP_LIST_REPLACE ||
             op == OP_LIST_INSERT || op == OP_LIST_DELETE ||
             op == OP_LIST_DELETEALL) &&
            ar >= nWriteLists)
            return false;
    }
    if (writeOpsOut) *writeOpsOut = writeOps;
    return halt;
}

bool supportedProgram(const ExecRequest& req) {
    if (!avxEnabled() || !hostAvx2()) return false;
    if (req.nSlots > 256 || req.nWb > 256 || req.lanes == 0) return false;
    // v1 は straight-line subset。読み取り専用リストと、GPU の
    // laneOut event 形式へそのまま写せる書込み専用リストは対象にする。
    // レーン専用/snapshot-RW/guarded slot・pen・motion・分岐は従来 executor へ残す。
    if (req.nPrivateLists || req.nSnapshotRW || req.nGuardedSlots)
        return false;
    uint32_t writeOps = 0;
    if (!scanSupported(req.code, req.codeLen, req.nSlots, req.nGlobals,
                       req.nConstants, req.nReadLists, req.nWriteLists,
                       &writeOps))
        return false;
    if (writeOps > req.maxListEvents) return false;
    if (!req.nReadLists) return true;
    if (!req.listOffsets) return false;
    for (uint32_t i = 0; i < req.nReadLists; ++i)
        if (req.listOffsets[i] > req.listOffsets[i + 1] ||
            req.listOffsets[i + 1] > req.nListItems)
            return false;
    return true;
}

double scalarMath(uint32_t kind, double x) {
    switch (kind) {
    case M_ABS: return std::fabs(x);
    case M_FLOOR: return std::floor(x);
    case M_CEIL: return std::ceil(x);
    case M_SQRT: return std::sqrt(x);
    case M_SIN:
        if (x == 0.0) return 0.0;
        return jsnum::jsRound(v8math::sin((M_PI * x) / 180.0) * 1e10) / 1e10;
    case M_COS:
        return jsnum::jsRound(v8math::cos((M_PI * x) / 180.0) * 1e10) / 1e10;
    case M_TAN: return rt::tanDeg(x);
    case M_ASIN: return (v8math::asin(x) * 180.0) / M_PI;
    case M_ACOS: return (v8math::acos(x) * 180.0) / M_PI;
    case M_ATAN: return (v8math::atan(x) * 180.0) / M_PI;
    case M_LN: return jsnum::jsLog(x);
    case M_LOG: return jsnum::jsLog(x) / M_LN10;
    case M_EXP: return v8math::exp(x);
    case M_EXP10: return std::pow(10.0, x);
    case M_ROUND: return jsnum::jsRound(x);
    default: return 0.0;
    }
}

uint32_t randNext(uint32_t& seed) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

double randDouble(uint32_t& seed) {
    const uint32_t a = randNext(seed);
    const uint32_t b = randNext(seed);
    const double m = double(a >> 6) * 67108864.0 + double(b >> 5);
    const double v = m * (1.0 / 9007199254740992.0);
    return v < 0.99999999999999989 ? v : 0.99999999999999989;
}

double scalarRandom(uint32_t lane, uint32_t baseSeed, double from, double to) {
    uint32_t seed = lane * 2654435761u ^ baseSeed;
    if (seed == 0) seed = 2654435769u;
    const double lo = from < to ? from : to;
    const double hi = from < to ? to : from;
    if (!std::isnan(lo) && !std::isinf(lo) && !std::isnan(hi) &&
        !std::isinf(hi) && std::floor(lo) == lo && std::floor(hi) == hi) {
        const double r = lo + std::floor(randDouble(seed) * ((hi + 1.0) - lo));
        return r < lo ? lo : (r > hi ? hi : r);
    }
    return lo + randDouble(seed) * (hi - lo);
}

uint32_t listLength(const ExecRequest& req, uint32_t index) {
    return req.listOffsets[index + 1] - req.listOffsets[index];
}

double listItem(const ExecRequest& req, uint32_t index, double idxd) {
    const uint32_t len = listLength(req, index);
    const double fi = std::floor(idxd);
    if (!(fi >= 1.0) || !(fi <= double(len))) return 0.0;
    return req.listItems[req.listOffsets[index] + uint32_t(fi) - 1];
}

double listFind(const ExecRequest& req, uint32_t index, double needle) {
    const uint32_t len = listLength(req, index);
    const uint32_t base = req.listOffsets[index];
    for (uint32_t i = 0; i < len; ++i) {
        const double v = req.listItems[base + i];
        if (v == needle || (std::isnan(v) && std::isnan(needle)))
            return double(i + 1);
    }
    return 0.0;
}

struct WriteEventPlan {
    uint32_t kind = 0;
    uint32_t list = 0;
    uint32_t payloadOffset = 0;
    uint32_t payloadWidth = 0;
};

uint32_t writePayloadWidth(uint32_t kind) {
    return kind == 0 || kind == 3 ? 1u : (kind == 1 || kind == 2 ? 2u : 0u);
}

bool scanWritePlan(const uint32_t* code, size_t codeLen,
                   std::vector<WriteEventPlan>& plan,
                   uint32_t& payloadStride) {
    plan.clear();
    payloadStride = 0;
    for (size_t pc = 0; pc + 1 < codeLen; pc += 2) {
        const uint32_t op = code[pc];
        const uint32_t ar = code[pc + 1];
        uint32_t kind;
        switch (op) {
        case OP_LIST_APPEND: kind = 0; break;
        case OP_LIST_REPLACE: kind = 1; break;
        case OP_LIST_INSERT: kind = 2; break;
        case OP_LIST_DELETE: kind = 3; break;
        case OP_LIST_DELETEALL: kind = 4; break;
        default: continue;
        }
        const uint32_t width = writePayloadWidth(kind);
        plan.push_back({kind, ar, payloadStride, width});
        payloadStride += width;
    }
    return true;
}

#ifdef XYO_GPU_CPU_AVX2

__attribute__((target("avx2"))) inline __m256d boolFromMask(__m256d mask) {
    return _mm256_and_pd(mask, _mm256_set1_pd(1.0));
}

__attribute__((target("avx2"))) inline __m256d nonzeroMask(__m256d x) {
    return _mm256_cmp_pd(x, _mm256_setzero_pd(), _CMP_NEQ_UQ);
}

__attribute__((target("avx2"))) void scatterMath(
    uint32_t kind, __m256d& v) {
    alignas(32) double x[4];
    _mm256_store_pd(x, v);
    for (int i = 0; i < 4; ++i) x[i] = scalarMath(kind, x[i]);
    v = _mm256_load_pd(x);
}

__attribute__((target("avx2"))) void scatterMod(__m256d& v, __m256d b) {
    alignas(32) double x[4], y[4];
    _mm256_store_pd(x, v);
    _mm256_store_pd(y, b);
    for (int i = 0; i < 4; ++i) x[i] = rt::mod(x[i], y[i]);
    v = _mm256_load_pd(x);
}

__attribute__((target("avx2"))) void scatterRandom(
    const ExecRequest& req, uint32_t lane0, __m256d& v, __m256d from) {
    alignas(32) double hi[4], lo[4];
    _mm256_store_pd(hi, v);
    _mm256_store_pd(lo, from);
    for (int i = 0; i < 4; ++i)
        lo[i] = scalarRandom(lane0 + uint32_t(i), req.baseSeed, lo[i], hi[i]);
    v = _mm256_load_pd(lo);
}

__attribute__((target("avx2"))) void scatterListItem(
    const ExecRequest& req, uint32_t index, __m256d& v) {
    alignas(32) double x[4];
    _mm256_store_pd(x, v);
    for (int i = 0; i < 4; ++i) x[i] = listItem(req, index, x[i]);
    v = _mm256_load_pd(x);
}

__attribute__((target("avx2"))) void scatterListFind(
    const ExecRequest& req, uint32_t index, __m256d& v, bool contains) {
    alignas(32) double x[4];
    _mm256_store_pd(x, v);
    for (int i = 0; i < 4; ++i) {
        const double found = listFind(req, index, x[i]);
        x[i] = contains ? (found > 0.0 ? 1.0 : 0.0) : found;
    }
    v = _mm256_load_pd(x);
}

__attribute__((target("avx2"))) bool emitListEventAvx(
    const ExecRequest& req, uint32_t lane0, uint32_t count,
    uint32_t eventIndex, uint32_t kind, uint32_t listIndex,
    __m256d idx, __m256d value, const WriteEventPlan* plan,
    uint32_t payloadStride, double* payload) {
    if (eventIndex >= req.maxListEvents) return false;
    const WriteEventPlan& ev = plan[eventIndex];
    if (ev.kind != kind || ev.list != listIndex) return false;
    alignas(32) double indices[4], values[4];
    _mm256_store_pd(indices, idx);
    _mm256_store_pd(values, value);
    for (uint32_t j = 0; j < count; ++j) {
        double* dst = payload + size_t(lane0 + j) * payloadStride +
                      ev.payloadOffset;
        switch (kind) {
        case 0:
            dst[0] = values[j];
            break;
        case 1:
        case 2:
            dst[0] = indices[j];
            dst[1] = values[j];
            break;
        case 3:
            dst[0] = indices[j];
            break;
        default:
            break;
        }
    }
    return true;
}

__attribute__((target("avx2"))) inline bool popAvx(
    const double* stack, int& sp, __m256d& v) {
    if (sp <= 0) return false;
    v = _mm256_load_pd(stack + size_t(--sp) * 4);
    return true;
}

__attribute__((target("avx2"))) inline bool pushAvx(
    double* stack, int& sp, __m256d v) {
    if (sp >= 128) return false;
    _mm256_store_pd(stack + size_t(sp++) * 4, v);
    return true;
}

__attribute__((target("avx2"))) bool writeGroupOutput(
    const ExecRequest& req, uint32_t lane0, uint32_t count,
    const double* slots, const uint32_t* wbMask, uint32_t eventCount,
    double* out) {
    const uint32_t stride = laneOutStride(req.nWb, req.maxListEvents);
    const uint32_t mw = (req.nWb + 31) / 32;
    for (uint32_t j = 0; j < count; ++j) {
        const uint32_t lane = lane0 + j;
        double* base = out + size_t(lane) * stride;
        const bool first = lane == 0;
        const bool down = first ? req.penDown : req.penDownAll;
        if (req.maxListEvents)
            base[laneOutListCountOffset(req.nWb)] = double(eventCount);
        if (lane + 1 != req.lanes) {
            // straight-line program では位置/pen の dirty flag は発生し得ない。
            // writeback が変数について実際に読むのは最終レーンの wb のみなので、
            // 中間レーンは flags=0 と listCount だけ書いてメモリ帯域を抑える。
            base[0] = 0.0;
            continue;
        }
        base[0] = down ? 8.0 : 0.0;
        base[1] = req.startX;
        base[2] = req.posStepY != 0.0
                      ? req.startY + double(lane) * req.posStepY
                      : req.startY;
        double size = req.penSize;
        double h = req.penHSV[0], s = req.penHSV[1];
        double v = req.penHSV[2], tr = req.penHSV[3];
        if (!first) {
            if (req.endAttrMask & 1u) size = req.endAttr[0];
            if (req.endAttrMask & 2u) h = req.endAttr[1];
            if (req.endAttrMask & 4u) s = req.endAttr[2];
            if (req.endAttrMask & 8u) v = req.endAttr[3];
            if (req.endAttrMask & 16u) tr = req.endAttr[4];
        }
        base[3] = size;
        base[4] = h;
        base[5] = s;
        base[6] = v;
        base[7] = tr;
        for (uint32_t w = 0; w < mw; ++w)
            base[8 + w] = w < 8 ? double(wbMask[w]) : 0.0;
        alignas(32) double laneValues[4];
        for (uint32_t i = 0; i < req.nWb; ++i) {
            const uint32_t slot = req.wbSlots[i];
            if (slot >= req.nSlots) return false;
            _mm256_store_pd(laneValues, _mm256_load_pd(slots + size_t(slot) * 4));
            base[8 + mw + i] = laneValues[j];
        }
        base[8 + mw + req.nWb] = 0.0;       // shade（PENCOLN 未実行）
        base[8 + mw + req.nWb + 1] = req.startDirection;
    }
    return true;
}

__attribute__((target("avx2"))) bool executeGroupAvx2(
    const ExecRequest& req, uint32_t lane0, uint32_t count, double* out,
    const WriteEventPlan* eventPlan, double* eventPayload,
    uint32_t eventPayloadStride) {
    alignas(32) thread_local double slots[256 * 4];
    alignas(32) thread_local double stack[128 * 4];
    uint32_t defMask[8] = {};
    uint32_t wbMask[8] = {};
    uint32_t eventCount = 0;
    int sp = 0;
    const size_t nCode = req.codeLen / 2;
    const __m256d one = _mm256_set1_pd(1.0);
    const __m256d zero = _mm256_setzero_pd();

    for (size_t pc = 0; pc < nCode; ++pc) {
        const uint32_t op = req.code[pc * 2];
        const uint32_t ar = req.code[pc * 2 + 1];
        __m256d a, b;
        switch (op) {
        case OP_HALT:
            return writeGroupOutput(req, lane0, count, slots, wbMask, eventCount, out);
        case OP_PUSH: {
            float f;
            std::memcpy(&f, &ar, 4);
            if (!pushAvx(stack, sp, _mm256_set1_pd(double(f)))) return false;
        } break;
        case OP_ITER:
            if (!pushAvx(stack, sp, _mm256_setr_pd(double(lane0), double(lane0 + 1),
                                     double(lane0 + 2), double(lane0 + 3))))
                return false;
            break;
        case OP_LOADV: {
            const uint32_t word = ar / 32, bit = 1u << (ar % 32);
            if (!(defMask[word] & bit)) return false;
            if (!pushAvx(stack, sp, _mm256_load_pd(slots + size_t(ar) * 4))) return false;
        } break;
        case OP_STOREV:
            if (!popAvx(stack, sp, a)) return false;
            _mm256_store_pd(slots + size_t(ar) * 4, a);
            defMask[ar / 32] |= 1u << (ar % 32);
            break;
        case OP_STOREVM: {
            if (!popAvx(stack, sp, a)) return false;
            const uint32_t slot = ar & 0xFFFFu, wb = ar >> 16;
            _mm256_store_pd(slots + size_t(slot) * 4, a);
            defMask[slot / 32] |= 1u << (slot % 32);
            if (wb < 256) wbMask[wb / 32] |= 1u << (wb % 32);
        } break;
        case OP_LOADG:
            if (!pushAvx(stack, sp, _mm256_set1_pd(req.globals[ar]))) return false;
            break;
        case OP_POSX:
            if (!pushAvx(stack, sp, _mm256_set1_pd(req.startX))) return false;
            break;
        case OP_POSY: {
            if (req.posStepY == 0.0) {
                if (!pushAvx(stack, sp, _mm256_set1_pd(req.startY))) return false;
            } else {
                const __m256d iter = _mm256_setr_pd(
                    double(lane0), double(lane0 + 1), double(lane0 + 2),
                    double(lane0 + 3));
                const __m256d y = _mm256_add_pd(
                    _mm256_set1_pd(req.startY),
                    _mm256_mul_pd(iter, _mm256_set1_pd(req.posStepY)));
                if (!pushAvx(stack, sp, y)) return false;
            }
        } break;
        case OP_ADD:
            if (!popAvx(stack, sp, b) || !popAvx(stack, sp, a) || !pushAvx(stack, sp, _mm256_add_pd(a, b))) return false;
            break;
        case OP_SUB:
            if (!popAvx(stack, sp, b) || !popAvx(stack, sp, a) || !pushAvx(stack, sp, _mm256_sub_pd(a, b))) return false;
            break;
        case OP_MUL:
            if (!popAvx(stack, sp, b) || !popAvx(stack, sp, a) || !pushAvx(stack, sp, _mm256_mul_pd(a, b))) return false;
            break;
        case OP_DIV:
            if (!popAvx(stack, sp, b) || !popAvx(stack, sp, a) || !pushAvx(stack, sp, _mm256_div_pd(a, b))) return false;
            break;
        case OP_MOD:
            if (!popAvx(stack, sp, b) || !popAvx(stack, sp, a)) return false;
            scatterMod(a, b);
            if (!pushAvx(stack, sp, a)) return false;
            break;
        case OP_LT:
            if (!popAvx(stack, sp, b) || !popAvx(stack, sp, a) ||
                !pushAvx(stack, sp, boolFromMask(_mm256_cmp_pd(a, b, _CMP_LT_OQ))))
                return false;
            break;
        case OP_GT:
            if (!popAvx(stack, sp, b) || !popAvx(stack, sp, a) ||
                !pushAvx(stack, sp, boolFromMask(_mm256_cmp_pd(a, b, _CMP_GT_OQ))))
                return false;
            break;
        case OP_EQ:
            if (!popAvx(stack, sp, b) || !popAvx(stack, sp, a) ||
                !pushAvx(stack, sp, boolFromMask(_mm256_cmp_pd(a, b, _CMP_EQ_OQ))))
                return false;
            break;
        case OP_LE:
            if (!popAvx(stack, sp, b) || !popAvx(stack, sp, a) ||
                !pushAvx(stack, sp, boolFromMask(_mm256_cmp_pd(a, b, _CMP_LE_OQ))))
                return false;
            break;
        case OP_GE:
            if (!popAvx(stack, sp, b) || !popAvx(stack, sp, a) ||
                !pushAvx(stack, sp, boolFromMask(_mm256_cmp_pd(a, b, _CMP_GE_OQ))))
                return false;
            break;
        case OP_NEQ:
            if (!popAvx(stack, sp, b) || !popAvx(stack, sp, a) ||
                !pushAvx(stack, sp, boolFromMask(_mm256_cmp_pd(a, b, _CMP_NEQ_UQ))))
                return false;
            break;
        case OP_AND:
            if (!popAvx(stack, sp, b) || !popAvx(stack, sp, a) ||
                !pushAvx(stack, sp, boolFromMask(_mm256_and_pd(nonzeroMask(a),
                                                 nonzeroMask(b)))))
                return false;
            break;
        case OP_OR:
            if (!popAvx(stack, sp, b) || !popAvx(stack, sp, a) ||
                !pushAvx(stack, sp, boolFromMask(_mm256_or_pd(nonzeroMask(a),
                                                nonzeroMask(b)))))
                return false;
            break;
        case OP_NOT:
            if (!popAvx(stack, sp, a) ||
                !pushAvx(stack, sp, boolFromMask(_mm256_cmp_pd(a, zero, _CMP_EQ_OQ))))
                return false;
            break;
        case OP_NEG:
            if (!popAvx(stack, sp, a) || !pushAvx(stack, sp, _mm256_xor_pd(a, _mm256_set1_pd(-0.0))))
                return false;
            break;
        case OP_MATH:
            if (!popAvx(stack, sp, a)) return false;
            if (ar == M_ABS) {
                a = _mm256_andnot_pd(_mm256_set1_pd(-0.0), a);
            } else if (ar == M_FLOOR) {
                a = _mm256_floor_pd(a);
            } else if (ar == M_CEIL) {
                a = _mm256_ceil_pd(a);
            } else if (ar == M_SQRT) {
                a = _mm256_sqrt_pd(a);
            } else {
                scatterMath(ar, a);
            }
            if (!pushAvx(stack, sp, a)) return false;
            break;
        case OP_RAND:
            if (!popAvx(stack, sp, b) || !popAvx(stack, sp, a)) return false;
            scatterRandom(req, lane0, b, a);
            if (!pushAvx(stack, sp, b)) return false;
            break;
        case OP_PUSH64:
            if (!pushAvx(stack, sp, _mm256_set1_pd(req.constants[ar]))) return false;
            break;
        case OP_DIR:
            if (!pushAvx(stack, sp, _mm256_set1_pd(req.startDirection))) return false;
            break;
        case OP_LIST_LEN:
            if (!pushAvx(stack, sp, _mm256_set1_pd(double(listLength(req, ar)))))
                return false;
            break;
        case OP_LIST_ITEM:
            if (!popAvx(stack, sp, a)) return false;
            scatterListItem(req, ar, a);
            if (!pushAvx(stack, sp, a)) return false;
            break;
        case OP_LIST_INDEXOF:
            if (!popAvx(stack, sp, a)) return false;
            scatterListFind(req, ar, a, false);
            if (!pushAvx(stack, sp, a)) return false;
            break;
        case OP_LIST_CONTAINS:
            if (!popAvx(stack, sp, a)) return false;
            scatterListFind(req, ar, a, true);
            if (!pushAvx(stack, sp, a)) return false;
            break;
        case OP_LIST_APPEND:
            if (!popAvx(stack, sp, a)) return false;
            if (!emitListEventAvx(req, lane0, count, eventCount, 0, ar,
                                  _mm256_setzero_pd(), a, eventPlan,
                                  eventPayloadStride, eventPayload))
                return false;
            ++eventCount;
            break;
        case OP_LIST_REPLACE:
        case OP_LIST_INSERT:
            if (!popAvx(stack, sp, b) || !popAvx(stack, sp, a)) return false;
            if (!emitListEventAvx(req, lane0, count, eventCount,
                                  op == OP_LIST_REPLACE ? 1u : 2u, ar,
                                  a, b, eventPlan,
                                  eventPayloadStride, eventPayload))
                return false;
            ++eventCount;
            break;
        case OP_LIST_DELETE:
            if (!popAvx(stack, sp, a)) return false;
            if (!emitListEventAvx(req, lane0, count, eventCount, 3, ar,
                                  a, _mm256_setzero_pd(), eventPlan,
                                  eventPayloadStride, eventPayload))
                return false;
            ++eventCount;
            break;
        case OP_LIST_DELETEALL:
            if (!emitListEventAvx(req, lane0, count, eventCount, 4, ar,
                                  _mm256_setzero_pd(), _mm256_setzero_pd(), eventPlan,
                                  eventPayloadStride, eventPayload))
                return false;
            ++eventCount;
            break;
        default:
            return false;
        }
    }
    return false;
}

#endif // XYO_GPU_CPU_AVX2

} // namespace

bool cpuSimdProgramSupported(const Program& program) {
    if (!avxEnabled() || !hostAvx2()) return false;
    if (program.nSlots > 256 || program.hasPenOps || program.hasMotionOps ||
        !program.privateLists.empty() || !program.snapshotRWLists.empty() ||
        !program.guardedSlots.empty())
        return false;
    uint32_t writeOps = 0;
    if (!scanSupported(program.code.data(), program.code.size(), program.nSlots,
                       uint32_t(program.globals.size()),
                       uint32_t(program.constants.size()),
                       uint32_t(program.readLists.size()),
                       uint32_t(program.writeLists.size()), &writeOps))
        return false;
    return writeOps <= program.maxListEvents;
}

bool cpuSimdExecParallel(ExecRequest& req) {
    req.executed = false;
    req.compactListEvents = false;
    req.laneStateOnlyFinal = false;
    req.compactListEventData = nullptr;
    req.compactListEventStride = 0;
    if (!supportedProgram(req)) return false;
#ifdef XYO_GPU_CPU_AVX2
    const uint32_t stride = laneOutStride(req.nWb, req.maxListEvents);
    const size_t outElems = size_t(req.lanes) * stride;
    thread_local double* out = nullptr;
    thread_local size_t outCap = 0;
    if (outCap < outElems) {
        std::free(out);
        out = static_cast<double*>(std::malloc(outElems * sizeof(double)));
        if (!out) { outCap = 0; return false; }
        outCap = outElems;
    }
    // thread_local 変数を worker thread の lambda から直接参照すると、
    // 各 thread の未初期化インスタンスが見えるため通常ローカルへコピーする。
    double* outBuf = out;
    uint32_t writeOps = 0;
    if (!scanSupported(req.code, req.codeLen, req.nSlots, req.nGlobals,
                       req.nConstants, req.nReadLists, req.nWriteLists,
                       &writeOps))
        return false;
    std::vector<WriteEventPlan> eventPlan;
    uint32_t eventPayloadStride = 0;
    scanWritePlan(req.code, req.codeLen, eventPlan, eventPayloadStride);
    if (eventPlan.size() != writeOps) return false;
    thread_local double* eventPayload = nullptr;
    thread_local size_t eventPayloadCap = 0;
    if (writeOps) {
        // deleteall-only program は payload 幅 0 でも compact protocol を
        // 使う。null + 0 への pointer arithmetic を避けて 1 要素確保する。
        const size_t eventElems = std::max<size_t>(
            1, size_t(req.lanes) * eventPayloadStride);
        if (eventPayloadCap < eventElems) {
            std::free(eventPayload);
            eventPayload = static_cast<double*>(
                std::malloc(eventElems * sizeof(double)));
            if (!eventPayload) { eventPayloadCap = 0; return false; }
            eventPayloadCap = eventElems;
        }
    }
    double* eventPayloadBuf = eventPayload;
    if (writeOps == 0) {
        // 位置/pen/list event を出さない straight-line program では、
        // 中間レーンのスロット値は外部から観測できない。変数 writeback は
        // 必ず最終ライタ規則で最終レーンに集約されるため、先頭レーン群の
        // dirty flag を無効化したうえで最終レーンだけを評価する。
        // （lane 独立なので乱数も最終レーンの seed だけで厳密に再現できる。）
        for (uint32_t lane = 0; lane < req.lanes; ++lane)
            outBuf[size_t(lane) * stride] = 0.0;
        if (!executeGroupAvx2(req, req.lanes - 1, 1, outBuf,
                             eventPlan.data(), eventPayloadBuf,
                             eventPayloadStride))
            return false;
    } else {
        // list event のように中間レーンが観測可能な場合だけ全レーンを
        // 評価する。GPU の大量並列に近付けるため、大きな dispatch は
        // レーン帯を分割して AVX2 グループを複数コアで走らせる。
        static const uint32_t maxWorkers = [] {
            const char* env = std::getenv("XYO_GPU_AVX_THREADS");
            const unsigned hw = std::thread::hardware_concurrency();
            uint32_t n = env ? uint32_t(std::max(1, std::atoi(env)))
                             : std::min(8u, hw ? hw : 1u);
            return std::max(1u, n);
        }();
        uint32_t workers = 1;
        if (req.lanes >= 16384 && maxWorkers > 1) {
            const uint32_t groups = (req.lanes + 3) / 4;
            workers = std::min(maxWorkers, groups);
        }
        if (workers == 1) {
            for (uint32_t lane = 0; lane < req.lanes; lane += 4) {
                const uint32_t count = req.lanes - lane < 4 ? req.lanes - lane : 4;
                if (!executeGroupAvx2(req, lane, count, outBuf,
                                 eventPlan.data(), eventPayloadBuf,
                                 eventPayloadStride))
                    return false;
            }
        } else {
            const uint32_t groups = (req.lanes + 3) / 4;
            const uint32_t groupsPer = (groups + workers - 1) / workers;
            std::vector<std::thread> threads;
            std::vector<uint8_t> failed(workers, 0);
            threads.reserve(workers - 1);
            auto runPart = [&](uint32_t part) {
                const uint32_t group0 = part * groupsPer;
                if (group0 >= groups) return;
                const uint32_t group1 =
                    std::min(groups, group0 + groupsPer);
                for (uint32_t group = group0; group < group1; ++group) {
                    const uint32_t lane = group * 4;
                    const uint32_t count =
                        req.lanes - lane < 4 ? req.lanes - lane : 4;
                    if (!executeGroupAvx2(req, lane, count, outBuf,
                                 eventPlan.data(), eventPayloadBuf,
                                 eventPayloadStride)) {
                        failed[part] = 1;
                        return;
                    }
                }
            };
            for (uint32_t part = 1; part < workers; ++part)
                threads.emplace_back(runPart, part);
            runPart(0);
            for (std::thread& th : threads) th.join();
            for (uint8_t f : failed) if (f) return false;
        }
    }
    if (writeOps) {
        req.compactListEvents = true;
        req.compactListEventData = eventPayloadBuf;
        req.compactListEventStride = eventPayloadStride;
    }
    req.laneStateOnlyFinal = true;
    req.laneOut = outBuf;
    req.nRecords = 0;
    req.overflow = false;
    req.executed = true;
    return true;
#else
    (void)req;
    return false;
#endif
}

} // namespace xyo::gpu
