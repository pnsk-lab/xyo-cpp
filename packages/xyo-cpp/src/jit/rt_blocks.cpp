// xyo-cpp: JIT 生成コードから呼ばれるブロックヘルパ（rt.cpp 以外の
// カバレッジ拡張分）。意味論は blocks/core.cpp のプリミティブと
// 同一の API/共有関数を呼ぶ。リスト系は jsexecute.js の listIndex
// 意味論（rt::list*）に従う。
// yield 系は fiber 上で中断してよい（ローカル状態は fiber スタックに残る）。
#include "jit.hpp"
#include "rtprof.hpp"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>

// M_PI/M_LN10 は ISO 標準ではない（mingw の <cmath> では未定義）
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#ifndef M_LN10
#define M_LN10 2.30258509299404568402
#endif


#include "../blocks/core.hpp"
#include "../blocks/music_shared.hpp"
#include "../blocks/pen_api.hpp"
#include "../core/cast.hpp"
#include "../core/v8math.hpp"
#include "../core/rng.hpp"
#include "../core/slist.hpp"
#include "../core/sstr.hpp"
#include "../engine/fiber.hpp"
#include "../engine/io_devices.hpp"
#include "../engine/runtime.hpp"
#include "../engine/sequencer.hpp"
#include "../engine/thread.hpp"
#include "../engine/timer.hpp"
#include "../model/blocks.hpp"
#include "../model/target.hpp"
#include "../model/variable.hpp"
#include "../rt/runtime_helpers.hpp"
#include "../ir/host_effect_abi.hpp"
#include "../ir/source_list_read_index_trace.hpp"
#include "../ir/source_scalar_read_events.hpp"

#include <chrono>

using namespace xyo;

namespace {

Value toV(uint64_t bits) { Value v; v.bits = bits; return v; }
uint64_t toB(Value v) { return v.bits; }

namespace { double sndTraceMs() {
    static const auto t0 = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t0).count();
} }
Value V(double n) { return Value::num(n); }
Value V(bool b) { return Value::boolean(b); }
Value VS(std::u16string_view s) {
    return s.empty() ? Value::emptyStr()
                     : Value::string(SStr::create(s));
}

bool isStuck(JitCtx* c) {
    // dangerMode は予算が無い（時計も読まない）。
    if (c->runtime->dangerMode) return false;
    return c->sequencer->timer.timeElapsed() > c->runtime->warpTimeMs;
}

/// 待機系の yield 判定 — danger でも待機中は他スレッドへ譲る（rt.cpp と同義）。
bool waitShouldYield(JitCtx* c) {
    return !c->isWarp || c->runtime->dangerMode || isStuck(c);
}

std::u16string u16(Value v) {
    SStr* s = cast::toString(v);
    return std::u16string(s->view());
}
std::u16string u16lower(Value v) {
    return u16ToLower(cast::toString(v)->view());
}

/// 解決済み Variable* → SList（lookupOrCreateList は list を必ず持つが、
/// ロード時点で既存 var が list=null になりうるためガード+生成）。
SList* listOfVar(Variable* v) {
    if (!v) return nullptr;
    if (!v->list) v->list = SList::create();
    return v->list;
}

} // namespace

namespace {

/// broadcast/背景切替等の startedThreads 待機ループ（JS waitThreads 相当）
void waitThreads(JitCtx* c, std::vector<Thread*>& started) {
    if (started.empty()) return;
    Runtime* rt = c->runtime;
    for (;;) {
        bool waiting = false, allWaiting = true;
        for (Thread* t : started) {
            bool inList = false;
            for (Thread* x : rt->threads)
                if (x == t) { inList = true; break; }
            if (inList) {
                waiting = true;
                if (!rt->isWaitingThread(t)) allWaiting = false;
            }
        }
        if (!waiting) break;
        if (!allWaiting && c->isWarp && !waitShouldYield(c)) continue;
        c->thread->status = allWaiting ? STATUS_YIELD_TICK : STATUS_YIELD;
        xyo_yield(c);
    }
    c->thread->status = STATUS_RUNNING;
}

/// sayforsecs/thinkforsecs 相当: バブル更新 + WaitEntry + PROMISE_WAIT
void bubbleForSecsBegin(JitCtx* c, const char* type, Value msg, double secs) {
    updateBubble(c->target, type, msg);
    Target* t = c->target;
    Runtime* rt = c->runtime;
    Runtime::WaitEntry w;
    w.thread = c->thread;
    w.deadlineMs = rt->currentMSecs + std::max(0.0, 1000.0 * secs);
    w.bubbleTarget = t;
    w.bubbleType = type;
    w.bubbleUsageId = t->bubbleUsageId;
    rt->enqueueWait(w);
    c->runtime->transitionThread(*c->thread, STATUS_PROMISE_WAIT);
}

void bubbleForSecs(JitCtx* c, const char* type, Value msg, double secs) {
    bubbleForSecsBegin(c, type, msg, secs);
    xyo_yield(c);
}

/// changeMonitorVisibility（data_show/hidevariable, show/hidelist）
void setMonitorVisible(JitCtx* c, const char* id, bool visible) {
    Runtime* rt = c->runtime;
    MonitorRecord& rec = rt->monitorState.getOrCreate(id);
    if (rec.id.empty()) rec.id = id;
    rec.visible = visible;
    rt->monitorState.dirty = true;
    Blocks::StructuralEdit edit(*rt->monitorBlocks);
    if (Block* b = edit.getBlock(id)) b->isMonitored = visible;
}

int32_t promiseNextTickBegin(JitCtx* c) {
    Runtime::WaitEntry w;
    w.thread = c->thread;
    w.nextTick = true;
    w.deadlineMs = c->runtime->currentMSecs + 1.0;
    c->runtime->enqueueWait(w);
    c->runtime->transitionThread(*c->thread, STATUS_PROMISE_WAIT);
    return 1;
}

void promiseNextTick(JitCtx* c) {
    promiseNextTickBegin(c);
    xyo_yield(c);
}

} // namespace

