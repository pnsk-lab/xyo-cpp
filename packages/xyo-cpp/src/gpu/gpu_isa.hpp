// xyo-cpp: GPU 並列実行用ミニ VM の ISA・プログラム構造。
// control_repeat の本体が「数値計算 + ペン描画のみ・反復間独立」と
// 静的に証明できるとき、JIT が本 ISA のバイトコードへコンパイルし、
// compute shader 上で 1 反復 = 1 レーンとして並列実行する
// （詳細は gpu_compile.cpp — 変数は「読む前に必ず書かれる」、
// 位置/ペン状態も「stroke/read 前に反復内で設定される」ことが必要）。
// VM は IEEE754 binary64（double）で計算する — Scratch の数値と同じ
// 精度。文字列・リスト・yield・動的ディスパッチは対象外（コンパイル
// 不可なら CPU ループへフォールバックする）。GPU が fp64 を持たない
// 環境では実行側が false を返し、同じ CPU ループへフォールバックする。
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace xyo::gpu {

/// VM 命令（op + operand の 8B 単位）。
enum Op : uint32_t {
    OP_HALT = 0,
    OP_PUSH,      // 旧形式: operand = f32 bits → f64 へ正確に拡張して stack
    OP_ITER,      // push 反復 index (0..lanes-1)
    OP_LOADV,     // push lane var[operand]
    OP_STOREV,    // pop → lane var[operand]（temp/arg スロット用）
    OP_STOREVM,   // operand = slot | wbIdx<<16: store + wbMask[wbIdx] セット
    OP_LOADG,     // push globals[operand]（dispatch 時スナップショット）
    OP_POSX,      // push 現在位置 x（lane ローカル）
    OP_POSY,      // push 現在位置 y
    OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD,
    OP_LT, OP_GT, OP_EQ, OP_LE, OP_GE, OP_NEQ,
    OP_AND, OP_OR, OP_NOT, OP_NEG,
    OP_MATH,      // operand = MathKind（単項）
    OP_RAND,      // pop to,from → random(from,to)（両方整数値なら int pick）
    OP_JMP,       // pc = operand
    OP_JMPIF0,    // pop cond; ==0 なら pc = operand
    OP_GOTOXY,    // pop y,x: フェンス内へ clamp。penDown なら線レコード出力。
    OP_SETX,      // pop x
    OP_SETY,      // pop y
    OP_CHANGEX,   // pop dx
    OP_CHANGEY,   // pop dy
    OP_PENDOWN,   // penDown=1 + 現位置にドット出力（size/color 現在値）
    OP_PENUP,     // penDown=0
    OP_PENSIZE,   // pop → clamp(1,1200)
    OP_PENSIZED,  // pop d → size = clamp(size+d, 1, 1200)
    OP_PENCOLN,   // pop → 0xRRGGBB 整数 → rgbToHsv → hsv 更新 + t=0 + shade=v/2
    OP_PENCOLP,   // operand: 0=color 1=sat 2=bri 3=trans; pop → パラメータ set
    OP_PENCOLPB,  // operand: 同上; pop → パラメータ += value
    OP_PUSH64,    // operand = constants[] index → f64 値 → stack
    OP_MOVESTEPS, // pop steps: heading 方向へ移動（fence clamp、penDown なら線）
    OP_SETDIR,    // pop direction: 絶対角を wrapClamp(-179,180) で設定
    OP_TURNRIGHT, // pop degrees: heading += degrees
    OP_TURNLEFT,  // pop degrees: heading -= degrees
    OP_DIR,       // push heading (degrees)
    OP_LIST_LEN,  // operand = read list index → push length
    OP_LIST_ITEM, // pop index, operand = read list index → push item (0 if invalid)
    OP_LIST_INDEXOF, // pop value, operand = read list index → push 1-based index (0)
    OP_LIST_CONTAINS,// pop value, operand = read list index → push 0/1
    OP_LIST_APPEND,  // pop value, operand = write list index → event(kind0)
    OP_LIST_REPLACE, // pop value,index; operand = write list index → event(kind1)
    OP_LIST_INSERT,  // pop value,index; operand = write list index → event(kind2)
    OP_LIST_DELETE,  // pop index; operand = write list index → event(kind3)
    OP_LIST_DELETEALL, // no pop; operand = write list index → event(kind4)
    _OP_MAX
};

// レーン専用可変リスト（同一ループ内で読み書きするリスト）の容量上限。
// シェーダの PRIVATE_CAP と一致。
constexpr uint32_t kPrivateListCap = 128;
constexpr uint32_t kMaxPrivateLists = 8;
constexpr uint32_t kMaxSnapshotRWLists = 8;
constexpr uint32_t kMaxGuardedSlots = 16;

// params double count（32 + wb + readListOffsets + 任意の補助テーブル）
inline uint64_t gpuParamDoubles(uint32_t nWb, uint32_t nReadLists,
                                uint32_t nPrivate, uint32_t nSnapshot,
                                uint32_t nGuarded) {
    uint64_t n = uint64_t(32) + nWb + nReadLists;
    if (nPrivate || nSnapshot || nGuarded)
        n += 1 + 2 * (uint64_t(nPrivate) + nSnapshot + nGuarded);
    // 末尾に target Y のレーン初期ステップ（未使用時は 0）
    return n + 1;
}
// [29+nWb] のパック値: maxEvents[0..11] private[12..16]
// snapshot[17..21] guarded[22..27]
inline double gpuListMeta(uint32_t maxEvents, uint32_t nPrivate,
                          uint32_t nSnapshot, uint32_t nGuarded) {
    return double(maxEvents | (nPrivate << 12) | (nSnapshot << 17) |
                  (nGuarded << 22));
}

/// OP_MATH の operand
enum MathKind : uint32_t {
    M_ABS = 0, M_FLOOR, M_CEIL, M_SQRT,
    M_SIN, M_COS, M_TAN, M_ASIN, M_ACOS, M_ATAN,
    M_LN, M_LOG, M_EXP, M_EXP10, M_ROUND,
    _M_MAX
};

/// 読み取り専用グローバル変数（dispatch 時に値をスナップショット）
struct GlobalVar {
    std::string id;
    std::u16string name;
};

/// writeback 変数 — 最終反復で「実際に書かれた」最後のレーンの値を戻す
struct WbVar {
    std::string id;
    std::u16string name;
    uint32_t slot = 0;
    uint32_t wbIdx = 0;
};

/// GPU が参照するリスト（readLists は dispatch 時スナップショット、
/// writeLists はレーン別イベントを CPU が lane 順に適用する）。
struct ListVar {
    std::string id;
    std::u16string name;
};

/// 外側ループのドメイン（実行側が lanes の導出に使用）
enum class LoopMode : uint32_t { Repeat = 0, ForEach, While };

/// affine 再帰（carried 変数の反復毎一定ステップ増分）。
/// preheader で slot = globals[globalIdx] + iter*step に初期化。
/// step/offsets は binary64 の厳密整数 — 実行時に ±2^53 の範囲を検査する。
struct InductionVar {
    uint32_t globalIdx = 0;   // 初期値スナップショットの LOADG index
    uint32_t slot = 0;
    double step = 0;          // 整数ステップ（実行時 exact 検査）
    int32_t stepGlobal = -1;  // >=0: globals[stepGlobal]*stepSign がステップ
    int32_t stepSign = 1;
    double minOff = 0, maxOff = 0;  // SelfPlus オフセットの観測範囲
};

/// コンパイル済み並列ループ プログラム。
struct PrivateList {
    uint32_t readIdx = 0;    // readLists 内の index
    uint32_t writeIdx = 0;   // writeLists 内の index
};

struct GuardedSlot {
    uint32_t slot = 0;
    uint32_t globalIdx = 0;   // dispatch 時初期値の globals index
};

struct Program {
    std::vector<uint32_t> code;              // {op,operand} のフラット列
    std::vector<GlobalVar> globals;          // globals[i] ← LOADG i
    std::vector<double> constants;           // OP_PUSH64 operand の f64 値
    std::vector<WbVar> wbVars;               // writeback 変数一覧
    std::vector<ListVar> readLists;          // dispatch 時スナップショットする数値リスト
    std::vector<ListVar> writeLists;         // 書込み先リスト（lane 順にイベント適用）
    // 同一ループ内で読み書きするリスト。レーン専用可変領域で実行し、
    // 最終状態は最終レーンから CPU へ書き戻す。
    std::vector<PrivateList> privateLists;
    // 同一ループ内で読み書きするが、各レーンが一意な index だけを
    // replace するリスト（dispatch スナップショット読み + レーン順の
    // replace イベント適用。全レーンが同じ index を読み書きしないことを
    // shader/runtime が実行時に検査する）。
    std::vector<PrivateList> snapshotRWLists;
    // 非 affine な carried 変数。dispatch 時の値から初期化し、読み取り前
    // 書込みが無いレーンの読みは shader が記録、CPU が全レーンの終端値が
    // 初期値と一致することを確認できた場合だけ採用する。
    std::vector<GuardedSlot> guardedSlots;
    uint32_t maxListEvents = 0;               // append イベント容量/レーン（0=リスト書込みなし）
    bool penUpStartRequired = false;          // dispatch penDown が true なら CPU へ
    // 反復ごとに target Y が単一の無条件 change y by (定数/グローバル) で
    // 進むループ。レーン k の初期 y を startY + k*step にする。
    bool carriedY = false;
    double posStepYConst = 0.0;
    int32_t posStepYGlobal = -1;
    uint32_t nSlots = 0;                     // lane ローカル変数スロット数
    uint32_t maxPerLane = 64;                // レコードバッファ容量/レーン
    /// 本体に penUp/penDown が存在する。false ならペン状態は
    /// 反復を通じて不変 — dispatch 時 penDown==true は逐次依存のため
    /// 実行側が拒否する（全ストロークが前反復終端位置に依存する）。
    bool hasPenOps = false;
    /// 本体が位置を変更する op を含む（GOTOXY/SETX/SETY/CHANGEX/Y）。
    /// pen op が無い本体で dispatch 時 penDown のとき、移動は前レーン
    /// 終端位置に依存するため実行側が CPU へフォールバックする。
    bool hasMotionOps = false;

    LoopMode mode = LoopMode::Repeat;
    std::vector<InductionVar> induction;
    /// While/Unil のみ: induction[] 内のカウンタ index と正規化済み
    /// 継続条件（counter <op> bound: 1='<',2='<=',3='>',4='>='）。
    /// 0 = while ドメインでない。
    int32_t whileInd = -1;
    uint32_t whileCmp = 0;
    /// globals 末尾 nBoundGuards 個は while 境界式が参照する
    /// 変数の実行時型ガード（VM は LOADG しない）。
    uint32_t nBoundGuards = 0;

    /// 全終了経路が pen down と証明された — 逐次では lanes>0 が
    /// 前レーン終端の down を継承するので、VM の lanes>0 も
    /// down 開始にする必要がある（実行側へ伝搬）。
    bool endMustDown = false;
    /// 全終了経路で一様な定数と証明されたペン属性
    /// {size,hue,sat,bri,transp}（bit k 有効）— lanes>0 の
    /// 初期属性。carried 観測の直列一致に必要。
    uint32_t endAttrMask = 0;
    double endAttr[5] = {};
};

/// laneOut（SSBO）の 1 レーンあたりフラット double レイアウト。
/// flags / wbMask は 32bit ビット集合を f64 の厳密整数として格納する
/// （f64 は uint32 を損失なく表現できる）。
/// [0]=flags [1]=endX [2]=endY [3]=penSize
/// [4]=h [5]=s [6]=v [7]=t  [8..8+MW)=wbMask  [8+MW..)=wb 値
/// [8+MW+nWb]=shade（PENCOLN 実行時点の brightness/2）
/// [8+MW+nWb+1]=direction（heading, Scratch degrees）
/// listEventCap>0 のとき末に [8+MW+nWb+2]=listCount（整数）、
/// その後に (kind, writeListIndex, index, value) × maxListEvents が続く。
/// kind: 0=append 1=replace 2=insert 3=delete 4=deleteall。
/// flags: bit0 posDirty, bit1 penAttrDirty, bit2 pdDirty, bit3 penDown,
///        bit4 PENCOLN 実行あり(shade 更新用), bit5 命令ガード超過,
///        bit6 X, bit7 Y, bit8 size, bit9 hue, bit10 saturation,
///        bit11 brightness, bit12 transparency, bit13 direction
///        （成分別 dirty — 集約 writeback が他レーンの古い成分で
///        上書きするのを防ぐ）
constexpr uint32_t kLaneOutFixed = 8;
constexpr uint32_t kLaneFlagX = 1u << 6, kLaneFlagY = 1u << 7,
                   kLaneFlagSize = 1u << 8, kLaneFlagHue = 1u << 9,
                   kLaneFlagSat = 1u << 10, kLaneFlagBri = 1u << 11,
                   kLaneFlagTransp = 1u << 12, kLaneFlagDirection = 1u << 13;
inline uint32_t laneOutShadeOffset(uint32_t nWb) {
    return kLaneOutFixed + (nWb + 31) / 32 + nWb;
}
inline uint32_t laneOutDirectionOffset(uint32_t nWb) {
    return laneOutShadeOffset(nWb) + 1;
}
inline uint32_t laneOutListCountOffset(uint32_t nWb) {
    return laneOutDirectionOffset(nWb) + 1;
}
inline uint32_t laneOutListEventsOffset(uint32_t nWb) {
    return laneOutListCountOffset(nWb) + 1;
}
/// listEventCap>0 のときだけ末尾に listCount と
/// (kind,listIdx,index,value) × maxListEvents を詰める。
inline uint32_t laneOutStride(uint32_t nWb, uint32_t listEventCap = 0) {
    const uint32_t base = laneOutDirectionOffset(nWb) + 1;
    return listEventCap ? base + 1 + 4 * listEventCap : base;
}

/// RendererAPI::gpuExecParallel への実行要求。
/// code/globals/constants/wbOut は要求中のみ有効。数値はすべて f64。
struct ExecRequest {
    const uint32_t* code = nullptr;
    size_t codeLen = 0;                      // u32 個数
    const double* globals = nullptr;
    uint32_t nGlobals = 0;
    const double* constants = nullptr;        // OP_PUSH64
    uint32_t nConstants = 0;
    // 読み取り専用リストの dispatch スナップショット（すべて数値）
    const double* listItems = nullptr;
    uint32_t nListItems = 0;
    uint32_t nReadLists = 0;
    const uint32_t* listOffsets = nullptr;    // nReadLists+1 個の累積先頭
    // append 出力（laneOut 末尾）の容量。0 ならリスト書込みなし。
    uint32_t maxListEvents = 0;
    uint32_t nWriteLists = 0;                // OP_LIST_* 書込み先 operand 上限
    uint32_t nPrivateLists = 0;              // privateLists 数（<= kMaxPrivateLists）
    const uint32_t* privateReadIdx = nullptr;  // readLists 内 index 配列
    const uint32_t* privateWriteIdx = nullptr; // writeLists 内 index 配列
    double* privateOut = nullptr;            // nPrivateLists*(kPrivateListCap+1) doubles
    uint32_t nSnapshotRW = 0;
    const uint32_t* snapshotRWReadIdx = nullptr;
    const uint32_t* snapshotRWWriteIdx = nullptr;
    uint32_t nGuardedSlots = 0;
    const uint32_t* guardedSlotIdx = nullptr;
    const uint32_t* guardedSlotGlobal = nullptr;
    // レーンごとの target Y 初期オフセット（0 なら従来どおり startY 共通）
    double posStepY = 0.0;
    uint32_t nSlots = 0;
    uint32_t lanes = 0;
    uint32_t maxPerLane = 64;
    uint32_t nWb = 0;
    const uint32_t* wbSlots = nullptr;   // nWb 個 — laneOut 書き戻し元スロット

    // フェンス矩形（scratch 座標、呼出し側で target から計算済み）
    double fenceL = -240, fenceR = 240, fenceB = -180, fenceT = 180;
    // lane 初期状態（dispatch 時点の実状態を全レーンへ複製）
    double startX = 0, startY = 0;
    double startDirection = 90;               // Heading (Scratch degrees)
    double penSize = 1;
    double penHSV[4] = {0, 100, 100, 0};      // h(0-100),s,v,transparency
    bool penDown = false;
    /// lanes>0 の初期 penDown（Program::endMustDown — 本体が全経路
    /// down 終了と証明された場合のみ真。lane0 は常に penDown）。
    bool penDownAll = false;
    /// lanes>0 の初期ペン属性（Program::endAttrMask/endAttr —
    /// 全終了経路で一様と証明された属性のみ）。bit k 未対応の
    /// 属性は dispatch 時点値を使う。
    uint32_t endAttrMask = 0;
    double endAttr[5] = {};
    bool miscLimits = true;                  // runtime->miscLimits（ペン幅 clamp）
    uint32_t baseSeed = 1;                   // 乱数 seed — dispatch 毎に変える
                                           // （固定だと全 dispatch で同一の
                                           // 乱数列になり描画が静止する）

    // 結果（executed=true のとき有効）: laneOut フラット double 配列
    // laneOutStride(nWb) × lanes — 呼出し側が走査して書き戻す。
    const double* laneOut = nullptr;         // GPU 側で readback 済み領域
    // CPU SIMD executor の compact list event 出力。kind/listIndex は
    // straight-line bytecode から静的に復元でき、ここには lane 昇順の
    // payload（append=value, replace/insert=index,value, delete=index,
    // deleteall=なし）だけを lane ごと compactListEventStride 幅で並べる。
    bool compactListEvents = false;
    // straight-line subset では位置/pen/変数の中間レーン writeback が
    // 観測不能なため、最終レーンだけを走査すればよいことを示す。
    bool laneStateOnlyFinal = false;
    const double* compactListEventData = nullptr;
    uint32_t compactListEventStride = 0;
    uint32_t nRecords = 0;                   // 描画された総ストローク数
    bool overflow = false;                   // レコード溢れ（→CPU へ）
    bool executed = false;
};

} // namespace xyo::gpu
