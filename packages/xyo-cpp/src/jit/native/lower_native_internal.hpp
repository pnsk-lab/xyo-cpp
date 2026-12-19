// xyo-cpp: native lowering の翻訳単位間で共有する内部宣言。
// lower_native.cpp をカテゴリ別ファイルへ分割するにあたり、もとは
// 単一ファイルの anonymous namespace にあった Shared/Lowerer/定数/
// ヘルパをここへ集約した。意味論は変更しない。詳細は
// docs/notes/jit/native-plugin-arch-2026-12-16.md。
#pragma once

#include <cstdio>
#include <cstdlib>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <cmath>

#include "lower_native.hpp"
#include "x86_emit.hpp"
#include "aot_emit.hpp"
#include "../jit.hpp"               // JitCtx ABI オフセット
#include "../../mlir/ir.hpp"
#include "../../core/value.hpp"     // val::kNan / kTrue / kFalse
#include "../../core/cast.hpp"      // parseNumberStringUncached
#include "../../core/sstr.hpp"      // SStr::numState / kPtrMask
#include "../../core/slist.hpp"
#include "../../model/blocks.hpp"   // utf8ToU16
#include "../../model/variable.hpp" // Variable::value オフセット

// 生成コードが直接呼ぶランタイムヘルパ（rt.cpp/rt_blocks.cpp の extern "C"）。

// backend_llvm.cpp からエクスポートされるランタイムシンボル検索
// （backend_none.cpp では nullptr を返す弱い代替）。
namespace xyo {
void* xyoRtSymbolLookup(const char* name);
std::pair<const char*, void*> const* rtSymbolsBegin();
std::pair<const char*, void*> const* rtSymbolsEnd();
}

extern "C" {
void xyo_yield(xyo::JitCtx*);
void xyo_wait_begin(xyo::JitCtx*, double);
int32_t xyo_wait_poll(xyo::JitCtx*);
void xyo_loop_yield(xyo::JitCtx*);
int32_t xyo_warp_yield_due(xyo::JitCtx*);
double xyo_to_num(uint64_t);
uint64_t xyo_num(double);
int32_t xyo_truthy(uint64_t);
uint64_t xyo_join(uint64_t, uint64_t);
uint64_t xyo_join_suffix(uint64_t, uint64_t);
uint64_t xyo_letterof(uint64_t, uint64_t);
uint64_t xyo_strlen(uint64_t);
xyo::SStr* const* xyo_ascii_cache();
uint64_t xyo_strcontains(uint64_t, uint64_t);
uint64_t xyo_add(uint64_t, uint64_t);
uint64_t xyo_sub(uint64_t, uint64_t);
uint64_t xyo_mul(uint64_t, uint64_t);
uint64_t xyo_div(uint64_t, uint64_t);
uint64_t xyo_mod(uint64_t, uint64_t);
int32_t xyo_lt(uint64_t, uint64_t);
int32_t xyo_gt(uint64_t, uint64_t);
int32_t xyo_eq(uint64_t, uint64_t);
double xyo_round(double);
double xyo_math_abs(xyo::JitCtx*, double);
double xyo_math_floor(xyo::JitCtx*, double);
double xyo_math_ceil(xyo::JitCtx*, double);
double xyo_math_sqrt(xyo::JitCtx*, double);
double xyo_math_sin(xyo::JitCtx*, double);
double xyo_math_cos(xyo::JitCtx*, double);
double xyo_math_tan(xyo::JitCtx*, double);
double xyo_math_asin(xyo::JitCtx*, double);
double xyo_math_acos(xyo::JitCtx*, double);
double xyo_math_atan(xyo::JitCtx*, double);
double xyo_math_ln(xyo::JitCtx*, double);
double xyo_math_log(xyo::JitCtx*, double);
double xyo_math_exp(xyo::JitCtx*, double);
double xyo_math_pow10(xyo::JitCtx*, double);
void xyo_varslot_init(xyo::JitCtx*, uint64_t, const char*, const char16_t*,
                      int32_t);
// 数値として完全に等価な表現（数値そのもの、または正準数値文字列）なら
// boxed 数値 bits を返し、それ以外は入力をそのまま返す（native の
// xyo.arg 数値正規化用）。
uint64_t xyo_native_canonical_number(uint64_t);
void xyo_stop_all_begin(xyo::JitCtx*);
void xyo_var_monitor(xyo::JitCtx*, const char*, int32_t);
void xyo_pen_setsize(xyo::JitCtx*, uint64_t);
uint64_t xyo_snd_getvolume(xyo::JitCtx*);
void xyo_snd_setvolume(xyo::JitCtx*, uint64_t);
void xyo_snd_changevolume(xyo::JitCtx*, uint64_t);
void xyo_stop_script_begin(xyo::JitCtx*);
int32_t xyo_ctl_deleteclone_begin(xyo::JitCtx*);
void xyo_empty_repeat_warp(xyo::JitCtx*, double);
// ---- リスト ----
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
// ---- 待機系 ----
int32_t xyo_wait_should_yield(xyo::JitCtx*);
void xyo_bcastwait_begin_v(xyo::JitCtx*, uint64_t);
int32_t xyo_bcastwait_step(xyo::JitCtx*);
void xyo_empty_repeat_begin(xyo::JitCtx*, double);
int32_t xyo_empty_repeat_step(xyo::JitCtx*);
// ---- blocking direct helpers (Fiber-less begin / step / yield forms) ----
void xyo_mot_glidebegin_xy(xyo::JitCtx*, uint64_t, uint64_t, uint64_t);
void xyo_mot_glidebegin_to(xyo::JitCtx*, uint64_t, uint64_t);
int32_t xyo_mot_glidestep(xyo::JitCtx*);
void xyo_looks_backdropbegin(xyo::JitCtx*, uint64_t);
int32_t xyo_looks_backdropstep(xyo::JitCtx*);
void xyo_looks_saybegin(xyo::JitCtx*, uint64_t, uint64_t);
void xyo_looks_thinkbegin(xyo::JitCtx*, uint64_t, uint64_t);
void xyo_sns_askbegin(xyo::JitCtx*, uint64_t);
int32_t xyo_snd_playbegin(xyo::JitCtx*, uint64_t);
int32_t xyo_music_playnote_begin(xyo::JitCtx*, uint64_t, uint64_t);
int32_t xyo_music_playdrum_begin(xyo::JitCtx*, uint64_t, uint64_t);
int32_t xyo_music_mididrum_begin(xyo::JitCtx*, uint64_t, uint64_t);
int32_t xyo_music_rest_begin(xyo::JitCtx*, uint64_t);
int32_t xyo_snd_seteffect_begin(xyo::JitCtx*, uint64_t, uint64_t);
int32_t xyo_snd_changeeffect_begin(xyo::JitCtx*, uint64_t, uint64_t);
int32_t xyo_snd_setvolume_begin(xyo::JitCtx*, uint64_t);
int32_t xyo_snd_changevolume_begin(xyo::JitCtx*, uint64_t);
// ---- compat / 手続き ----
void xyo_rt_setarg(const void*, const char*, uint64_t);
uint64_t xyo_rt_compat(xyo::JitCtx*, const void*);
int32_t xyo_proc_push_ex(xyo::JitCtx*, const char*, const void*, int32_t,
                         const char*, int32_t, int32_t, int32_t);
void xyo_proc_pop(xyo::JitCtx*);
int32_t xyo_recursion_yield_due(xyo::JitCtx*);
double xyo_sns_dayssince2000_f64(xyo::JitCtx*);
double xyo_timer(xyo::JitCtx*);
int xyo_matpow(void*, double, const xyo::Value* const*, int64_t,
               const int64_t*, int64_t, int64_t, double*, const int32_t*,
               const uint8_t*, int32_t, int32_t, int32_t, const int64_t*);
int xyo_par_for(xyo::JitCtx*, int64_t trip, double init, double delta,
                void** lists, int64_t* bases, int64_t nl,
                void (*body)(xyo::JitCtx*, int64_t, double, void**, int64_t*));
}

namespace xyo::native_detail {
int32_t intExactOk(uint64_t bits, int32_t nonNeg);
} // namespace xyo::native_detail

namespace xyo::native {

// Blocking direct helpers whose Fiber implementation yields internally.
// Native coroutine lowering expands them to begin/step/(suspend) form
// (mirroring lower_llvm.cpp emitCoroBlockingDirect).
enum class CoroBlockingDirect {
    None,
    GlideXY,
    GlideTo,
    BackdropWait,
    SaySecs,
    ThinkSecs,
    AskWait,
    PlayWait,
    MusicPlayNote,
    MusicPlayDrum,
    MusicMidiDrum,
    MusicRest,
    SndSetEffect,
    SndChangeEffect,
};

inline CoroBlockingDirect coroBlockingDirectOf(const std::string& sym) {
    if (sym == "xyo_mot_glidexy") return CoroBlockingDirect::GlideXY;
    if (sym == "xyo_mot_glideto") return CoroBlockingDirect::GlideTo;
    if (sym == "xyo_looks_switchbackdropwait")
        return CoroBlockingDirect::BackdropWait;
    if (sym == "xyo_looks_saysecs") return CoroBlockingDirect::SaySecs;
    if (sym == "xyo_looks_thinksecs") return CoroBlockingDirect::ThinkSecs;
    if (sym == "xyo_sns_askwait") return CoroBlockingDirect::AskWait;
    if (sym == "xyo_snd_playwait") return CoroBlockingDirect::PlayWait;
    if (sym == "xyo_music_playnote")
        return CoroBlockingDirect::MusicPlayNote;
    if (sym == "xyo_music_playdrum")
        return CoroBlockingDirect::MusicPlayDrum;
    if (sym == "xyo_music_mididrum")
        return CoroBlockingDirect::MusicMidiDrum;
    if (sym == "xyo_music_rest") return CoroBlockingDirect::MusicRest;
    if (sym == "xyo_snd_seteffect")
        return CoroBlockingDirect::SndSetEffect;
    if (sym == "xyo_snd_changeeffect")
        return CoroBlockingDirect::SndChangeEffect;
    return CoroBlockingDirect::None;
}

constexpr uint64_t kNanBits = static_cast<uint64_t>(val::kNan);
constexpr uint64_t kFalseBits = static_cast<uint64_t>(val::kFalse);
constexpr uint64_t kUndefinedBits = static_cast<uint64_t>(val::kUndefined);
constexpr int64_t kNumBitsLimit = static_cast<int64_t>(val::kNan);

inline bool numericBitsGuaranteed(const mlir::Value& v) {
    if (!v.op) return false;
    const std::string& n = v.op->name;
    if (n == "xyo.from_int") return true;
    if (n == "xyo.const") {
        const mlir::Attr* a = v.op->attr("bits");
        if (a && a->isInt())
            return static_cast<uint64_t>(a->i) <
                   static_cast<uint64_t>(kNumBitsLimit);
        return false;
    }
    // xyo.list.length は fast path も helper も必ず boxed 数値（有限 u32
    // 由来の素の double ビット）を返すので読み出し値の数値証明に使える。
    if (n == "xyo.list.length") return true;
    // 注意: 数値リストの item 読みは範囲外で空文字列を返し得るため、
    // 読み出し値の数値証明には使えない（LLVM の guaranteedNumericBits
    // は書き込み値の numericOnly 更新判定専用）。読み出しには使わない。
    return false;
}

// boxed 値が「素の非 NaN 数値ビット（< kNumBitsLimit）」であることの
// 限定証明。xyo.div(_, 有限非零定数) は NaN を toNumber で 0 に潰す
// Scratch 意味論もあり結果が NaN にならない。floor/ceil/abs も非 NaN
// 入力なら非 NaN。これらはタグ検査・boxXmm0ToRax の NaN 分岐を省ける。
inline bool nonNanNumberBitsGuaranteed(const mlir::Value& v, int depth = 0) {
    if (depth > 16 || !v.op) return false;
    const std::string& n = v.op->name;
    if (n == "xyo.from_int") return true;
    if (n == "xyo.list.length") return true;
    // list.item.num(.i) は toNumber 意味論で f64 を返す（NaN は 0、空/不正
    // 文字列は 0、OOB は 0）ため、結果は常に非 NaN 数値。
    if (n == "xyo.list.item.num" || n == "xyo.list.item.num.i")
        return true;
    if (n == "xyo.const") {
        const mlir::Attr* a = v.op->attr("bits");
        if (!a || !a->isInt()) return false;
        const uint64_t bits = static_cast<uint64_t>(a->i);
        if (static_cast<int64_t>(bits) >= kNumBitsLimit) return false;
        double d = 0.0;
        std::memcpy(&d, &bits, 8);
        return !std::isnan(d);
    }
    if (n == "xyo.div" && v.op->operands.size() >= 2) {
        const mlir::Value& dv = v.op->operands[1];
        if (!dv.op) return false;
        double d = 0.0;
        bool has = false;
        if (dv.op->name == "xyo.const") {
            const mlir::Attr* a = dv.op->attr("bits");
            if (!a || !a->isInt()) return false;
            const uint64_t bits = static_cast<uint64_t>(a->i);
            if (static_cast<int64_t>(bits) < kNumBitsLimit) {
                std::memcpy(&d, &bits, 8);
            } else {
                // 数値文字列の boxed 定数は div の ldBitsConst が constNum
                // 同様に数値へ畳んでから使う（sha256 の "256" 等）。
                d = xyo_to_num(bits);
            }
            has = true;
        } else if (dv.op->name == "xyo.const.f64") {
            const mlir::Attr* a = dv.op->attr("d");
            if (a && a->isDouble()) { d = a->d; has = true; }
            else if (a && a->isInt()) { d = static_cast<double>(a->i); has = true; }
        }
        return has && std::isfinite(d) && d != 0.0;
    }
    if ((n == "xyo.mathop") && v.op->operands.size() >= 1) {
        const int64_t fn = v.op->attrInt("op");
        // abs(0)/floor(1)/ceil(2) は非 NaN 入力なら非 NaN 結果。
        if (fn >= 0 && fn <= 2)
            return nonNanNumberBitsGuaranteed(v.op->operands[0], depth + 1);
        return false;
    }
    if (n == "xyo.round" && v.op->operands.size() >= 1)
        return nonNanNumberBitsGuaranteed(v.op->operands[0], depth + 1);
    return false;
}

// NUL 終端 UTF-8 文字列を安定アドレスで得る（実体は lower_native.cpp）。
const char* internCStr(const std::string& s);
// 読み取り専用の定数配列（matpow の行列/型/書戻し情報）を安定アドレスで
// 保持する。words は 8 バイト単位で、呼出し後は内容を変更しないこと。
const uint8_t* internConstWords(const std::vector<uint64_t>& words);

// ---- AOT helper symbol resolution (aot_native.cpp) ----
// callSym が埋め込むホストアドレスを AOT ではシンボル名へ逆引きする。
// kRtSymbols + ネイティブ固有補助（canonical_number/intExactOk/puts）の
// 双方向テーブル。見つからなければ nullptr。
const char* aotHelperName(const void* addr);
void* aotHelperAddr(const char* name);

// 変数スロット初期化レコード共有レジストリ。モジュール内の全関数で
// index を一致させる必要がある（init は entry 関数の先頭だけ）。
struct SlotDef {
    std::string id;
    std::u16string name;
    bool isList = false;
};
struct Shared {
    std::map<std::string, uint32_t> slotIndex;
    std::vector<SlotDef> slotDefs;
    // xyo.parfor.try ごとの並列本体 region（モジュール走査順で採番）。
    // invalid は本体の lower が未対応 op で失敗したもの — callsite は
    // 常に false を返して逐次 else へ落とす。
    std::vector<mlir::Region*> parforRegions;
    std::unordered_map<const mlir::Op*, uint32_t> parforIndex;
    std::vector<char> parforInvalid;
    // lowerNative が保持する本体関数ラベル配列（emit 中有効）。
    std::vector<Emitter::Label>* pfLabelVec = nullptr;
    // 小さな純粋手続きの lowering 時インライン化。true なら xyo.call の
    // emit で callee 本体を直接展開する（call/ret・引数 spill・out
    // スロット・stopped 検査がすべて消える）。モジュール参照は展開
    // 本体の op を引くために使う。
    std::unordered_map<std::string, bool> inlineOk;
    // true ならその関数（と推移的な callee）は c->stopped を立てない
    // と静的に分かる。xyo.call 後の stopped 検査を消すために使う。
    std::unordered_map<std::string, bool> noStop;
    mlir::Module* mod = nullptr;
    // probe/real で共通のパス種別フラグ（デバッグ用、未使用でもよい）。
    // ---- AOT mode ----
    // aotBuild/aotScript が非 null のとき lowering は AOT オブジェクト用に
    // 全ポインタ埋め込みを relocation 記録へ切り替える（通常 JIT では null）。
    AotBuild* aotBuild = nullptr;
    AotScriptOut* aotScript = nullptr;
    // isOriginal target の index（BlockCached slot キー "ti\x01blockId" 用）。
    uint32_t aotTargetIndex = 0;
    // ---- native stackless coroutine ----
    // true: native coroutine lowering is enabled for this module/entry.
    // coroFn marks every function that is lowered as a stackless coroutine
    // (the entry root plus reachable procedures that can suspend directly or
    // through a call).  fnFrameSize holds each coroutine function's probe
    // pass FRAME so the real emit pass can emit suspend-site immediates and
    // verify the layout.
    bool coroEntry = false;
    std::unordered_map<std::string, bool> coroFn;
    std::unordered_map<std::string, uint32_t> fnFrameSize;
};

// インライン展開のネスト上限。callee 適格性は非再帰が保証されている
// ので深さは静的に抑えられるが、膨胀制限として設ける。
constexpr int kMaxInlineDepth = 8;

inline bool vfwDebugEnv() {
    static const bool on = std::getenv("XYO_NATIVE_VFWDEBUG") != nullptr;
    return on;
}

inline bool inlineEnabledEnv() {
    static const bool off = [] {
        const char* v = std::getenv("XYO_NATIVE_NOINLINE");
        return v && v[0] == '1';
    }();
    return !off;
}

// op が emit 時にインライン展開される xyo.call か（scan と emit で
// 同一の判定を使う — ずれると xmm/gpr 割付の前提が壊れる）。
inline bool callWillInline(const mlir::Op& op, const Shared* sh, int depth) {
    if (!sh || !inlineEnabledEnv()) return false;
    if (op.name != "xyo.call") return false;
    if (depth >= kMaxInlineDepth) return false;
    if (op.attrInt("rec") != 0) return false;
    auto it = sh->inlineOk.find(std::string(op.attrStr("callee")));
    return it != sh->inlineOk.end() && it->second;
}

// SSA 値キー（op 結果か block argument）。
struct Key {
    const void* owner = nullptr;
    uint32_t index = 0;
    bool blockArg = false;
    bool operator<(const Key& o) const {
        if (owner != o.owner) return owner < o.owner;
        if (index != o.index) return index < o.index;
        return blockArg < o.blockArg;
    }
};

inline Key keyOf(const mlir::Value& v) {
    if (v.isBlockArg()) return Key{v.block, v.argIndex, true};
    return Key{v.op, v.index, false};
}

struct Lowerer {
    Emitter* ep = nullptr;
    Shared* sh = nullptr;
    mlir::Module::Function* curFn = nullptr;
    std::string error;
    bool mayYield = false;
    bool voluntaryYield = false;
    bool warpFn = false;    // 手続き定義が warp（isWarp を昇格・復元）
    unsigned argBase = 1;   // reporter 手続きは 2（ret slot 分）
    // ---- native stackless coroutine ----
    // coroFn はこの関数がコルーチン化されているとき真（entry または
    // suspend し得る手続き）。suspend 点はフレームスナップショットを heap
    // の NativeCoroFrame へ写してから coroSuspendRet（done を立てない
    // epilogue）へ jump する。coroSelfSlot はこの起動の own handle を保持
    // するフレームスロット（entry は初回先頭で確保、手続きは初回 suspend
    // 時に遅延確保）。
    bool coroFn = false;
    bool coroIsEntry = false;
    uint32_t coroFrameBytes = 0;
    bool coroHasRegions = false;  // r12-r14 を保存/復元する
    bool coroUsesR15 = false;     // r15（yield カウンタ）を保存/復元する
    int32_t coroSelfSlot = 0;     // own handle slot
    Emitter::Label coroResumeBB;   // resolve block（resume入口）のラベル
    Emitter::Label coroBodyStart;  // 初回実行の本体入口
    Emitter::Label coroSuspendRet; // suspend 用 epilogue（done を立てない）
    const std::unordered_map<std::string, Emitter::Label>* fnResumeLabels =
        nullptr;                   // coroFn の resume wrapper ラベル
    // ---- warp ループの 64 反復チャンク展開（emitChunkedRepeat） ----
    // 0 でない間: xyo.loop_yield(warp) / xyo.warp_yield の検査は emit せず
    // 純粋な pass-through になる（63 コピー）。最終コピーでは 1 に戻し、
    // 検査は出るがカウンタを 64 進める（warpChunkStep）。不変条件:
    // 64 反復あたりのカウンタ増分の総和が非チャンクと一致し、検査の
    // 位相が保存される。lower_native_control.cpp の emitRepeat だけが
    // 設定する（probe/emit 両パスで同一 — IR のみの決定論的判定）。
    int warpChunkSuppress = 0;
    int warpChunkStep = 1;
    // ループ block argument 等の f64 非 NaN 仮定（固定点証明）。
    // emitRepeat/emitWhile が save/restore する。
    std::set<Key> nonNanAssumed;