extern "C" {

// ============================================================ 文字列 ====

uint64_t xyo_join(uint64_t a, uint64_t b) {
    XYO_RT_PROF(kStr);
    // Hot string/string path: handle empty/short strings directly and build
    // the default rope cons node without the generic host-effect dispatch
    // layers. Non-string operands retain the full Scratch join semantics.
    auto asString = [](uint64_t bits, SStr*& out) -> bool {
        if ((bits >> 48) == (val::kTagStr >> 48)) {
            out = reinterpret_cast<SStr*>(bits & val::kPtrMask);
            return true;
        }
        if (bits == val::kEmptyStr) {
            out = nullptr;
            return true;
        }
        return false;
    };
    SStr* s1 = nullptr;
    SStr* s2 = nullptr;
    if (asString(a, s1) && asString(b, s2)) {
        if (!s1 || s1->len == 0) return b;
        if (!s2 || s2->len == 0) return a;
        const size_t totalLen = size_t(s1->len) + s2->len;
        if (totalLen < 16)
            return toB(Value::string(sstrConcatStrings(s1, s2)));
        if (stringStorageMode() == StringStorageMode::Rope &&
            totalLen <= UINT32_MAX) {
            auto* s = static_cast<SStr*>(
                Gc::get().alloc(GcType::Str, sizeof(SStr)));
            s->len = static_cast<uint32_t>(totalLen);
            s->hash = 0;
            s->initCaches();
            s->flags = SStr::kConsFlag;
            const uint32_t af = std::atomic_ref<uint32_t>(s1->flags)
                                    .load(std::memory_order_acquire);
            if ((af & (SStr::kNumDeadKnown | SStr::kNumDeadValue)) ==
                (SStr::kNumDeadKnown | SStr::kNumDeadValue))
                s->flags |= SStr::kNumDeadKnown | SStr::kNumDeadValue;
            s->left = s1;
            s->right = s2;
            return toB(Value::string(s));
        }
        return toB(Value::string(sstrConsOrAppend(s1, s2)));
    }
    uint64_t result = 0;
    if (!ir::invokeHostEffect(ir::HostEffectOp::Join, a, b, 0, result))
        return val::kUndefined;
    return result;
}
// JIT uses this for join(dynamic, text shadow). The suffix is guaranteed
// to be a string literal by the code generator. The dynamic value remains
// generic: other types preserve the normal Scratch coercion behavior.
uint64_t xyo_join_suffix(uint64_t a, uint64_t suffix) {
    XYO_RT_PROF(kStr);
    Value lhs = toV(a);
    if (!lhs.isString()) return toB(rt::join(lhs, toV(suffix)));
    SStr* s1 = lhs.asStrPtr();
    SStr* s2 = toV(suffix).asStrPtr();
    if (!s1 || s1->len == 0) return suffix;
    if (!s2 || s2->len == 0) return a;
    if (size_t(s1->len) + s2->len >= 16)
        return toB(Value::string(sstrConsOrAppend(s1, s2)));
    return toB(Value::string(sstrConcatStrings(s1, s2)));
}
#if defined(XYO_STRING_JOIN_SPECIALIZED)
uint64_t xyo_join_strings(uint64_t a, uint64_t b) {
    XYO_RT_PROF(kStr);
    return toB(rt::joinStrings(toV(a), toV(b)));
}
#endif
uint64_t xyo_letterof(uint64_t letter, uint64_t s) {
    XYO_RT_PROF(kStr);
    uint64_t result = 0;
    if (!ir::invokeHostEffect(ir::HostEffectOp::LetterOf, letter, s, 0, result))
        return val::kUndefined;
    return result;
}
// letter of <idx> == <1 文字定数> を、1 文字文字列を作らずに比較する。
// 位置の解釈は rt::letterOf と同一（NaN→0、範囲外は不一致）。
int32_t xyo_letter_eq(uint64_t letter, uint64_t str, int32_t ch) {
    XYO_RT_PROF(kStr);
    const Value l{letter};
    const Value s{str};
    double index = cast::toNumber(l) - 1.0;
    if (std::isnan(index)) index = 0.0;
    SStr* ss = cast::toString(s);
    if (index < 0 || index >= static_cast<double>(ss->len)) return 0;
    return ss->unitAt(static_cast<uint32_t>(index)) ==
                   static_cast<char16_t>(ch)
               ? 1
               : 0;
}
/// 整数 SSA の添字版（toNumber を挟まない）。idx は 1 始まり。
int32_t xyo_letter_eq_i(int32_t idx, uint64_t str, int32_t ch) {
    XYO_RT_PROF(kStr);
    SStr* ss = cast::toString(Value{str});
    const int64_t i = static_cast<int64_t>(idx) - 1;
    if (i < 0 || i >= static_cast<int64_t>(ss->len)) return 0;
    return ss->unitAt(static_cast<uint32_t>(i)) ==
                   static_cast<char16_t>(ch)
               ? 1
               : 0;
}
uint64_t xyo_strlen(uint64_t s) {
    XYO_RT_PROF(kStr);
    uint64_t result = 0;
    if (!ir::invokeHostEffect(ir::HostEffectOp::StringLength, s, 0, 0, result))
        return val::kUndefined;
    return result;
}
uint64_t xyo_strcontains(uint64_t a, uint64_t b) {
    XYO_RT_PROF(kStr);
    uint64_t result = 0;
    if (!ir::invokeHostEffect(ir::HostEffectOp::Contains, a, b, 0, result))
        return val::kUndefined;
    return result;
}

// ============================================================= リスト ====

// Single call target for optional LLVM-inlined list writes. The C++
// SList primitives already report their own writes and do not call this.
void xyo_ir001_list_content_write_begin() {
    ir::beginSourceListContentWrite();
}
void xyo_ir001_list_content_write_end() {
    ir::endSourceListContentWrite();
}

void xyo_list_add_impl(JitCtx* c, Variable* v, uint64_t item);
void xyo_list_add(JitCtx* c, Variable* v, uint64_t item) {
    if (std::getenv("XYO_SND_TRACE"))
        std::fprintf(stderr, "[snd] list_add th=%p var=%p bits=%llx @%.1fms",
                     (void*)(c ? c->thread : nullptr), (void*)v,
                     (unsigned long long)item, sndTraceMs());
    xyo_list_add_impl(c, v, item);
}
void xyo_list_add_impl(JitCtx* c, Variable* v, uint64_t item) {
    XYO_RT_PROF(kList);
    if (SList* l = listOfVar(v)) {
        l->push(toV(item));
        l->monitorDirty = true;
    }
}
void xyo_list_delete(JitCtx* c, Variable* v, uint64_t idx) {
    XYO_RT_PROF(kList);
    if (SList* l = listOfVar(v)) rt::listDelete(l, toV(idx));
}
void xyo_list_deleteall(JitCtx* c, Variable* v) {
    XYO_RT_PROF(kList);
    if (SList* l = listOfVar(v)) {
        rt::listDeleteAll(l);
        l->monitorDirty = true;
    }
}
void xyo_list_insert(JitCtx* c, Variable* v, uint64_t idx, uint64_t item) {
    XYO_RT_PROF(kList);
    if (SList* l = listOfVar(v)) rt::listInsert(l, toV(idx), toV(item));
}
void xyo_list_replace(JitCtx* c, Variable* v, uint64_t idx, uint64_t item) {
    XYO_RT_PROF(kList);
    if (SList* l = listOfVar(v)) rt::listReplace(l, toV(idx), toV(item));
}
// Sample before the real LLVM/helper list read, not inside the after-read
// observer. A zero token is an in-flight/untracked mutation, never proof.
uint64_t xyo_ir001_list_read_epoch() {
    return ir::sourceListContentEpoch();
}

// Global ordering shared by scalar and list read observers. Exact native
// evaluator call order, not a reconstructed Scratch opcode order.
static uint64_t ir001NextReporterReadSequence(Thread& thread) {
    auto& value = thread.nativeSourceReporterReadSequence;
    if (!value || value == std::numeric_limits<uint64_t>::max())
        return 0;
    return value++;
}

// IR-001: retain the already evaluated native scalar reporter result.
// Do NOT call xyo_var_get/emitVarGet or look at mutable Variable::value
// again. An old value may differ from the one currently in the variable.
void xyo_ir001_scalar_read_eval(JitCtx* c, uint64_t reporterPc,
                                const char* variableId,
                                uint64_t resultBits) {
    if (!c || !c->thread || !c->target || !reporterPc ||
        !variableId || !*variableId) return;
    auto& events = c->thread->nativeSourceScalarReads;
    if (!events) events = std::make_unique<ir::SourceScalarReadEvents>();
    const auto* owner = c->target->lookupVariableById(variableId);
    // Never certify a name-fallback/unknown owner as an exact scalar ID.
    if (!owner || owner->type != Variable::kScalarType) {
        events->overflow = true;
        return;
    }
    const uint64_t sequence = ir001NextReporterReadSequence(*c->thread);
    if (!sequence) { events->overflow = true; return; }
    (void)events->record(reporterPc, std::string(variableId),
                        Value{resultBits}, sequence);
}

// IR-001: a purely diagnostic observer run after the ACTUAL list read.
 // It must not call listGet(), listIndex() or a Scratch reporter again:
 // random/last indices, time and list mutation could then diverge.
void xyo_ir001_list_read_eval(
        JitCtx* c, uint64_t reporterPc, const char* listId,
        uint64_t indexBits, uint64_t resultBits,
        uint64_t beforeReadEpoch) {
    if (!c || !c->thread || !c->target || !listId ||
        !*listId || !reporterPc)
        return;
    auto& trace = c->thread->nativeSourceListReads;
    if (!trace) trace = std::make_unique<ir::SourceListReadEvents>();
    // Lookup by ID; no creating a missing list. A borrowed Variable* is
    // NOT persisted in the event or detached snapshot.
    Variable* variable = c->target->lookupVariableById(listId);
    const bool typed = variable &&
        variable->type == Variable::kListType &&
        variable->list != nullptr;
    const uint32_t length = typed ? variable->list->len : 0;
    const uint64_t storageEpoch =
        typed ? variable->list->storageEpoch : 0;
    const uint64_t sequence = ir001NextReporterReadSequence(*c->thread);
    if (!typed || !sequence) { trace->overflow = true; return; }
    (void)trace->record(reporterPc, std::string(listId),
                        Value{indexBits}, Value{resultBits},
                        length, storageEpoch,
                        std::optional<uint64_t>{beforeReadEpoch}, sequence);
}

uint64_t xyo_list_item(JitCtx* c, Variable* v, uint64_t idx) {
    XYO_RT_PROF(kList);
    if (SList* l = listOfVar(v)) return toB(rt::listGet(l, toV(idx)));
    return toB(Value::emptyStr());
}
uint64_t xyo_list_itemnum(JitCtx* c, Variable* v, uint64_t item) {
    XYO_RT_PROF(kList);
    if (SList* l = listOfVar(v))
        return toB(V(rt::listIndexOf(l, toV(item))));
    return toB(V(0.0));
}
uint64_t xyo_list_length(JitCtx* c, Variable* v) {
    XYO_RT_PROF(kList);
    if (SList* l = listOfVar(v)) return toB(V(double(l->len)));
    return toB(V(0.0));
}
uint64_t xyo_list_contains(JitCtx* c, Variable* v, uint64_t item) {
    XYO_RT_PROF(kList);
    if (SList* l = listOfVar(v))
        return toB(V(rt::listContains(l, toV(item))));
    return toB(V(false));
}
uint64_t xyo_list_contents(JitCtx* c, Variable* v) {
    XYO_RT_PROF(kList);
    if (SList* l = listOfVar(v)) return toB(rt::listContents(l));
    return toB(Value::emptyStr());
}
void xyo_var_monitor(JitCtx* c, const char* id, int32_t visible) {
    XYO_RT_PROF(kVar);
    setMonitorVisible(c, id, visible != 0);
}

// ============================================================= pen ========
// compat 経由を避けるため pen ブロックは直接ヘルパ化（実体は
// blocks/pen.cpp の共有コア — セマンティクスはプリミティブと同一）

void xyo_pen_up(JitCtx* c) {
    XYO_RT_PROF(kPen);
    penrt::up(c->target, c->runtime);
}
void xyo_pen_down(JitCtx* c) {
    XYO_RT_PROF(kPen);
    penrt::down(c->target, c->runtime);
}
void xyo_pen_clear(JitCtx* c) {
    XYO_RT_PROF(kPen);
    penrt::clear(c->runtime);
}
void xyo_pen_stamp(JitCtx* c) {
    XYO_RT_PROF(kPen);
    penrt::stamp(c->target, c->runtime);
}
void xyo_pen_setcolor(JitCtx* c, uint64_t color) {
    XYO_RT_PROF(kPen);
    penrt::setColorToColor(c->target, toV(color));
}
/// penSetColorToColorCore の PenState 直接版。生成コードは penState 非
/// null を確認済みなので target 解決を省ける。色確定は往復キャッシュ。
void xyo_pen_setcolor_ps(void* ps, uint64_t color) {
    XYO_RT_PROF(kPen);
    penrt::setColorToColorState(*static_cast<PenState*>(ps), toV(color));
}
void xyo_pen_changeparam(JitCtx* c, uint64_t param, uint64_t v) {
    XYO_RT_PROF(kPen);
    SStr* s = cast::toString(toV(param));
    penrt::colorParam(c->target,
                      s ? s->view() : std::u16string_view{},
                      toV(v), true);
}
void xyo_pen_setparam(JitCtx* c, uint64_t param, uint64_t v) {
    XYO_RT_PROF(kPen);
    SStr* s = cast::toString(toV(param));
    penrt::colorParam(c->target,
                      s ? s->view() : std::u16string_view{},
                      toV(v), false);
}
/// テスト用カウンタ: pen set size の実行回数（ループ不変 setter の
/// ホイストが効いているかを検証する）。
int64_t xyo_pen_size_calls = 0;

void xyo_pen_setsize(JitCtx* c, uint64_t v) {
    ++xyo_pen_size_calls;
    XYO_RT_PROF(kPen);
    penrt::size(c->target, c->runtime, toV(v), false);
}
void xyo_pen_changesize(JitCtx* c, uint64_t v) {
    XYO_RT_PROF(kPen);
    penrt::size(c->target, c->runtime, toV(v), true);
}
/// 生成コードの inline パラメータ更新後の updatePenColor 相当
/// （penState 非 null 前提 — 生成コード側で確認済み）
void xyo_pen_recolor(JitCtx* c) {
    XYO_RT_PROF(kPen);
    penrt::recolor(c->target);
}
/// penState==null 経路（遅延生成込みのフォールバック）
void xyo_pen_paramnum(JitCtx* c, int32_t kind, int32_t change, double v) {
    XYO_RT_PROF(kPen);
    penrt::colorParamNum(c->target, kind, v, change != 0);
}

// ============================================================= motion ====

void xyo_mot_movesteps(JitCtx* c, uint64_t steps) {
    XYO_RT_PROF(kPen);
    moveSteps(cast::toNumber(toV(steps)), c->target);
}
void xyo_mot_gotoxy(JitCtx* c, uint64_t x, uint64_t y) {
    XYO_RT_PROF(kPen);
    c->target->setXY(cast::toNumber(toV(x)), cast::toNumber(toV(y)));
}
// JIT has already evaluated inputs and performed Scratch toNumber conversion.
// Do not re-cast coordinates here: arithmetic with existing +/-Inf or NaN
// positions may itself produce NaN, which Target::setXY must see unchanged.
void xyo_mot_setxy_num(JitCtx* c, double x, double y) {
    XYO_RT_PROF(kBlocks);
    c->target->setXY(x, y);
}
void xyo_mot_goto(JitCtx* c, uint64_t to) {
    XYO_RT_PROF(kPen);
    double tx, ty;
    if (getTargetXY(toV(to), *c->runtime, tx, ty))
        c->target->setXY(tx, ty);
}
void xyo_mot_turnright(JitCtx* c, uint64_t deg) {
    XYO_RT_PROF(kPen);
    c->target->setDirection(c->target->direction + cast::toNumber(toV(deg)));
}
void xyo_mot_turnleft(JitCtx* c, uint64_t deg) {
    XYO_RT_PROF(kPen);
    c->target->setDirection(c->target->direction - cast::toNumber(toV(deg)));
}
void xyo_mot_pointdir(JitCtx* c, uint64_t dir) {
    XYO_RT_PROF(kPen);
    c->target->setDirection(cast::toNumber(toV(dir)));
}
void xyo_mot_pointtowards(JitCtx* c, uint64_t towards) {
    XYO_RT_PROF(kPen);
    Value tw = toV(towards);
    Target* t = c->target;
    Runtime* rt = c->runtime;
    double tx = 0, ty = 0;
    if (tw.isString() && tw.asStrPtr() &&
        tw.asStrPtr()->view() == u"_mouse_") {
        tx = rt->ioDevices.mouse.getScratchX();
        ty = rt->ioDevices.mouse.getScratchY();
    } else if (tw.isString() && tw.asStrPtr() &&
               tw.asStrPtr()->view() == u"_random_") {
        t->setDirection(jsnum::jsRound(Rng::global().nextDouble() * 360) - 180);
        return;
    } else {
        Target* pt = rt->getSpriteTargetByName(u16(tw));
        if (!pt) return;
        tx = pt->x;
        ty = pt->y;
    }
    double dx = tx - t->x, dy = ty - t->y;
    t->setDirection(90.0 - (v8math::atan2(dy, dx) * 180.0 / M_PI));
}

/// glide 内部で使う位置補間ループ（fiber 中断でフレーム毎に再開）
static void glideImpl(JitCtx* c, double secs, double endX, double endY) {
    Target* t = c->target;
    if (secs <= 0) { t->setXY(endX, endY); return; }
    Timer timer([rt = c->runtime] { return rt->currentMSecs; });
    timer.start();
    const double sx = t->x, sy = t->y;
    const double durMs = secs * 1000.0;
    // A glide's starting frame records the destination and yields without
    // moving. An independently scheduled thread in that same frame must
    // still see the original coordinates.
    if (!c->isWarp) {
        c->thread->status = STATUS_YIELD;
        xyo_yield(c);
    }
    for (;;) {
        const double elapsed = timer.timeElapsed();
        if (elapsed >= durMs) { t->setXY(endX, endY); break; }
        const double fraction = elapsed / durMs;
        t->setXY(sx + fraction * (endX - sx),
                 sy + fraction * (endY - sy));
        // Scratch's run-without-screen-refresh procedure keeps executing
        // until the warp watchdog expires; a short glide is a busy wait.
        // An unbounded (+Infinity) glide must remain interruptible so that
        // another script can delete its clone; spinning without yielding
        // would trap the VM even inside a Warp procedure.
        if (!c->isWarp || !std::isfinite(secs) || isStuck(c)) {
            c->thread->status = STATUS_YIELD;
            xyo_yield(c);
        }
    }
}
void xyo_mot_glidexy(JitCtx* c, uint64_t secs, uint64_t x, uint64_t y) {
    XYO_RT_PROF(kBlocks);
    glideImpl(c, cast::toNumber(toV(secs)), cast::toNumber(toV(x)),
              cast::toNumber(toV(y)));
}
void xyo_mot_glideto(JitCtx* c, uint64_t secs, uint64_t to) {
    XYO_RT_PROF(kBlocks);
    double tx, ty;
    if (getTargetXY(toV(to), *c->runtime, tx, ty))
        glideImpl(c, cast::toNumber(toV(secs)), tx, ty);
}
// Fiber-less glide: begin records the start/destination, step moves and
// reports 0 = done, 1 = yield, 2 = warp busy.
void xyo_mot_glidebegin_xy(JitCtx* c, uint64_t secs, uint64_t x, uint64_t y) {
    const double s = cast::toNumber(toV(secs));
    const double ex = cast::toNumber(toV(x));
    const double ey = cast::toNumber(toV(y));
    c->glideActive = 0;
    if (s <= 0) {
        c->target->setXY(ex, ey);
        return;
    }
    // glide は reference (scratch3_motion.glide) と同じく実時計
    // (new Timer() = steady clock) で測る。currentMSecs は headless では
    // 1ms/step 合成されるのでこれより速く進み、glide が実時間より早く
    // 終わってしまう。
    c->glideStartMs = Timer::stdNow();
    c->glideDurationMs = s * 1000.0;
    c->glideInfinite = std::isfinite(s) ? 0 : 1;
    c->glideStartX = c->target->x;
    c->glideStartY = c->target->y;
    c->glideEndX = ex;
    c->glideEndY = ey;
    // Non-warp glide records its destination and yields once without
    // moving (another thread in the same frame sees the old position).
    c->glideFirst = c->isWarp ? 0 : 1;
    c->glideActive = 1;
}

void xyo_mot_glidebegin_to(JitCtx* c, uint64_t secs, uint64_t to) {
    double tx, ty;
    if (getTargetXY(toV(to), *c->runtime, tx, ty))
        xyo_mot_glidebegin_xy(c, secs,
                              toB(V(tx)), toB(V(ty)));
}

int32_t xyo_mot_glidestep(JitCtx* c) {
    if (!c->glideActive) return 0;
    Target* t = c->target;
    if (c->glideFirst) {
        c->glideFirst = 0;
        if (!c->isWarp) {
            c->thread->status = STATUS_YIELD;
            return 1;
        }
    }
    const double elapsed = Timer::stdNow() - c->glideStartMs;
    if (elapsed >= c->glideDurationMs) {
        t->setXY(c->glideEndX, c->glideEndY);
        c->glideActive = 0;
        return 0;
    }
    const double fraction = elapsed / c->glideDurationMs;
    t->setXY(c->glideStartX + fraction * (c->glideEndX - c->glideStartX),
             c->glideStartY + fraction * (c->glideEndY - c->glideStartY));
    if (!c->isWarp || c->glideInfinite || isStuck(c)) {
        c->thread->status = STATUS_YIELD;
        return 1;
    }
    return 2;
}

void xyo_mot_edgebounce(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    bounceOffEdge(c->target, c->runtime);
}
void xyo_mot_setrotstyle(JitCtx* c, uint64_t style) {
    XYO_RT_PROF(kBlocks);
    c->target->setRotationStyle(SStr::toUtf8(u16(toV(style))));
}
void xyo_mot_changex(JitCtx* c, uint64_t dx) {
    XYO_RT_PROF(kBlocks);
    Target* t = c->target;
    t->setXY(t->x + cast::toNumber(toV(dx)), t->y);
}
void xyo_mot_setx(JitCtx* c, uint64_t x) {
    XYO_RT_PROF(kBlocks);
    c->target->setXY(cast::toNumber(toV(x)), c->target->y);
}
void xyo_mot_changey(JitCtx* c, uint64_t dy) {
    XYO_RT_PROF(kBlocks);
    Target* t = c->target;
    t->setXY(t->x, t->y + cast::toNumber(toV(dy)));
}
void xyo_mot_sety(JitCtx* c, uint64_t y) {
    XYO_RT_PROF(kBlocks);
    c->target->setXY(c->target->x, cast::toNumber(toV(y)));
}
uint64_t xyo_mot_getx(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    return toB(V(rt::limitPrecision(c->target->x)));
}
uint64_t xyo_mot_gety(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    return toB(V(rt::limitPrecision(c->target->y)));
}
uint64_t xyo_mot_getdir(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    return toB(V(c->target->direction));
}

// ============================================================== looks ====

void xyo_looks_say(JitCtx* c, uint64_t msg) {
    XYO_RT_PROF(kBlocks);
    updateBubble(c->target, "say", toV(msg));
}
void xyo_looks_think(JitCtx* c, uint64_t msg) {
    XYO_RT_PROF(kBlocks);
    updateBubble(c->target, "think", toV(msg));
}
void xyo_looks_saybegin(JitCtx* c, uint64_t msg, uint64_t secs) {
    XYO_RT_PROF(kBlocks);
    bubbleForSecsBegin(c, "say", toV(msg), cast::toNumber(toV(secs)));
}
void xyo_looks_thinkbegin(JitCtx* c, uint64_t msg, uint64_t secs) {
    XYO_RT_PROF(kBlocks);
    bubbleForSecsBegin(c, "think", toV(msg), cast::toNumber(toV(secs)));
}
void xyo_looks_saysecs(JitCtx* c, uint64_t msg, uint64_t secs) {
    XYO_RT_PROF(kBlocks);
    bubbleForSecs(c, "say", toV(msg), cast::toNumber(toV(secs)));
}
void xyo_looks_thinksecs(JitCtx* c, uint64_t msg, uint64_t secs) {
    XYO_RT_PROF(kBlocks);
    bubbleForSecs(c, "think", toV(msg), cast::toNumber(toV(secs)));
}
void xyo_looks_show(JitCtx* c) { c->target->setVisible(true); }
void xyo_looks_hide(JitCtx* c) { c->target->setVisible(false); }
void xyo_looks_switchcostume(JitCtx* c, uint64_t costume) {
    XYO_RT_PROF(kBlocks);
    setCostumeArg(c->target, toV(costume), false);
}
void xyo_looks_nextcostume(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    setCostumeArg(c->target, V(c->target->currentCostume + 1.0), true);
}
void xyo_looks_switchbackdrop(JitCtx* c, uint64_t backdrop) {
    XYO_RT_PROF(kBlocks);
    if (Target* stage = c->runtime->getTargetForStage())
        setBackdropArg(*c->runtime, stage, toV(backdrop), false);
}
void xyo_looks_nextbackdrop(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    if (Target* stage = c->runtime->getTargetForStage())
        setBackdropArg(*c->runtime, stage,
                       V(stage->currentCostume + 1.0), true);
}
// Fiber-less "switch backdrop and wait": the started threads are kept on
// the heap and polled with the same rules as waitThreads().
void xyo_looks_backdropbegin(JitCtx* c, uint64_t backdrop) {
    XYO_RT_PROF(kBlocks);
    Target* stage = c->runtime->getTargetForStage();
    if (!stage) return;
    std::vector<Thread*> started =
        setBackdropArg(*c->runtime, stage, toV(backdrop), false);
    if (started.empty()) return;
    auto* list = new std::vector<Thread*>(std::move(started));
    c->coroJoinRefs = list;
    c->joinRefs = list;
}

int32_t xyo_looks_backdropstep(JitCtx* c) {
    if (!c->coroJoinRefs) return 0;
    Runtime* rt = c->runtime;
    bool waiting = false, allWaiting = true;
    for (Thread* t : *c->coroJoinRefs) {
        if (rt->containsThread(t)) {
            waiting = true;
            if (!rt->isWaitingThread(t)) allWaiting = false;
        }
    }
    if (!waiting) {
        delete c->coroJoinRefs;
        c->coroJoinRefs = nullptr;
        c->joinRefs = nullptr;
        c->thread->status = STATUS_RUNNING;
        return 0;
    }
    if (!allWaiting && c->isWarp && !waitShouldYield(c)) return 2;
    c->thread->status = allWaiting ? STATUS_YIELD_TICK : STATUS_YIELD;
    return 1;
}

void xyo_looks_switchbackdropwait(JitCtx* c, uint64_t backdrop) {
    XYO_RT_PROF(kBlocks);
    Target* stage = c->runtime->getTargetForStage();
    if (!stage) return;
    std::vector<Thread*> started =
        setBackdropArg(*c->runtime, stage, toV(backdrop), false);
    waitThreads(c, started);
}
void xyo_looks_changeeffect(JitCtx* c, uint64_t change, uint64_t effect) {
    XYO_RT_PROF(kBlocks);
    std::u16string e = u16lower(toV(effect));
    Target* t = c->target;
    std::string e8 = SStr::toUtf8(e);
    if (!t->effects.count(e8)) return;
    double nv = cast::toNumber(toV(change)) + t->effects[e8];
    t->setEffect(e8, clampEffect(e, nv));
}
void xyo_looks_seteffect(JitCtx* c, uint64_t value, uint64_t effect) {
    XYO_RT_PROF(kBlocks);
    std::u16string e = u16lower(toV(effect));
    c->target->setEffect(SStr::toUtf8(e),
                       clampEffect(e, cast::toNumber(toV(value))));
}
void xyo_looks_cleareffects(JitCtx* c) { c->target->clearEffects(); }
void xyo_looks_changesize(JitCtx* c, uint64_t change) {
    XYO_RT_PROF(kBlocks);
    c->target->setSize(c->target->size + cast::toNumber(toV(change)));
}
void xyo_looks_setsize(JitCtx* c, uint64_t size) {
    XYO_RT_PROF(kBlocks);
    c->target->setSize(cast::toNumber(toV(size)));
}
void xyo_looks_frontback(JitCtx* c, uint64_t fb) {
    XYO_RT_PROF(kBlocks);
    Target* t = c->target;
    if (t->isStage) return;
    if (u16(toV(fb)) == u"front") t->goToFront();
    else t->goToBack();
}
void xyo_looks_fwdbacklayers(JitCtx* c, uint64_t n, uint64_t fb) {
    XYO_RT_PROF(kBlocks);
    Target* t = c->target;
    if (t->isStage) return;
    if (u16(toV(fb)) == u"forward")
        t->goForwardLayers(cast::toNumber(toV(n)));
    else
        t->goBackwardLayers(cast::toNumber(toV(n)));
}
uint64_t xyo_looks_size(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    return toB(V(jsnum::jsRound(c->target->size)));
}
uint64_t xyo_looks_costumenumname(JitCtx* c, uint64_t numname) {
    XYO_RT_PROF(kBlocks);
    Target* t = c->target;
    if (u16(toV(numname)) == u"number")
        return toB(V(t->currentCostume + 1.0));
    const Costume* cs = t->getCurrentCostume();
    return cs ? toB(VS(cs->name)) : toB(Value::emptyStr());
}
uint64_t xyo_looks_backdropnumname(JitCtx* c, uint64_t numname) {
    XYO_RT_PROF(kBlocks);
    Target* stage = c->runtime->getTargetForStage();
    if (!stage) return toB(V(0.0));
    if (u16(toV(numname)) == u"number")
        return toB(V(stage->currentCostume + 1.0));
    const Costume* cs = stage->getCurrentCostume();
    return cs ? toB(VS(cs->name)) : toB(Value::emptyStr());
}

// ============================================================ sensing ====

uint64_t xyo_sns_touchingobj(JitCtx* c, uint64_t menu) {
    XYO_RT_PROF(kBlocks);
    return toB(V(c->target->isTouchingObject(u16(toV(menu)))));
}
uint64_t xyo_sns_touchingcolor(JitCtx* c, uint64_t color) {
    XYO_RT_PROF(kBlocks);
    Rgb rgb = cast::toRgbColorList(toV(color));
    uint32_t p = (uint32_t(rgb.r) << 16) | (uint32_t(rgb.g) << 8) | rgb.b;
    return toB(V(c->target->isTouchingColor(p)));
}
uint64_t xyo_sns_coloristouching(JitCtx* c, uint64_t color2, uint64_t color) {
    XYO_RT_PROF(kBlocks);
    Rgb t = cast::toRgbColorList(toV(color2));
    Rgb m = cast::toRgbColorList(toV(color));
    uint32_t tp = (uint32_t(t.r) << 16) | (uint32_t(t.g) << 8) | t.b;
    uint32_t mp = (uint32_t(m.r) << 16) | (uint32_t(m.g) << 8) | m.b;
    return toB(V(c->target->colorIsTouchingColor(tp, mp)));
}
uint64_t xyo_sns_distanceto(JitCtx* c, uint64_t menu) {
    XYO_RT_PROF(kBlocks);
    Target* t = c->target;
    if (t->isStage) return toB(V(10000.0));
    Value m = toV(menu);
    double tx = 0, ty = 0;
    if (m.isString() && m.asStrPtr() && m.asStrPtr()->view() == u"_mouse_") {
        tx = c->runtime->ioDevices.mouse.getScratchX();
        ty = c->runtime->ioDevices.mouse.getScratchY();
    } else {
        Target* other = c->runtime->getSpriteTargetByName(u16(m));
        if (!other) return toB(V(10000.0));
        tx = other->x;
        ty = other->y;
    }
    double dx = t->x - tx, dy = t->y - ty;
    return toB(V(std::sqrt(dx * dx + dy * dy)));
}
uint64_t xyo_sns_mousex(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    return toB(V(c->runtime->ioDevices.mouse.getScratchX()));
}
uint64_t xyo_sns_mousey(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    return toB(V(c->runtime->ioDevices.mouse.getScratchY()));
}
uint64_t xyo_sns_mousedown(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    return toB(V(c->runtime->ioDevices.mouse.getIsDown()));
}
uint64_t xyo_sns_keypressed(JitCtx* c, uint64_t key) {
    XYO_RT_PROF(kBlocks);
    return toB(V(c->runtime->ioDevices.keyboard.getKeyIsDown(toV(key))));
}
void xyo_sns_setdragmode(JitCtx* c, uint64_t mode) {
    XYO_RT_PROF(kBlocks);
    c->target->setDraggable(u16(toV(mode)) == u"draggable");
}
void xyo_sns_resettimer(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    c->runtime->ioDevices.clock.resetProjectTimer();
}
static bool rtLocaltimePortable(const std::time_t* t, std::tm* out) {
#ifdef _WIN32
    return localtime_s(out, t) == 0;
#else
    return localtime_r(t, out) != nullptr;
#endif
}
uint64_t xyo_sns_current(JitCtx* c, uint64_t menu) {
    XYO_RT_PROF(kBlocks);
    std::u16string option = u16lower(toV(menu));
    std::time_t now = rt::wallTimeForCurrent(c->runtime->clockOverrideEnabled);
    std::tm tm{};
    (void)rtLocaltimePortable(&now, &tm);
    if (option == u"year") return toB(V(tm.tm_year + 1900.0));
    if (option == u"month") return toB(V(tm.tm_mon + 1.0));
    if (option == u"date") return toB(V(double(tm.tm_mday)));
    if (option == u"dayofweek") return toB(V(tm.tm_wday + 1.0));
    if (option == u"hour") return toB(V(double(tm.tm_hour)));
    if (option == u"minute") return toB(V(double(tm.tm_min)));
    if (option == u"second") return toB(V(double(tm.tm_sec)));
    return toB(V(0.0));
}
uint64_t xyo_sns_dayssince2000(JitCtx*) {
    XYO_RT_PROF(kBlocks);
    return toB(V(rt::daysSince2000()));
}
// Exact synchronous wall-clock reporter. Returning f64 lets the LLVM
// caller retain the numeric SSA fact instead of re-testing a boxed Value.
// Scratch's millisecond precision and epoch conversion stay in the same
// rt::daysSince2000 function used by the interpreter.
double xyo_sns_dayssince2000_f64(JitCtx*) {
    XYO_RT_PROF(kBlocks);
    return rt::daysSince2000();
}
uint64_t xyo_sns_loudness(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    Runtime* rt = c->runtime;
    if (!rt->audioEngine) return toB(V(-1.0));
    double since =
        rt->loudnessTimer.timeElapsed() - rt->cachedLoudnessTimestamp;
    if (since < rt->currentStepTime) return toB(V(rt->cachedLoudness));
    rt->cachedLoudnessTimestamp = rt->loudnessTimer.timeElapsed();
    rt->cachedLoudness = rt->audioEngine->getLoudness();
    return toB(V(rt->cachedLoudness));
}
uint64_t xyo_sns_loud(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    uint64_t r = xyo_sns_loudness(c);
    return toB(V(cast::toNumber(toV(r)) > 10));
}
uint64_t xyo_sns_answer(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    return toB(VS(c->runtime->answer));
}
static void askBegin(JitCtx* c, uint64_t question) {
    XYO_RT_PROF(kBlocks);
    Runtime* rt = c->runtime;
    Target* t = c->target;
    Runtime::AskEntry e;
    e.question = u16(toV(question));
    e.thread = c->thread;
    e.target = t;
    e.wasVisible = t->visible;
    e.wasStage = t->isStage;
    bool wasEmpty = rt->questionList.empty();
    rt->questionList.push_back(e);
    if (wasEmpty) {
        if (e.wasVisible && !e.wasStage) {
            t->setSay("say", e.question);
            if (rt->onQuestion) {
                static const std::u16string kEmpty;
                rt->onQuestion(&kEmpty);
            }
        } else if (rt->onQuestion) {
            rt->onQuestion(&e.question);
        }
    }
    c->runtime->transitionThread(*c->thread, STATUS_PROMISE_WAIT);
}

void xyo_sns_askbegin(JitCtx* c, uint64_t question) {
    askBegin(c, question);
}

void xyo_sns_askwait(JitCtx* c, uint64_t question) {
    askBegin(c, question);
    xyo_yield(c);
}
uint64_t xyo_sns_of(JitCtx* c, uint64_t obj, uint64_t prop) {
    XYO_RT_PROF(kBlocks);
    Runtime* rt = c->runtime;
    Value objArg = toV(obj);
    Target* attrTarget;
    if (objArg.isString() && objArg.asStrPtr() &&
        objArg.asStrPtr()->view() == u"_stage_") {
        attrTarget = rt->getTargetForStage();
    } else {
        attrTarget = rt->getSpriteTargetByName(u16(objArg));
    }
    if (!attrTarget) return toB(V(0.0));
    std::u16string p = u16(toV(prop));
    if (attrTarget->isStage) {
        if (p == u"background #" || p == u"backdrop #")
            return toB(V(attrTarget->currentCostume + 1.0));
        if (p == u"backdrop name") {
            const Costume* cs = attrTarget->getCurrentCostume();
            return cs ? toB(VS(cs->name)) : toB(Value::emptyStr());
        }
        if (p == u"volume") return toB(V(attrTarget->volume));
    } else {
        if (p == u"x position") return toB(V(attrTarget->x));
        if (p == u"y position") return toB(V(attrTarget->y));
        if (p == u"direction") return toB(V(attrTarget->direction));
        if (p == u"costume #") return toB(V(attrTarget->currentCostume + 1.0));
        if (p == u"costume name") {
            const Costume* cs = attrTarget->getCurrentCostume();
            return cs ? toB(VS(cs->name)) : toB(Value::emptyStr());
        }
        if (p == u"size") return toB(V(attrTarget->size));
        if (p == u"volume") return toB(V(attrTarget->volume));
    }
    Variable* var = attrTarget->lookupVariableByNameAndType(
        p, Variable::kScalarType, true);
    if (var) return toB(var->value);
    return toB(V(0.0));
}
uint64_t xyo_sns_username(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    return toB(VS(c->runtime->ioDevices.userData.getUsername()));
}
uint64_t xyo_sns_online(JitCtx*) {
    XYO_RT_PROF(kBlocks);
    return toB(V(true));
}

// ============================================================ control ====

uint64_t xyo_ctl_getcounter(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    return toB(V(c->runtime->controlCounter));
}
void xyo_ctl_incrcounter(JitCtx* c) { c->runtime->controlCounter++; }
void xyo_ctl_clearcounter(JitCtx* c) { c->runtime->controlCounter = 0; }

void xyo_ctl_createclone(JitCtx* c, uint64_t opt) {
    XYO_RT_PROF(kBlocks);
    std::u16string o = u16(toV(opt));
    Target* cloneTarget;
    if (o == u"_myself_") {
        cloneTarget = c->target;
    } else {
        cloneTarget = c->runtime->getSpriteTargetByName(o);
    }
    if (!cloneTarget) return;
    createCloneForTarget(cloneTarget, c->runtime);
}
// Fiber-less "delete this clone": returns 1 when the thread ended, 0 when
// the target is the original sprite (the script continues, matching the
// legacy helper's early return).
int32_t xyo_ctl_deleteclone_begin(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    Target* t = c->target;
    if (t->isOriginal) return 0;
    c->runtime->disposeTarget(t);
    c->runtime->stopForTarget(t, nullptr);
    c->stopped = 1;
    c->runtime->transitionThread(*c->thread, STATUS_DONE);
    return 1;
}

void xyo_ctl_deleteclone(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    Target* t = c->target;
    if (t->isOriginal) return;
    c->runtime->disposeTarget(t);
    c->runtime->stopForTarget(t, nullptr);
    // このスレッドは削除済み — 二度と resume されないよう永久中断
    c->stopped = 1;
    c->runtime->transitionThread(*c->thread, STATUS_DONE);
    for (;;) xyo_yield(c);
}

// ============================================================== sound ====

void xyo_snd_play(JitCtx* c, uint64_t menu) {
    XYO_RT_PROF(kBlocks);
    Target* t = c->target;
    if (!t->sprite || !t->sprite->soundBank) return;
    int idx = getSoundIndex(toV(menu), t);
    if (idx >= 0)
        startSoundPlayback(t, t->sprite->sounds[idx].soundId, nullptr);
}
int32_t xyo_snd_playbegin(JitCtx* c, uint64_t menu) {
    XYO_RT_PROF(kBlocks);
    Target* t = c->target;
    if (!t->sprite || !t->sprite->soundBank) return 0;
    int idx = getSoundIndex(toV(menu), t);
    if (idx >= 0) {
        c->runtime->transitionThread(*c->thread, STATUS_PROMISE_WAIT);
        startSoundPlayback(t, t->sprite->sounds[idx].soundId, c->thread);
        return 1;
    }
    // scratch-vm: play-until-done with an unresolvable sound does not wait.
    return 0;
}
static bool sndTrace() {
    static const bool on = std::getenv("XYO_SND_TRACE") != nullptr;
    return on;
}
void xyo_snd_playwait(JitCtx* c, uint64_t menu) {
    XYO_RT_PROF(kBlocks);
    Target* t = c->target;
    if (!t->sprite || !t->sprite->soundBank) return;
    int idx = getSoundIndex(toV(menu), t);
    if (idx >= 0) {
        if (sndTrace())
            std::fprintf(stderr, "[snd] playwait start th=%p fiber=%p status=%d @%.1fms",
                         (void*)c->thread, (void*)c->fiber, c->thread ? c->thread->status : -1, sndTraceMs());
        c->runtime->transitionThread(*c->thread, STATUS_PROMISE_WAIT);
        startSoundPlayback(t, t->sprite->sounds[idx].soundId, c->thread);
        xyo_yield(c);
        if (sndTrace())
            std::fprintf(stderr, "[snd] playwait resumed th=%p status=%d @%.1fms",
                         (void*)c->thread, c->thread ? c->thread->status : -1, sndTraceMs());
    }
}
void xyo_snd_stopall(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    for (Target* t : c->runtime->targets) {
        if (t->sprite && t->sprite->soundBank)
            t->sprite->soundBank->stopAllSounds(t);
    }
}

static void sndEffectImpl(JitCtx* c, uint64_t value, uint64_t effect,
                        bool change) {
    std::u16string e = u16lower(toV(effect));
    std::string e8 = SStr::toUtf8(e);
    double val = cast::toNumber(toV(value));
    Target* t = c->target;
    if (e8 != "pitch" && e8 != "pan") return;
    if (!t->soundEffects.count(e8)) {
        t->soundEffects["pitch"] = 0;
        t->soundEffects["pan"] = 0;
    }
    if (change) t->soundEffects[e8] += val;
    else t->soundEffects[e8] = val;
    Runtime* rt = c->runtime;
    double lo, hi;
    if (e8 == "pitch") { lo = rt->miscLimits ? -360 : -1000;
                         hi = rt->miscLimits ? 360 : 1000; }
    else { lo = -100; hi = 100; }
    t->soundEffects[e8] = std::min(std::max(t->soundEffects[e8], lo), hi);
    if (rt->miscLimits) promiseNextTick(c);
    else rt->redrawRequested = true;
}
static int32_t sndEffectBegin(JitCtx* c, uint64_t value, uint64_t effect,
                               bool change) {
    std::u16string e = u16lower(toV(effect));
    std::string e8 = SStr::toUtf8(e);
    double val = cast::toNumber(toV(value));
    Target* t = c->target;
    if (e8 != "pitch" && e8 != "pan") return 0;
    if (!t->soundEffects.count(e8)) {
        t->soundEffects["pitch"] = 0;
        t->soundEffects["pan"] = 0;
    }
    if (change) t->soundEffects[e8] += val;
    else t->soundEffects[e8] = val;
    Runtime* rt = c->runtime;
    double lo, hi;
    if (e8 == "pitch") { lo = rt->miscLimits ? -360 : -1000;
                         hi = rt->miscLimits ? 360 : 1000; }
    else { lo = -100; hi = 100; }
    t->soundEffects[e8] = std::min(std::max(t->soundEffects[e8], lo), hi);
    if (rt->miscLimits) return promiseNextTickBegin(c);
    rt->redrawRequested = true;
    return 0;
}

static int32_t sndVolumeBegin(JitCtx* c, uint64_t vol, bool change) {
    double volume = cast::toNumber(toV(vol));
    if (change) volume += c->target->volume;
    volume = std::min(std::max(volume, 0.0), 100.0);
    c->target->volume = volume;
    Runtime* rt = c->runtime;
    if (rt->miscLimits) return promiseNextTickBegin(c);
    rt->redrawRequested = true;
    return 0;
}

int32_t xyo_snd_seteffect_begin(JitCtx* c, uint64_t value, uint64_t effect) {
    return sndEffectBegin(c, value, effect, false);
}
int32_t xyo_snd_changeeffect_begin(JitCtx* c, uint64_t value, uint64_t effect) {
    return sndEffectBegin(c, value, effect, true);
}
int32_t xyo_snd_setvolume_begin(JitCtx* c, uint64_t vol) {
    return sndVolumeBegin(c, vol, false);
}
int32_t xyo_snd_changevolume_begin(JitCtx* c, uint64_t vol) {
    return sndVolumeBegin(c, vol, true);
}

void xyo_snd_seteffect(JitCtx* c, uint64_t value, uint64_t effect) {
    XYO_RT_PROF(kBlocks);
    sndEffectImpl(c, value, effect, false);
}
void xyo_snd_changeeffect(JitCtx* c, uint64_t value, uint64_t effect) {
    XYO_RT_PROF(kBlocks);
    sndEffectImpl(c, value, effect, true);
}
void xyo_snd_cleareffects(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    Target* t = c->target;
    t->soundEffects["pitch"] = 0;
    t->soundEffects["pan"] = 0;
}

static void sndVolumeImpl(JitCtx* c, uint64_t vol, bool change) {
    double volume = cast::toNumber(toV(vol));
    if (change) volume += c->target->volume;
    volume = std::min(std::max(volume, 0.0), 100.0);
    c->target->volume = volume;
    Runtime* rt = c->runtime;
    if (rt->miscLimits) promiseNextTick(c);
    else rt->redrawRequested = true;
}
void xyo_snd_setvolume(JitCtx* c, uint64_t vol) {
    XYO_RT_PROF(kBlocks);
    sndVolumeImpl(c, vol, false);
}
void xyo_snd_changevolume(JitCtx* c, uint64_t vol) {
    XYO_RT_PROF(kBlocks);
    sndVolumeImpl(c, vol, true);
}
uint64_t xyo_snd_getvolume(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    return toB(V(c->target->volume));
}

// ============================================================== music ====

int32_t xyo_music_playnote_begin(JitCtx* c, uint64_t note, uint64_t beats) {
    XYO_RT_PROF(kBlocks);
    return musicPlayNoteBegin(*c->runtime, *c->target, c->thread,
                              cast::toNumber(toV(note)),
                              cast::toNumber(toV(beats))) ? 1 : 0;
}
int32_t xyo_music_playdrum_begin(JitCtx* c, uint64_t drum, uint64_t beats) {
    XYO_RT_PROF(kBlocks);
    return musicPlayDrumBegin(*c->runtime, *c->target, c->thread,
                              cast::toNumber(toV(drum)),
                              cast::toNumber(toV(beats)), false) ? 1 : 0;
}
int32_t xyo_music_mididrum_begin(JitCtx* c, uint64_t drum, uint64_t beats) {
    XYO_RT_PROF(kBlocks);
    return musicPlayDrumBegin(*c->runtime, *c->target, c->thread,
                              cast::toNumber(toV(drum)),
                              cast::toNumber(toV(beats)), true) ? 1 : 0;
}
int32_t xyo_music_rest_begin(JitCtx* c, uint64_t beats) {
    XYO_RT_PROF(kBlocks);
    return musicRestBegin(*c->runtime, c->thread,
                          cast::toNumber(toV(beats))) ? 1 : 0;
}

void xyo_music_playnote(JitCtx* c, uint64_t note, uint64_t beats) {
    if (xyo_music_playnote_begin(c, note, beats)) xyo_yield(c);
}
void xyo_music_playdrum(JitCtx* c, uint64_t drum, uint64_t beats) {
    if (xyo_music_playdrum_begin(c, drum, beats)) xyo_yield(c);
}
void xyo_music_mididrum(JitCtx* c, uint64_t drum, uint64_t beats) {
    if (xyo_music_mididrum_begin(c, drum, beats)) xyo_yield(c);
}
void xyo_music_rest(JitCtx* c, uint64_t beats) {
    if (xyo_music_rest_begin(c, beats)) xyo_yield(c);
}

void xyo_music_setinstrument(JitCtx* c, uint64_t instrument) {
    XYO_RT_PROF(kBlocks);
    musicSetInstrument(*c->target, cast::toNumber(toV(instrument)));
}
void xyo_music_midiinstrument(JitCtx* c, uint64_t instrument) {
    XYO_RT_PROF(kBlocks);
    musicMidiSetInstrument(*c->target, cast::toNumber(toV(instrument)));
}
void xyo_music_settempo(JitCtx* c, uint64_t tempo) {
    XYO_RT_PROF(kBlocks);
    musicSetTempo(*c->runtime, cast::toNumber(toV(tempo)));
}
void xyo_music_changetempo(JitCtx* c, uint64_t tempo) {
    XYO_RT_PROF(kBlocks);
    musicChangeTempo(*c->runtime, cast::toNumber(toV(tempo)));
}
uint64_t xyo_music_gettempo(JitCtx* c) {
    XYO_RT_PROF(kBlocks);
    return toB(V(musicGetTempo(*c->runtime)));
}

} // extern "C"
