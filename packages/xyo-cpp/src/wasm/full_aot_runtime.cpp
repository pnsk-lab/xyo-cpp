#include "full_aot.hpp"
#include "hot_jit.hpp"
#include "host_bridge.hpp"
#include "../engine/thread.hpp"
#include "../engine/runtime.hpp"
#include "../engine/sequencer.hpp"
#include "../engine/block_utility.hpp"
#include "../blocks/pen_api.hpp"
#include "../blocks/music_api.hpp"
#include "../jit/jit.hpp"
#include "../model/target.hpp"
#include "../core/cast.hpp"
#include "../core/jsnum.hpp"
#include "../core/sstr.hpp"
#include "../rt/runtime_helpers.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

#if defined(__EMSCRIPTEN__) && defined(XYO_JIT)
extern "C" {
#define F0(n) void n(xyo::JitCtx*);
#define F1(n) void n(xyo::JitCtx*, uint64_t);
#define F2(n) void n(xyo::JitCtx*, uint64_t, uint64_t);
#define F3(n) void n(xyo::JitCtx*, uint64_t, uint64_t, uint64_t);
#define R0(n) uint64_t n(xyo::JitCtx*);
#define R1(n) uint64_t n(xyo::JitCtx*, uint64_t);
#define R2(n) uint64_t n(xyo::JitCtx*, uint64_t, uint64_t);
F1(xyo_mot_movesteps) F1(xyo_mot_setx) F1(xyo_mot_sety)
F1(xyo_mot_changex) F1(xyo_mot_changey) F1(xyo_mot_turnright) F1(xyo_mot_turnleft)
F1(xyo_mot_pointdir) F1(xyo_mot_goto) F1(xyo_mot_pointtowards)
F0(xyo_mot_edgebounce) F1(xyo_mot_setrotstyle)
F1(xyo_looks_say) F1(xyo_looks_think) F0(xyo_looks_show) F0(xyo_looks_hide)
F1(xyo_looks_switchcostume) F0(xyo_looks_nextcostume)
F1(xyo_looks_switchbackdrop) F0(xyo_looks_nextbackdrop)
F2(xyo_looks_changeeffect) F2(xyo_looks_seteffect) F0(xyo_looks_cleareffects)
F1(xyo_looks_changesize) F1(xyo_looks_setsize)
F1(xyo_looks_frontback) F2(xyo_looks_fwdbacklayers)
F0(xyo_pen_up) F0(xyo_pen_down) F0(xyo_pen_clear) F0(xyo_pen_stamp)
F1(xyo_pen_setcolor) F1(xyo_pen_setsize) F1(xyo_pen_changesize)
F2(xyo_pen_setparam) F2(xyo_pen_changeparam)
F0(xyo_sns_resettimer) F1(xyo_sns_setdragmode)
F1(xyo_snd_play) F0(xyo_snd_stopall)
int32_t xyo_snd_playbegin(xyo::JitCtx*, uint64_t);
F1(xyo_snd_setvolume) F1(xyo_snd_changevolume)
F2(xyo_snd_seteffect) F2(xyo_snd_changeeffect) F0(xyo_snd_cleareffects)
F1(xyo_sns_askbegin) F1(xyo_ctl_createclone) F0(xyo_stop_all_begin)
F0(xyo_stop_script_begin) F0(xyo_stop_others) F0(xyo_ctl_incrcounter) F0(xyo_ctl_clearcounter)
R0(xyo_mot_getx) R0(xyo_mot_gety) R0(xyo_mot_getdir) R0(xyo_looks_size)
R1(xyo_looks_costumenumname) R1(xyo_looks_backdropnumname)
R0(xyo_sns_mousex) R0(xyo_sns_mousey) R0(xyo_sns_mousedown)
R1(xyo_sns_keypressed) R0(xyo_sns_answer) R0(xyo_sns_username)
R0(xyo_sns_loudness) R0(xyo_sns_dayssince2000) R1(xyo_sns_current)
R1(xyo_sns_touchingobj) R1(xyo_sns_touchingcolor) R2(xyo_sns_coloristouching)
R1(xyo_sns_distanceto) R2(xyo_sns_of) R0(xyo_snd_getvolume) R0(xyo_ctl_getcounter)
R2(xyo_random)
double xyo_mathop(xyo::JitCtx*, int32_t, double);
double xyo_timer(xyo::JitCtx*);
void xyo_wait_begin(xyo::JitCtx*, double);
int32_t xyo_wait_poll(xyo::JitCtx*);
void xyo_mot_setxy_num(xyo::JitCtx*, double, double);
void xyo_mot_glidebegin_xy(xyo::JitCtx*, uint64_t, uint64_t, uint64_t);
void xyo_mot_glidebegin_to(xyo::JitCtx*, uint64_t, uint64_t);
int32_t xyo_snd_seteffect_begin(xyo::JitCtx*, uint64_t, uint64_t);
int32_t xyo_snd_changeeffect_begin(xyo::JitCtx*, uint64_t, uint64_t);
int32_t xyo_snd_setvolume_begin(xyo::JitCtx*, uint64_t);
int32_t xyo_snd_changevolume_begin(xyo::JitCtx*, uint64_t);
int32_t xyo_mot_glidestep(xyo::JitCtx*);
void xyo_looks_backdropbegin(xyo::JitCtx*,uint64_t);
int32_t xyo_looks_backdropstep(xyo::JitCtx*);
void xyo_looks_saybegin(xyo::JitCtx*, uint64_t, uint64_t);
void xyo_looks_thinkbegin(xyo::JitCtx*, uint64_t, uint64_t);
int32_t xyo_ctl_deleteclone_begin(xyo::JitCtx*);
void xyo_var_monitor(xyo::JitCtx*, const char*, int32_t);
uint64_t xyo_var_get(xyo::JitCtx*, const char*, const char16_t*);
void xyo_var_set(xyo::JitCtx*, const char*, const char16_t*, uint64_t);
void xyo_var_change(xyo::JitCtx*, const char*, const char16_t*, uint64_t);
void xyo_list_add(xyo::JitCtx*, xyo::Variable*, uint64_t);
void xyo_list_delete(xyo::JitCtx*, xyo::Variable*, uint64_t);
void xyo_list_deleteall(xyo::JitCtx*, xyo::Variable*);
void xyo_list_insert(xyo::JitCtx*, xyo::Variable*, uint64_t, uint64_t);
void xyo_list_replace(xyo::JitCtx*, xyo::Variable*, uint64_t, uint64_t);
uint64_t xyo_list_item(xyo::JitCtx*, xyo::Variable*, uint64_t);
uint64_t xyo_list_itemnum(xyo::JitCtx*, xyo::Variable*, uint64_t);
uint64_t xyo_list_length(xyo::JitCtx*, xyo::Variable*);
uint64_t xyo_list_contains(xyo::JitCtx*, xyo::Variable*, uint64_t);
uint64_t xyo_list_contents(xyo::JitCtx*, xyo::Variable*);
#undef F0
#undef F1
#undef F2
#undef F3
#undef R0
#undef R1
#undef R2
}
#endif