    Emitter& e() { return *ep; }

    // ---- スロット管理（rbp 相対の負オフセット） ----
    std::map<Key, int32_t> slots;
    // スロットは保存済み callee-saved レジスタ（rbp-8 〜 rbp-48）を
    // 避けて [rbp-48] から下へ配置する。
    int32_t nextOff = -48;
    int32_t minOff = 0;

    int32_t allocSlot() {
        int32_t r = nextOff;
        nextOff -= 8;
        if (nextOff < minOff) minOff = nextOff;
        return r;
    }
    int32_t slotOf(const mlir::Value& v) {
        Key k = keyOf(v);
        auto it = slots.find(k);
        if (it != slots.end()) return it->second;
        int32_t s = allocSlot();
        slots.emplace(k, s);
        return s;
    }

    // ---- ループ phi の callee-saved ピン留め ----
    // ループ運搬の block argument を r12/r13/r14 に置く。callee-saved
    // なので helper 呼出し（xyo_yield の fiber スイッチ込み）をまたぐ。
    // 不変条件: pin が有効な間はスロットが stale になり得る。pin を
    // 解除するときは必ず reg をスロットへ spill する。構造化制御フロー
    // 内部（入れ子の if/while/repeat/forever/wait 系）では pin を全て
    // freeze（spill+解除）して、抜けたらスロットから復元（thaw）する。
    struct PinInfo {
        Key key;
        Reg reg;
    };
    std::vector<PinInfo> pins;
    // freeze 中の pin（thaw で復元する）。key+reg のみ。
    std::vector<PinInfo> frozenPins;

    int pinIndexOf(Key k) const {
        for (size_t i = 0; i < pins.size(); ++i)
            if (pins[i].key.owner == k.owner && pins[i].key.index == k.index &&
                pins[i].key.blockArg == k.blockArg)
                return static_cast<int>(i);
        return -1;
    }
    Reg pinRegOf(const mlir::Value& v) {
        if (!v.valid()) return Reg::rax; // 意味なし（呼び出し側で pinIndexOf を先に見る）
        int i = pinIndexOf(keyOf(v));
        return i >= 0 ? pins[static_cast<size_t>(i)].reg : Reg::rax;
    }
    bool isPinned(const mlir::Value& v) const {
        return v.valid() && pinIndexOf(keyOf(v)) >= 0;
    }
    void spillPin(size_t i) {
        e().movRM(Reg::rbp, slotForKey(pins[i].key), pins[i].reg);
    }
    void unpin(size_t i) {
        spillPin(i);
        pins.erase(pins.begin() + static_cast<long>(i));
    }
    // 使用中の pin レジスタ集合。
    bool pinRegInUse(Reg r) const {
        for (const PinInfo& p : pins)
            if (p.reg == r) return true;
        return false;
    }
    // 全 pin をスロットへ spill して解除し、復元用に frozenPins へ記憶。
    // 戻り値は thawPins に渡すレベル（入れ子の構造化 op と LIFO に対応）。
    size_t freezePins() {
        const size_t level = frozenPins.size();
        if (pins.empty()) return level;
        for (size_t i = 0; i < pins.size(); ++i) spillPin(i);
        for (const PinInfo& p : pins) frozenPins.push_back(p);
        pins.clear();
        return level;
    }
    // freeze した pin をスロットから復元する。level は対応する
    // freezePins の戻り値（それ以降に凍結された分だけ復元）。
    void thawPins(size_t level) {
        if (frozenPins.size() <= level) return;
        for (size_t i = level; i < frozenPins.size(); ++i) {
            const PinInfo& p = frozenPins[i];
            e().movMR(p.reg, Reg::rbp, slotForKey(p.key));
            pins.push_back(p);
        }
        frozenPins.resize(level);
    }
    int32_t slotForKey(Key k) {
        auto it = slots.find(k);
        if (it != slots.end()) return it->second;
        int32_t s = allocSlot();
        slots.emplace(k, s);
        return s;
    }
    // v を pin する（reg が空いているときだけ。pin は block argument のみ）。
    bool tryPin(const mlir::Value& v, Reg reg) {
        if (!v.isBlockArg()) return false;
        if (pinRegInUse(reg) || isPinned(v)) return false;
        Key k = keyOf(v);
        e().movMR(reg, Reg::rbp, slotForKey(k));
        pins.push_back({k, reg});
        return true;
    }

    // 手続き仮引数スロット（prologue で引数を spill しておく場所）。
    std::vector<int32_t> paramSlots;
    // lowering 時インライン化のフレームスタック。xyo.arg は実引数
    // スロットから、xyo.procret は retSlot への代入 + done への
    // ジャンプに読み替える。意味論は意味のある副作用（getvar/setvar
    // 等）だけを残し、ABI は完全に消える。
    struct InlineFrame {
        // 実引数の SSA 値（呼出し側オペランド）を直接保持する。
        // callee の xyo.arg はこの値への読み替えになるので、実引数の
        // 一時スロット spill も xyo.arg のスロットコピーも消える。
        // SSA は不変なので複数回読んでも 1 回評価と同じ意味論。
        std::vector<mlir::Value> argVals;
        // この frame が展開している callee の本体 block。xyo.arg の
        // op->parent と照合して正しい frame の実引数を引くために使う。
        const mlir::Block* body = nullptr;
        int32_t retSlot = 0;
        bool hasRet = false;
        Emitter::Label done;
    };
    std::vector<InlineFrame> inlineStack;
    // ---- getvar のストア転送キャッシュ ----
    // 同一直線区間内で、setvar x=...; getvar x の再読を「直前に書いた
    // SSA 値」へ転送する。キーは変数スロット index。制御フロー合流や
    // 外部からの書き込みで不変条件が壊れるので、region 入り口/出口・
    // call/compat/yield 境界で全クリアする（保守的）。
    std::unordered_map<uint32_t, mlir::Value> varFw;
    void varFwClear() { varFw.clear(); }
    // 同一基本ブロック内の定数索引 list.item / list.item.num の CSE。
    // 値がスロット常駐（レジスタ割付なし）のときだけ再利用する。
    std::unordered_map<std::string, mlir::Value> listReadCache;
    void listReadCacheClear() { listReadCache.clear(); }
    static bool listReadCseOff() {
        static const bool off = [] {
            const char* v = std::getenv("XYO_NATIVE_NOLISTCSE");
            return v && v[0] == '1';
        }();
        return off;
    }
    void invalidateListReadCache(const mlir::Op& op) {
        static const std::unordered_set<std::string> keep = {
            "xyo.const", "xyo.const.f64", "xyo.const.i", "xyo.arg",
            "xyo.to_num", "xyo.to_num.d", "xyo.from_num", "xyo.box.f",
            "xyo.from_int", "xyo.add", "xyo.sub", "xyo.mul", "xyo.div",
            "xyo.mod", "xyo.mathop", "xyo.round", "xyo.add.f",
            "xyo.sub.f", "xyo.mul.f", "xyo.div.f", "xyo.mathop.f",
            "xyo.round.f", "xyo.list.ptr", "xyo.list.item",
            "xyo.list.item.i", "xyo.list.item.num", "xyo.list.item.num.i",
            "xyo.list.length", "xyo.cmp.f", "xyo.cmp.i", "xyo.and",
            "xyo.or", "xyo.bnot", "xyo.not", "xyo.select",
            "xyo.select.f64", "xyo.truthy", "xyo.boolval",
        };
        if (!keep.count(op.name)) listReadCache.clear();
    }
    // ---- 関数 prologue で準備する変数/不変値のキャッシュ ----
    // scan は IR のみの決定論的な走査（probe/emit 両パスで一致）。
    // varPtrSlots: 変数スロット idx → Variable* を保持するフレーム
    //   スロット。prologue で ctx->varSlotData から preload し、
    //   loadVarPtr を 1 ロードにする（entry は varslot_init の後）。
    // directListPtr: 全 use が xyo.list.* の ptr オペランド(0) だけ、
    //   または use なしの xyo.list.ptr。emit を省き、consumer が
    //   loadVarPtr を直接発行する。
    // hoistedOps: prologue で 1 回だけ計算した xyo.arg /
    //   xyo.to_num(xyo.arg)。本体では計算せず、regalloc が割り当てた
    //   レジスタへスロット値を再ロードするだけにする。
    std::map<uint32_t, int32_t> varPtrSlots;
    // list.ptr が参照するリスト変数の SList* を保持するフレームスロット。
    // Variable::list は非 null になった後は置き換わらないので、fast path
    // は Variable* 経由の 1 ロードを省いて直接 SList* を読める。
    std::map<uint32_t, int32_t> listDataSlots;
    // 関数単位のリストヘッダキャッシュ（len/items/ok）。関数内の呼出し
    // 戻り・yield ハンドオフ後に reloadFuncListHdr() で再読込する。
    struct ListHdrSlots {
        int32_t okSlot = 0;
        int32_t lenSlot = 0;
        int32_t itemsSlot = 0;
    };
    std::map<uint32_t, ListHdrSlots> funcListHdr;
    std::unordered_map<const mlir::Op*, uint32_t> directListPtr;
    std::unordered_set<const mlir::Op*> hoistedOps;
    // prologue で数値正準化してから hoist する xyo.arg（use が数値/比較系
    // に閉じているものだけ。詳しくは preparePrologue）。
    std::unordered_set<const mlir::Op*> numericArgOps;
    // xyo.from_int の結果が xyo.to_num に 1 回だけ使われている場合、
    // from_int を消して to_num 側で直接 cvtsi2sd する（ボックス化往復を
    // 省く）。elidedOps は emission を丸ごと省く死んだ from_int。
    std::unordered_set<const mlir::Op*> elidedOps;
    // bnot の唯一的 consumer が cmp.guarded/cmp.i なら、比較側で反転した
    // 真偽値を出して bnot を省く。
    std::unordered_set<const mlir::Op*> invertedCmpOps;
    // while cond から preheader へホイストした純粋 op（本体内では再 emit
    // しない）。値はフレームスロットにのみ存在する。
    std::unordered_set<const mlir::Op*> loopHoistedOps;
    // chunk 先頭で 1 回だけ emit し、64 コピー内ではスキップする
    // 不変リスト読み（xyo.list.item.num + 定数 index、本体にリスト
    // 変更も途中 yield も無い場合のみ）。
    std::unordered_set<const mlir::Op*> chunkSkipOps;
    // cmp.guarded の影 operand が「その比較のためだけ」の xyo.to_num なら
    // 両 to_num を elide し、fast path で素の bits を直接 bitcast 比較する。
    std::unordered_set<const mlir::Op*> fusedShadowCmp;
    // cmp.guarded(from_int(x), list.length(L), to_num, to_num) を整数比較へ
    // 特化した op の情報（x と list.ptr、from_int 側が左か）。
    struct CmpIntLenFuse {
        const mlir::Value* x = nullptr;
        const mlir::Value* listPtr = nullptr;
        bool fromLeft = true;
    };
    std::unordered_map<const mlir::Op*, CmpIntLenFuse> cmpIntLenFuse;
    // cmp.guarded の片側が from_int(i32) で、その影が to_num(from_int) の
    // 場合に box 化・to_num をまとめて消す（x0/x1 が i32 オペランド）。
    // while の condition が単純な pure boolean tree のとき、bool op を
    // 実体化せずに比較/分岐へ直接落とすための計画。
    struct CondTreePlan;
    using CondTreePtr = std::shared_ptr<CondTreePlan>;
    struct CondTreePlan {
        enum class Kind { Leaf, CmpI, CmpGuarded, Not, And, Or, AlwaysTrue };
        Kind kind = Kind::Leaf;
        mlir::Value value;       // Leaf（emit 済みの bool 結果）
        mlir::Op* cmpOp = nullptr; // CmpI
        mlir::Value a, b;
        int64_t pred = 0;
        CondTreePtr l, r;
    };
    std::unordered_map<const mlir::Op*, CondTreePtr> condTreePlans;
    // 全 consumer が numeric-only（boxed 算術/mathop/round/to_num/to_int）
    // の boxed 演算結果。NaN を +0 に正規化して素の非 NaN 数値 bits として
    // 扱えるため、下流のタグ検査・box NaN 分岐を省略できる。
    std::set<Key> nonNanNumericKeys;
    bool isNonNanNormalizedResult(const mlir::Value& v) const {
        return v.valid() && nonNanNumericKeys.count(keyOf(v)) != 0;
    }
    bool strongNonNanProof(const mlir::Value& v) const {
        return nonNanNumberBitsGuaranteed(v) ||
               isNonNanNormalizedResult(v);
    }
    struct CmpFromIntFuse {
        const mlir::Value* x0 = nullptr;
        const mlir::Value* x1 = nullptr;
        // from_int と融合しなかった側の影 to_num も単一使用なら省略し、
        // fast path は bits を直接 bitcast する。
        bool s0 = false;
        bool s1 = false;
    };
    std::unordered_map<const mlir::Op*, CmpFromIntFuse> cmpFromIntFuse;
    std::unordered_set<const mlir::Op*> directFromIntNumOps;
    bool emittingHoist = false;
    // warp 手続きの isWarp 退避スロット。
    int32_t warpSaveSlot = 0;
    // 関数名 → この Lowerer が属する Emitter のラベル。
    const std::unordered_map<std::string, Emitter::Label>* fnLabels = nullptr;
    // parfor 本体関数 emit 中だけ使う引数スロット。
    // （反復 index, カウンタ f64, lists*, bases*）
    bool pfBody = false;
    int32_t pfIterSlot = 0;
    int32_t pfCvSlot = 0;
    int32_t pfListsSlot = 0;
    int32_t pfBasesSlot = 0;
    // parfor 本体関数のラベル（採番順）。
    const std::vector<Emitter::Label>* pfBodyLabels = nullptr;

