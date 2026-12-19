// xyo-cpp: GPU 並列ループの JIT ランタイムヘルパ。
// 生成コードは `if (xyo_gpu_repeat(ctx, prog, limit)) skip; else CPU loop`
// を emit する。実行可否の判定・dispatch 時スナップショット・
// 終了状態の書き戻し（直列意味論と一致するよう「最後に書いたレーン」
// の値を成分別に採用）を行う。
#include "../jit/jit.hpp"

#include <cmath>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../blocks/pen_api.hpp"
#include "../rt/runtime_helpers.hpp"
#include "../core/cast.hpp"
#include "../core/rng.hpp"
#include "../core/slist.hpp"
#include "../engine/runtime.hpp"
#include "../model/target.hpp"
#include "../model/variable.hpp"
#include "gpu_cpu_simd.hpp"
#include "gpu_isa.hpp"
#include "gpu_vulkan.hpp"
#include "gpu_webgpu.hpp"

namespace xyo {

namespace {

// laneOut flags（gpu_isa.hpp のレイアウトと一致）
constexpr uint32_t kFPosDirty = 1, kFPenAttr = 2, kFPdDirty = 4,
                   kFPenDown = 8, kFColN = 16;
constexpr uint32_t kWbMaskOff = 8;   // wbMask 開始オフセット

constexpr double kExactDoubleInt = 9007199254740992.0;   // 2^53

uint32_t flagAt(const double* lo, size_t stride, uint32_t lane) {
    return uint32_t(lo[size_t(lane) * stride]);
}
uint32_t maskAt(const double* lo, size_t stride, uint32_t lane,
                uint32_t wbIdx) {
    return uint32_t(lo[size_t(lane) * stride + kWbMaskOff + wbIdx / 32]);
}

struct CompactWriteOp {
    uint32_t kind = 0;
    uint32_t target = 0;
    uint32_t payloadWidth = 0;
};

uint32_t compactPayloadWidth(uint32_t kind) {
    return kind == 0 || kind == 3 ? 1u : (kind == 1 || kind == 2 ? 2u : 0u);
}

// CPU SIMD executor は straight-line bytecode の書込み op 列が静的に
// 一意なので、kind/listIndex を event payload へ重複して書かない。
// ここで同じ走査をして適用時の解釈へ使う。
bool scanCompactWriteOps(const gpu::Program& p,
                         std::vector<CompactWriteOp>& ops,
                         uint32_t& payloadStride) {
    ops.clear();
    payloadStride = 0;
    for (size_t pc = 0; pc + 1 < p.code.size(); pc += 2) {
        uint32_t kind;
        switch (p.code[pc]) {
        case gpu::OP_LIST_APPEND: kind = 0; break;
        case gpu::OP_LIST_REPLACE: kind = 1; break;
        case gpu::OP_LIST_INSERT: kind = 2; break;
        case gpu::OP_LIST_DELETE: kind = 3; break;
        case gpu::OP_LIST_DELETEALL: kind = 4; break;
        default: continue;
        }
        const uint32_t target = p.code[pc + 1];
        if (target >= p.writeLists.size()) return false;
        const uint32_t width = compactPayloadWidth(kind);
        ops.push_back({kind, target, width});
        payloadStride += width;
    }
    return true;
}

// 変数の非破壊的解決（生成しない）。未解決は nullptr。
Variable* resolveVar(Target* t, const std::string& id,
                     const std::u16string& name) {
    if (Variable* v = t->lookupVariableById(id)) return v;
    return t->lookupVariableByNameAndType(name, Variable::kScalarType);
}

Variable* resolveList(Target* t, const std::string& id,
                      const std::u16string& name) {
    Variable* v = t->lookupVariableById(id);
    if (v && v->type != Variable::kListType) return nullptr;
    if (!v) v = t->lookupVariableByNameAndType(name, Variable::kListType);
    if (!v || v->type != Variable::kListType || !v->list) return nullptr;
    return v;
}

// f64 の厳密整数か
bool exactInt(double d) {
    return std::isfinite(d) && d == std::floor(d) &&
           d >= -kExactDoubleInt && d <= kExactDoubleInt;
}

// 2^-20 単位の dyadic 値で、反復加算・ITER*step が f64 で厳密に
// 計算できる範囲（|v| < 2^33）か。画面座標の半ピクセル等を含む
// repeat の induction（例: -179.5 + iter*1）を受理する。
bool exactDyadic(double d) {
    constexpr double kScale = 1048576.0;          // 2^20
    constexpr double kLimit = 8589934592.0;       // 2^33
    if (!std::isfinite(d) || d <= -kLimit || d >= kLimit) return false;
    double s = d * kScale;
    return std::isfinite(s) && s == std::floor(s);
}

// GPU VM は数値のみ扱う。数値または数値へ変換できる文字列
// （JSON 初期化で数値が文字列保存された Scratch 変数を含む）を
// 有限 double へ変換する。非数値文字列は CPU フォールバック。
bool gpuNumber(const Value& v, double& out) {
    if (v.isNumber()) {
        out = v.asNumberUnchecked();
        return std::isfinite(out);
    }
    if (v.isString()) {
        double d = cast::toNumberOrNaN(v);
        if (!std::isfinite(d)) return false;
        out = d;
        return true;
    }
    return false;
}
// GPU 読み取りリストの数値スナップショットキャッシュ。
// 巨大な定数リスト（テクスチャ・BVH 等）の Value→double 変換を
// dispatch ごとに繰り返さない。生の Value bits を保持して内容を
// 厳密比較し、変化したリストだけ再変換する。
struct GpuListCache {
    std::vector<uint64_t> raw;
    std::vector<double> nums;
    bool ok = true;
};
thread_local std::unordered_map<const SList*, GpuListCache> g_gpuListCache;
thread_local std::vector<double> g_gpuListItemsScratch;

const GpuListCache* gpuListNumericSnapshot(SList* list) {
    auto& ent = g_gpuListCache[list];
    const uint32_t len = list->len;
    bool same = ent.raw.size() == len;
    if (same && len) {
        if (!list->extra) {
            same = std::memcmp(list->items, ent.raw.data(),
                               size_t(len) * sizeof(Value)) == 0;
        } else {
            for (uint32_t i = 0; i < len; ++i)
                if (list->get0(i).bits != ent.raw[size_t(i)]) {
                    same = false;
                    break;
                }
        }
    }
    if (!same) {
        ent.raw.resize(len);
        ent.nums.resize(len);
        ent.ok = true;
        for (uint32_t i = 0; i < len; ++i) {
            const Value v = list->get0(i);
            ent.raw[size_t(i)] = v.bits;
            double d = 0;
            if (!gpuNumber(v, d)) {
                ent.ok = false;
                break;
            }
            ent.nums[size_t(i)] = d;
        }
    }
    return ent.ok ? &ent : nullptr;
}

void gpuListCacheInvalidate(SList* list) {
    auto it = g_gpuListCache.find(list);
    if (it != g_gpuListCache.end()) g_gpuListCache.erase(it);
}

void gpuListCacheApplyReplace(SList* list, double idxd, const Value& nv) {
    auto it = g_gpuListCache.find(list);
    if (it == g_gpuListCache.end()) return;
    GpuListCache& ent = it->second;
    if (!ent.ok || ent.raw.size() != list->len) return;
    const int32_t i = cast::listIndex(Value::num(idxd), list->len);
    if (i < 0) return;
    const size_t ui = size_t(i);
    ent.raw[ui] = nv.bits;
    double d = 0;
    if (!gpuNumber(nv, d)) {
        ent.ok = false;
        return;
    }
    ent.nums[ui] = d;
}



} // namespace

extern "C" int32_t xyo_gpu_repeat(JitCtx* c, const void* progPtr,
                                  double limit) {
    static const bool disabled = std::getenv("XYO_GPU") &&
                                 std::getenv("XYO_GPU")[0] == '0';
    static const bool dbg = std::getenv("XYO_GPU_DEBUG") != nullptr;
    if (disabled || !progPtr || !c || !c->runtime || !c->target)
        return 0;
    const gpu::Program& p = *static_cast<const gpu::Program*>(progPtr);
    Runtime* rt = c->runtime;
    Target* t = c->target;

    // 非 warp では直列は反復毎に yield する — GPU 一括実行は
    // 観測可能なタイミングを変えるため CPU ループを維持する。
    if (!c->isWarp) return 0;
    // stage は setXY no-op、dragging 中は移動拒否 — 意味論が違うため
    if (t->isStage || t->dragging) return 0;
    const bool cpuSimdCandidate = gpu::cpuSimdProgramSupported(p);
    // CPU SIMD は GPU device/context を使わないため、software GL を
    // 避ける gpuComputeAllowed の性能判定で落とさない。
    if (!cpuSimdCandidate && c->runtime->renderer &&
        !c->runtime->renderer->gpuComputeAllowed())
        return 0;
    if (!rt->renderer && !gpu::vulkanExecSupported() && !cpuSimdCandidate)
        return 0;
    // 高コストなリストスナップショット構築より前に、pen 状態だけで
    // 確定する拒否条件を判定する（pen 付き CPU ループの毎回の無駄を防ぐ）。
    if (t->penState) {
        const bool pd = t->penState->penDown;
        if (!p.hasPenOps && pd && p.hasMotionOps) return 0;
        if (p.penUpStartRequired && pd) return 0;
    }

    // ---- 変数解決（失敗しても状態を変更しない — 生成もしない）----
    const uint32_t nG = uint32_t(p.globals.size());
    const uint32_t nWb = uint32_t(p.wbVars.size());
    std::vector<Variable*> gvars(nG), wbvars(nWb);
    std::unordered_map<Variable*, std::string> seenIds;
    std::unordered_set<std::string> writtenIds;
    for (auto& w : p.wbVars) writtenIds.insert(w.id);
    auto noteVar = [&](Variable* v, const std::string& id) -> bool {
        auto [it, ins] = seenIds.emplace(v, id);
        if (!ins && it->second != id) {
            // 別 id が同一 Variable* へ解決（エイリアス）— 書き込み側が
            // 絡む場合 id ベースの証明が成り立たないため拒否。
            if (writtenIds.count(id) || writtenIds.count(it->second))
                return false;
        }
        return true;
    };
    for (uint32_t i = 0; i < nG; ++i) {
        Variable* v = resolveVar(t, p.globals[i].id, p.globals[i].name);
        if (!v || v->type != Variable::kScalarType) return 0;
        // スナップショット/bound ガードは有限の数値へ変換できる値を要求 —
        // 非数値文字列を数値と見做さない。
        double d = 0;
        if (!gpuNumber(v->value, d)) return 0;
        if (!noteVar(v, p.globals[i].id)) return 0;
        gvars[i] = v;
    }
    for (uint32_t i = 0; i < nWb; ++i) {
        Variable* v = resolveVar(t, p.wbVars[i].id, p.wbVars[i].name);
        if (!v || v->type != Variable::kScalarType) return 0;
        if (!noteVar(v, p.wbVars[i].id)) return 0;
        wbvars[i] = v;
    }

    // ---- リスト（読取りは dispatch スナップショット、書込みはイベント）----
    if (!p.privateLists.empty() && xyo_list_limit) return 0;
    if (p.privateLists.size() > gpu::kMaxPrivateLists) return 0;
    if (p.snapshotRWLists.size() > gpu::kMaxSnapshotRWLists) return 0;
    std::vector<uint32_t> privReadIdx, privWriteIdx;
    std::unordered_map<uint32_t, uint32_t> privReadToWrite, privWriteToRead;
    for (const gpu::PrivateList& pl : p.privateLists) {
        if (pl.readIdx >= p.readLists.size() ||
            pl.writeIdx >= p.writeLists.size())
            return 0;
        if (!privReadToWrite.emplace(pl.readIdx, pl.writeIdx).second ||
            !privWriteToRead.emplace(pl.writeIdx, pl.readIdx).second)
            return 0;
        privReadIdx.push_back(pl.readIdx);
        privWriteIdx.push_back(pl.writeIdx);
    }
    std::vector<uint32_t> snapReadIdx, snapWriteIdx;
    std::unordered_map<uint32_t, uint32_t> snapReadToWrite, snapWriteToRead;
    for (const gpu::PrivateList& pl : p.snapshotRWLists) {
        if (pl.readIdx >= p.readLists.size() ||
            pl.writeIdx >= p.writeLists.size())
            return 0;
        if (privReadToWrite.count(pl.readIdx) ||
            privWriteToRead.count(pl.writeIdx))
            return 0;
        if (!snapReadToWrite.emplace(pl.readIdx, pl.writeIdx).second ||
            !snapWriteToRead.emplace(pl.writeIdx, pl.readIdx).second)
            return 0;
        snapReadIdx.push_back(pl.readIdx);
        snapWriteIdx.push_back(pl.writeIdx);
    }
    if (p.guardedSlots.size() > gpu::kMaxGuardedSlots) return 0;
    std::vector<uint32_t> guardSlotIdx, guardGlobalIdx;
    for (const gpu::GuardedSlot& gs : p.guardedSlots) {
        if (gs.slot >= p.nSlots || gs.globalIdx >= p.globals.size())
            return 0;
        guardSlotIdx.push_back(gs.slot);
        guardGlobalIdx.push_back(gs.globalIdx);
    }
    const auto timeSnap0 = std::chrono::steady_clock::now();
    std::vector<double>& listItems = g_gpuListItemsScratch;
    listItems.clear();
    std::vector<uint32_t> listOffsets;
    listOffsets.push_back(0);
    std::unordered_set<SList*> readListPtrs;
    std::vector<SList*> readListByIndex(p.readLists.size(), nullptr);
    for (uint32_t li = 0; li < p.readLists.size(); ++li) {
        const gpu::ListVar& lv = p.readLists[li];
        Variable* v = resolveList(t, lv.id, lv.name);
        if (!v) return 0;
        SList* list = v->list;
        if (!readListPtrs.insert(list).second) return 0;   // 重複読み
        readListByIndex[li] = list;
        const bool isPrivate = privReadToWrite.count(li) != 0;
        if (isPrivate) {
            // lane 専用可変リストは dispatch 時の内容を読まない。
            listOffsets.push_back(uint32_t(listItems.size()));
            continue;
        }
        const uint32_t n = list->len;
        if (listItems.size() + n > size_t(UINT32_MAX)) return 0;
        const GpuListCache* cache = gpuListNumericSnapshot(list);
        if (!cache) return 0;
        if (n)
            listItems.insert(listItems.end(), cache->nums.begin(),
                             cache->nums.end());
        listOffsets.push_back(uint32_t(listItems.size()));
    }
    std::vector<SList*> writeListPtrs;
    for (uint32_t wi = 0; wi < p.writeLists.size(); ++wi) {
        const gpu::ListVar& lv = p.writeLists[wi];
        Variable* v = resolveList(t, lv.id, lv.name);
        if (!v) return 0;
        auto pit = privWriteToRead.find(wi);
        auto spit = snapWriteToRead.find(wi);
        const bool isPrivate = pit != privWriteToRead.end();
        const bool isSnap = spit != snapWriteToRead.end();
        if (readListPtrs.count(v->list)) {
            if (!isPrivate && !isSnap) return 0;
            const uint32_t ri = isPrivate ? pit->second : spit->second;
            if (readListByIndex[ri] != v->list) return 0;
        } else if (isPrivate || isSnap) {
            return 0;
        }
        writeListPtrs.push_back(v->list);
    }
    if (p.maxListEvents > 2048) return 0;
    if (p.writeLists.empty() && p.maxListEvents != 0) return 0;
    if (!p.writeLists.empty() && p.maxListEvents == 0) return 0;
    std::vector<double> privateOut(p.privateLists.size() *
                                       (gpu::kPrivateListCap + 1),
                                   0.0);

    auto inductionStep = [&](const gpu::InductionVar& iv) -> double {
        if (iv.stepGlobal >= 0) {
            if (size_t(iv.stepGlobal) >= gvars.size()) return NAN;
            double st = 0;
            if (!gpuNumber(gvars[size_t(iv.stepGlobal)]->value, st))
                return NAN;
            return iv.stepSign < 0 ? -st : st;
        }
        return iv.step;
    };

    // ---- lanes の導出 ------------------------------------------------
    double lanesD = 0;
    if (p.mode == gpu::LoopMode::While) {
        // counted while: 初期カウンタ・ステップ・境界から回数を導出。
        // 反転方向・ゼロステップ・非整数開始・非数値境界・範囲外は CPU。
        if (p.whileInd < 0 || size_t(p.whileInd) >= p.induction.size())
            return 0;
        const gpu::InductionVar& iv = p.induction[size_t(p.whileInd)];
        const gpu::GlobalVar& cg = p.globals[iv.globalIdx];
        Variable* cv = gvars[iv.globalIdx];
        (void)cg;
        double i0 = 0;
        if (!gpuNumber(cv->value, i0)) return 0;
        double step = inductionStep(iv);
        double bound = limit;
        if (!exactInt(i0) || !exactInt(step) || step == 0.0 ||
            !std::isfinite(bound))
            return 0;
        double dist = 0;   // 境界方向への距離（正=進む余地あり）
        bool inclusive = false;
        double count = 0;
        bool needDist = true;
        switch (p.whileCmp) {
        case 1:   // counter < bound (step>0)
            if (step <= 0) return 0;
            dist = bound - i0; inclusive = false; break;
        case 2:   // counter <= bound
            if (step <= 0) return 0;
            dist = bound - i0; inclusive = true; break;
        case 3:   // counter > bound (step<0)
            if (step >= 0) return 0;
            dist = i0 - bound; inclusive = false; break;
        case 4:   // counter >= bound
            if (step >= 0) return 0;
            dist = i0 - bound; inclusive = true; break;
        case 5:   // counter == bound: 一致時のみ 1 反復（step!=0）
            count = i0 == bound ? 1.0 : 0.0;
            needDist = false; break;
        case 6: { // counter != bound: 一致するまで（割り切れる場合のみ）
            if (i0 == bound) {
                count = 0.0;
            } else {
                double ratio = (bound - i0) / step;
                if (!std::isfinite(ratio) || !(ratio > 0.0) ||
                    ratio != std::floor(ratio))
                    return 0;
                count = ratio;
            }
            needDist = false; break;
        }
        default: return 0;
        }
        if (needDist) {
            double as = std::fabs(step);
            if (inclusive)
                count = dist >= 0.0 ? std::floor(dist / as) + 1.0 : 0.0;
            else
                count = dist > 0.0 ? std::ceil(dist / as) : 0.0;
        }
        if (!std::isfinite(count) || count < 0.0 ||
            count > double(UINT32_MAX))
            return 0;
        // 導出回数の検証: 最終レーンが条件を満たし次が満たさないこと。
        auto holds = [&](double v) {
            switch (p.whileCmp) {
            case 1: return v < bound;
            case 2: return v <= bound;
            case 3: return v > bound;
            case 4: return v >= bound;
            case 5: return v == bound;
            case 6: return v != bound;
            default: return false;
            }
        };
        if (count == 0.0) {
            if (holds(i0)) return 0;   // 0 なのに条件成立は矛盾
        } else {
            double last = i0 + (count - 1.0) * step;
            double next = i0 + count * step;
            if (!holds(last) || holds(next)) return 0;
        }
        lanesD = count;
    } else {
        lanesD = p.mode == gpu::LoopMode::ForEach
                     ? std::floor(limit)
                     : std::floor(limit + 0.5);
    }
    if (!(lanesD > 0.0) || !std::isfinite(lanesD)) return 0;
    static const uint32_t kMinLanes = [] {
        const char* e = std::getenv("XYO_GPU_MIN");
        return e ? std::max(1, std::atoi(e)) : 16;
    }();
    if (lanesD < kMinLanes) return 0;
    if (lanesD > double(UINT32_MAX)) return 0;
    const uint32_t lanes = uint32_t(lanesD);
    if (dbg)
        std::fprintf(stderr, "xyo-gpu: dispatch lanes=%u slots=%u wb=%u "
                             "code=%zu penOps=%d mode=%u ind=%zu\n",
                     lanes, p.nSlots, nWb, p.code.size() / 2,
                     int(p.hasPenOps), uint32_t(p.mode),
                     p.induction.size());
    if (std::getenv("XYO_GPU_DUMP")) {
        static bool dumped = false;
        if (!dumped) {
            dumped = true;
            std::fprintf(stderr, "=== GPU program (%zu instrs, %u slots,"
                                 " %u wb, %u globals) ===\n",
                         p.code.size() / 2, p.nSlots,
                         uint32_t(p.wbVars.size()),
                         uint32_t(p.globals.size()));
            for (size_t i = 0; i < p.code.size(); i += 2) {
                uint32_t op = p.code[i], ar = p.code[i + 1];
                if (op == gpu::OP_PUSH64)
                    std::fprintf(stderr, "  %4zu: %2u  const[%u] = %.17g\n",
                                 i / 2, op, ar,
                                 ar < p.constants.size()
                                     ? p.constants[ar] : 0.0);
                else {
                    float f;
                    std::memcpy(&f, &ar, 4);
                    std::fprintf(stderr, "  %4zu: %2u  %10u (%.6g)\n",
                                 i / 2, op, ar, double(f));
                }
            }
        }
    }

    // ---- induction exactness ガード ----------------------------------
    // 初期値・ステップ・lane 積・中間/終端値が全て f64 厳密整数範囲
    // （±2^53）。近似はせず範囲外は CPU へ。
    for (const gpu::InductionVar& iv : p.induction) {
        Variable* v = gvars[iv.globalIdx];
        double i0 = 0;
        if (!gpuNumber(v->value, i0))
            return 0;
        double step = inductionStep(iv);
        if (!exactDyadic(i0) || !exactDyadic(step)) {
            if (dbg)
                std::fprintf(stderr,
                             "xyo-gpu: reject induction i0/step var=%s "
                             "i0=%.17g step=%.17g\n",
                             p.globals[iv.globalIdx].id.c_str(), i0, step);
            return 0;
        }
        double lastK = double(lanes - 1) * step;
        if (!exactDyadic(lastK)) {
            if (dbg) std::fprintf(stderr, "xyo-gpu: reject induction lastK\n");
            return 0;
        }
        for (double base : {i0, i0 + lastK})
            for (double off : {double(iv.minOff), double(iv.maxOff)})
                if (!exactDyadic(base + off)) {
                    if (dbg) std::fprintf(stderr, "xyo-gpu: reject induction off\n");
                    return 0;
                }
        if (!exactDyadic(i0 + lastK)) {
            if (dbg) std::fprintf(stderr, "xyo-gpu: reject induction end\n");
            return 0;
        }
    }

    gpu::ExecRequest req;
    req.code = p.code.data();
    req.codeLen = p.code.size();
    req.nGlobals = nG;
    req.nSlots = p.nSlots;
    req.lanes = lanes;
    req.maxPerLane = p.maxPerLane;
    req.nWb = nWb;
    std::vector<uint32_t> wbs(nWb);
    for (uint32_t i = 0; i < nWb; ++i) wbs[i] = p.wbVars[i].slot;
    req.wbSlots = wbs.data();

    // 読み専用変数のスナップショット（上で解決済み・有限数値を確認済み）
    std::vector<double> gvals(nG);
    for (uint32_t i = 0; i < nG; ++i) {
        if (!gpuNumber(gvars[i]->value, gvals[i])) return 0;
    }
    req.globals = gvals.data();
    req.constants = p.constants.data();
    req.nConstants = uint32_t(p.constants.size());
    req.listItems = listItems.empty() ? nullptr : listItems.data();
    req.nListItems = uint32_t(listItems.size());
    req.nReadLists = uint32_t(p.readLists.size());
    req.listOffsets = listOffsets.data();
    req.maxListEvents = p.maxListEvents;
    req.nWriteLists = uint32_t(p.writeLists.size());
    req.nPrivateLists = uint32_t(p.privateLists.size());
    req.privateReadIdx = privReadIdx.empty() ? nullptr : privReadIdx.data();
    req.privateWriteIdx = privWriteIdx.empty() ? nullptr : privWriteIdx.data();
    req.privateOut = privateOut.empty() ? nullptr : privateOut.data();
    req.nSnapshotRW = uint32_t(p.snapshotRWLists.size());
    req.snapshotRWReadIdx =
        snapReadIdx.empty() ? nullptr : snapReadIdx.data();
    req.snapshotRWWriteIdx =
        snapWriteIdx.empty() ? nullptr : snapWriteIdx.data();
    req.nGuardedSlots = uint32_t(p.guardedSlots.size());
    req.guardedSlotIdx =
        guardSlotIdx.empty() ? nullptr : guardSlotIdx.data();
    req.guardedSlotGlobal =
        guardGlobalIdx.empty() ? nullptr : guardGlobalIdx.data();

    // フェンス矩形（getFencedPosition と同じ計算を矩形化したもの）。
    // renderer 無しの headless では setXY が clamp をスキップするため
    // ±inf（= clamp 無し）に合わせる。
    if (rt->renderer) {
        double fr[4];
        rt->renderer->getFenceRect(t->drawableID, fr);
        req.fenceL = fr[0]; req.fenceR = fr[1];
        req.fenceB = fr[2]; req.fenceT = fr[3];
    }
    req.startX = t->x;
    req.startY = t->y;
    req.startDirection = t->direction;
    req.posStepY = 0.0;
    if (!std::isfinite(t->x) || !std::isfinite(t->y)) return 0;
    if (p.carriedY) {
        double step = p.posStepYConst;
        if (p.posStepYGlobal >= 0) {
            if (size_t(p.posStepYGlobal) >= gvars.size()) return 0;
            if (!gpuNumber(gvars[size_t(p.posStepYGlobal)]->value, step))
                return 0;
        }
        const double y0 = t->y;
        const double endK = double(lanes) * step;
        if (!std::isfinite(step) || !exactDyadic(step) ||
            !exactDyadic(y0) ||
            !exactDyadic(double(lanes - 1) * step) ||
            !exactDyadic(y0 + double(lanes - 1) * step) ||
            !exactDyadic(y0 + endK))
            return 0;
        req.posStepY = step;
    }
    if (rt->fencing) {
        // 初期位置がフェンス外なら SETX 等で「書かれない成分」が
        // 暗黙の初期クランプで変わり得る — CPU フォールバック。
        if (t->x < req.fenceL || t->x > req.fenceR ||
            t->y < req.fenceB || t->y > req.fenceT)
            return 0;
    }
    // GPU compilation can dispatch before the first interpreted pen block
    // has lazily created Target::penState. Use the same default-constructed
    // Scratch pen state here; otherwise the VM would see zeroed HSV fields
    // (red) instead of Scratch's default blue.
    if (!t->penState) t->penState = std::make_unique<PenState>();
    if (t->penState) {
        PenState& ps = *t->penState;
        // HSV/size は真値なので recolor（rgba 再計算）不要 — 状態を
        // 変更せずにスナップショットする。
        req.penSize = ps.penSize;
        req.penHSV[0] = ps.color;
        req.penHSV[1] = ps.saturation;
        req.penHSV[2] = ps.brightness;
        req.penHSV[3] = ps.transparency;
        req.penDown = ps.penDown;
    }
    // 本体に penUp/penDown が無ければペン状態は反復で不変。dispatch 時
    // penDown のまま位置を動かすと前レーン終端位置に依存する（直列の
    // 線分がレーン毎に異なる）ため CPU へ戻す。移動の無い本体なら全
    // レーンが dispatch と同じ pen 状態で開始できる。
    // pen op がある場合は全終了経路の証明結果（lanes>0 初期状態）を使い、
    // lane0 のみ dispatch 実状態を継承する。
    if (!p.hasPenOps && req.penDown && p.hasMotionOps) {
        if (dbg) std::fprintf(stderr, "xyo-gpu: reject pen-down motion carry\n");
        return 0;
    }
    if (p.penUpStartRequired && req.penDown) {
        if (dbg) std::fprintf(stderr, "xyo-gpu: reject pen-down start required\n");
        return 0;
    }
    req.penDownAll = p.hasPenOps ? p.endMustDown : req.penDown;
    req.endAttrMask = p.endAttrMask;
    std::memcpy(req.endAttr, p.endAttr, sizeof(req.endAttr));
    req.miscLimits = rt->miscLimits;
    // 乱数系列は dispatch 毎に進める — 固定だと全 dispatch が同一の
    // 乱数値を生成して描画が静止する。シードの一致は不要（分布のみ）。
    // 失敗パスで実 RNG を進めないようコピーから採り、成功時に確定する。
    Rng rngCopy = Rng::global();
    req.baseSeed = rngCopy.next();
    if (!rt->fencing || !rt->renderer) {
        req.fenceL = req.fenceB = -1e30;
        req.fenceR = req.fenceT = 1e30;
    }

    // renderer 接続中は GL 経路（ストロークをペン FBO へ直接ラスタ化）。
    // headless/Windows では Vulkan compute executor（ストロークは
    // 描画しない — headless の CPU フォールバックと同じ観測結果）。
    const auto timeSnap1 = std::chrono::steady_clock::now();
    // straight-line numeric/list subset は GPU dispatch/readback を介さず、
    // AVX2 CPU SIMD で先に実行する。対象外・実行失敗時のみ GL/Vulkan/WebGPU。
    bool execOk = cpuSimdCandidate && gpu::cpuSimdExecParallel(req);
#if defined(__EMSCRIPTEN__)
    if (!execOk) execOk = gpu::webgpuExecParallel(req, rt);
#else
    if (!execOk)
        execOk = rt->renderer
                     ? rt->renderer->gpuExecParallel(req)
                     : gpu::vulkanExecParallel(req);
#endif
    const auto timeExec1 = std::chrono::steady_clock::now();
    if (std::getenv("XYO_GPU_TIMING")) {
        static thread_local int timingN = 0;
        if (timingN++ < 40) {
            auto ms = [](auto a, auto b) {
                return std::chrono::duration<double, std::milli>(b - a).count();
            };
            std::fprintf(stderr,
                         "xyo-gpu: timing lanes=%u snap=%.2fms exec=%.2fms listItems=%zu\n",
                         lanes, ms(timeSnap0, timeSnap1), ms(timeSnap1, timeExec1),
                         listItems.size());
        }
    }
    if (!execOk || !req.executed || !req.laneOut) {
        if (dbg)
            std::fprintf(stderr, "xyo-gpu: exec failed (overflow/guard/"
                                 "unavailable) -> CPU fallback\n");
        return 0;
    }
    if (dbg)
        std::fprintf(stderr, "xyo-gpu: executed %u lanes\n", lanes);
    // list append 出力の検証を全件先に済ませる（不正なら副作用なしで CPU）。
    const size_t stride = req.compactListEvents
        ? gpu::laneOutStride(req.nWb, 0)
        : gpu::laneOutStride(req.nWb, req.maxListEvents);
    const double* lo = req.laneOut;
    const uint32_t listCountOff = gpu::laneOutListCountOffset(nWb);
    const uint32_t listEventsOff = gpu::laneOutListEventsOffset(nWb);
    std::vector<CompactWriteOp> compactOps;
    uint32_t compactStride = 0;
    if (req.compactListEvents) {
        if (!scanCompactWriteOps(p, compactOps, compactStride) ||
            compactStride != req.compactListEventStride ||
            (compactStride && !req.compactListEventData))
            return 0;
        for (const CompactWriteOp& op : compactOps)
            if (op.target >= writeListPtrs.size()) return 0;
    }
    std::unordered_map<uint64_t, uint32_t> snapSeen;
    if (!req.compactListEvents && req.maxListEvents > 0) {
        for (uint32_t l = 0; l < lanes; ++l) {
            double cd = lo[size_t(l) * stride + listCountOff];
            if (!std::isfinite(cd) || cd < 0.0 ||
                cd > double(req.maxListEvents) ||
                cd != std::floor(cd))
                return 0;
            uint32_t cnt = uint32_t(cd);
            for (uint32_t k = 0; k < cnt; ++k) {
                const double* ev = lo + size_t(l) * stride +
                                   listEventsOff + 4 * k;
                double kind = ev[0], li = ev[1];
                if (!std::isfinite(kind) || kind < 0.0 ||
                    kind > 4.0 || kind != std::floor(kind))
                    return 0;
                if (!std::isfinite(li) || li < 0.0 ||
                    li != std::floor(li) ||
                    size_t(li) >= writeListPtrs.size() ||
                    privWriteToRead.count(uint32_t(li)))
                    return 0;
                const uint32_t ti = uint32_t(li);
                if (snapWriteToRead.count(ti)) {
                    if (kind != 1.0) return 0;   // replace のみ
                    double idx = ev[2];
                    if (!std::isfinite(idx)) return 0;
                    double fi = std::floor(idx);
                    SList* wl = writeListPtrs[ti];
                    if (fi >= 1.0 && fi <= double(wl->len)) {
                        if (fi > double(UINT32_MAX)) return 0;
                        uint64_t key = (uint64_t(ti) << 32) |
                                       uint64_t(uint32_t(fi));
                        auto [it, ins] = snapSeen.emplace(key, l);
                        if (!ins && it->second != l) return 0;
                    }
                }
            }
        }
    }
    if (req.nGuardedSlots) {
        const uint32_t mw = (nWb + 31) / 32;
        const size_t wbValOff = 8 + mw;
        uint32_t readMask = 0;
        for (uint32_t l = 0; l < lanes; ++l)
            readMask |= (flagAt(lo, stride, l) >> 16) & 0xFFFFu;
        if (readMask) {
            for (uint32_t gi = 0; gi < req.nGuardedSlots; ++gi) {
                if (!(readMask & (1u << gi))) continue;
                const uint32_t slot = req.guardedSlotIdx[gi];
                int wb = -1;
                for (uint32_t i = 0; i < nWb; ++i)
                    if (p.wbVars[i].slot == slot) { wb = int(i); break; }
                if (wb < 0) return 0;
                const double init =
                    gvals[req.guardedSlotGlobal[gi]];
                for (uint32_t l = 0; l < lanes; ++l) {
                    if (lo[size_t(l) * stride + wbValOff + size_t(wb)] !=
                        init)
                        return 0;
                }
            }
        }
    }
    if (req.nPrivateLists) {
        if (!req.privateOut) return 0;
        const size_t pstride = gpu::kPrivateListCap + 1;
        for (uint32_t p = 0; p < req.nPrivateLists; ++p) {
            double ld = req.privateOut[size_t(p) * pstride];
            if (!std::isfinite(ld) || ld < 0.0 ||
                ld > double(gpu::kPrivateListCap) ||
                ld != std::floor(ld))
                return 0;
        }
    }
    // ここまで副作用なし — dispatch 成功を確定してから実 RNG を進める。
    Rng::global() = rngCopy;
    if (req.nRecords > 0 ||
        ((req.maxListEvents > 0 || req.nPrivateLists > 0) &&
         !writeListPtrs.empty()))
        rt->redrawRequested = true;

    // ---- 終了状態の書き戻し（直列意味論: 最後に変更したレーンが勝つ）----

    // 位置は成分別の最終ライタ（集約 dirty では他成分の古い値が
    // 復活し得るため）。
    int lastX = -1, lastY = -1;
    const uint32_t stateScans = req.laneStateOnlyFinal ? 1 : lanes;
    for (uint32_t scan = stateScans; scan-- > 0 && (lastX < 0 || lastY < 0);) {
        const uint32_t l = req.laneStateOnlyFinal ? lanes - 1 : scan;
        uint32_t fl = flagAt(lo, stride, l);
        if (lastX < 0 && (fl & gpu::kLaneFlagX)) lastX = int(l);
        if (lastY < 0 && (fl & gpu::kLaneFlagY)) lastY = int(l);
    }
    if (lastX >= 0 || lastY >= 0) {
        if (lastX >= 0) t->x = lo[size_t(lastX) * stride + 1];
        if (lastY >= 0) t->y = lo[size_t(lastY) * stride + 2];
        if (rt->renderer && t->visible) {
            t->emitVisualChange();
            rt->redrawRequested = true;
        }
        rt->requestTargetsUpdate(t);
    }

    // 方向: 最終ライタのレーン
    {
        int lastDir = -1;
        for (uint32_t scan = stateScans; scan-- > 0;) {
            const uint32_t l = req.laneStateOnlyFinal ? lanes - 1 : scan;
            if (flagAt(lo, stride, l) & gpu::kLaneFlagDirection) {
                lastDir = int(l);
                break;
            }
        }
        if (lastDir >= 0) {
            double v = lo[size_t(lastDir) * stride +
                         gpu::laneOutDirectionOffset(req.nWb)];
            t->setDirection(v);
        }
    }

    // ペン属性 / penDown: それぞれ成分別の最終ライタ
    {
        int lastPd = -1, lastColN = -1;
        int lastAttr[5] = {-1, -1, -1, -1, -1};   // size,hue,sat,bri,transp
        static const uint32_t kBit[5] = {
            gpu::kLaneFlagSize, gpu::kLaneFlagHue, gpu::kLaneFlagSat,
            gpu::kLaneFlagBri, gpu::kLaneFlagTransp};
        bool any = false;
        for (uint32_t scan = stateScans; scan-- > 0;) {
            const uint32_t l = req.laneStateOnlyFinal ? lanes - 1 : scan;
            uint32_t fl = flagAt(lo, stride, l);
            if (lastPd < 0 && (fl & kFPdDirty)) lastPd = int(l);
            if (lastColN < 0 && (fl & kFColN)) lastColN = int(l);
            for (int k = 0; k < 5; ++k)
                if (lastAttr[k] < 0 && (fl & kBit[k])) lastAttr[k] = int(l);
            if (lastPd >= 0 && lastColN >= 0) {
                bool done = true;
                for (int k = 0; k < 5; ++k)
                    if (lastAttr[k] < 0) { done = false; break; }
                if (done) break;
            }
        }
        for (int k = 0; k < 5; ++k) if (lastAttr[k] >= 0) any = true;
        if (any || lastPd >= 0 || lastColN >= 0) {
            if (!t->penState)
                t->penState = std::make_unique<PenState>();
            PenState& ps = *t->penState;
            bool attrWrote = false;
            if (lastAttr[0] >= 0) {
                ps.penSize = lo[size_t(lastAttr[0]) * stride + 3];
                attrWrote = true;
            }
            const int fieldOf[4] = {4, 5, 6, 7};   // hue,sat,bri,transp
            for (int k = 1; k < 5; ++k) {
                if (lastAttr[k] >= 0) {
                    double v = lo[size_t(lastAttr[k]) * stride +
                                   fieldOf[k - 1]];
                    if (k == 1) ps.color = v;
                    else if (k == 2) ps.saturation = v;
                    else if (k == 3) ps.brightness = v;
                    else ps.transparency = v;
                    attrWrote = true;
                }
            }
            // shade は setPenColorToColor (PENCOLN) 経由でのみ
            // 「その時点の brightness/2」に更新される（pen.cpp と
            // 同一規則）— 後の brightness 変更では更新しない。
            if (lastColN >= 0)
                ps.shade = lo[size_t(lastColN) * stride +
                              gpu::laneOutShadeOffset(req.nWb)];
            if (attrWrote) {
                ps.colorDirty = true;
                ps.lastSetColor = ~0ULL;
            }
            if (lastPd >= 0) {
                bool down =
                    (flagAt(lo, stride, uint32_t(lastPd)) & kFPenDown) != 0;
                ps.penDown = down;
                t->onTargetMoved = down ? penrt::movedHook() : nullptr;
            }
        }
    }

    // 変数: 各 wbVar について最後に書いたレーンの値
    {
        const uint32_t mw = (req.nWb + 31) / 32;
        const size_t wbOff = kWbMaskOff + mw;
        for (uint32_t i = 0; i < req.nWb; ++i) {
            for (uint32_t scan = stateScans; scan-- > 0;) {
                const uint32_t l = req.laneStateOnlyFinal ? lanes - 1 : scan;
                if (maskAt(lo, stride, l, i) & (1u << (i % 32))) {
                    double v = lo[size_t(l) * stride + wbOff + i];
                    // Scratch の NaN は単一表現へ正規化する（CPU 演算と同様）
                    wbvars[i]->value = Value::numCanonical(v);
                    break;
                }
            }
        }
    }

    // リスト書込みイベント: 論理反復順（lane 昇順、レーン内イベント順）
    // に CPU で適用する。同一リストの読み書きは privateLists 側で
    // lane 専用状態として処理済みなので、ここには現れない。
    if (req.compactListEvents && !writeListPtrs.empty()) {
        // 最も多い「各レーンが同じリストへ 1 回 append」は順序が
        // そのまま連続する。ensure を 1 回にして lane-major payload を
        // 直接書き込み、イベント適用ループ自身のメモリ帯域を避ける。
        bool applied = false;
        if (compactOps.size() == 1 && compactOps[0].kind == 0) {
            SList* list = writeListPtrs[compactOps[0].target];
            uint64_t accepted64 = lanes;
            if (xyo_list_limit) {
                accepted64 = list->len >= xyo_list_limit
                    ? 0 : uint64_t(xyo_list_limit - list->len);
                if (accepted64 > lanes) accepted64 = lanes;
            }
            const uint64_t capRoom = UINT32_MAX - uint64_t(list->len);
            if (accepted64 > capRoom) accepted64 = capRoom;
            const uint32_t accepted = uint32_t(accepted64);
            if (!list->extra) {
                gpuListCacheInvalidate(list);
                list->ensure(list->len + accepted);
                ir::beginSourceListContentWrite();
                Value* dst = list->items + list->len;
                for (uint32_t i = 0; i < accepted; ++i) {
                    const double value =
                        req.compactListEventData[size_t(i) * compactStride];
                    dst[i] = Value::numCanonical(value);
                }
                list->len += accepted;
                ir::endSourceListContentWrite();
                if (lanes) list->monitorDirty = true;
                applied = true;
            }
        }
        if (!applied) {
            for (uint32_t l = 0; l < lanes; ++l) {
                const double* data = req.compactListEventData +
                                     size_t(l) * compactStride;
                for (const CompactWriteOp& op : compactOps) {
                    SList* list = writeListPtrs[op.target];
                    switch (op.kind) {
                    case 0:
                        gpuListCacheInvalidate(list);
                        list->push(Value::numCanonical(data[0]));
                        list->monitorDirty = true;
                        break;
                    case 1: {
                        const double idx = data[0], value = data[1];
                        rt::listReplace(list, Value::num(idx),
                                        Value::numCanonical(value));
                        const int32_t ri =
                            cast::listIndex(Value::num(idx), list->len);
                        if (ri >= 0 && size_t(ri) < list->len)
                            gpuListCacheApplyReplace(
                                list, idx, list->get0(uint32_t(ri)));
                    } break;
                    case 2:
                        gpuListCacheInvalidate(list);
                        rt::listInsert(list, Value::num(data[0]),
                                       Value::numCanonical(data[1]));
                        break;
                    case 3:
                        gpuListCacheInvalidate(list);
                        rt::listDelete(list, Value::num(data[0]));
                        break;
                    case 4:
                        gpuListCacheInvalidate(list);
                        rt::listDeleteAll(list);
                        list->monitorDirty = true;
                        break;
                    default:
                        break;
                    }
                    data += op.payloadWidth;
                }
            }
        }
    } else if (req.maxListEvents > 0 && !writeListPtrs.empty()) {
        for (uint32_t l = 0; l < lanes; ++l) {
            const double* laneBase = lo + size_t(l) * stride;
            uint32_t cnt = uint32_t(laneBase[listCountOff]);
            for (uint32_t k = 0; k < cnt; ++k) {
                const double* ev = laneBase + listEventsOff + 4 * k;
                uint32_t kind = uint32_t(ev[0]);
                uint32_t target = uint32_t(ev[1]);
                double idx = ev[2], value = ev[3];
                SList* list = writeListPtrs[target];
                switch (kind) {
                case 0:
                    gpuListCacheInvalidate(list);
                    list->push(Value::numCanonical(value));
                    list->monitorDirty = true;
                    break;
                case 1: {
                    rt::listReplace(list, Value::num(idx),
                                    Value::numCanonical(value));
                    // listReplace が範囲外なら内容は不変。成功時だけ
                    // キャッシュの該当要素を更新する。
                    const int32_t ri =
                        cast::listIndex(Value::num(idx), list->len);
                    if (ri >= 0 && size_t(ri) < list->len)
                        gpuListCacheApplyReplace(list, idx,
                                                 list->get0(uint32_t(ri)));
                } break;
                case 2:
                    gpuListCacheInvalidate(list);
                    rt::listInsert(list, Value::num(idx),
                                   Value::numCanonical(value));
                    break;
                case 3:
                    gpuListCacheInvalidate(list);
                    rt::listDelete(list, Value::num(idx));
                    break;
                case 4:
                    gpuListCacheInvalidate(list);
                    rt::listDeleteAll(list);
                    list->monitorDirty = true;
                    break;
                default:
                    break;
                }
            }
        }
    }
    // lane 専用可変リスト: 最終レーンの最終状態を書き戻す。
    if (req.nPrivateLists) {
        const size_t pstride = gpu::kPrivateListCap + 1;
        for (uint32_t pi = 0; pi < req.nPrivateLists; ++pi) {
            const uint32_t wi = p.privateLists[pi].writeIdx;
            SList* list = writeListPtrs[wi];
            const double* out = req.privateOut + size_t(pi) * pstride;
            const uint32_t len = uint32_t(out[0]);
            gpuListCacheInvalidate(list);
            list->clear();
            for (uint32_t i = 0; i < len; ++i)
                list->push(Value::numCanonical(out[1 + i]));
            list->monitorDirty = true;
        }
    }
    return 1;
}

} // namespace xyo