namespace xyo::wasm {
namespace {
[[noreturn]] void fail(const char* message) {
    std::fprintf(stderr, "xyo-full-aot: %s (interpreter fallback forbidden)\n", message);
    std::abort();
}
bool integer(const JsonValue& v, double max) {
    return v.isNumber() && std::isfinite(v.asNumber()) && v.asNumber() >= 0 &&
        v.asNumber() <= max && std::trunc(v.asNumber()) == v.asNumber();
}
std::u16string utf16(const JsonValue& j) {
    if (!j.isArray()) fail("invalid UTF16 metadata");
    std::u16string s;
    for (const auto& u : j.asArray()) {
        if (!integer(u, 65535)) fail("invalid UTF16 unit");
        s += char16_t(u.asNumber());
    }
    return s;
}
}
bool fullAotActive() {
    // XYO_WEB_AOT はプロセス起動時に決まり実行中は変わらない。execute() の
    // ブロック毎ディスパッチから呼ばれるため getenv を毎回走らせないよう
    // 初回だけ読む（magic static でスレッドセーフ初期化）。
    static const bool active = [] {
        const char* path = std::getenv("XYO_WEB_AOT");
        return path && *path;
    }();
    return active;
}
#if defined(__EMSCRIPTEN__) && defined(XYO_JIT)
namespace {
struct VariableBinding { std::string id; std::u16string name; bool list; };
struct CallFrame { uint32_t resume, result, entry, controlDepth; int32_t warp; };
struct FullState {
    std::shared_ptr<HotCode> code;
    std::vector<VariableBinding> variables;
    std::vector<CallFrame> callers;
    JitCtx context{};
    size_t words = 0;
    bool done = false;
    bool forceYield = false;
    uint32_t currentEntry = 0;
    ~FullState() { delete context.coroJoinRefs; }
};
thread_local FullState* current = nullptr;
uint64_t reg(const JsonValue& index, const FullState& state) {
    if (!integer(index, double(state.words - 1))) fail("invalid register index");
    return state.context.thread->wasmSlotBits[size_t(index.asNumber())];
}
uint64_t parseBits(const std::string& text) {
    if (text.empty() || text.size() > 16) fail("invalid constant bits");
    uint64_t result = 0;
    for (char c : text) {
        const int digit = c >= '0' && c <= '9' ? c-'0' : c >= 'a' && c <= 'f' ? c-'a'+10 : -1;
        if (digit < 0) fail("invalid constant bits");
        result = (result << 4) | uint64_t(digit);
    }
    return result;
}
}
std::shared_ptr<HotCode> restoreFullAot(const JsonValue& record) {
    if (record.get("format").asString() != "full-aot-v1" ||
        !integer(record.get("registers"), std::numeric_limits<uint32_t>::max()/8) ||
        record.get("registers").asNumber() < 1 || !integer(record.get("entry"), UINT32_MAX) ||
        !record.get("variables").isArray() || !record.get("literals").isArray() ||
        !record.get("calls").isArray() || !record.get("module").isString()) return {};
    const auto& text = record.get("module").asString();
    if (text.empty() || text.size() % 2 || text.size()/2 > INT32_MAX) return {};
    std::vector<uint8_t> bytes;
    bytes.reserve(text.size()/2);
    for (size_t i=0; i<text.size(); i+=2) {
        uint8_t v = 0;
        for (int k=0;k<2;++k) {
            char c = text[i+k];
            int d = c>='0'&&c<='9'? c-'0':c>='a'&&c<='f'?c-'a'+10:-1;
            if (d < 0) return {};
            v = uint8_t(v*16+d);
        }
        bytes.push_back(v);
    }
    int handle = instantiate(bytes.data(), int(bytes.size()));
    if (handle < 0) return {};
    auto code = std::make_shared<HotCode>(handle, std::vector<std::string>{});
    code->fullAot = true;
    code->fullRecord = record;
    return code;
}
static void driveFullAot(Thread& thread, Runtime& runtime, bool hatOnly) {
    const auto* compiled = static_cast<const CompiledScript*>(thread.compiled);
    if (!compiled || !compiled->wasm || !compiled->wasm->fullAot) fail("missing compiled script");
    auto state = std::static_pointer_cast<FullState>(thread.fullAotState);
    if (!state) {
        state = std::make_shared<FullState>();
        state->code = compiled->wasm;
        const auto& record = state->code->fullRecord;
        state->words = size_t(record.get("registers").asNumber());
        // +4 words: the helper mailbox [helper][binding][a][b][d]/[result]
        // lives immediately after the register file, still inside this
        // vector, so the guest can reach it from the same ctx pointer and
        // the GC traces it like any other register word.
        thread.wasmSlotBits.assign(state->words+4, Value::undefined().bits);
        // The guest module addresses registers through wasmSlotBits.data()
        // for the entire activation, so that base must be stable: caller
        // frames go to wasmSlotStack instead of growing this vector.
        thread.wasmSlotStack.clear();
        thread.wasmSlotBits[0] = uint64_t(record.get("entry").asNumber());
        state->currentEntry = uint32_t(record.get("entry").asNumber());
        for (const auto& v : record.get("variables").asArray()) {
            if (!v.get("id").isString() || !v.get("list").isBool()) fail("invalid variable binding");
            state->variables.push_back({v.get("id").asString(), utf16(v.get("name")),v.get("list").asBool()});
        }
        // Intern every literal once per activation: hot loops evaluate the
        // same constants many times, and creating a fresh SStr per hit is
        // pure GC churn (Chirpy Reverie / Tetris AI profiling).
        thread.fullAotLiterals.clear();
        for (const auto& v : record.get("literals").asArray()) {
            if (v.get("bits").isString())
                thread.fullAotLiterals.push_back(parseBits(v.get("bits").asString()));
            else if (v.get("text").isArray())
                thread.fullAotLiterals.push_back(
                    Value::string(SStr::create(utf16(v.get("text")))).bits);
            else fail("invalid literal");
        }
        state->context.thread = &thread;
        state->context.target = thread.target;
        state->context.runtime = &runtime;
        state->context.sequencer = runtime.sequencer.get();
        state->context.fiber = nullptr;
        thread.fullAotState = state;
    }
    // Keep a strong local reference across stopAll()/deleteclone, which may
    // release the owning Thread's continuation while a host call is active.
    struct Scope { FullState* previous; Scope(FullState* s):previous(current){current=s;} ~Scope(){current=previous;} } scope(state.get());
    auto started = std::chrono::steady_clock::now();
    for (;;) {
        if (thread.isKilled || thread.status == STATUS_DONE || state->done) {
            thread.status = STATUS_DONE;
            thread.stack.clear();
            return;
        }
        if (thread.status == STATUS_PROMISE_WAIT) return;
        auto& registers = thread.wasmSlotBits;
        if (registers.size() < state->words) fail("lost activation registers");
        thread.fullAotExecuting = true;
        int status = invoke(state->code->handle, int(reinterpret_cast<uintptr_t>(registers.data())));
        thread.fullAotExecuting = false;
        if (status < 0 || status > 3) fail("compiled module trapped or returned invalid status");
        if (status == 3 && hatOnly) return;
        if (thread.isKilled || thread.status == STATUS_DONE || state->done || status == 2) {
            thread.status = STATUS_DONE;
            thread.stack.clear();
            return;
        }
        if (thread.status == STATUS_PROMISE_WAIT) return;
        if (status == 1 || state->forceYield) {
            state->forceYield = false;
            if (thread.status != STATUS_YIELD_TICK) thread.status = STATUS_RUNNING;
            return;
        }
        if (!runtime.dangerMode &&
            std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count() >= runtime.warpTimeMs) {
            thread.status = STATUS_RUNNING;
            return;
        }
    }
}
void resumeFullAot(Thread& thread, Runtime& runtime) { driveFullAot(thread, runtime, false); }
void prepareFullAotHat(Thread& thread, Runtime& runtime) {
    driveFullAot(thread, runtime, true);
    if (thread.status == STATUS_DONE) runtime.sequencer->retireThread(thread);
}
#else
std::shared_ptr<HotCode> restoreFullAot(const JsonValue&) { return {}; }
void resumeFullAot(Thread&, Runtime&) { fail("full Web AOT requires Wasm backend"); }
void prepareFullAotHat(Thread&, Runtime&) { fail("full Web AOT requires Wasm backend"); }
#endif
} // namespace xyo::wasm