    uint32_t slotFor(const std::string& id, const std::string& name,
                     bool isList) {
        std::string key = id;
        key += '\x03';
        key += name;
        key += isList ? '\x01' : '\x02';
        auto it = sh->slotIndex.find(key);
        if (it != sh->slotIndex.end()) return it->second;
        const uint32_t idx = static_cast<uint32_t>(sh->slotDefs.size());
        sh->slotIndex.emplace(std::move(key), idx);
        sh->slotDefs.push_back({id, utf8ToU16(name), isList});
        return idx;
    }

    // 終了ラベル（stop/procret/関数末尾はここへ）。
    Emitter::Label retLabel;
    bool retLabelMade = false;
    Emitter::Label ret() {
        if (!retLabelMade) {
            retLabel = e().newLabel();
            retLabelMade = true;
        }
        return retLabel;
    }

    void failOp(const mlir::Op& op, const char* msg) {
        if (error.empty())
            error = std::string(msg) + " (at " + op.name + ")";
    }

    // ---- レジスタ常駐割付（linear scan、スロットを発行しない） ----
    // write-through の xmm/gpr 割付とは別系統: こちらは「定義から最終
    // 使用まで live range が clobber（call や region 実行）を跨がない」
    // SSA 値だけを選び、スロットへの書き込み自体を省略する。不変条件:
    //  1. 使用は全て同一直線区間（最内ループの region ブロック）内にあり、
    //     ループ外・入れ子 region・phi 受け（edge copy はメモリ読み）・
    //     xyo.warp_yield の pass-through オペランドに出ない。
    //  2. live range 中にある fence op（call を emit し得るもの）では
    //     その値が使われないか、使われても readSafe（全 SSA 読みが
    //     clobber より前）な op に限る。
    //  3. def op が結果を stI/stD 経由で書く（region op や warp_yield
    //     のようにメモリコピー経由で結果が作られるものは候補外）。
    // これらは IR のみの決定論関数なので probe/emit で一致する。
    std::map<Key, Reg> lsaGpr;
    std::map<Key, Xmm> lsaXmm;
    Reg lsaGprOf(const mlir::Value& v, bool* ok) {
        if (!v.valid()) { *ok = false; return Reg::rax; }
        auto it = lsaGpr.find(keyOf(v));
        if (it == lsaGpr.end()) { *ok = false; return Reg::rax; }
        *ok = true;
        return it->second;
    }
    Xmm lsaXmmOf(const mlir::Value& v, bool* ok) {
        if (!v.valid()) { *ok = false; return Xmm::xmm0; }
        auto it = lsaXmm.find(keyOf(v));
        if (it == lsaXmm.end()) { *ok = false; return Xmm::xmm0; }
        *ok = true;
        return it->second;
    }

    // ---- 整数/value SSA 値の GPR 静的割付（callee-saved r12-r14） ----
    // callee-saved なので helper/proc call をまたいで生きる（復元不要）。
    // write-through は xmm と同じ。pin された phi とはレジスタを共有
    // しない（pinRegInUse で空きだけ使う）。
    std::map<Key, Reg> gprAlloc;
    Reg gaRegOf(const mlir::Value& v, bool* ok) {
        if (!v.valid()) { *ok = false; return Reg::rax; }
        auto it = gprAlloc.find(keyOf(v));
        if (it == gprAlloc.end()) { *ok = false; return Reg::rax; }
        *ok = true;
        return it->second;
    }

    // ---- f64 SSA 値の xmm 静的割付（最内ループ内だけ生きる値） ----
    // 設計: 値は常にメモリへ write-through で書く（メモリは常に正）。
    // xmm4-15 をループ単位で SSA 値へ静的に割り当て、割当済み値の ldD は
    // メモリロードを省いて xmm から読む。正しさの支点:
    //  * 値は SSA 不変で、定義はループ本体トップレベル（無条件）のみ、
    //    使用もループ内部だけ → 値の live range が xmm の実効値と一致。
    //  * 制御フロー合流で xmm 割当が失われないのは「全実行パスで同一」
    //    という静的割当だから（境界で spill/reload が要らない）。
    //  * helper/proc call は xmm を破壊し得る → call 直後に割当全数を
    //    スロットから復元する。call が cold パスにしか無ければ hot パス
    //    のコストはゼロ。phi は edge copy（メモリ並行代入）の直後に同様
    //    に復元する。
    std::map<Key, Xmm> xmmAlloc;
    Xmm xaRegOf(const mlir::Value& v, bool* ok) {
        if (!v.valid()) { *ok = false; return Xmm::xmm0; }
        auto it = xmmAlloc.find(keyOf(v));
        if (it == xmmAlloc.end()) { *ok = false; return Xmm::xmm0; }
        *ok = true;
        return it->second;
    }
    // 割当てた xmm をスロットから全数復元（call / phi edge copy の後）。
    // 同じフレームスロットを共有する SSA 値（phi スロット併合や
    // warp_yield/if 結果のエイリアス）に同じ xmm を割り当てる。
    // write-through スロットのモデルと一致し、stD→次 ldD がメモリを
    // 経由せずレジスタコピーで済む。
    void unifyXaSlots() {
        std::unordered_map<int32_t, Xmm> bySlot;
        for (auto& kv : xmmAlloc) {
            auto sit = slots.find(kv.first);
            if (sit == slots.end()) continue;
            auto it = bySlot.find(sit->second);
            if (it == bySlot.end())
                bySlot.emplace(sit->second, kv.second);
            else
                kv.second = it->second;
        }
    }
    // elided op の結果はレジスタ割付（xmm/gpr/lsa）から外し、スロット
    // 併合先の値を読むようにする。
    void eraseElidedKeys() {
        for (const mlir::Op* eop : elidedOps) {
            for (uint32_t i = 0; i < eop->resultTypes.size(); ++i) {
                Key k = keyOf(eop->result(i));
                xmmAlloc.erase(k);
                gprAlloc.erase(k);
                lsaGpr.erase(k);
                lsaXmm.erase(k);
            }
        }
    }
    // 同じ (slot, xmm) への重複 reload を避ける。call 後の resetSym で
    // メモリタグが消えるため、スロットを共有する複数キーが同じ xmm を
    // 使っていても Emitter の重複 load 省略が効かない。
    struct XaReloadSet {
        std::vector<std::pair<int32_t, Xmm>> done;
        bool add(int32_t slot, Xmm x) {
            for (const auto& d : done)
                if (d.first == slot && d.second == x) return false;
            done.emplace_back(slot, x);
            return true;
        }
    };
    void xaReloadAll() {
        XaReloadSet seen;
        for (const auto& kv : xmmAlloc) {
            const int32_t s = slotForKey(kv.first);
            if (!seen.add(s, kv.second)) continue;
            e().movsdLoad(kv.second, Reg::rbp, s);
        }
    }
    void xaReloadPhis() {
        // phi（block argument）だけ復元 — edge copy で書き換わるのは
        // phi のスロットだけ。非 phi の値は edge copy では変化しない。
        XaReloadSet seen;
        for (const auto& kv : xmmAlloc) {
            if (!kv.first.blockArg) continue;
            const int32_t s = slotForKey(kv.first);
            if (!seen.add(s, kv.second)) continue;
            e().movsdLoad(kv.second, Reg::rbp, s);
        }
    }
    // stD を経由せずメモリに直接書かれる op 結果（xyo.if の合流コピー、
    // xyo.warp_yield の pass-through コピー）の xmm を復元する。
    // この phi 辺コピーが xa 割付済みの destination スロットを実際に
    // 書き換えるか。全 xa phi が self-slot コピーなら xa レジスタは
    // write-through で既に正しいので xaReloadPhis を省略できる。
    bool xaPhiNeedsReloadOnEdge(const std::vector<mlir::Value>& srcs,
                                const std::vector<mlir::Value>& dstPhis) {
        const size_t n = srcs.size() < dstPhis.size() ? srcs.size()
                                                      : dstPhis.size();
        for (size_t i = 0; i < n; ++i) {
            if (!srcs[i].valid() || !dstPhis[i].valid()) continue;
            bool xa = false;
            const Xmm dr = xaRegOf(dstPhis[i], &xa);
            if (!xa) continue;
            // A slot write by a body result does not automatically update the
            // destination phi's xa register unless that result itself owns the
            // same xmm. Same-key/self-edge needs no reload; same-xmm source was
            // written through to the register; everything else (including a
            // slot-aliased body def without an xa reg) must reload the phi.
            const Key dk = keyOf(dstPhis[i]);
            const Key sk = keyOf(srcs[i]);
            if (sk.owner == dk.owner && sk.index == dk.index &&
                sk.blockArg == dk.blockArg)
                continue;
            bool sxa = false;
            const Xmm sr = xaRegOf(srcs[i], &sxa);
            if (sxa && sr == dr) continue;
            return true;
        }
        return false;
    }
    void xaReloadResults(mlir::Op& op,
                         const std::set<Key>* skipXa = nullptr) {
        XaReloadSet seen;
        for (uint32_t i = 0; i < op.resultTypes.size(); ++i) {
            const mlir::Value v = op.result(i);
            if (!v.valid()) continue;
            bool xa = false;
            Xmm xr = xaRegOf(v, &xa);
            if (xa) {
                const bool skip =
                    skipXa && skipXa->count(keyOf(v)) != 0;
                const int32_t s = slotForKey(keyOf(v));
                if (!skip && seen.add(s, xr))
                    e().movsdLoad(xr, Reg::rbp, s);
            }
            bool ga = false;
            Reg gr = gaRegOf(v, &ga);
            if (ga) e().movMR(gr, Reg::rbp, slotForKey(keyOf(v)));
        }
    }

    // ---- 基本シーケンス（pin 対応: pin された値はレジスタが正） ----
    // xyo.const の boxed bits を r へ。AOT では文字列リテラル
    // （kTagStr|SStr*）を StrLit スロット load + タグ付けに置き換える
    // （生 SStr* は別プロセスで無効なため）。数値/bool/undefined/空文字列
    // （kEmptyStr は定数シングルトン）は従来どおり即値。
    void emitConstBits(mlir::Op& cop, Reg r) {
        const uint64_t bits = static_cast<uint64_t>(cop.attrInt("bits"));
        if (aotMode() && (bits >> 48) == (val::kTagStr >> 48)) {
            SStr* s = reinterpret_cast<SStr*>(bits & val::kPtrMask);
            if (s) {
                const uint32_t sym = aotSymForStrLit(s->view());
                if (sym != UINT32_MAX) {
                    emitAotPtr(Reg::r11, sym);   // r11 = &slotCell
                    e().movMR(r, Reg::r11, 0);   // r = SStr*
                    e().movImm64(Reg::r11,
                                 static_cast<int64_t>(val::kTagStr));
                    e().orRR(r, Reg::r11);       // r = kTagStr | SStr*
                    return;
                }
                error = "aot: strlit intern failed";
                return;
            }
        }
        e().movImm64(r, static_cast<int64_t>(bits));
    }
    void ldI(const mlir::Value& v, Reg r) {
        // 単一使用の定数は const op を emit せず使用点で即値を積む。
        if (v.valid() && v.op && v.op->name == "xyo.const") {
            emitConstBits(*v.op, r);
            return;
        }
        bool la = false;
        Reg lr = lsaGprOf(v, &la);
        if (la) {
            // レジスタ常駐: スロットは書かれていないので必ず reg から読む。
            if (lsaSlotRead())
                e().movMR(r, Reg::rbp, slotOf(v));
            else if (lr != r)
                e().movRR(r, lr);
            return;
        }
        if (isPinned(v)) {
            Reg pr = pinRegOf(v);
            if (pr != r) e().movRR(r, pr);
            return;
        }
        bool ga = false;
        Reg gr = gaRegOf(v, &ga);
        if (ga) {
            if (gr != r) e().movRR(r, gr);
            return;
        }
        e().movMR(r, Reg::rbp, slotOf(v));
    }
    // i32 値のロード＋符号拡張を 1 命令に（mem→reg は movsxd 直接）。
    void ldI32(const mlir::Value& v, Reg r) {
        if (v.valid() && v.op && v.op->name == "xyo.const.i") {
            e().movImm64(r, v.op->attrInt("v"));
            return;
        }
        bool la = false;
        Reg lr = lsaGprOf(v, &la);
        if (la) {
            if (lsaSlotRead())
                e().movsxdMR(r, Reg::rbp, slotOf(v));
            else
                e().movsxd(r, lr);
            return;
        }
        if (isPinned(v)) {
            e().movsxd(r, pinRegOf(v));
            return;
        }
        bool ga = false;
        Reg gr = gaRegOf(v, &ga);
        if (ga) {
            e().movsxd(r, gr);
            return;
        }
        e().movsxdMR(r, Reg::rbp, slotOf(v));
    }
    void loadIntNorm(const mlir::Value& v, Reg r) {
        if (v.type == mlir::Type::i32())
            ldI32(v, r);
        else
            ldI(v, r);
    }
    // デバッグ: 1 で LSA def もスロットへ write-through する（読みは
    // 依然レジスタ）。チェックサムが直るなら「レジスタが壊される」、
    // 直らないなら「def/store 経路か interval 割付自体」にバグがある。
    static bool lsaWriteThrough() {
        static const bool wt = [] {
            const char* v = std::getenv("XYO_NATIVE_LSA_WT");
            return v && v[0] == '1';
        }();
        return wt;
    }
    // デバッグ: 2 なら読みもスロットから（割付は効果を持たない純粋な
    // オーバーヘッドになる — 解析が emit を歪めていないかの対照）。
    static bool lsaSlotRead() {
        static const bool sr = [] {
            const char* v = std::getenv("XYO_NATIVE_LSA_WT");
            return v && v[0] == '2';
        }();
        return sr;
    }

    void stI(const mlir::Value& v, Reg r) {
        bool la = false;
        Reg lr = lsaGprOf(v, &la);
        if (la) {
            // スロットは発行しない（SSA 値は不変・全使用がレジスタ読み）。
            if (lr != r) e().movRR(lr, r);
            if (lsaWriteThrough())
                e().movRM(Reg::rbp, slotOf(v), lr);
            return;
        }
        if (isPinned(v)) {
            Reg pr = pinRegOf(v);
            if (pr != r) e().movRR(pr, r);
            return;
        }
        bool ga = false;
        Reg gr = gaRegOf(v, &ga);
        if (ga) {
            if (gr != r) e().movRR(gr, r);
            e().movRM(Reg::rbp, slotOf(v), gr);
            return;
        }
        e().movRM(Reg::rbp, slotOf(v), r);
    }
    void ldD(const mlir::Value& v, Xmm x) {
        if (v.valid() && v.op && v.op->name == "xyo.const.f64") {
            const mlir::Attr* a = v.op->attr("d");
            double d = 0.0;
            if (a) {
                if (a->isDouble()) d = a->d;
                else if (a->isInt()) d = static_cast<double>(a->i);
            }
            loadDConst(x, d);
            return;
        }
        if (v.valid() && v.op && v.op->name == "xyo.const") {
            // boxed const を f64 として読む経路。タグ付き定数（Fractch の
            // 数値リテラルは数値文字列の text shadow）は生ビットを double
            // とみなすと NaN→heal で 0 になるため、toNumber 意味論で畳む。
            double d = 0.0;
            if (constNum(v, &d)) {
                loadDConst(x, d);
                return;
            }
        }
        bool la = false;
        Xmm lx = lsaXmmOf(v, &la);
        if (la) {
            if (lsaSlotRead())
                e().movsdLoad(x, Reg::rbp, slotOf(v));
            else if (lx != x)
                e().movsdRR(x, lx);
            return;
        }
        if (isPinned(v)) {
            // f64 値を GPR pin している（ビット保持のみ）。
            Reg pr = pinRegOf(v);
            e().movqToXmm(x, pr);
            return;
        }
        bool xa = false;
        Xmm xr = xaRegOf(v, &xa);
        if (xa) {
            if (xr != x) e().movsdRR(x, xr);
            return;
        }
        e().movsdLoad(x, Reg::rbp, slotOf(v));
    }
    void stD(const mlir::Value& v, Xmm x) {
        bool la = false;
        Xmm lx = lsaXmmOf(v, &la);
        if (la) {
            if (lx != x) e().movsdRR(lx, x);
            if (lsaWriteThrough())
                e().movsdStore(Reg::rbp, slotOf(v), lx);
            return;
        }
        if (isPinned(v)) {
            Reg pr = pinRegOf(v);
            e().movqFromXmm(pr, x);
            return;
        }
        bool xa = false;
        Xmm xr = xaRegOf(v, &xa);
        if (xa) {
            // write-through: メモリは常に正しく保ち、レジスタは読み専用
            // の加速コピーにする（call 後の復元が単純で済む）。
            if (xr != x) e().movsdRR(xr, x);
            e().movsdStore(Reg::rbp, slotOf(v), xr);
            return;
        }
        e().movsdStore(Reg::rbp, slotOf(v), x);
    }

    // ---- 定数オペランドの数値取得 ----
    // xyo.const（boxed bits が素の double）または xyo.const.f64 のとき
    // true を返して値を out へ。
    // ---- 定数オペランドの数値取得 ----
    // xyo.const（boxed bits が素の double）または xyo.const.f64 のとき
    // true を返して値を out へ。inline 展開中の xyo.arg は実引数へ解決し、
    // 定数同士の add/sub/mul/div・abs/floor/ceil も畳む（NaN は畳まない）。
    bool constNum(const mlir::Value& v, double* out, int depth = 0) const {
        if (depth > 16 || !v.valid() || !v.op) return false;
        const std::string& n = v.op->name;
        if (n == "xyo.arg" && !inlineStack.empty()) {
            for (auto it = inlineStack.rbegin();
                 it != inlineStack.rend(); ++it) {
                if (it->body != v.op->parent) continue;
                const uint32_t ai =
                    static_cast<uint32_t>(v.op->attrInt("index"));
                if (ai < it->argVals.size() && it->argVals[ai].valid())
                    return constNum(it->argVals[ai], out, depth + 1);
                return false;
            }
            return false;
        }
        if (n == "xyo.const") {
            const uint64_t bits =
                static_cast<uint64_t>(v.op->attrInt("bits"));
            if (static_cast<int64_t>(bits) < kNumBitsLimit) {
                std::memcpy(out, &bits, 8);
                return true;
            }
            // 文字列/ブール定数: to_num は決定的かつ無副作用（文字列の
            // numCache 埋めは結果を変えない）なのでコンパイル時に畳む。
            *out = xyo_to_num(bits);
            return true;
        }
        if (n == "xyo.const.f64") {
            const mlir::Attr* a = v.op->attr("d");
            if (!a) return false;
            if (a->isDouble()) *out = a->d;
            else if (a->isInt()) *out = static_cast<double>(a->i);
            else return false;
            return true;
        }
        if ((n == "xyo.add" || n == "xyo.sub" || n == "xyo.mul" ||
             n == "xyo.div") && v.op->operands.size() >= 2) {
            double a = 0.0, b = 0.0;
            if (!constNum(v.op->operands[0], &a, depth + 1) ||
                !constNum(v.op->operands[1], &b, depth + 1))
                return false;
            double r = 0.0;
            if (n == "xyo.add") r = a + b;
            else if (n == "xyo.sub") r = a - b;
            else if (n == "xyo.mul") r = a * b;
            else r = a / b;
            if (std::isnan(r)) return false;
            *out = r;
            return true;
        }
        if (n == "xyo.mathop" && v.op->operands.size() >= 1) {
            const int64_t fn = v.op->attrInt("op");
            if (fn >= 0 && fn <= 2) {
                double a = 0.0;
                if (!constNum(v.op->operands[0], &a, depth + 1))
                    return false;
                double r = fn == 0 ? std::fabs(a)
                         : fn == 1 ? std::floor(a)
                                   : std::ceil(a);
                if (std::isnan(r)) return false;
                *out = r;
                return true;
            }
        }
        return false;
    }

    // constNum 値なら即値で、それ以外はスロット/ピンから bits を r へ。
    // 数値に変換済みの定数はタグ検査で必ず fast 側へ落ちるようになる。
    // 算術（add/sub/mul/div/mod）はオペランドを toNumber するだけなので
    // 文字列の numCache と同じ結果になり、どんな定数でも畳んでよい。
    void ldBitsConst(const mlir::Value& v, Reg r) {
        double d = 0.0;
        if (constNum(v, &d)) {
            uint64_t b;
            std::memcpy(&b, &d, 8);
            e().movImm64(r, static_cast<int64_t>(b));
            return;
        }
        ldI(v, r);
    }

    // 比較専用（lt/gt/eq/cmp.guarded）: 素の double 定数だけ畳む。
    // 非数値文字列を 0 に畳むと字句比較の意味論が壊れる（Scratch の
    // 比較は両辺が数値的なときだけ数値比較、それ以外は文字列比較）。
    void ldBitsConstCmp(const mlir::Value& v, Reg r) {
        if (v.valid() && v.op && v.op->name == "xyo.const") {
            const uint64_t bits =
                static_cast<uint64_t>(v.op->attrInt("bits"));
            if (static_cast<int64_t>(bits) < kNumBitsLimit) {
                e().movImm64(r, static_cast<int64_t>(bits));
                return;
            }
        }
        ldI(v, r);
    }
    // 数値的文脈専用: 正準数値文字列の定数も数値 bits へ畳む。数値比較では
    // 数値文字列と数値は同値（toString が一致）だが、costume/sound 名の
    // ように文字列/数値を区別する consumer には使わないこと。
    void ldBitsConstNumeric(const mlir::Value& v, Reg r) {
        if (v.valid() && v.op && v.op->name == "xyo.const") {
            const uint64_t bits =
                static_cast<uint64_t>(v.op->attrInt("bits"));
            if (static_cast<int64_t>(bits) < kNumBitsLimit) {
                e().movImm64(r, static_cast<int64_t>(bits));
                return;
            }
            const uint64_t nb = xyo_native_canonical_number(bits);
            if (nb != bits) {
                e().movImm64(r, static_cast<int64_t>(nb));
                return;
            }
        }
        ldI(v, r);
    }

    static bool isPow2Const(double x) {
        // |x| が 2 の冪（正規化数）。frexp は nullptr を取れない環境が
        // あるためビットで判定: 仮数部が 0（指数部は任意だが有限）。
        uint64_t bits;
        std::memcpy(&bits, &x, 8);
        if (!std::isfinite(x)) return false;
        return (bits & 0x000FFFFFFFFFFFFFull) == 0;
    }

    // mod(floor(div(x, K)), M) 融合パターンの判定（preparePrologue の
    // elision と emitArithOp の融合で同一条件を使うため共通化）。
    struct ModFloorDivMatch {
        mlir::Op* mathOp = nullptr;
        mlir::Op* divOp = nullptr;
        mlir::Value x;
        double kd = 0.0;
        int shift = 0;
        uint64_t mask = 0;
    };
    bool matchModFloorDiv(const mlir::Op& op,
                          ModFloorDivMatch* out) const {
        if (op.name != "xyo.mod" || op.operands.size() < 2) return false;
        const mlir::Value& fv = op.operands[0];
        if (!fv.valid() || !fv.op || fv.op->name != "xyo.mathop" ||
            fv.op->operands.size() != 1 || fv.op->attrInt("op") != 1)
            return false;
        const mlir::Value& dv = fv.op->operands[0];
        if (!dv.valid() || !dv.op || dv.op->name != "xyo.div" ||
            dv.op->operands.size() < 2)
            return false;
        double kd = 0.0, md = 0.0;
        if (!constNum(dv.op->operands[1], &kd) ||
            !constNum(op.operands[1], &md))
            return false;
        if (!std::isfinite(kd) || kd < 1.0 || !isPow2Const(kd) ||
            !std::isfinite(md) || md < 1.0 ||
            md > 4503599627370496.0 || std::floor(md) != md ||
            !isPow2Const(md))
            return false;
        uint64_t kb = 0;
        std::memcpy(&kb, &kd, 8);
        const int shift = static_cast<int>((kb >> 52) & 0x7ff) - 1023;
        if (shift < 0 || shift > 52) return false;
        if (out) {
            out->mathOp = fv.op;
            out->divOp = dv.op;
            out->x = dv.op->operands[0];
            out->kd = kd;
            out->shift = shift;
            out->mask = static_cast<uint64_t>(md) - 1ULL;
        }
        return true;
    }

    // ---- Scratch mod の f64 インライン実装（lower_llvm.cpp の
    // emitModF64 の移植）。入力 xmm0 = n（f64）、除数は定数 d。
    // 結果は xmm0。破壊: rax/rcx/rdx/r10/r11, xmm1..xmm3。
    // other へは「整数/2冪 fast path が適用できない」場合に分岐する
    // （呼出し側は other で汎用経路を emit する）。other は null 可
    // （その場合整数パス非対象の除数でも必ずインラインで完結する
    // pow2 経路だけを使う前提で呼ぶこと）。
    // smallInt: 1 <= d <= 2^31-1 の整数（i32 srem/and 経路）。
    void emitModConstF64(double d, Emitter::Label other,
                         bool inputIntegerKnown = false) {
        const int64_t di = static_cast<int64_t>(d);
        const bool smallInt =
            d >= 1.0 && d <= 2147483647.0 && std::floor(d) == d;
        if (smallInt) {
            // n が整数かつ |n| <= 2^52 なら整数パス、それ以外は other。
            // 除数はコンパイル時定数なので m 側の整数/範囲/非零検査は不要。
            Emitter::Label copysignChk = e().newLabel();
            Emitter::Label convert = e().newLabel();
            Emitter::Label neg0 = e().newLabel();
            Emitter::Label modDone = e().newLabel();
            if (!inputIntegerKnown) {
                // trunc(n) == n か（NaN は unordered で落ちる）。
                e().roundsd(Xmm::xmm1, Xmm::xmm0, 3);
                e().ucomisd(Xmm::xmm1, Xmm::xmm0);
                e().jcc(Cond::p, other);
                e().jcc(Cond::ne, other);
            }
            // |n| <= 2^52 を bits の unsigned 比較で行う（符号ビットを
            // 落とした 2*bits と 2*bits(2^52) を比較）。NaN/Inf/範囲外は
            // ここで other へ落ちる。
            e().movqFromXmm(Reg::rax, Xmm::xmm0);
            e().shlImm(Reg::rax, 1);
            e().movImm64(Reg::rcx,
                         static_cast<int64_t>(0x8660000000000000ull));
            e().cmpRR(Reg::rax, Reg::rcx);
            e().jcc(Cond::a, other);
            e().cvttsd2si(Reg::rax, Xmm::xmm0);
            if ((di & (di - 1)) == 0) {
                // 2 冪: and が床剰余を直接与える（二の補数の下位ビット）。
                e().andImm(Reg::rax, static_cast<int32_t>(di - 1));
            } else {
                // n>=0 は magic multiply で床商を求め、r=n-q*d を
                // 1 回補正して [0,d) に収める（n<0 は従来の idiv 経路）。
                // M = ceil(2^64/d) なので q は真の商か +1 のみ。
                uint64_t M = static_cast<uint64_t>(
                    (((__uint128_t)1 << 64) + (uint64_t)di - 1) /
                    (uint64_t)di);
                Emitter::Label negPath = e().newLabel();
                Emitter::Label mergePath = e().newLabel();
                Emitter::Label posR = e().newLabel();
                e().testRR(Reg::rax, Reg::rax);
                e().jcc(Cond::s, negPath);
                e().movRR(Reg::r10, Reg::rax);
                e().movImm64(Reg::rcx, static_cast<int64_t>(M));
                e().mulReg(Reg::rcx);
                e().movImm32signext(Reg::rcx, static_cast<int32_t>(di));
                e().imulRR(Reg::rdx, Reg::rcx);
                e().subRR(Reg::r10, Reg::rdx);
                e().testRR(Reg::r10, Reg::r10);
                e().jcc(Cond::ns, posR);
                e().addRR(Reg::r10, Reg::rcx);
                e().bind(posR);
                e().movRR(Reg::rax, Reg::r10);
                e().jmp(mergePath);
                e().bind(negPath);
                e().cqo();
                e().movImm32signext(Reg::rcx, static_cast<int32_t>(di));
                e().idivReg(Reg::rcx);
                e().movRR(Reg::rax, Reg::rdx);
                e().testRR(Reg::rax, Reg::rax);
                e().jcc(Cond::ge, mergePath);
                e().addRR(Reg::rax, Reg::rcx);
                e().bind(mergePath);
            }
            e().bind(copysignChk);
            // rem == 0 なら copysign(0, n)（-0.0 の保存、LLVM と同じ）。
            e().testRR(Reg::rax, Reg::rax);
            e().jcc(Cond::nz, convert);
            e().movqFromXmm(Reg::r10, Xmm::xmm0);
            e().shlImm(Reg::r10, 1);
            e().jcc(Cond::b, neg0); // CF = 符号ビット
            e().xorpdZero(Xmm::xmm0);
            e().jmp(modDone);
            e().bind(neg0);
            e().movImm64(Reg::rax,
                         static_cast<int64_t>(0x8000000000000000ull));
            e().movqToXmm(Xmm::xmm0, Reg::rax);
            e().jmp(modDone);
            e().bind(convert);
            e().cvtsi2sd(Xmm::xmm0, Reg::rax);
            e().bind(modDone);
            return;
        }
        // ---- 2 冪（|d| >= 1）の f64 正確経路: r0 = n - d*trunc(n/d) ----
        double ad = std::fabs(d);
        const bool pow2 = ad >= 1.0 && isPow2Const(ad);
        if (!pow2) {
            // 呼出し側はこの形状では呼ばない前提。
            e().jmp(other);
            return;
        }
        // 1/d は pow2 なので正確（ただし d が denormal 級だと inf に
        // なる — LLVM と同じくその場合は除算にフォールバック）。
        const double inv = 1.0 / d;
        const bool invOk = std::isfinite(inv);
        Emitter::Label r0nz = e().newLabel();
        Emitter::Label notNegZeroIn = e().newLabel();
        Emitter::Label signDone = e().newLabel();
        Emitter::Label neg0 = e().newLabel();
        Emitter::Label noFix = e().newLabel();
        // xmm1 = q = n * (1/d)
        loadDConst(Xmm::xmm1, invOk ? inv : 0.0);
        if (!invOk) {
            // 除算にフォールバック: xmm1 = n / d
            loadDConst(Xmm::xmm2, d);
            e().movsdRR(Xmm::xmm1, Xmm::xmm0);
            e().divsd(Xmm::xmm1, Xmm::xmm2);
        } else {
            e().mulsd(Xmm::xmm1, Xmm::xmm0);
        }
        // xmm2 = trunc(q)
        e().roundsd(Xmm::xmm2, Xmm::xmm1, 3);
        // xmm3 = d * trunc(q)
        loadDConst(Xmm::xmm3, d);
        e().mulsd(Xmm::xmm3, Xmm::xmm2);
        // xmm1 = r0 = n - d*trunc(q)  （xmm0 に n を残す）
        e().movsdRR(Xmm::xmm1, Xmm::xmm0);
        e().subsd(Xmm::xmm1, Xmm::xmm3);
        // r0 == 0 なら signed zero: n<0 → -0.0、n が -0.0 なら n そのもの。
        e().xorpdZero(Xmm::xmm3);
        e().ucomisd(Xmm::xmm1, Xmm::xmm3);
        e().jcc(Cond::p, r0nz);   // unordered（NaN）は signed-zero 不適用
        e().jcc(Cond::ne, r0nz);
        // signedZero の決定: まず n < 0 ?
        e().ucomisd(Xmm::xmm0, Xmm::xmm3);
        // CF: n<0 or unordered。ここでの n<0 判定は ordered でよいが、
        // -0.0 入力の上書きが後段であるので NaN はどちらでも同値になる
        // （NaN 入力では r0 が NaN でこの経路に来ない）。
        e().jcc(Cond::b, neg0);
        // n が -0.0 ビットなら signedZero = n
        e().movqFromXmm(Reg::r10, Xmm::xmm0);
        e().movImm64(Reg::r11,
                     static_cast<int64_t>(0x8000000000000000ull));
        e().cmpRR(Reg::r10, Reg::r11);
        e().jcc(Cond::ne, notNegZeroIn);
        e().movsdRR(Xmm::xmm1, Xmm::xmm0);
        e().jmp(signDone);
        e().bind(notNegZeroIn);
        e().xorpdZero(Xmm::xmm1);
        e().jmp(signDone);
        e().bind(neg0);
        e().movImm64(Reg::rax,
                     static_cast<int64_t>(0x8000000000000000ull));
        e().movqToXmm(Xmm::xmm1, Reg::rax);
        e().bind(signDone);
        e().bind(r0nz);
        // qc = r0 * (1/d)（または r0 / d）。qc < 0 なら r0 += d。
        if (invOk) {
            loadDConst(Xmm::xmm2, inv);
            e().movsdRR(Xmm::xmm3, Xmm::xmm1);
            e().mulsd(Xmm::xmm3, Xmm::xmm2);
        } else {
            loadDConst(Xmm::xmm2, d);
            e().movsdRR(Xmm::xmm3, Xmm::xmm1);
            e().divsd(Xmm::xmm3, Xmm::xmm2);
        }
        e().xorpdZero(Xmm::xmm2);
        e().ucomisd(Xmm::xmm3, Xmm::xmm2);
        // OLT: unordered は補正しない（LLVM FCmpOLT と同じ）。
        // ucomisd では unordered で CF=1 になるため jb では誤補正する。
        // ordered-less は CF=1 かつ PF=0。
        e().jcc(Cond::p, noFix);
        e().jcc(Cond::ae, noFix);
        loadDConst(Xmm::xmm2, d);
        e().addsd(Xmm::xmm1, Xmm::xmm2);
        e().bind(noFix);
        e().movsdRR(Xmm::xmm0, Xmm::xmm1);
    }