// Mailbox ABI (full-aot-v2): the guest writes [helper:i32][binding:i32] at
// mailbox+0/+4 and three i64 args at +8/+16/+24, then calls g(ctx, mailbox)
// with i32-only operands. The result i64 is written back to mailbox+0. This
// avoids the JS wasm-call boundary boxing four i64 <-> BigInt per helper
// call, which dominates helper-per-op execution cost.
extern "C" int32_t xyo_full_aot_g(int32_t context, int32_t mailbox) {
#if defined(__EMSCRIPTEN__) && defined(XYO_JIT)
    using namespace xyo;
    using namespace xyo::wasm;
    FullState* s = current;
    if (!s || !s->context.thread) fail("invalid helper context");
    Thread& t = *s->context.thread;
    const uint64_t* regs = t.wasmSlotBits.data();
    if (context != int32_t(reinterpret_cast<uintptr_t>(regs)) ||
        mailbox != context + int32_t(s->words*8))
        fail("invalid helper context");
    char* mb = reinterpret_cast<char*>(mailbox);
    const int32_t helper = *reinterpret_cast<const int32_t*>(mb);
    const int32_t binding = *reinterpret_cast<const int32_t*>(mb+4);
    const uint64_t* argp = reinterpret_cast<const uint64_t*>(mb+8);
    const uint64_t a = argp[0], b = argp[1], d = argp[2];
    JitCtx* c = &s->context;
    const auto R = [&](uint64_t v) -> int32_t {
        *reinterpret_cast<uint64_t*>(mb) = v;
        return 0;
    };
    const auto number = [](uint64_t v) {return cast::toNumber(Value{v});};
    const auto boxed = [](double v) {return Value::numCanonical(v).bits;};
    const auto boolean = [](bool v) {return Value::boolean(v).bits;};
    const auto var = [&]() -> Variable* {
        if (binding < 0 || size_t(binding) >= s->variables.size())
            fail("invalid variable slot");
        const auto& v = s->variables[size_t(binding)];
        return v.list ? c->target->lookupOrCreateList(v.id,v.name) : c->target->lookupOrCreateVariable(v.id,v.name);
    };
    using H = FullHelper;
    switch (H(helper)) {
    case H::Constant: {
        if (binding < 0 || size_t(binding) >= c->thread->fullAotLiterals.size())
            fail("invalid literal");
        return R(c->thread->fullAotLiterals[size_t(binding)]);
    }
    case H::Variable: return R(var()->value.bits);
    case H::SetVariable: { auto* v=var(); v->value=Value{a}; c->runtime->notifyWaitVariableWrite(*v); break; }
    case H::ChangeVariable: { auto* v=var(); v->value=Value{boxed(number(v->value.bits)+number(a))}; c->runtime->notifyWaitVariableWrite(*v); break; }
    case H::Add:return R(boxed(number(a)+number(b)));
    case H::Subtract:return R(boxed(number(a)-number(b)));
    case H::Multiply:return R(boxed(number(a)*number(b)));
    case H::Divide:return R(boxed(number(a)/number(b)));
    case H::Modulo:return R(boxed(rt::mod(number(a),number(b))));
    case H::Round:return R(boxed(jsnum::jsRound(number(a))));
    case H::Math:{
        const auto& literal=s->code->fullRecord.get("literals").at(size_t(binding));
        const auto name=utf16(literal.get("text"));
        const char16_t* names[]={u"abs",u"floor",u"ceiling",u"sqrt",u"sin",u"cos",u"tan",u"asin",u"acos",u"atan",u"ln",u"log",u"e ^",u"10 ^"};
        for(int i=0;i<14;++i)if(name==names[i])return R(boxed(xyo_mathop(c,i,number(a))));
        return R(boxed(0));
    }
    case H::Less:return R(boolean(rt::compareLessThan(Value{a},Value{b})));
    case H::Greater:return R(boolean(rt::compareGreaterThan(Value{a},Value{b})));
    case H::Equal:return R(boolean(rt::compareEqual(Value{a},Value{b})));
    case H::And:return R(boolean(cast::toBoolean(Value{a})&&cast::toBoolean(Value{b})));
    case H::Or:return R(boolean(cast::toBoolean(Value{a})||cast::toBoolean(Value{b})));
    case H::Not:return R(boolean(!cast::toBoolean(Value{a})));
    case H::Random:return R(xyo_random(c,a,b));
    case H::Join:return R(rt::join(Value{a},Value{b}).bits);
    case H::Letter:return R(rt::letterOf(Value{a},Value{b}).bits);
    case H::Length:return R(boxed(rt::strLength(Value{a})));
    case H::Contains:return R(boolean(rt::strContains(Value{a},Value{b})));
    case H::ListAdd:xyo_list_add(c,var(),a);break;
    case H::ListDelete:xyo_list_delete(c,var(),a);break;
    case H::ListClear:xyo_list_deleteall(c,var());break;
    case H::ListInsert:xyo_list_insert(c,var(),a,b);break;
    case H::ListReplace:xyo_list_replace(c,var(),a,b);break;
    case H::ListItem:return R(xyo_list_item(c,var(),a));
    case H::ListIndex:return R(xyo_list_itemnum(c,var(),a));
    case H::ListLength:return R(xyo_list_length(c,var()));
    case H::ListContains:return R(xyo_list_contains(c,var(),a));
    case H::ListContents:return R(xyo_list_contents(c,var()));
    case H::Monitor: {var(); xyo_var_monitor(c,s->variables[size_t(binding)].id.c_str(),cast::toBoolean(Value{a}));break;}
#define E0(k,f) case H::k:f(c);break;
#define E1(k,f) case H::k:f(c,a);break;
#define E2(k,f) case H::k:f(c,a,b);break;
#define G0(k,f) case H::k:return R(f(c));
#define G1(k,f) case H::k:return R(f(c,a));
#define G2(k,f) case H::k:return R(f(c,a,b));
    E1(Move,xyo_mot_movesteps) E1(SetX,xyo_mot_setx) E1(SetY,xyo_mot_sety)
    E1(ChangeX,xyo_mot_changex) E1(ChangeY,xyo_mot_changey)
    E1(TurnRight,xyo_mot_turnright) E1(TurnLeft,xyo_mot_turnleft) E1(PointDir,xyo_mot_pointdir)
    E1(Goto,xyo_mot_goto) E1(PointTowards,xyo_mot_pointtowards) E0(Bounce,xyo_mot_edgebounce) E1(RotationStyle,xyo_mot_setrotstyle)
    case H::GotoXY:xyo_mot_setxy_num(c,number(a),number(b));break;
    G0(GetX,xyo_mot_getx) G0(GetY,xyo_mot_gety) G0(GetDirection,xyo_mot_getdir)
    E1(Say,xyo_looks_say) E1(Think,xyo_looks_think) E0(Show,xyo_looks_show) E0(Hide,xyo_looks_hide)
    E1(Costume,xyo_looks_switchcostume) E0(NextCostume,xyo_looks_nextcostume)
    E1(Backdrop,xyo_looks_switchbackdrop) E0(NextBackdrop,xyo_looks_nextbackdrop)
    case H::ChangeEffect:xyo_looks_changeeffect(c,b,a);break;
    case H::SetEffect:xyo_looks_seteffect(c,b,a);break;
    E0(ClearEffects,xyo_looks_cleareffects)
    E1(ChangeSize,xyo_looks_changesize) E1(SetSize,xyo_looks_setsize) G0(GetSize,xyo_looks_size)
    G1(CostumeName,xyo_looks_costumenumname) G1(BackdropName,xyo_looks_backdropnumname)
    E1(FrontBack,xyo_looks_frontback)
    case H::Layers:xyo_looks_fwdbacklayers(c,b,a);break;
    E0(PenUp,xyo_pen_up) E0(PenDown,xyo_pen_down) E0(PenClear,xyo_pen_clear) E0(PenStamp,xyo_pen_stamp)
    E1(PenColor,xyo_pen_setcolor) E1(PenSize,xyo_pen_setsize) E1(PenChangeSize,xyo_pen_changesize)
    E2(PenParam,xyo_pen_setparam) E2(PenChangeParam,xyo_pen_changeparam)
    G0(MouseX,xyo_sns_mousex) G0(MouseY,xyo_sns_mousey) G0(MouseDown,xyo_sns_mousedown)
    G1(KeyPressed,xyo_sns_keypressed) G0(Answer,xyo_sns_answer) G0(Username,xyo_sns_username)
    G0(Loudness,xyo_sns_loudness) G0(Days,xyo_sns_dayssince2000) G1(Current,xyo_sns_current)
    G1(Touching,xyo_sns_touchingobj) G1(TouchingColor,xyo_sns_touchingcolor)
    case H::ColorsTouching:return R(xyo_sns_coloristouching(c,b,a));
    G1(Distance,xyo_sns_distanceto) G2(SensingOf,xyo_sns_of) E1(DragMode,xyo_sns_setdragmode)
    case H::Timer:return R(boxed(xyo_timer(c)));
    E0(ResetTimer,xyo_sns_resettimer)
    case H::WaitBegin:xyo_wait_begin(c,number(a));break;
    case H::WaitPoll:return R(uint64_t(xyo_wait_poll(c)));
    case H::Broadcast:{ const std::u16string name(cast::toString(Value{a})->view()); c->runtime->startBroadcast(name);break; }
    case H::BroadcastWaitBegin:{
        const std::u16string name(cast::toString(Value{a})->view());
        auto& refs=c->thread->compatibilityStackFrame;
        refs.startedThreads=c->runtime->startBroadcastAndWait(name);
        c->thread->hasCompatStackFrame=true;
        break;
    }
    case H::BroadcastWaitPoll:{
        auto& refs=c->thread->compatibilityStackFrame.startedThreads;
        bool waiting=false,allWaiting=true;
        for(auto* t:refs) if(c->runtime->isActiveThread(t)) {waiting=true;if(!c->runtime->isWaitingThread(t))allWaiting=false;}
        if(!waiting){refs.clear();return R(0);}
        c->thread->status=allWaiting?STATUS_YIELD_TICK:STATUS_YIELD;
        return R(1);
    }
    E0(StopAll,xyo_stop_all_begin) E0(StopScript,xyo_stop_script_begin) E0(StopOthers,xyo_stop_others)
    E1(Clone,xyo_ctl_createclone)
    case H::DeleteClone:{int ended=xyo_ctl_deleteclone_begin(c);if(ended)s->done=true;return R(uint64_t(ended));}
    case H::Call:{
        const auto& call=s->code->fullRecord.get("calls").at(size_t(binding));
        if(!call.isObject() || !integer(call.get("entry"),UINT32_MAX) || !integer(call.get("resume"),UINT32_MAX) ||
           !integer(call.get("result"),double(s->words-1)) || !call.get("args").isArray() || !call.get("params").isArray() ||
           call.get("args").size()!=call.get("params").size())fail("invalid compiled call");
        const auto& argList=call.get("args").asArray();
        // Procedure arity is small; a heap vector per call dominates helper
        // cost on call-heavy workloads (Tetris AI lookahead).
        uint64_t argsBuf[32];
        std::vector<uint64_t> argsHeap;
        uint64_t* args = argsBuf;
        const size_t argc = argList.size();
        if (argc > 32) { argsHeap.resize(argc); args = argsHeap.data(); }
        for (size_t i = 0; i < argc; ++i) args[i] = reg(argList[i], *s);
        auto& registers=c->thread->wasmSlotBits;
        auto& stack=c->thread->wasmSlotStack;
        if(stack.size() > std::numeric_limits<size_t>::max()-s->words)fail("activation memory exhausted");
        // The guest register base must stay put: save callers on the side
        // stack instead of extending the vector the guest addresses.
        const size_t oldSize=stack.size();
        stack.resize(oldSize+s->words);
        std::memcpy(stack.data()+oldSize,registers.data(),s->words*sizeof(uint64_t));
        const auto& depthValue=call.get("depth");
        if(!depthValue.isNull()&&!integer(depthValue,UINT32_MAX))fail("invalid compiled control depth");
        const uint32_t depth=uint32_t(depthValue.asNumber());
        const uint32_t entry=uint32_t(call.get("entry").asNumber());
        if(!c->isWarp&&!call.get("warp").asBool()) {
            uint64_t distance=uint64_t(depth)+1;
            bool recursive=distance<=6&&s->currentEntry==entry;
            for(auto it=s->callers.rbegin();!recursive&&it!=s->callers.rend()&&distance<=6;++it){
                distance+=uint64_t(it->controlDepth)+1;
                recursive=distance<=6&&it->entry==entry;
            }
            s->forceYield=recursive;
        }
        s->callers.push_back({uint32_t(call.get("resume").asNumber()),uint32_t(call.get("result").asNumber()),s->currentEntry,depth,c->isWarp});
        s->currentEntry=entry;
        std::fill_n(registers.data(),s->words,Value::undefined().bits);
        registers[0]=uint64_t(call.get("entry").asNumber());
        for(size_t i=0;i<argc;++i){const auto& index=call.get("params").at(i);if(!integer(index,double(s->words-1))||index.asNumber()==0)fail("invalid parameter register");registers[size_t(index.asNumber())]=args[i];}
        c->isWarp=c->isWarp||call.get("warp").asBool();
        break;
    }
    case H::Return:{
        if(s->callers.empty()){s->done=true;break;}
        auto frame=s->callers.back();s->callers.pop_back();
        auto& registers=c->thread->wasmSlotBits;
        auto& stack=c->thread->wasmSlotStack;
        if(stack.size()<s->words||registers.size()<s->words)fail("invalid return activation");
        std::memcpy(registers.data(),stack.data()+stack.size()-s->words,s->words*sizeof(uint64_t));
        stack.resize(stack.size()-s->words);
        registers[0]=frame.resume;
        if(frame.result)registers[frame.result]=a;
        c->isWarp=frame.warp;
        s->currentEntry=frame.entry;
        break;
    }
    case H::LoopRound:return R(boxed(std::max(0.0,jsnum::jsRound(number(a)))));
    case H::ToBoolean:return R(cast::toBoolean(Value{a})?1:0);
    case H::IsWarp:return R(c->isWarp?1:0);
    case H::GlideBegin:if(binding==1)xyo_mot_glidebegin_to(c,a,b);else xyo_mot_glidebegin_xy(c,a,b,d);break;
    case H::GlidePoll:return R(uint64_t(xyo_mot_glidestep(c)));
    E2(SayBegin,xyo_looks_saybegin) E2(ThinkBegin,xyo_looks_thinkbegin)
    E1(PlaySound,xyo_snd_play) E0(StopSounds,xyo_snd_stopall)
    case H::PlaySoundBegin:return R(uint64_t(xyo_snd_playbegin(c,a)));
    case H::SetVolume:xyo_snd_setvolume_begin(c,a);break;
    case H::ChangeVolume:xyo_snd_changevolume_begin(c,a);break;
    G0(Volume,xyo_snd_getvolume)
    case H::SetSoundEffect:xyo_snd_seteffect_begin(c,b,a);break;
    case H::ChangeSoundEffect:xyo_snd_changeeffect_begin(c,b,a);break;
    E0(ClearSoundEffects,xyo_snd_cleareffects)
    E1(AskBegin,xyo_sns_askbegin)
    case H::PromisePoll:return R(c->thread->status==STATUS_PROMISE_WAIT?1:0);
    G0(Counter,xyo_ctl_getcounter) E0(IncrementCounter,xyo_ctl_incrcounter) E0(ClearCounter,xyo_ctl_clearcounter)
    case H::BackdropWaitBegin:{
        xyo_looks_backdropbegin(c,a);
        if(c->coroJoinRefs){c->thread->compatibilityStackFrame.startedThreads=*c->coroJoinRefs;c->thread->hasCompatStackFrame=true;}
        break;
    }
    case H::BackdropWaitPoll:{
        int status=xyo_looks_backdropstep(c);
        if(!status)c->thread->compatibilityStackFrame.startedThreads.clear();
        return R(uint64_t(status));
    }
    case H::PenLegacy:if(binding<0||binding>3)fail("invalid legacy pen mode");penrt::legacy(*c->thread,*c->runtime,Value{a},binding);break;
    case H::HatGreater:{
        auto option=u16ToLower(utf16(s->code->fullRecord.get("literals").at(size_t(binding)).get("text")));
        if(option==u"timer")return R(boolean(xyo_timer(c)>number(a)));
        if(option==u"loudness")return R(boolean(c->runtime->audioEngine&&number(xyo_sns_loudness(c))>number(a)));
        return R(boolean(false));
    }
    case H::EdgeTest:{
        const auto& id=c->thread->topBlock;
        bool had=c->target->hasEdgeActivatedValue(id);
        Value old=c->target->updateEdgeActivatedValue(id,Value{a});
        return R(cast::toBoolean(Value{a})&&(!had||!cast::toBoolean(old))?1:0);
    }
    case H::Music:return R(musicrt::invoke(*c->thread,*c->runtime,binding,a,b));
    case H::ArgumentFallback:{
        if(!Value{a}.isUndefined())return R(a);
        auto name=u16ToLower(utf16(s->code->fullRecord.get("literals").at(size_t(binding)).get("text")));
        if(b==0&&name==u"last key pressed"){
            BlockUtility utility;utility.thread=c->thread;utility.sequencer=c->sequencer;
            return R(Value::string(SStr::create(utility.keyboardLastKeyPressed())).bits);
        }
        if(b!=0&&((name==u"is compiled?"&&c->runtime->compilerOptionsEnabled)||name==u"is turbowarp?"))return R(boolean(true));
        return R(boxed(0));
    }
#undef E0
#undef E1
#undef E2
#undef G0
#undef G1
#undef G2
    default:fail("unknown linked semantic helper");
    }
    return R(Value::undefined().bits);
#else
    (void)context;(void)mailbox;
    return -1;
#endif
}