    // ---- 実行時整数 mod（lower_llvm.cpp の mod.c32/intfast の一般化）。
    // xmm0 = n、xmm1 = m（f64、ヒール済み）。両辺が |x| <= 2^52 の整数で
    // m != 0 なら i64 srem + 床補正 + copysign(0,n) でインライン完結。
    // それ以外は other へ（bits は呼出し側が退避済みの前提）。
    // 破壊: rax/rcx/rdx/r10/r11, xmm2/xmm3。出力 xmm0。
    void emitModIntRuntime(Emitter::Label other) {
        Emitter::Label convert = e().newLabel();
        Emitter::Label neg0 = e().newLabel();
        Emitter::Label noCorr = e().newLabel();
        Emitter::Label modDone = e().newLabel();
        // n が整数か
        e().roundsd(Xmm::xmm2, Xmm::xmm0, 3);
        e().ucomisd(Xmm::xmm2, Xmm::xmm0);
        e().jcc(Cond::p, other);
        e().jcc(Cond::ne, other);
        // m が整数か
        e().roundsd(Xmm::xmm2, Xmm::xmm1, 3);
        e().ucomisd(Xmm::xmm2, Xmm::xmm1);
        e().jcc(Cond::p, other);
        e().jcc(Cond::ne, other);
        // m != 0（整数なので NaN は無い。+0/-0 ともに除数不適格）
        e().xorpdZero(Xmm::xmm3);
        e().ucomisd(Xmm::xmm1, Xmm::xmm3);
        e().jcc(Cond::e, other);
        // |n| <= 2^52
        loadDConst(Xmm::xmm3, 4503599627370496.0);
        e().movqFromXmm(Reg::rax, Xmm::xmm0);
        e().shlImm(Reg::rax, 1);
        e().shrImm(Reg::rax, 1);
        e().movqToXmm(Xmm::xmm2, Reg::rax);
        e().ucomisd(Xmm::xmm2, Xmm::xmm3);
        e().jcc(Cond::a, other);
        // |m| <= 2^52
        e().movqFromXmm(Reg::rax, Xmm::xmm1);
        e().shlImm(Reg::rax, 1);
        e().shrImm(Reg::rax, 1);
        e().movqToXmm(Xmm::xmm2, Reg::rax);
        e().ucomisd(Xmm::xmm2, Xmm::xmm3);
        e().jcc(Cond::a, other);
        // i64 変換。srem は |n| <= 2^52 で桁あふれしない。
        e().cvttsd2si(Reg::r10, Xmm::xmm0);   // r10 = n
        e().cvttsd2si(Reg::rcx, Xmm::xmm1);   // rcx = m
        e().movRR(Reg::rax, Reg::r10);
        e().cqo();
        e().idivReg(Reg::rcx);                // rdx = srem
        // 床補正: rem != 0 かつ符号(rem) != 符号(m) なら rem += m。
        e().movRR(Reg::rax, Reg::rdx);        // rax = rem
        e().testRR(Reg::rdx, Reg::rdx);
        e().jcc(Cond::e, convert);            // rem == 0 は copysign 判定へ
        e().movRR(Reg::r11, Reg::rdx);
        e().xorRR(Reg::r11, Reg::rcx);
        e().shlImm(Reg::r11, 1);              // CF = 符号ビット xor
        e().jcc(Cond::ae, noCorr);            // 符号一致（CF=0）
        e().addRR(Reg::rax, Reg::rcx);
        e().bind(noCorr);
        // rem != 0: 整数を f64 へ
        e().cvtsi2sd(Xmm::xmm0, Reg::rax);
        e().jmp(modDone);
        // rem == 0: copysign(0, n)
        e().bind(convert);
        e().movqFromXmm(Reg::r10, Xmm::xmm0);
        e().shlImm(Reg::r10, 1);              // CF = n の符号
        e().jcc(Cond::b, neg0);
        e().xorpdZero(Xmm::xmm0);
        e().jmp(modDone);
        e().bind(neg0);
        e().movImm64(Reg::rax,
                     static_cast<int64_t>(0x8000000000000000ull));
        e().movqToXmm(Xmm::xmm0, Reg::rax);
        e().bind(modDone);
    }

    // bits→toNumber 意味論で xmm0 へ。plain double は bitcast、数値文字列は
    // numCache 直読み、未キャッシュ/非数値は xyo_to_num へ。全経路 done へ。
    void emitToNumFromBits(Emitter::Label done) {
        Emitter& em = e();
        Emitter::Label tagged = em.newLabel();
        Emitter::Label nonStr = em.newLabel();
        Emitter::Label zero = em.newLabel();
        Emitter::Label cacheHit = em.newLabel();
        em.movImm64(Reg::rcx, static_cast<int64_t>(kNumBitsLimit));
        em.cmpRR(Reg::rax, Reg::rcx);
        em.jcc(Cond::ge, tagged);
        em.movqToXmm(Xmm::xmm0, Reg::rax);
        em.jmp(done);
        em.bind(tagged);
        em.movRR(Reg::rcx, Reg::rax);
        em.shrImm(Reg::rcx, 48);
        // kTagStr >> 48 = 0x7ff9 は imm32 に収まる。
        em.cmpImm(Reg::rcx,
                  static_cast<int32_t>(val::kTagStr >> 48));
        em.jcc(Cond::ne, nonStr);
        em.movRR(Reg::rcx, Reg::rax);
        em.shlImm(Reg::rcx, 16);
        em.shrImm(Reg::rcx, 16);
        em.testRR(Reg::rcx, Reg::rcx);
        em.jcc(Cond::e, zero);
        em.movMR32(Reg::rdx, Reg::rcx,
                   static_cast<int32_t>(offsetof(SStr, numState)));
        // 数値キャッシュ済み (state==1) を最短経路に。
        em.cmpImm(Reg::rdx, 1);
        em.jcc(Cond::e, cacheHit);
        em.testRR(Reg::rdx, Reg::rdx);
        em.jcc(Cond::e, nonStr);
        em.cmpImm(Reg::rdx, 2);
        em.jcc(Cond::e, zero);
        em.bind(cacheHit);
        em.movsdLoad(Xmm::xmm0, Reg::rcx,
                     static_cast<int32_t>(offsetof(SStr, numCache)));
        em.jmp(done);
        em.bind(zero);
        em.xorpdZero(Xmm::xmm0);
        em.jmp(done);
        em.bind(nonStr);
        em.movRR(Reg::rdi, Reg::rax);
        callSym((void*)&xyo_to_num);
        em.jmp(done);
    }
    void storeResult(const mlir::Value& v) {
        if (v.type == mlir::Type::f64())
            stD(v, Xmm::xmm0);
        else
            stI(v, Reg::rax);
    }

    // i32 型 SSA のレジスタ値を 64bit へ符号拡張して正規化する。
    void normInt(const mlir::Value& v, Reg r) {
        if (v.type == mlir::Type::i32()) e().movsxd(r, r);
    }

    // A/B 計測用: XYO_NATIVE_NOHEAL=1 で heal を emit しない（不正確）。
    static bool noHealEnv() {
        static const bool on = [] {
            const char* v = std::getenv("XYO_NATIVE_NOHEAL");
            return v && v[0] == '1';
        }();
        return on;
    }
    // xmm の生 NaN を 0.0 へ heal（toNumber 境界の意味論）。
    // 分岐なし版: mask = (x==x ordered ? all-ones : 0)、x &= mask。
    // ラベルを挟まないので emitter のシンボリック追跡（同一値の再ロード
    // 除去）が op をまたいで生き残り、直線的な .f チェーンの余分な
    // movsd ロードが消える。scratch は xmm3（heal 対象は常に xmm0/1）。
    void healXmm(Xmm x) {
        if (noHealEnv()) return;
        // 分岐版: 通常の非 NaN では ucomisd + 予測分岐だけ。旧 branchless
        // 版は movsd/cmpordpd/andpd が f64 チェーンに乗り、マイクロリード
        // のような加算キャリー鎖でレイテンシを伸ばしていた。
        Emitter::Label ok = e().newLabel();
        e().ucomisd(x, x);
        e().jcc(Cond::np, ok); // ordered（非 NaN）
        e().xorpdZero(x);      // NaN → +0.0
        e().bind(ok);
    }
    // !xyo.f64 値が有限と静的証明できるか（そこから non-NaN も導ける）。
    bool f64IsFinite(const mlir::Value& v, int depth = 0) const {
        if (depth > 32 || !v.valid() || !v.op) return false;
        const std::string& n = v.op->name;
        if (n == "xyo.const.f64") {
            const mlir::Attr* a = v.op->attr("d");
            if (!a) return false;
            if (a->isDouble()) return std::isfinite(a->d);
            if (a->isInt()) return true;
            return false;
        }
        if (n == "xyo.to_num" || n == "xyo.to_num.d") {
            if (v.op->operands.empty() || !v.op->operands[0].valid())
                return false;
            const mlir::Value& in = v.op->operands[0];
            if (in.op && in.op->name == "xyo.from_int") return true;
            double d = 0.0;
            if (constNum(in, &d)) return std::isfinite(d);
            return false;
        }
        return false;
    }
    // !xyo.f64 が整数値（常に floor(v)==v）と静的証明できるか。
    // NaN/Inf は範囲検査側で落ちるので、ここでは有限性までは要求しない。
    bool f64IsIntegerValued(const mlir::Value& v, int depth = 0) const {
        if (depth > 32 || !v.valid() || !v.op) return false;
        const std::string& n = v.op->name;
        if (n == "xyo.const.f64") {
            const mlir::Attr* a = v.op->attr("d");
            if (!a) return false;
            if (a->isDouble())
                return std::isfinite(a->d) &&
                       std::floor(a->d) == a->d;
            if (a->isInt()) return true;
            return false;
        }
        if (n == "xyo.from_int" || n == "xyo.from_int.i") return true;
        if (n == "xyo.to_num" || n == "xyo.to_num.d") {
            if (v.op->operands.empty() || !v.op->operands[0].valid())
                return false;
            const mlir::Value& in = v.op->operands[0];
            if (in.op && in.op->name == "xyo.from_int") return true;
            double d = 0.0;
            if (constNum(in, &d))
                return std::isfinite(d) && std::floor(d) == d;
            return false;
        }
        if (n == "xyo.add.f" || n == "xyo.sub.f" || n == "xyo.mul.f") {
            if (v.op->operands.size() < 2) return false;
            return f64IsIntegerValued(v.op->operands[0], depth + 1) &&
                   f64IsIntegerValued(v.op->operands[1], depth + 1);
        }
        if (n == "xyo.round.f" || n == "xyo.round")
            return true;
        if (n == "xyo.warp_yield") {
            if (v.index < v.op->operands.size() &&
                v.op->operands[v.index].type == mlir::Type::f64())
                return f64IsIntegerValued(v.op->operands[v.index],
                                          depth + 1);
            return false;
        }
        if (n == "xyo.select.f64") {
            if (v.op->operands.size() < 3) return false;
            return f64IsIntegerValued(v.op->operands[1], depth + 1) &&
                   f64IsIntegerValued(v.op->operands[2], depth + 1);
        }
        return false;
    }
    // !xyo.value の bits が素の数値（数値タグ・NaN でない）と静的証明
    // できるか。numericBitsGuaranteed に加え、非 NaN な f64 を箱化する
    // box.f/from_num も対象（box の NaN 正規化は kNan を作るため、非 NaN
    // 証明があるときだけ）。
    bool boxedNumericBitsGuaranteed(const mlir::Value& v) const {
        if (numericBitsGuaranteed(v)) return true;
        if (isNonNanNormalizedResult(v)) return true;
        if (!v.valid() || !v.op) return false;
        const std::string& n = v.op->name;
        if ((n == "xyo.box.f" || n == "xyo.from_num") &&
            v.op->operands.size() == 1 &&
            f64IsNonNan(v.op->operands[0]))
            return true;
        return false;
    }
    // !xyo.f64 の producer が非 NaN と静的証明できるか（toNumber 意味論を
    // 通す値・有限値・inf-inf を除く加減算など）。true なら toNumber 境界の
    // heal を省略できる。
    bool f64IsNonNan(const mlir::Value& v, int depth = 0) const {
        if (depth > 32 || !v.valid()) return false;
        if (v.isBlockArg()) {
            if (nonNanAssumed.count(keyOf(v))) return true;
            return false;
        }
        if (!v.op) return false;
        const std::string& n = v.op->name;
        if (n == "xyo.to_num" || n == "xyo.to_num.d" ||
            n == "xyo.list.item.num" || n == "xyo.list.item.num.i")
            return true;
        if (n == "xyo.const.f64") {
            const mlir::Attr* a = v.op->attr("d");
            if (!a) return false;
            if (a->isDouble()) return !std::isnan(a->d);
            if (a->isInt()) return true;
            return false;
        }
        if (n == "xyo.add.f" || n == "xyo.sub.f") {
            if (v.op->operands.size() < 2) return false;
            const mlir::Value& a = v.op->operands[0];
            const mlir::Value& b = v.op->operands[1];
            // 片側が有限なら、もう片側が ±Inf でも inf-inf だけが NaN を
            // 生む。有限側があるのでその組み合わせは起きない。
            if (f64IsFinite(a, depth + 1) &&
                f64IsNonNan(b, depth + 1))
                return true;
            if (f64IsFinite(b, depth + 1) &&
                f64IsNonNan(a, depth + 1))
                return true;
            return false;
        }
        if (n == "xyo.mul.f") {
            if (v.op->operands.size() < 2) return false;
            // 有限×有限は overflow で ±Inf になり得るが NaN にはならない
            // （0×Inf の組み合わせが無い）。
            return f64IsFinite(v.op->operands[0], depth + 1) &&
                   f64IsFinite(v.op->operands[1], depth + 1);
        }
        if (n == "xyo.round.f") {
            return !v.op->operands.empty() &&
                   f64IsNonNan(v.op->operands[0], depth + 1);
        }
        if (n == "xyo.warp_yield") {
            // 非ハンドオフは operand の pass-through、ハンドオフは to_num
            // （非NaN）。operand が非NaN ならどちらの経路も非NaN。
            if (v.index < v.op->operands.size() &&
                v.op->operands[v.index].type == mlir::Type::f64())
                return f64IsNonNan(v.op->operands[v.index], depth + 1);
            return false;
        }
        if (n == "xyo.select.f64") {
            if (v.op->operands.size() < 3) return false;
            return f64IsNonNan(v.op->operands[1], depth + 1) &&
                   f64IsNonNan(v.op->operands[2], depth + 1);
        }
        if (n == "xyo.if") {
            // 両分岐の yield が同じ index の f64 を非NaN で返すなら非NaN。
            if (v.index >= v.op->regions.size() || !v.op->regions[v.index])
                return false;
            mlir::Block* thenB = v.op->regions[0]->entry();
            mlir::Block* elseB = v.op->regions.size() > 1
                                     ? v.op->regions[1]->entry()
                                     : nullptr;
            if (!thenB || !elseB) return false;
            mlir::Op* ty = thenB->lastOp();
            mlir::Op* ey = elseB->lastOp();
            if (!ty || !ey) return false;
            if (v.index >= ty->operands.size() ||
                v.index >= ey->operands.size())
                return false;
            return f64IsNonNan(ty->operands[v.index], depth + 1) &&
                   f64IsNonNan(ey->operands[v.index], depth + 1);
        }
        return false;
    }
    void loadF64Healed(const mlir::Value& v, Xmm x) {
        ldD(v, x);
        if (f64IsNonNan(v)) return;
        healXmm(x);
    }
    void assumeLoopArgsNonNan(
        const std::vector<mlir::Value>& args,
        const std::vector<std::vector<mlir::Value>>& incomingSets);
    // while の before/body 両 group を同時に固定点化する（body arg を
    // 参照する backedge 値と、before arg を参照する body  incoming を
    // 相互に仮定して non-NaN を証明する）。
    void assumeLoopArgsNonNan2(
        const std::vector<mlir::Value>& args1,
        const std::vector<std::vector<mlir::Value>>& incomingSets1,
        const std::vector<mlir::Value>& args2,
        const std::vector<std::vector<mlir::Value>>& incomingSets2);

    // !xyo.bool 規格の truthy 化: false は raw 0 と box 済み kFalse のみ、
    // それ以外（raw 1 / box kTrue / 非 0）は true。結果は rax = 0/1。
    void loadBool(const mlir::Value& v) {
        // !xyo.bool 値は全 producer が 0/1 に正規化して格納している
        // （setcc+movzx / xor 1 / and-or）。kFalse 判定の 10 命令ほどを
        // 省き、raw 0/1 をそのまま返す。
        if (v.type == mlir::Type::boolean()) {
            ldI(v, Reg::rax);
            return;
        }
        ldI(v, Reg::rax);
        e().movImm64(Reg::rdx, static_cast<int64_t>(kFalseBits));
        e().cmpRR(Reg::rax, Reg::rdx);
        Emitter::Label isFalse = e().newLabel();
        Emitter::Label nonzero = e().newLabel();
        Emitter::Label done = e().newLabel();
        e().jcc(Cond::e, isFalse);       // rax == kFalse → false
        e().testRR(Reg::rax, Reg::rax);
        e().jcc(Cond::ne, nonzero);      // rax != 0 → true
        e().jmp(isFalse);                // rax == 0 → false
        e().bind(nonzero);
        e().movImm32signext(Reg::rax, 1);
        e().jmp(done);
        e().bind(isFalse);
        e().movImm32signext(Reg::rax, 0);
        e().bind(done);
    }

    void loadDConst(Xmm x, double d) {
        uint64_t bits;
        static_assert(sizeof(bits) == sizeof(d));
        std::memcpy(&bits, &d, 8);
        e().movImm64(Reg::rax, static_cast<int64_t>(bits));
        e().movqToXmm(x, Reg::rax);
    }

    // リスト索引オペランドのコンパイル時解析。LLVM lower_llvm.cpp の
    // indexF と同じく、(1) xyo.const は to_num をコンパイル時に畳んで
    // trunc(idx)-1 を定数化、(2) xyo.box.f producer は数値影 f64 を直接
    // 使って箱化→タグ検査の往復を省く。
    struct ListIndexPlan {
        enum Kind { Runtime, Const, BoxF, FromInt } kind = Runtime;
        uint64_t uoff = 0;       // Const: (uint64)(trunc(d) - 1)
        bool fastPossible = false; // Const: uoff < 2^32（len は u32）
        const mlir::Value* f64v = nullptr; // BoxF: 数値影 f64
        const mlir::Value* intv = nullptr; // FromInt: i32/i64 operand
    };
    ListIndexPlan planListIndex(const mlir::Value& v) const {
        ListIndexPlan p;
        static const bool noFold = [] {
            const char* e = std::getenv("XYO_NATIVE_NOIDXFOLD");
            return e && e[0] == '1';
        }();
        if (noFold) return p;
        double d = 0.0;
        if (v.valid() && constNum(v, &d)) {
            p.kind = ListIndexPlan::Const;
            int64_t i0;
            if (std::isnan(d) || d >= 9223372036854775808.0 ||
                d < -9223372036854775808.0)
                i0 = static_cast<int64_t>(0x8000000000000000ull);
            else
                i0 = static_cast<int64_t>(d);
            p.uoff = static_cast<uint64_t>(i0) - 1ull;
            p.fastPossible = p.uoff < 0x100000000ull;
            if (!p.fastPossible) {
                // toNumber が NaN/範囲外の定数（"last"/"all"/"random"/"any"
                // などの特殊文字列や範囲外の数値文字列）は helper の
                // 意味論に委ねる（fast path の bounds check では扱えない）。
                p.kind = ListIndexPlan::Runtime;
                return p;
            }
            return p;
        }
        if (v.valid() && v.op && v.op->name == "xyo.box.f" &&
            !v.op->operands.empty() && v.op->operands[0].valid()) {
            p.kind = ListIndexPlan::BoxF;
            p.f64v = &v.op->operands[0];
            return p;
        }
        if (v.valid() && v.op && v.op->name == "xyo.from_int" &&
            v.op->operands.size() == 1 && v.op->operands[0].valid() &&
            (v.op->operands[0].type == mlir::Type::i32() ||
             v.op->operands[0].type == mlir::Type::i64())) {
            p.kind = ListIndexPlan::FromInt;
            p.intv = &v.op->operands[0];
        }
        return p;
    }
    // SSA 値のスロットが現時点で有効か（slot 書き込みがあるか）。
    // pin / LSA はレジスタのみが正でスロット stale。ga(xa) は write-through
    // なのでスロットも有効。
    bool slotWritableValue(const mlir::Value& v) {
        if (isPinned(v)) return false;
        bool la = false;
        (void)lsaGprOf(v, &la);
        if (la) return false;
        (void)lsaXmmOf(v, &la);
        if (la) return false;
        return true;
    }
    // このリスト ptr 値のヘッダキャッシュが有効なら返す。
    const ListHdrSlots* listHdrFor(const mlir::Value& listPtr,
                                   uint32_t* outVarIdx = nullptr) const {
        if (!listPtr.valid() || !listPtr.op) return nullptr;
        auto it = directListPtr.find(listPtr.op);
        if (it == directListPtr.end()) return nullptr;
        auto hit = funcListHdr.find(it->second);
        if (hit == funcListHdr.end()) return nullptr;
        if (outVarIdx) *outVarIdx = it->second;
        return &hit->second;
    }
    // 直接呼出し先が、この関数の funcListHdr に載っているリストの
    // 構造（len/items/extra）を変更し得るか、または yield して他スレッドに
    // 変更させ得るか。変更/yield が無いと証明できたら call 後の
    // reloadFuncListHdr を省略できる。inline 展開される call も含めて
    // モジュール内関数を再帰走査する（未知関数・深い再帰は保守的に true）。
    bool callMayInvalidateListHdr(const std::string& calleeName) const {
        if (funcListHdr.empty()) return false;
        if (!sh || !sh->mod) return true;
        std::unordered_set<std::string> cachedIds;
        for (const auto& kv : funcListHdr) {
            const uint32_t vi = kv.first;
            if (vi < sh->slotDefs.size())
                cachedIds.insert(sh->slotDefs[vi].id);
        }
        std::unordered_set<std::string> visiting;
        std::function<bool(mlir::Block&, int)> scanBlk;
        std::function<bool(const std::string&, int)> scanFn;
        scanBlk = [&](mlir::Block& b, int depth) -> bool {
            if (depth > 16) return true;
            for (mlir::Op* op : b.ops) {
                const std::string& n = op->name;
                if (n == "xyo.yield" || n == "xyo.loop_yield" ||
                    n == "xyo.warp_yield" || n == "xyo.wait" ||
                    n == "xyo.wait_until" || n == "xyo.bcastwait" ||
                    n == "xyo.stop" || n == "xyo.empty_repeat" ||
                    n == "xyo.compat.call" || n == "xyo.compat.get" ||
                    n == "xyo.direct" || n == "xyo.direct.get" ||
                    n == "xyo.parfor.try" || n == "xyo.parfor.wait" ||
                    n == "xyo.while" || n == "xyo.repeat" ||
                    n == "xyo.forever" || n == "xyo.parfor")
                    return true;
                if (n == "xyo.list.add" || n == "xyo.list.insert" ||
                    n == "xyo.list.delete" || n == "xyo.list.deleteall") {
                    if (!op->operands.empty() && op->operands[0].valid() &&
                        op->operands[0].op &&
                        op->operands[0].op->name == "xyo.list.ptr") {
                        const std::string id(
                            op->operands[0].op->attrStr("id"));
                        if (cachedIds.count(id)) return true;
                    } else {
                        return true;
                    }
                }
                if (n == "xyo.call") {
                    if (scanFn(std::string(op->attrStr("callee")),
                               depth + 1))
                        return true;
                }
                for (auto& r : op->regions)
                    if (r)
                        for (auto& rb : r->blocks)
                            if (scanBlk(*rb, depth + 1)) return true;
            }
            return false;
        };
        scanFn = [&](const std::string& fn, int depth) -> bool {
            if (depth > 16) return true;
            mlir::Module::Function* cf = sh->mod->function(fn);
            if (!cf || !cf->body) return true;
            if (!visiting.insert(fn).second) return false;
            const bool r = scanBlk(*cf->body, depth);
            visiting.erase(fn);
            return r;
        };
        return scanFn(calleeName, 0);
    }
    // キャッシュを SList* から再読込する。r10/r11 のみを破壊する
    // （rax/xmm0 の戻り値や xa/pin レジスタを保護する）。
    void reloadFuncListHdr() {
        if (funcListHdr.empty()) return;
        constexpr int32_t kExtraOff =
            static_cast<int32_t>(offsetof(xyo::SList, extra));
        constexpr int32_t kLenOff =
            static_cast<int32_t>(offsetof(xyo::SList, len));
        constexpr int32_t kItemsOff =
            static_cast<int32_t>(offsetof(xyo::SList, items));
        for (const auto& kv : funcListHdr) {
            auto ls = listDataSlots.find(kv.first);
            if (ls == listDataSlots.end()) continue;
            const ListHdrSlots& hs = kv.second;
            Emitter::Label skip = e().newLabel();
            e().movMR(Reg::r10, Reg::rbp, ls->second);
            e().movImm(Reg::r11, 0);
            e().movRM(Reg::rbp, hs.okSlot, Reg::r11);
            // ok=0 のとき len=0/items=0 にしておくと、header ok 検査を
            // 省く reads は必ず bounds 失敗で slow へ落ちる。
            e().movRM(Reg::rbp, hs.lenSlot, Reg::r11);
            e().movRM(Reg::rbp, hs.itemsSlot, Reg::r11);
            e().testRR(Reg::r10, Reg::r10);
            e().jcc(Cond::z, skip);
            e().movMR(Reg::r11, Reg::r10, kExtraOff);
            e().testRR(Reg::r11, Reg::r11);
            e().jcc(Cond::nz, skip);
            e().movMR32(Reg::r11, Reg::r10, kLenOff);
            e().movRM(Reg::rbp, hs.lenSlot, Reg::r11);
            e().movMR(Reg::r11, Reg::r10, kItemsOff);
            e().movRM(Reg::rbp, hs.itemsSlot, Reg::r11);
            e().movImm(Reg::r11, 1);
            e().movRM(Reg::rbp, hs.okSlot, Reg::r11);
            e().bind(skip);
        }
    }
    // ================= AOT relocation emit =================
    // sh->aotBuild/aotScript が非 null のとき、ポインタ埋め込みは
    // 「imm64=0 を emit + relocation 記録」へ切り替わる。解決は
    // addObjectFile 時にシンボル名/スロット/データ index から行う。
    bool aotMode() const { return sh && sh->aotBuild && sh->aotScript; }

    void aotReloc(uint32_t symIdx, int64_t addend) {
        if (!aotMode()) return;
        const int64_t at = e().lastImm64At();
        if (at < 0) {
            error = "aot: relocation without imm64 field";
            return;
        }
        sh->aotScript->relocs.push_back(
            AotReloc{static_cast<uint32_t>(at), symIdx, addend});
    }

    // movImm64(dst, placeholder) + reloc → 解決後アドレスが dst に入る。
    void emitAotPtr(Reg dst, uint32_t symIdx, int64_t addend = 0) {
        e().movImm64(dst, 0);
        aotReloc(symIdx, addend);
    }

    // ランタイムスロット（BlockCached/StrLit）の「セルの中身」を dst へ。
    // emitAotPtr はセルアドレス（void**）を返すが、bc/op/SStr* として
    // 使う側はセルが保持する値（BlockCached* 等）が必要なので 1 段
    // デリファレンスする。r11 は純粋スクラッチ。
    void emitAotSlotValue(Reg dst, uint32_t slotSym) {
        emitAotPtr(Reg::r11, slotSym);   // r11 = &slotCell
        e().movMR(dst, Reg::r11, 0);     // dst = *slotCell
    }

    // callAbs 相当: rax=解決後アドレス; call rax。callSym の AOT 版。
    void callAbsAot(uint32_t symIdx) {
        e().movImm64(Reg::rax, 0);
        aotReloc(symIdx, 0);
        e().call(Reg::rax);
    }

    // helper アドレス → シンボル index（kRtSymbols + 補助表を逆引き）。
    // 未登録アドレスは error を立てて UINT32_MAX を返す。
    uint32_t aotSymForAddr(const void* addr) {
        const char* name = aotHelperName(addr);
        if (!name) {
            error = "aot: unregistered helper address";
            return UINT32_MAX;
        }
        return sh->aotBuild->internSym(name, AotSymKind::Helper, 0);
    }

    // 生バイト列 → xyo_aot_data_N シンボル index。
    uint32_t aotSymForData(uint8_t type, const void* bytes, size_t n) {
        const uint32_t di = sh->aotBuild->internData(type, bytes, n);
        char nm[32];
        std::snprintf(nm, sizeof(nm), "xyo_aot_data_%u", di);
        return sh->aotBuild->internSym(nm, AotSymKind::Data,
                                     static_cast<uint64_t>(di));
    }

    // ランタイムスロット → xyo_aot_slot_N シンボル index。
    uint32_t aotSymForSlot(uint8_t kind, const std::string& key) {
        const uint32_t si = sh->aotBuild->internSlot(kind, key);
        char nm[32];
        std::snprintf(nm, sizeof(nm), "xyo_aot_slot_%u", si);
        return sh->aotBuild->internSym(nm, AotSymKind::Slot,
                                     static_cast<uint64_t>(si));
    }

    // NUL 終端 UTF-8 → データシンボル（varslot id / compat 名 / bid 等）。
    uint32_t aotSymForCStr(const std::string& s) {
        // internCStr は NUL 終端を保証するので s.size()+1 バイトを格納。
        return aotSymForData(0, s.data(), s.size() + 1);
    }

    // C 文字列ポインタを dst へ。通常 JIT は internCStr の安定ポインタ、
    // AOT はデータ blob への relocation。デバッグ文字列等に使う。
    void emitCStrPtr(Reg dst, const std::string& s) {
        if (aotMode()) {
            const uint32_t sym = aotSymForCStr(s);
            if (sym == UINT32_MAX) {
                error = "aot: cstr intern failed";
                return;
            }
            emitAotPtr(dst, sym);
        } else {
            e().movImm64(dst, reinterpret_cast<int64_t>(internCStr(s)));
        }
    }

    // UTF-16 文字列 → データシンボル（varslot name。u16 + NUL）。
    uint32_t aotSymForU16(const std::u16string& s) {
        return aotSymForData(1, s.data(), (s.size() + 1) * sizeof(char16_t));
    }

    // BlockCached スロットキー "ti\x01blockId"。
    uint32_t aotSymForBlockCached(const std::string& blockId) {
        std::string key;
        key.reserve(16 + blockId.size());
        key += std::to_string(sh->aotTargetIndex);
        key.push_back('\x01');
        key += blockId;
        return aotSymForSlot(2 /*BlockCached*/, key);
    }

    // StrLit スロットキー = UTF-16 リテラルの生バイト列（loadAot の
    // hexDecode(h)→u16 と一致させるため u16 のバイト表現をそのまま使う）。
    uint32_t aotSymForStrLit(std::u16string_view u) {
        return aotSymForSlot(3 /*StrLit*/,
                             std::string(reinterpret_cast<const char*>(u.data()),
                                         u.size() * sizeof(char16_t)));
    }

    void callSym(const void* sym) {
        if (aotMode()) {
            const uint32_t si = aotSymForAddr(sym);
            if (si == UINT32_MAX) return;
            callAbsAot(si);
        } else {
            e().callAbs(sym);
        }
        // SysV では xmm は全て caller-saved → 静的割付は call で失われる。
        // スロット（write-through で常に正）から復元する。割当が無ければ
        // 何も emit されないので hot パスに影響しない。
        xaReloadAll();
    }

    // xmm0 の f64 を canonical box して rax へ（生 NaN → kNan）。
    void boxXmm0ToRax() {
        Emitter::Label notNan = e().newLabel();
        Emitter::Label done = e().newLabel();
        e().ucomisd(Xmm::xmm0, Xmm::xmm0);
        e().jcc(Cond::np, notNan);
        e().movImm64(Reg::rax, static_cast<int64_t>(kNanBits));
        e().jmp(done);
        e().bind(notNan);
        e().movqFromXmm(Reg::rax, Xmm::xmm0);
        e().bind(done);
    }

    // boxed 結果を rax へ。全 consumer が numeric-only と証明済みの結果は
    // NaN を +0 に正規化して素の非 NaN 数値 bits として返す（canonical
    // NaN のままにすると下流の proof が崩れる）。
    void boxResultToRax(const mlir::Value& out) {
        if (isNonNanNormalizedResult(out)) {
            Emitter::Label ok = e().newLabel();
            e().ucomisd(Xmm::xmm0, Xmm::xmm0);
            e().jcc(Cond::np, ok);
            e().xorpdZero(Xmm::xmm0);
            e().bind(ok);
            e().movqFromXmm(Reg::rax, Xmm::xmm0);
            return;
        }
        boxXmm0ToRax();
    }
    // helper が canonical NaN (kNanBits) を返した場合、numeric-only 結果なら
    // +0.0 bits に潰す。slow 経路にだけ emit する。
    void normalizeSlowRax(const mlir::Value& out) {
        if (!isNonNanNormalizedResult(out)) return;
        Emitter::Label ok = e().newLabel();
        e().movImm64(Reg::rcx, static_cast<int64_t>(kNanBits));
        e().cmpRR(Reg::rax, Reg::rcx);
        e().jcc(Cond::ne, ok);
        e().xorRR(Reg::rax, Reg::rax); // +0.0 bits
        e().bind(ok);
    }
    // SSA 値を boxed bits として rax へ載せる（helper 引数用）。
    // !xyo.value はそのまま、i32/i64 は整数値の f64 bits、
    // f64 は canonical box。ptr 型はそのまま（list.ptr 参照は渡さない）。
    void loadAsBits(const mlir::Value& v) {
        // elide した box.f（リスト書き込み/索引専用）は元の f64 から
        // boxed bits を再構成する。
        if (v.valid() && v.type == mlir::Type::value() && v.op &&
            v.op->name == "xyo.box.f" && elidedOps.count(v.op) &&
            v.op->operands.size() == 1 && v.op->operands[0].valid()) {
            ldD(v.op->operands[0], Xmm::xmm0);
            if (f64IsNonNan(v.op->operands[0]))
                e().movqFromXmm(Reg::rax, Xmm::xmm0);
            else
                boxXmm0ToRax();
            return;
        }
        if (v.type == mlir::Type::f64()) {
            ldD(v, Xmm::xmm0);
            boxXmm0ToRax();
            return;
        }
        if (v.type == mlir::Type::i32() || v.type == mlir::Type::i64()) {
            ldI(v, Reg::rax);
            normInt(v, Reg::rax);
            e().cvtsi2sd(Xmm::xmm0, Reg::rax);
            e().movqFromXmm(Reg::rax, Xmm::xmm0);
            return;
        }
        ldI(v, Reg::rax);
    }

    // ---- 並行代入（phi 解体） ----
    struct CopyItem {
        int32_t srcOff;
        int32_t dstOff;
    };
    // 全コピーを「読み → 書き」の 2 相で行う。pin された dst は最後に
    // スロットから復元する形で pin を維持する（並行代入の正しさは
    // 2 相なので自明、pin reg は読み側として使われても先に spill で
    // スロットに反映される）。
    void edgeCopy(const std::vector<CopyItem>& items) {
        if (items.empty()) return;
        edgeCopySlots(items);
    }
    // srcOff/dstOff はスロットオフセットだけの並行代入。
    // 依存のないコピーから直接 mov で書き、サイクルは 1 個の temp で破る
    // （全項目を temp へ退避する 4 命令/項目の 2 相方式より軽い）。
    void parallelCopySlots(std::vector<CopyItem> pending) {
        // src==dst は自明な no-op。
        pending.erase(std::remove_if(pending.begin(), pending.end(),
                                     [](const CopyItem& c) {
                                         return c.srcOff == c.dstOff;
                                     }),
                      pending.end());
        while (!pending.empty()) {
            size_t pick = pending.size();
            for (size_t i = 0; i < pending.size(); ++i) {
                bool needed = false;
                for (size_t j = 0; j < pending.size(); ++j) {
                    if (j != i && pending[j].srcOff == pending[i].dstOff) {
                        needed = true;
                        break;
                    }
                }
                if (!needed) {
                    pick = i;
                    break;
                }
            }
            if (pick < pending.size()) {
                e().movMR(Reg::rax, Reg::rbp, pending[pick].srcOff);
                e().movRM(Reg::rbp, pending[pick].dstOff, Reg::rax);
                pending.erase(pending.begin() + pick);
            } else {
                // 残り全部がサイクル: 1 個の dst を temp に保存して破る。
                CopyItem c = pending[0];
                const int32_t t = allocSlot();
                e().movMR(Reg::rax, Reg::rbp, c.dstOff);
                e().movRM(Reg::rbp, t, Reg::rax);
                e().movMR(Reg::rax, Reg::rbp, c.srcOff);
                e().movRM(Reg::rbp, c.dstOff, Reg::rax);
                pending.erase(pending.begin());
                for (auto& it : pending)
                    if (it.srcOff == c.dstOff) it.srcOff = t;
            }
        }
    }
    void edgeCopySlots(const std::vector<CopyItem>& items) {
        parallelCopySlots(items);
    }

    // ldI がスロットではなくレジスタから読む値か（pin/xmm/gpr 割付）。
    bool srcReadsFromReg(const mlir::Value& v) {
        if (isPinned(v)) return true;
        bool la = false;
        lsaGprOf(v, &la);
        if (la) return true;
        bool ga = false;
        gaRegOf(v, &ga);
        return ga;
    }
    // phi 辺コピーの本体: srcs は SSA 値、dstPhi は block argument 群。
    // pin された phi は「pin reg も更新する」。並行代入のため 2 相:
    //   相1: 全 src を（必要なら pin の読み出し経由で）rax へ読み、
    //        dst スロットへ書く前に一旦 temp スロットへ退避
    //   相2: temp → dst スロット
    //   相3: dst が pin されていれば temp/スロットから pin reg へ
    // pin 同士の直接書き込みはしない（スロット経由で線形化できる）。
    void edgeCopyPhis(const std::vector<mlir::Value>& srcs,
                      const std::vector<mlir::Value>& dstPhis,
                      const std::unordered_set<uint32_t>* skipDst = nullptr) {
        const size_t n = srcs.size() < dstPhis.size() ? srcs.size()
                                                      : dstPhis.size();
        if (!n) return;
        auto skipped = [&](size_t i) {
            return skipDst && skipDst->count(static_cast<uint32_t>(i)) != 0;
        };
        // スロット間コピーは並行代入で in-place 解決する。レジスタ常駐の
        // src（pin/lsa/gpr 割付）はスロット書き込みの後でレジスタから
        // 直接 dst へ積む（temp スロット経由の store+load を省く）。
        // レジスタはスロット間コピーでは変化しないので、遅延しても値は
        // 同一。dst 宛の pin 復元はその後に dst スロットから行う。
        std::vector<CopyItem> items;
        items.reserve(n);
        std::vector<std::pair<mlir::Value, int32_t>> regItems;
        struct PinDirect {
            int32_t srcOff;
            int32_t dstOff;
            Reg reg;
        };
        std::vector<PinDirect> pinDirect;
        std::vector<int32_t> dOff(n, 0);
        std::vector<char> directPin(n, 0);
        std::vector<Reg> regSrcPins;
        for (size_t i = 0; i < n; ++i) {
            if (skipped(i) || !srcs[i].valid()) continue;
            dOff[i] = slotOf(dstPhis[i]);
            if (srcReadsFromReg(srcs[i])) {
                // pin 元の値が dst と同じスロットを既に指すなら、slot は
                // pin と同値で最新（pinDirect でも dst スロットへ書く）。
                // 体入口で pin を再 store する無駄を省く。
                if (isPinned(srcs[i]) &&
                    dOff[i] == slotForKey(keyOf(srcs[i])))
                    continue;
                regItems.emplace_back(srcs[i], dOff[i]);
                if (isPinned(srcs[i])) regSrcPins.push_back(pinRegOf(srcs[i]));
            }
        }
        auto isDstSlot = [&](int32_t off) {
            for (size_t i = 0; i < n; ++i)
                if (srcs[i].valid() && dOff[i] == off) return true;
            return false;
        };
        auto regIsOverwritten = [&](Reg r) {
            for (Reg rp : regSrcPins)
                if (rp == r) return true;
            return false;
        };
        for (size_t i = 0; i < n; ++i) {
            if (skipped(i) || !srcs[i].valid()) continue;
            const int32_t dstOff = dOff[i];
            if (srcReadsFromReg(srcs[i])) continue;
            const int32_t srcOff = slotOf(srcs[i]);
            if (isPinned(dstPhis[i])) {
                const Reg pr = pinRegOf(dstPhis[i]);
                // src スロットが他のコピー先ではなく、dst pin がレジスタ
                // 常駐 src の読み出し元でもなければ、dst スロットへの
                // store を省いて src スロットから pin へ直読みする。
                if (!isDstSlot(srcOff) && !regIsOverwritten(pr)) {
                    pinDirect.push_back({srcOff, dstOff, pr});
                    directPin[i] = 1;
                    continue;
                }
            }
            items.push_back({srcOff, dstOff});
        }
        parallelCopySlots(items);
        for (const auto& pd : pinDirect) {
            e().movMR(pd.reg, Reg::rbp, pd.srcOff);
            // pin の slot を常に最新に保つ（次回の cond→body で pin と
            // 同スロットのコピーを省略できるようにする）。
            if (pd.dstOff != pd.srcOff)
                e().movRM(Reg::rbp, pd.dstOff, pd.reg);
        }
        for (const auto& ri : regItems) {
            ldI(ri.first, Reg::rax);
            e().movRM(Reg::rbp, ri.second, Reg::rax);
        }
        // pin 宛の復元。pin は dst スロットが確定してから読む。
        for (size_t i = 0; i < n; ++i) {
            if (skipped(i) || !srcs[i].valid() || directPin[i]) continue;
            if (isPinned(dstPhis[i])) {
                Reg pr = pinRegOf(dstPhis[i]);
                e().movMR(pr, Reg::rbp, slotOf(dstPhis[i]));
            }
        }
    }
    // srcs の値を dstSlots へ並行代入。src は pin を透過して読む
    // （pin されたループ phi がソースにあると生スロットは stale）。
    void edgeCopyVals(const std::vector<mlir::Value>& srcs,
                      const std::vector<int32_t>& dstSlots) {
        const size_t n = srcs.size() < dstSlots.size() ? srcs.size()
                                                       : dstSlots.size();
        if (!n) return;
        std::vector<CopyItem> items;
        items.reserve(n);
        std::vector<std::pair<mlir::Value, int32_t>> regItems;
        for (size_t i = 0; i < n; ++i) {
            if (!srcs[i].valid()) continue;
            if (srcReadsFromReg(srcs[i])) {
                regItems.emplace_back(srcs[i], dstSlots[i]);
            } else {
                items.push_back({slotOf(srcs[i]), dstSlots[i]});
            }
        }
        parallelCopySlots(items);
        for (const auto& ri : regItems) {
            ldI(ri.first, Reg::rax);
            e().movRM(Reg::rbp, ri.second, Reg::rax);
        }
    }

    // region 内の op を実行順（親 op の直後に入れ子 region）へフラット化。
    static void collectLinearOps(mlir::Block& b,
                                 std::vector<mlir::Op*>& out) {
        for (mlir::Op* op : b.ops) {
            out.push_back(op);
            for (auto& r : op->regions)
                if (r)
                    for (auto& rb : r->blocks) collectLinearOps(*rb, out);
        }
    }
    // 直線的な repeat body の phi スロットをバックエッジ値のスロットへ
    // 併合する。body arg の全使用がバックエッジ値の定義位置以前なら
    // 上書き順序は安全（同一 op の operand 読みは結果 store より前）。
    // warp_yield 結果は operand のスロットを共有するので、その operand
    // の定義位置を基準にする（別スロットに落ちた場合も edgeCopy で移る）。
    void aliasRepeatPhiSlots(mlir::Block& body, mlir::Op& term) {
        if (!term.operands.size() || body.ops.empty()) return;
        std::unordered_map<const mlir::Op*, size_t> topPos;
        for (size_t i = 0; i < body.ops.size(); ++i)
            topPos.emplace(body.ops[i], i);
        if (body.ops.back() != &term) return;
        std::vector<mlir::Op*> lin;
        collectLinearOps(body, lin);
        std::unordered_map<const mlir::Op*, size_t> lpos;
        for (size_t i = 0; i < lin.size(); ++i) lpos.emplace(lin[i], i);
        // region 付き op の結果 store は region 実行の後（emitIf/while の
        // 合流時）。nested region 内の operand 使用もその op の定義以前と
        // みなすため、定義位置を region 内 op の最大位置にする。
        auto posAfter = [&](const mlir::Op* o0) {
            size_t dp = 0;
            bool found = false;
            std::vector<const mlir::Op*> st{o0};
            while (!st.empty()) {
                const mlir::Op* o = st.back();
                st.pop_back();
                auto it = lpos.find(o);
                if (it != lpos.end()) {
                    found = true;
                    if (it->second > dp) dp = it->second;
                }
                for (auto& r : o->regions)
                    if (r)
                        for (auto& b : r->blocks)
                            for (auto* x : b->ops) st.push_back(x);
            }
            return found ? dp : size_t(0);
        };
        const size_t termTop = body.ops.size() - 1;
        std::set<int32_t> usedSlots;
        const size_t n = std::min(body.args.size(), term.operands.size());
        for (size_t i = 0; i < n; ++i) {
            const mlir::Value& arg = body.args[i];
            const mlir::Value& src = term.operands[i];
            if (!src.valid() || !src.op) continue;
            const mlir::Value* val = &src;
            if (src.op->name == "xyo.warp_yield") {
                if (src.index >= src.op->operands.size()) continue;
                const mlir::Value& opnd = src.op->operands[src.index];
                if (!opnd.valid() || !opnd.op) continue;
                val = &opnd;
            }
            if (val->type != arg.type) continue;
            // prologue で 1 回だけ計算する値（xyo.arg / to_num(arg) 等）を
            // phi スロットへ併合すると、ループ入口の edge copy がその
            // プロローグ値を上書きしてしまう。本体で再定義されないため
            // 併合してはならない。
            if (hoistedOps.count(val->op)) continue;
            auto pit = topPos.find(val->op);
            if (pit == topPos.end() || pit->second >= termTop) continue;
            const size_t defPos = posAfter(val->op);
            bool ok = true;
            for (size_t j = 0; j < lin.size() && ok; ++j) {
                for (const mlir::Value& u : lin[j]->operands) {
                    if (u.valid() && u.isBlockArg() && u.block == arg.block &&
                        u.argIndex == arg.argIndex && u.type == arg.type) {
                        if (j > defPos) {
                            ok = false;
                            break;
                        }
                    }
                }
            }
            if (!ok) continue;
            const int32_t slot = slotOf(*val);
            if (usedSlots.count(slot)) continue;
            usedSlots.insert(slot);
            slots[keyOf(arg)] = slot;
        }
    }

    // ループ本体のトップレベル xyo.warp_yield について、emitWarpYield
    // と同じ pass-through スロット併合を regalloc より前に適用する。
    // これで warp_yield 結果と operand が同じ slot/xmm を得て、chunk
    // 境界や yield 周りの重複 reload が消える（emit 時の併合はそのまま
    // 冪等に残す）。
    void aliasWarpYieldSlots(mlir::Block& blk) {
        for (mlir::Op* op : blk.ops) {
            if (op->name != "xyo.warp_yield") continue;
            if (op->resultTypes.size() != op->operands.size()) continue;
            for (size_t i = 0; i < op->operands.size(); ++i) {
                const mlir::Value& src = op->operands[i];
                const mlir::Value& dst =
                    op->result(static_cast<uint32_t>(i));
                if (!src.valid() || !dst.valid()) continue;
                if (!slotWritableValue(src)) continue;
                bool la = false;
                lsaXmmOf(dst, &la);
                if (la) continue;
                bool lg = false;
                lsaGprOf(dst, &lg);
                if (lg) continue;
                slots[keyOf(dst)] = slotOf(src);
            }
        }
    }

    // 直線的な while の cond/body について、cond phi（before arg）の
    // スロットをバックエッジ値のスロットへ併合する。cond 内の使用は
    // 常に body の定義より前。cond が before arg をそのまま body arg へ
    // 渡す場合は body arg の使用も定義位置以前であることを確認する。
    void aliasWhileBackedgeSlots(mlir::Block& before, mlir::Op& condTerm,
                                 mlir::Block& body, mlir::Op& bodyTerm,
                                 std::unordered_set<uint32_t>* outAliased) {
        for (mlir::Op* op : before.ops)
            if (!op->regions.empty()) return;
        if (body.ops.empty() || body.ops.back() != &bodyTerm) return;
        std::unordered_map<const mlir::Op*, size_t> topPos;
        for (size_t i = 0; i < body.ops.size(); ++i)
            topPos.emplace(body.ops[i], i);
        std::vector<mlir::Op*> lin;
        collectLinearOps(body, lin);
        std::unordered_map<const mlir::Op*, size_t> lpos;
        for (size_t i = 0; i < lin.size(); ++i) lpos.emplace(lin[i], i);
        auto posAfter = [&](const mlir::Op* o0) {
            size_t dp = 0;
            bool found = false;
            std::vector<const mlir::Op*> st{o0};
            while (!st.empty()) {
                const mlir::Op* o = st.back();
                st.pop_back();
                auto it = lpos.find(o);
                if (it != lpos.end()) {
                    found = true;
                    if (it->second > dp) dp = it->second;
                }
                for (auto& r : o->regions)
                    if (r)
                        for (auto& b : r->blocks)
                            for (auto* x : b->ops) st.push_back(x);
            }
            return found ? dp : size_t(0);
        };
        const size_t termTop = body.ops.size() - 1;
        std::unordered_map<uint32_t, std::vector<size_t>> sharedBody;
        for (size_t j = 0; j < body.args.size(); ++j) {
            const size_t oi = j + 1;
            if (oi >= condTerm.operands.size()) break;
            const mlir::Value& v = condTerm.operands[oi];
            if (v.valid() && v.isBlockArg() && v.block == &before)
                sharedBody[v.argIndex].push_back(j);
        }
        std::set<int32_t> usedSlots;
        const size_t n = std::min(before.args.size(), bodyTerm.operands.size());
        for (size_t i = 0; i < n; ++i) {
            const mlir::Value& arg = before.args[i];
            const mlir::Value& src = bodyTerm.operands[i];
            if (!src.valid() || !src.op) continue;
            const mlir::Value* val = &src;
            if (src.op->name == "xyo.warp_yield") {
                if (src.index >= src.op->operands.size()) continue;
                const mlir::Value& opnd = src.op->operands[src.index];
                if (!opnd.valid() || !opnd.op) continue;
                val = &opnd;
            }
            if (val->type != arg.type) continue;
            // prologue で 1 回だけ計算する値（xyo.arg / to_num(arg) 等）を
            // phi スロットへ併合すると、ループ入口の edge copy がその
            // プロローグ値を上書きしてしまう。本体で再定義されないため
            // 併合してはならない。
            if (hoistedOps.count(val->op)) continue;
            auto pit = topPos.find(val->op);
            if (pit == topPos.end() || pit->second >= termTop) continue;
            const size_t defPos = posAfter(val->op);
            bool ok = true;
            auto sit = sharedBody.find(static_cast<uint32_t>(i));
            if (sit != sharedBody.end()) {
                for (size_t j : sit->second) {
                    const mlir::Value& barg = body.args[j];
                    for (size_t k = 0; k < lin.size() && ok; ++k) {
                        for (const mlir::Value& u : lin[k]->operands) {
                            if (u.valid() && u.isBlockArg() &&
                                u.block == barg.block &&
                                u.argIndex == barg.argIndex &&
                                u.type == barg.type) {
                                if (k > defPos) {
                                    ok = false;
                                    break;
                                }
                            }
                        }
                    }
                    if (!ok) break;
                }
            }
            if (!ok) continue;
            const int32_t slot = slotOf(*val);
            if (usedSlots.count(slot)) continue;
            usedSlots.insert(slot);
            slots[keyOf(arg)] = slot;
            if (outAliased) outAliased->insert(static_cast<uint32_t>(i));
        }
    }

    // ---- region 本体（終端 op は呼出し側が処理する） ----
    void lowerBlock(mlir::Block& blk) {
        // ストア転送キャッシュは基本ブロック内の直線区間だけに閉じる。
        // 分岐・ループ region は emitIf/emitWhile/emitRepeat が別々の
        // lowerBlock として lowering するため、ブロック入口/出口で必ず
        // 破棄する（then の setvar が else の getvar に漏れる等、実行
        // されない経路の SSA を転送する誤コンパイルを防ぐ）。
        varFwClear();
        listReadCacheClear();
        for (mlir::Op* op : blk.ops) {
            if (!error.empty()) return;
            if (op->name == "xyo.yield" || op->name == "xyo.condition") {
                // 構造化制御フローの終端。emitter が直接読む。
                continue;
            }
            if (op->name == "func.return") {
                if (!op->operands.empty())
                    failOp(*op, "func.return with value unsupported");
                e().jmp(ret());
                continue;
            }
            emitOp(*op);
            // region 合流点以降は、どの経路で書かれたか分からないので
            // 転送キャッシュは捨てる（emitOp 先頭でも入口側は消える）。
            if (!op->regions.empty()) {
                varFwClear();
                listReadCacheClear();
            }
        }
        varFwClear();
        listReadCacheClear();
    }

    // slot idx の Variable* を r へ。prologue で preload 済みなら
    // フレームスロットから 1 ロード（rax を破壊しない）。未 preload
    // なら従来どおり ctx->varSlotData[idx] の 2 段ロード（rax 破壊）。
    void loadVarPtr(uint32_t idx, Reg r) {
        auto it = varPtrSlots.find(idx);
        if (it != varPtrSlots.end()) {
            e().movMR(r, Reg::rbp, it->second);
            return;
        }
        e().movMR(Reg::rax, Reg::rbx,
                  static_cast<int32_t>(offsetof(JitCtx, varSlotData)));
        e().movMR(r, Reg::rax, static_cast<int32_t>(idx) * 8);
    }
    // list op の ptr オペランドを読む。直結可能な xyo.list.ptr なら
    // Variable* を直接フレームスロットから読む（list.ptr の stI と
    // consumer の再読を省く）。preload 済み前提で rax を破壊しない。
    // xyo.const の raw bits を即値で r へ（const スロット経由の
    // 2 命令ロードを 1 命令にする）。const でなければ false。
    bool loadBitsConstRaw(const mlir::Value& v, Reg r) {
        if (!v.valid() || !v.op || v.op->name != "xyo.const") return false;
        emitConstBits(*v.op, r);
        return true;
    }
    void loadListPtr(const mlir::Value& v, Reg r) {
        if (v.valid() && v.op) {
            auto it = directListPtr.find(v.op);
            if (it != directListPtr.end()) {
                loadVarPtr(it->second, r);
                return;
            }
        }
        ldI(v, r);
    }
    // list op の fast path 用: SList* を r へ。直結 list.ptr は prologue
    // で preload した SList* を 1 ロードで読む。非直結なら ptr SSA
    // （Variable*）から list を引く。rax を破壊しない（直結時）。
    void loadListData(const mlir::Value& v, Reg r) {
        if (v.valid() && v.op) {
            auto it = directListPtr.find(v.op);
            if (it != directListPtr.end()) {
                auto dit = listDataSlots.find(it->second);
                if (dit != listDataSlots.end()) {
                    e().movMR(r, Reg::rbp, dit->second);
                    return;
                }
                loadVarPtr(it->second, r);
                e().movMR(r, r, static_cast<int32_t>(
                                       offsetof(xyo::Variable, list)));
                return;
            }
        }
        ldI(v, r);
        e().movMR(r, r,
                  static_cast<int32_t>(offsetof(xyo::Variable, list)));
    }
    // prologue で計算済みの op を本体でスキップするとき、regalloc が
    // その結果に割り当てたレジスタへスロット値を戻す。
    void reloadHoistedResult(const mlir::Op& op) {
        for (uint32_t i = 0; i < op.resultTypes.size(); ++i) {
            const mlir::Value v = op.result(i);
            if (!v.valid()) continue;
            if (v.type == mlir::Type::f64()) {
                bool la = false;
                Xmm lx = lsaXmmOf(v, &la);
                if (la) {
                    e().movsdLoad(lx, Reg::rbp, slotOf(v));
                    continue;
                }
                bool xa = false;
                Xmm xr = xaRegOf(v, &xa);
                if (xa) e().movsdLoad(xr, Reg::rbp, slotOf(v));
            } else {
                bool la = false;
                Reg lr = lsaGprOf(v, &la);
                if (la) {
                    e().movMR(lr, Reg::rbp, slotOf(v));
                    continue;
                }
                bool ga = false;
                Reg gr = gaRegOf(v, &ga);
                if (ga) e().movMR(gr, Reg::rbp, slotOf(v));
            }
        }
    }

    // rax（bits）を bitsTmp スロットへ退避しつつ helper 引数レジスタ
    // rdi..r9 へ並べる共通シーケンス。bits オペランド列を左→右で評価し、
    // 6 引数まで対応（先頭引数は呼出し側で積むことが多い）。
    void marshal(const std::vector<const mlir::Value*>& vals,
                 size_t firstReg, void* sym) {
        static const Reg argRegs[6] = {Reg::rdi, Reg::rsi, Reg::rdx,
                                       Reg::rcx, Reg::r8, Reg::r9};
        std::vector<int32_t> tmps(vals.size());
        for (size_t i = 0; i < vals.size(); ++i) {
            tmps[i] = allocSlot();
            loadAsBits(*vals[i]);
            e().movRM(Reg::rbp, tmps[i], Reg::rax);
        }
        for (size_t i = 0; i < vals.size(); ++i) {
            e().movMR(argRegs[firstReg + i], Reg::rbp, tmps[i]);
        }
        callSym(sym);
    }

    // op が変数メモリを外部から書き換え得るとき、ストア転送キャッシュ
    // を無効化する。全クリアは yield/compat/direct/call/制御フロー境界。
    // リスト系 helper は自分のリスト変数の遅延生成で value を書き得る
    // のでそのスロットだけ消す。
    void invalidateVarFw(const mlir::Op& op) {
        const std::string& n = op.name;
        if (n == "xyo.getvar" || n == "xyo.setvar") return;
        if (!op.regions.empty() || n == "xyo.call" ||
            n == "xyo.compat.call" || n == "xyo.compat.get" ||
            n == "xyo.direct" || n == "xyo.direct.get" ||
            n == "xyo.wait" || n == "xyo.wait_until" ||
            n == "xyo.bcastwait" || n == "xyo.stop" ||
            n == "xyo.loop_yield" || n == "xyo.warp_yield" ||
            n == "xyo.empty_repeat" || n == "xyo.parfor.try" ||
            n == "xyo.matpow.try" || n == "xyo.procret") {
            varFwClear();
            return;
        }
        if (n.compare(0, 9, "xyo.list.") == 0) {
            // リスト helper は遅延生成等で値を書き換え得る。以前は
            // 誤ったキー書式（slotFor は id + '\x03' + name + kind）で
            // 該当スロットを消そうとしていたが一度も一致していなかった。
            // 実行時の id→name フォールバックで別スロットが同一 Variable
            // を指す可能性もあるため、安全側で全クリアする。
            varFwClear();
        }
    }

    void emitOp(mlir::Op& op);
    void emitCondJump(const CondTreePlan& plan, bool whenTrue,
                      Emitter::Label target);
    void emitCmpGuardedBranch(mlir::Op& op, bool whenTrue,
                              Emitter::Label target);
    void emitIf(mlir::Op& op);
    void emitAllAtOnce(mlir::Op& op);
    /// If both boxed values are plain numbers or cached numeric strings
    /// (numState 1/4), load their numbers into xmm0/xmm1 and jump done;
    /// otherwise jump slow. Used for comparison fast paths.
    void emitNumericComparablePair(const mlir::Value& a, const mlir::Value& b,
                                   Emitter::Label slow, Emitter::Label done);
    void emitWhile(mlir::Op& op);
    void emitRepeat(mlir::Op& op);
    void emitChunkedRepeat(mlir::Op& op);
    void emitForever(mlir::Op& op);
    void emitForEach(mlir::Op& op);
    void emitWarpYield(mlir::Op& op);
    void emitLoopYield(mlir::Op& op);
    /// Stackless coroutine suspend: save callee-saved regs + local frame to
    /// ctx->coroHandle and jump to coroSuspendRet. `resume` is the label bound
    /// right after this sequence (its runtime address is stored in the frame).
    void emitCoroSuspend(Emitter::Label resume);
    void emitStop(mlir::Op& op);
    void emitWaitUntil(mlir::Op& op);
    void emitBcastWait(mlir::Op& op);
    void emitCompat(mlir::Op& op, bool asValue);
    void emitCall(mlir::Op& op);
    void emitParForTry(mlir::Op& op);
    void emitMatPowTry(mlir::Op& op);
    void emitListOp(mlir::Op& op);
    // ---- カテゴリ別ハンドラ（別翻訳単位。true を返したら処理済み） ----
    bool emitArithOp(mlir::Op& op);
    bool emitCmpOp(mlir::Op& op);
    bool emitConvOp(mlir::Op& op);
    bool emitVarOp(mlir::Op& op);
    bool emitStringOp(mlir::Op& op);
    bool emitPfOps(mlir::Op& op);
    bool emitArgOp(mlir::Op& op);
    bool emitProcRetOp(mlir::Op& op);
    bool emitDirectOp(mlir::Op& op);
    bool emitWaitOp(mlir::Op& op);
    bool emitEmptyRepeatOp(mlir::Op& op);
};

// ---- ループメタ最適化の解析（lower_native_regalloc.cpp） ----
// これらは構造化制御フローの emit（lower_native_control.cpp）からも
// 呼ばれる。probe/emit 両パスで同じ決定を返す必要があるため、全て
// IR のみの決定論的関数。
int pinPriority(mlir::Type t);
bool regionHasLoop(mlir::Block* blk, int depth);
void computeXmmAlloc(mlir::Module::Function* mf, mlir::Op& loopOp,
                     const std::vector<mlir::Value>& phis,
                     const std::vector<mlir::Value>& defs,
                     std::map<Key, Xmm>* out,
                     const Shared* sh = nullptr,
                     const Lowerer* lowerer = nullptr);
void collectTopLevelDefs(mlir::Block& blk, std::vector<mlir::Value>* defs,
                         const Shared* sh = nullptr, int inlineDepth = 0);
void collectTopLevelDefsI(mlir::Block& blk, std::vector<mlir::Value>* defs,
                          const Shared* sh = nullptr, int inlineDepth = 0);
void computeGprAlloc(mlir::Module::Function* mf, mlir::Op& loopOp,
                     const std::vector<mlir::Value>& defs,
                     const Lowerer& lowerer,
                     std::map<Key, Reg>* out,
                     const Shared* sh = nullptr);
void computeLsaAlloc(mlir::Module::Function* mf, mlir::Op& loopOp,
                     Lowerer* lowerer,
                     std::map<Key, Reg>* gprOut,
                     std::map<Key, Xmm>* xmmOut,
                     const Shared* sh);

// ---- 関数/parfor 本体の emit ----
struct EmitFrameInfo {
    int32_t frame = 0;
    int32_t nPush = 0;
    bool hasRegions = false;
    bool usesR15 = false;
};
bool emitOneFunction(
    Emitter& e, Shared& sh,
    const std::unordered_map<std::string, Emitter::Label>& labels,
    const std::unordered_map<std::string, Emitter::Label>& resumeLabels,
    const mlir::Module::Function& mf, bool emitSlotInits, bool isEntry,
    std::string* error, bool* outMayYield, bool* outVoluntary,
    EmitFrameInfo* outFrame = nullptr);
bool emitParForBody(Emitter& e, Shared& sh, mlir::Region* region,
                    std::string* error);

// ---- op フック（実験的 fast path の差し替えポイント） ----
// emitOp は組込みディスパッチの前に登録順でフックを試す。true を返したら
// その op は処理済み。契約: emit 開始前に処理可否を判断し、途中で bail
// しないこと（probe/emit 2 パスの一致が壊れる）。可否は IR のみの
// 決定論的関数で判断すること。新規ファイルを src/jit/native/ に追加して
// static 初期化で登録すれば本体を触らずに実験できる（CMake は
// GLOB_RECURSE なので編集不要）。
using OpEmitHook = bool (*)(Lowerer&, mlir::Op&);
bool registerOpHook(OpEmitHook hook);

} // namespace xyo::native
