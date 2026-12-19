// xyo-cpp: xyo dialect → x86-64 機械語 lowering（LLVM 非依存バックエンド）。
//
// 正しさ優先の最も単純な方式:
//  - すべての SSA 値（op 結果・block argument）は 8 バイトのスタック
//    スロット住み。計算は rax/rcx/rdx/r8/r9（整数）と xmm0/xmm1（f64）
//    だけをスクラッチとして使い、結果は即座にスロットへ書き戻す。
//  - rbx = JitCtx*、r15 = yield カウンタ（callee-saved、helper 呼出しを
//    またいで生きる）。rbp フレーム。
//  - 構造化制御フローはラベル＋分岐へ展開。block argument（phi）は
//    合流点での並行代入を「全値を temp スロットへ読んでから書く」で実現。
//  - NaN 正規化: boxed を生む全経路で numCanonical（生 NaN → kNan）。
//    !xyo.f64 値は使いどきに NaN→0 heal（toNumber 境界と同じ意味論）。
//  - モジュールの全関数（entry + 手続き）を 1 つのコードバッファへ emit
//    し、xyo.call は関数ラベルへの直接 call。手続き ABI は
//    (JitCtx*, [ret slot], a0..aN) を SysV レジスタ/スタック引数で渡す。
//
// このファイルは lowering の中核（probe/emit 2 パス駆動・スロット配置・
// ABI・emitOp ディスパッチ）だけを持つ。op カテゴリ別の emit は
// lower_native_{yield,control,call,list,arith,cmp,conv,vars,string,parfor}.cpp、
// ループ単位の regalloc 解析は lower_native_regalloc.cpp へ分割済み。
// 新しい最適化の追加手順は docs/notes/jit/native-plugin-arch-2026-12-16.md。
#include <cstdlib>
#include "lower_native_internal.hpp"
#include "native_coro.hpp"

namespace xyo::native {

// 文字列の安定ストレージ。生成コードはポインタを直接焼き込むため、
// コンパイル後も生存し続ける必要がある。スクリプトキャッシュはエンジン
// 寿命まで生きるので、こちらも append-only のまま解放しない。
namespace {
std::mutex g_strPoolMtx;
std::deque<std::string> g_idPool;
std::deque<std::u16string> g_namePool;
std::deque<std::string> g_cstrPool;
std::unordered_map<std::string, const char*> g_cstrIndex;
std::deque<std::vector<uint64_t>> g_constPool;
} // namespace

// NUL 終端 UTF-8 文字列を安定アドレスで得る。
const char* internCStr(const std::string& s) {
    std::lock_guard<std::mutex> lock(g_strPoolMtx);
    auto it = g_cstrIndex.find(s);
    if (it != g_cstrIndex.end()) return it->second;
    g_cstrPool.push_back(s);
    const char* p = g_cstrPool.back().c_str();
    g_cstrIndex.emplace(g_cstrPool.back(), p);
    return p;
}

const uint8_t* internConstWords(const std::vector<uint64_t>& words) {
    std::lock_guard<std::mutex> lock(g_strPoolMtx);
    g_constPool.push_back(words);
    return reinterpret_cast<const uint8_t*>(g_constPool.back().data());
}

// ---------------- op フックレジストリ ----------------
//
// 実験的な op emit 改善を本体に触れずに差し込むためのテーブル。
// 契約は lower_native_internal.hpp の registerOpHook 宣言を参照。
// コンパイルは単一スレッドで行われ登録は static 初期化で完了するので
// ロックは要らない（並列 compile からの登録はサポートしない）。
namespace {
std::vector<OpEmitHook>& opHooks() {
    static std::vector<OpEmitHook> hooks;
    return hooks;
}
} // namespace

bool registerOpHook(OpEmitHook hook) {
    if (!hook) return false;
    opHooks().push_back(hook);
    return true;
}

// ---------------- 個別 op ----------------

void Lowerer::emitOp(mlir::Op& op) {
    invalidateVarFw(op);
    // prologue で計算済みの xyo.arg / xyo.to_num(arg)。本体では計算を
    // 省き、regalloc が割り当てたレジスタだけスロット値で更新する。
    if (!emittingHoist && hoistedOps.count(&op)) {
        reloadHoistedResult(op);
        return;
    }
    if (!emittingHoist && elidedOps.count(&op)) return;
    if (!emittingHoist && loopHoistedOps.count(&op)) return;
    if (!emittingHoist && chunkSkipOps.count(&op)) return;
    if (!emittingHoist) invalidateListReadCache(op);
    const std::string& n = op.name;
    // 実験フックを組込みより先に試す（契約は internal ヘッダ参照）。
    for (OpEmitHook hook : opHooks())
        if (hook(*this, op)) return;
    // bool×bool の and/or は truthy 化も一時スロット退避も不要。
    // (conv.cpp の汎用経路は !xyo.value オペランドの truthy 強制のため
    //  第1項を毎回 temp スロットへ退避するが、bool はその必要がない。)
    if ((n == "xyo.and" || n == "xyo.or" || n == "xyo.band" ||
         n == "xyo.bor") &&
        op.operands.size() >= 2 &&
        op.operands[0].type == mlir::Type::boolean() &&
        op.operands[1].type == mlir::Type::boolean()) {
        ldI(op.operands[0], Reg::rax);
        ldI(op.operands[1], Reg::rcx);
        if (n == "xyo.and" || n == "xyo.band")
            e().andRR(Reg::rax, Reg::rcx);
        else
            e().orRR(Reg::rax, Reg::rcx);
        storeResult(op.result(0));
        return;
    }
    // xyo.select with boolean condition: skip the cond temp slot round-trip.
    if (n == "xyo.select" && op.operands.size() >= 3 &&
        op.operands[0].type == mlir::Type::boolean()) {
        ldI(op.operands[0], Reg::rax);
        ldI(op.operands[1], Reg::rcx);
        ldI(op.operands[2], Reg::rdx);
        e().testRR(Reg::rax, Reg::rax);
        e().cmovcc(Cond::ne, Reg::rdx, Reg::rcx);
        e().movRR(Reg::rax, Reg::rdx);
        storeResult(op.result(0));
        return;
    }
    // 単一 use の from_int を to_num に融合した形: from_int を emit せず
    // ここで i32→f64 変換まで直接行う。
    if (n == "xyo.to_num" && !emittingHoist &&
        directFromIntNumOps.count(&op) && !op.operands.empty() &&
        op.operands[0].valid() && op.operands[0].op &&
        op.operands[0].op->operands.size() == 1) {
        const mlir::Value& src = op.operands[0].op->operands[0];
        loadIntNorm(src, Reg::rax);
        e().cvtsi2sd(Xmm::xmm0, Reg::rax);
        storeResult(op.result(0));
        return;
    }
    // xyo.to_num(xyo.from_int(x)) は from_int が既に素の double ビットを
    // 持つ（i32→double は常に有限・NaN なし）ので bitcast だけでよい。
    if (n == "xyo.to_num" && !op.operands.empty() &&
        op.operands[0].valid() && op.operands[0].op &&
        op.operands[0].op->name == "xyo.from_int") {
        ldI(op.operands[0], Reg::rax);
        e().movqToXmm(Xmm::xmm0, Reg::rax);
        storeResult(op.result(0));
        return;
    }
    if (emitConvOp(op)) return;
    if (emitArithOp(op)) return;
    if (emitCmpOp(op)) return;
    if (emitPfOps(op)) return;
    if (emitStringOp(op)) return;
    if (emitVarOp(op)) return;
    if (emitArgOp(op)) return;
    // ---- 手続き呼出し ----
    if (n == "xyo.call") {
        emitCall(op);
        return;
    }
    if (emitProcRetOp(op)) return;
    // ---- リスト ----
    if (n.compare(0, 9, "xyo.list.") == 0) {
        emitListOp(op);
        return;
    }
    // ---- yield 系 ----
    if (n == "xyo.loop_yield") {
        emitLoopYield(op);
        return;
    }
    if (n == "xyo.warp_yield") {
        emitWarpYield(op);
        return;
    }
    if (n == "xyo.stop") {
        emitStop(op);
        return;
    }
    if (emitEmptyRepeatOp(op)) return;
    // ---- 構造化制御フロー ----
    if (n == "xyo.if") {
        emitIf(op);
        return;
    }
    if (n == "xyo.all_at_once") {
        emitAllAtOnce(op);
        return;
    }
    if (n == "xyo.while") {
        emitWhile(op);
        return;
    }
    if (n == "xyo.repeat") {
        emitRepeat(op);
        return;
    }
    if (n == "xyo.forever") {
        emitForever(op);
        return;
    }
    if (n == "xyo.for_each") {
        emitForEach(op);
        return;
    }
    // ---- 待機系 ----
    if (n == "xyo.wait_until") {
        emitWaitUntil(op);
        return;
    }
    if (n == "xyo.bcastwait") {
        emitBcastWait(op);
        return;
    }
    // ---- compat ----
    if (n == "xyo.compat.call") {
        emitCompat(op, false);
        return;
    }
    if (n == "xyo.compat.get") {
        emitCompat(op, true);
        return;
    }
    if (emitDirectOp(op)) return;
    if (emitWaitOp(op)) return;
    if (n == "xyo.matpow.try") {
        emitMatPowTry(op);
        return;
    }
    if (n == "xyo.monitor") {
        const std::string id(op.attrStr("id"));
        e().movRR(Reg::rdi, Reg::rbx);
        e().movImm64(Reg::rsi, reinterpret_cast<int64_t>(
                         internCStr(id)));
        e().movImm32signext(Reg::rdx,
                            static_cast<int32_t>(op.attrInt("vis")));
        callSym((void*)&xyo_var_monitor);
        if (!funcListHdr.empty()) reloadFuncListHdr();
        return;
    }
    if (n == "xyo.pen.setsize") {
        if (op.operands.empty()) {
            failOp(op, "xyo.pen.setsize missing operand");
            return;
        }
        loadAsBits(op.operands[0]);
        e().movRR(Reg::rsi, Reg::rax);
        e().movRR(Reg::rdi, Reg::rbx);
        callSym((void*)&xyo_pen_setsize);
        if (!funcListHdr.empty()) reloadFuncListHdr();
        return;
    }
    if (n == "xyo.snd.volume") {
        e().movRR(Reg::rdi, Reg::rbx);
        callSym((void*)&xyo_snd_getvolume);
        storeResult(op.result(0));
        return;
    }
    if (n == "xyo.snd.setvolume" || n == "xyo.snd.changevolume") {
        if (op.operands.empty()) {
            failOp(op, "xyo.snd volume missing operand");
            return;
        }
        loadAsBits(op.operands[0]);
        if (coroFn) {
            // miscLimits の 1-tick 待ちは begin の戻り値で条件付き
            // suspend する（Fiber なしでは helper 内 xyo_yield が効かない）。
            mayYield = true;
            voluntaryYield = true;
            e().movRR(Reg::rsi, Reg::rax);
            e().movRR(Reg::rdi, Reg::rbx);
            callSym(n == "xyo.snd.setvolume"
                        ? (void*)&xyo_snd_setvolume_begin
                        : (void*)&xyo_snd_changevolume_begin);
            if (!funcListHdr.empty()) reloadFuncListHdr();
            Emitter::Label done = e().newLabel();
            e().testRR(Reg::rax, Reg::rax);
            e().jcc(Cond::e, done);
            Emitter::Label resume = e().newLabel();
            emitCoroSuspend(resume);
            e().bind(resume);
            xaReloadAll();
            if (!funcListHdr.empty()) reloadFuncListHdr();
            e().bind(done);
            return;
        }
        e().movRR(Reg::rsi, Reg::rax);
        e().movRR(Reg::rdi, Reg::rbx);
        callSym(n == "xyo.snd.setvolume"
                    ? (void*)&xyo_snd_setvolume
                    : (void*)&xyo_snd_changevolume);
        if (!funcListHdr.empty()) reloadFuncListHdr();
        return;
    }
    failOp(op, "unsupported op");
}

// ---------------- 関数単位の emit ----------------

namespace {

// 1 関数の本体（region 内を再帰）を決定論的に走査し、prologue で行う
// 準備を済ませる。IR のみで決まるので probe/emit 両パスで一致する。
//  1. 使用する全変数スロットの Variable* を ctx->varSlotData から
//     フレームスロットへ preload（loadVarPtr を 1 ロードにする）。
//  2. 全 use が xyo.list.* の ptr オペランド(0) だけの xyo.list.ptr
//     （use なしを含む）を directListPtr に登録し、consumer が
//     loadVarPtr を直発行できるようにする。同じリスト変数は
//     Variable::list (SList*) も preload し、fast path の 1 ロードを省く。
//  3. 不変な xyo.arg と xyo.to_num(xyo.arg) を prologue で 1 回だけ
//     計算し、本体ではスキップ（regalloc 割付レジスタのみ再ロード）。
//     use が比較・算術など型非依存な consumer に閉じている arg は
//     正準数値文字列なら数値へ正規化してから hoist する。
//  4. xyo.to_num(xyo.from_int(x)) で from_int が単一 use なら from_int を
//     emit せず to_num 側で直接 i32→f64 変換する（その IR 情報を収集）。
void preparePrologue(Lowerer& l, mlir::Block& body) {
    std::map<uint32_t, int32_t> varSlots;
    auto addVar = [&](uint32_t idx) {
        if (varSlots.find(idx) != varSlots.end()) return;
        varSlots.emplace(idx, l.allocSlot());
    };
    std::unordered_map<const mlir::Op*, uint32_t> listPtrs;
    std::unordered_set<const mlir::Op*> nonDirect;
    std::unordered_set<const mlir::Op*> argOps;
    std::vector<mlir::Op*> argOrder;
    std::function<void(mlir::Block&, bool, int)> walk =
        [&](mlir::Block& b, bool inCallee, int depth) {
        for (mlir::Op* op : b.ops) {
            // list.ptr の use: list op の operand 0 以外は直結不可。
            for (size_t oi = 0; oi < op->operands.size(); ++oi) {
                const mlir::Value& v = op->operands[oi];
                if (v.valid() && v.op && v.op->name == "xyo.list.ptr" &&
                    !(oi == 0 && op->name.compare(0, 9, "xyo.list.") == 0))
                    nonDirect.insert(v.op);
            }
            const std::string& n = op->name;
            if (n == "xyo.getvar" || n == "xyo.setvar") {
                addVar(l.slotFor(std::string(op->attrStr("id")),
                                 std::string(op->attrStr("name")), false));
            } else if (n == "xyo.list.ptr") {
                const uint32_t idx =
                    l.slotFor(std::string(op->attrStr("id")),
                              std::string(op->attrStr("name")), true);
                addVar(idx);
                listPtrs.emplace(op, idx);
            } else if (n == "xyo.warp_yield") {
                const std::string vars(op->attrStr("vars"));
                size_t pos = 0;
                while (!vars.empty()) {
                    const size_t end = vars.find('\x1e', pos);
                    const std::string entry = vars.substr(
                        pos, end == std::string::npos ? std::string::npos
                                                      : end - pos);
                    const size_t sep = entry.find('\x1f');
                    if (sep != std::string::npos)
                        addVar(l.slotFor(entry.substr(0, sep),
                                         entry.substr(sep + 1), false));
                    if (end == std::string::npos) break;
                    pos = end + 1;
                }
            } else if (n == "xyo.parfor.try") {
                std::string raw(op->attrStr("lists"));
                std::vector<std::string> tokens;
                size_t pos = 0;
                while (pos <= raw.size()) {
                    const size_t sep = raw.find('\x1e', pos);
                    std::string tok = raw.substr(
                        pos, sep == std::string::npos ? std::string::npos
                                                      : sep - pos);
                    if (!tok.empty()) tokens.push_back(std::move(tok));
                    if (sep == std::string::npos) break;
                    pos = sep + 1;
                }
                const size_t k = tokens.size() / 2;
                if (k >= 1 && k <= 16) {
                    for (size_t t = 0; t + 1 < tokens.size(); t += 2)
                        addVar(l.slotFor(tokens[t], tokens[t + 1], true));
                    addVar(l.slotFor(std::string(op->attrStr("counter")),
                                     std::string(op->attrStr("cname")),
                                     false));
                }
            } else if (n == "xyo.matpow.try") {
                const std::string raw(op->attrStr("vars"));
                size_t pos = 0;
                while (pos < raw.size()) {
                    const size_t sep = raw.find('\x1e', pos);
                    const std::string part = raw.substr(
                        pos, sep == std::string::npos ? std::string::npos
                                                      : sep - pos);
                    if (part.empty()) break;
                    const size_t mid = part.find('\x1f');
                    if (mid == std::string::npos) break;
                    addVar(l.slotFor(part.substr(0, mid),
                                     part.substr(mid + 1), false));
                    if (sep == std::string::npos) break;
                    pos = sep + 1;
                }
            } else if (n == "xyo.arg") {
                // inline 展開される callee 内の arg は呼出し側で hoist
                // できない（実引数で置き換わる）ので収集しない。
                if (!inCallee) {
                    const uint32_t ai =
                        static_cast<uint32_t>(op->attrInt("index"));
                    if (ai + l.argBase < l.paramSlots.size()) {
                        if (argOps.insert(op).second) argOrder.push_back(op);
                    }
                }
            }
            for (auto& r : op->regions)
                if (r)
                    for (auto& rb : r->blocks) walk(*rb, inCallee, depth);
            // inline 展開される呼出し先の変数・リスト参照も caller の
            // prologue で preload/ヘッダキャッシュする（p3..p8 に inline
            // される p9 の pow2 リスト等）。
            if (n == "xyo.call" && depth < 8 && l.sh && l.sh->mod &&
                callWillInline(*op, l.sh, depth)) {
                mlir::Module::Function* cf =
                    l.sh->mod->function(std::string(op->attrStr("callee")));
                if (cf && cf->body) walk(*cf->body, true, depth + 1);
            }
        }
    };
    walk(body, false, 0);

    // 不変 to_num(arg) を収集（arg 集合が確定した後）。同時に xyo.arg の
    // use を走査し、数値比較・算術などの型非依存な consumer だけに使われて
    // いる arg を「数値正準化してよい」ものとして集める。
    std::vector<mlir::Op*> numOrder;
    std::unordered_map<const mlir::Op*, int> useCount;
    std::vector<mlir::Op*> fromIntNumCandidates;
    std::unordered_set<const mlir::Op*> foldedFromInt;
    std::unordered_set<const mlir::Op*> otherFromInt;
    std::unordered_set<const mlir::Op*> nonNumericUse;
    std::unordered_set<const mlir::Op*> numericArgOps = argOps;
    auto isFoldedListIndexOp = [](const std::string& n) {
        return n == "xyo.list.item" || n == "xyo.list.item.i" ||
               n == "xyo.list.item.num" || n == "xyo.list.item.num.i" ||
               n == "xyo.list.replace";
    };
    auto argConsumerNumericSafe = [](const std::string& cn) {
        return cn == "xyo.to_num" || cn == "xyo.to_num.d" ||
               cn == "xyo.cmp.guarded" || cn == "xyo.lt" ||
               cn == "xyo.gt" || cn == "xyo.eq" ||
               cn == "xyo.int_exact_ok" || cn == "xyo.to_int" ||
               cn == "xyo.add" || cn == "xyo.sub" || cn == "xyo.mul" ||
               cn == "xyo.div" || cn == "xyo.mod" || cn == "xyo.round" ||
               cn == "xyo.mathop";
    };
    std::function<void(mlir::Block&)> walkNum = [&](mlir::Block& b) {
        for (mlir::Op* op : b.ops) {
            if (op->name == "xyo.to_num" && !op->operands.empty() &&
                op->operands[0].valid() && op->operands[0].op) {
                if (argOps.count(op->operands[0].op))
                    numOrder.push_back(op);
                if (op->operands[0].op->name == "xyo.from_int")
                    fromIntNumCandidates.push_back(op);
            }
            for (size_t oi = 0; oi < op->operands.size(); ++oi) {
                const mlir::Value& v = op->operands[oi];
                if (!v.valid() || !v.op) continue;
                ++useCount[v.op];
                {
                    // boxed 演算/mathop/round/to_num/to_int のオペランドは
                    // toNumber 境界の numeric consumer。それ以外の consumer
                    // （setvar/yield/call/list 書き込み/比較/truthy 等）は
                    // 生の boxed 値を観測し得るので numeric-only としない。
                    const std::string& cn = op->name;
                    const bool numC =
                        cn == "xyo.add" || cn == "xyo.sub" ||
                        cn == "xyo.mul" || cn == "xyo.div" ||
                        cn == "xyo.mod" || cn == "xyo.mathop" ||
                        cn == "xyo.round" || cn == "xyo.to_num" ||
                        cn == "xyo.to_int" ||
                        // list index は toNumber 境界（NaN→0 で等価）。
                        // 値側の operand も数値なら stored box も同じ。
                        cn == "xyo.list.item" ||
                        cn == "xyo.list.item.i" ||
                        cn == "xyo.list.item.num" ||
                        cn == "xyo.list.item.num.i";
                    if (!numC) nonNumericUse.insert(v.op);
                }
                if (v.op->name == "xyo.from_int") {
                    if (oi == 1 && isFoldedListIndexOp(op->name))
                        foldedFromInt.insert(v.op);
                    else
                        otherFromInt.insert(v.op);
                }
                if (!argOps.count(v.op)) continue;
                if (!argConsumerNumericSafe(op->name))
                    numericArgOps.erase(v.op);
            }
            for (auto& r : op->regions)
                if (r)
                    for (auto& rb : r->blocks) walkNum(*rb);
        }
    };
    walkNum(body);
    for (mlir::Op* num : fromIntNumCandidates) {
        mlir::Op* fi = num->operands[0].op;
        if (fi && fi->operands.size() == 1 && useCount[fi] == 1) {
            l.elidedOps.insert(fi);
            l.directFromIntNumOps.insert(num);
        }
    }
    // mod(floor(div(x,K)),M) の融合では mod 側が x から直接再計算する。
    // 単一使用の floor と div は emission を省き、融合 guard が外れた
    // ときだけ generic 経路で helper を使って再構成する。
    {
        std::function<void(mlir::Block&)> walkModFuse =
            [&](mlir::Block& b) {
                for (mlir::Op* op : b.ops) {
                    if (op->name == "xyo.mod") {
                        Lowerer::ModFloorDivMatch m;
                        if (l.matchModFloorDiv(*op, &m) && m.mathOp &&
                            m.divOp && useCount[m.mathOp] == 1 &&
                            useCount[m.divOp] == 1) {
                            l.elidedOps.insert(m.mathOp);
                            l.elidedOps.insert(m.divOp);
                        }
                    }
                    for (auto& r : op->regions)
                        if (r)
                            for (auto& rb : r->blocks) walkModFuse(*rb);
                }
            };
        walkModFuse(body);
    }
    // cmp.guarded(abox,bbox, to_num(a), to_num(b)) で影 to_num が比較専用
    // なら、両 to_num を省いて fast path は bits を直接 bitcast 比較する。
    {
        auto sameVal = [](const mlir::Value& a, const mlir::Value& b) {
            if (a.valid() != b.valid()) return false;
            if (!a.valid()) return false;
            if (a.isBlockArg() != b.isBlockArg()) return false;
            if (a.isBlockArg())
                return a.block == b.block && a.argIndex == b.argIndex &&
                       a.type == b.type;
            return a.op == b.op && a.index == b.index && a.type == b.type;
        };
        std::function<void(mlir::Block&)> walkCmp = [&](mlir::Block& b) {
            for (mlir::Op* op : b.ops) {
                if (op->name == "xyo.cmp.guarded" && op->operands.size() >= 4) {
                    auto shadowSrc = [&](const mlir::Value& sh,
                                         const mlir::Value& bits)
                        -> mlir::Op* {
                        if (!sh.valid() || !sh.op ||
                            sh.op->name != "xyo.to_num" ||
                            sh.op->operands.size() != 1)
                            return nullptr;
                        if (useCount[sh.op] != 1) return nullptr;
                        if (!sameVal(sh.op->operands[0], bits)) return nullptr;
                        return sh.op;
                    };
                    mlir::Op* t2 = shadowSrc(op->operands[2], op->operands[0]);
                    mlir::Op* t3 = shadowSrc(op->operands[3], op->operands[1]);
                    bool specialized = false;
                    if (t2 && t3 && t2 != t3 &&
                        op->operands[0].op && op->operands[1].op) {
                        mlir::Op* aOp = op->operands[0].op;
                        mlir::Op* bOp = op->operands[1].op;
                        auto xOf = [](mlir::Op* o) -> const mlir::Value* {
                            if (o && o->name == "xyo.from_int" &&
                                o->operands.size() == 1 &&
                                o->operands[0].type == mlir::Type::i32())
                                return &o->operands[0];
                            return nullptr;
                        };
                        auto lpOf = [](mlir::Op* o) -> const mlir::Value* {
                            if (o && o->name == "xyo.list.length" &&
                                o->operands.size() == 1 &&
                                o->operands[0].valid() && o->operands[0].op &&
                                o->operands[0].op->name == "xyo.list.ptr")
                                return &o->operands[0];
                            return nullptr;
                        };
                        const mlir::Value* x0 = xOf(aOp);
                        const mlir::Value* l0 = lpOf(aOp);
                        const mlir::Value* x1 = xOf(bOp);
                        const mlir::Value* l1 = lpOf(bOp);
                        const int64_t pred = op->attrInt("pred");
                        if (((x0 && l1) || (l0 && x1)) && pred >= 0 &&
                            pred <= 5 && useCount[aOp] == 2 &&
                            useCount[bOp] == 2) {
                            l.elidedOps.insert(aOp);
                            l.elidedOps.insert(bOp);
                            l.elidedOps.insert(t2);
                            l.elidedOps.insert(t3);
                            Lowerer::CmpIntLenFuse f;
                            f.x = x0 ? x0 : x1;
                            f.listPtr = l0 ? l0 : l1;
                            f.fromLeft = x0 != nullptr;
                            l.cmpIntLenFuse[op] = f;
                            specialized = true;
                        }
                    }
                    bool sideFused = false;
                    if (!specialized) {
                        auto fuseSide = [&](const mlir::Value& bits,
                                            const mlir::Value& sh)
                            -> const mlir::Value* {
                            if (!bits.valid() || !bits.op ||
                                bits.op->name != "xyo.from_int" ||
                                bits.op->operands.size() != 1 ||
                                bits.op->operands[0].type !=
                                    mlir::Type::i32())
                                return nullptr;
                            if (!sh.valid() || !sh.op ||
                                sh.op->name != "xyo.to_num" ||
                                sh.op->operands.size() != 1)
                                return nullptr;
                            if (!sameVal(sh.op->operands[0], bits))
                                return nullptr;
                            if (useCount[bits.op] != 2 ||
                                useCount[sh.op] != 1)
                                return nullptr;
                            return &bits.op->operands[0];
                        };
                        const mlir::Value* fx0 =
                            fuseSide(op->operands[0], op->operands[2]);
                        const mlir::Value* fx1 =
                            fuseSide(op->operands[1], op->operands[3]);
                        const int64_t gp = op->attrInt("pred");
                        if ((fx0 || fx1) &&
                            (gp == 0 || gp == 1 || gp == 4)) {
                            Lowerer::CmpFromIntFuse cf;
                            if (fx0) {
                                l.elidedOps.insert(op->operands[0].op);
                                l.elidedOps.insert(op->operands[2].op);
                                cf.x0 = fx0;
                            } else {
                                // 反対側の影 to_num も単一使用・同一値なら
                                // 省略し、fast path は bits を直接 bitcast。
                                const mlir::Value& bits = op->operands[0];
                                const mlir::Value& sh = op->operands[2];
                                if (bits.valid() && sh.valid() && sh.op &&
                                    sh.op->name == "xyo.to_num" &&
                                    sh.op->operands.size() == 1 &&
                                    useCount[sh.op] == 1 &&
                                    sameVal(sh.op->operands[0], bits)) {
                                    cf.s0 = true;
                                    l.elidedOps.insert(sh.op);
                                }
                            }
                            if (fx1) {
                                l.elidedOps.insert(op->operands[1].op);
                                l.elidedOps.insert(op->operands[3].op);
                                cf.x1 = fx1;
                            } else {
                                const mlir::Value& bits = op->operands[1];
                                const mlir::Value& sh = op->operands[3];
                                if (bits.valid() && sh.valid() && sh.op &&
                                    sh.op->name == "xyo.to_num" &&
                                    sh.op->operands.size() == 1 &&
                                    useCount[sh.op] == 1 &&
                                    sameVal(sh.op->operands[0], bits)) {
                                    cf.s1 = true;
                                    l.elidedOps.insert(sh.op);
                                }
                            }
                            l.cmpFromIntFuse[op] = cf;
                            sideFused = true;
                        }
                    }
                    if (!specialized && !sideFused && t2 && t3 &&
                        t2 != t3) {
                        l.elidedOps.insert(t2);
                        l.elidedOps.insert(t3);
                        l.fusedShadowCmp.insert(op);
                    }
                }
                for (auto& r : op->regions)
                    if (r)
                        for (auto& rb : r->blocks) walkCmp(*rb);
            }
        };
        walkCmp(body);
    }
    // while condition の pure boolean tree（and/or/bnot/cmp.i）を、bool を
    // 実体化せず分岐へ直接落とす計画を立てる。tree node は同一 before
    // block 内で単一使用のものだけ elide し、leaf（cmp.guarded など既に
    // emit される bool 値）は元の位置で emit された結果を loadBool する。
    {
        std::function<void(mlir::Block&, mlir::Op*)> walkCond =
            [&](mlir::Block& b, mlir::Op* regionOwner) {
            auto planHasCmpI = [](const Lowerer::CondTreePtr& p,
                                  auto&& self) -> bool {
                if (!p) return false;
                if (p->kind == Lowerer::CondTreePlan::Kind::CmpI)
                    return true;
                return self(p->l, self) || self(p->r, self);
            };
            auto makePlan = [&](mlir::Op* target,
                                const mlir::Value& condVal,
                                bool requireCmpI = false) {
                std::vector<mlir::Op*> toElide;
                std::function<Lowerer::CondTreePtr(const mlir::Value&)>
                    build;
                build = [&](const mlir::Value& v) -> Lowerer::CondTreePtr {
                    if (!v.valid() ||
                        v.type != mlir::Type::boolean())
                        return nullptr;
                    if (!v.op) {
                        // block argument bool（emit 済み slot を読む leaf）
                        auto n = std::make_shared<Lowerer::CondTreePlan>();
                        n->kind = Lowerer::CondTreePlan::Kind::Leaf;
                        n->value = v;
                        return n;
                    }
                    mlir::Op* op = v.op;
                    if (l.elidedOps.count(op)) return nullptr;
                    const std::string& n = op->name;
                    const bool sameBlock = op->parent == &b;
                    const bool tree = n == "xyo.bnot" || n == "xyo.not" ||
                                      n == "xyo.and" || n == "xyo.or" ||
                                      n == "xyo.band" || n == "xyo.bor" ||
                                      n == "xyo.cmp.i" ||
                                      (n == "xyo.cmp.guarded" &&
                                       l.cmpFromIntFuse.count(op) != 0);
                    if (tree && sameBlock && useCount[op] == 1) {
                        if (n == "xyo.bnot" || n == "xyo.not") {
                            if (op->operands.size() == 1 &&
                                op->resultTypes.size() == 1 &&
                                op->resultTypes[0] ==
                                    mlir::Type::boolean()) {
                                auto child = build(op->operands[0]);
                                if (!child) return nullptr;
                                auto node = std::make_shared<
                                    Lowerer::CondTreePlan>();
                                node->kind =
                                    Lowerer::CondTreePlan::Kind::Not;
                                node->l = child;
                                toElide.push_back(op);
                                return node;
                            }
                        } else if (n == "xyo.and" || n == "xyo.or" ||
                                   n == "xyo.band" ||
                                   n == "xyo.bor") {
                            if (op->operands.size() >= 2 &&
                                op->operands[0].valid() &&
                                op->operands[1].valid() &&
                                op->operands[0].type ==
                                    mlir::Type::boolean() &&
                                op->operands[1].type ==
                                    mlir::Type::boolean() &&
                                op->resultTypes.size() == 1 &&
                                op->resultTypes[0] ==
                                    mlir::Type::boolean()) {
                                auto a = build(op->operands[0]);
                                if (!a) return nullptr;
                                auto bb = build(op->operands[1]);
                                if (!bb) return nullptr;
                                auto node = std::make_shared<
                                    Lowerer::CondTreePlan>();
                                node->kind =
                                    (n == "xyo.and" || n == "xyo.band")
                                        ? Lowerer::CondTreePlan::Kind::And
                                        : Lowerer::CondTreePlan::Kind::Or;
                                node->l = a;
                                node->r = bb;
                                toElide.push_back(op);
                                return node;
                            }
                        } else if (n == "xyo.cmp.i") {
                            if (op->operands.size() >= 2 &&
                                op->resultTypes.size() == 1 &&
                                op->resultTypes[0] ==
                                    mlir::Type::boolean()) {
                                auto node = std::make_shared<
                                    Lowerer::CondTreePlan>();
                                node->kind =
                                    Lowerer::CondTreePlan::Kind::CmpI;
                                node->cmpOp = op;
                                node->a = op->operands[0];
                                node->b = op->operands[1];
                                node->pred = op->attrInt("pred");
                                toElide.push_back(op);
                                return node;
                            }
                        } else if (n == "xyo.cmp.guarded" &&
                                   l.cmpFromIntFuse.count(op)) {
                            auto node = std::make_shared<
                                Lowerer::CondTreePlan>();
                            node->kind =
                                Lowerer::CondTreePlan::Kind::CmpGuarded;
                            node->cmpOp = op;
                            node->pred = op->attrInt("pred");
                            toElide.push_back(op);
                            return node;
                        }
                    }
                    // 通常 emit される bool leaf（tree node でも単一使用で
                    // なければこちらに落ちる）。
                    auto n2 = std::make_shared<Lowerer::CondTreePlan>();
                    n2->kind = Lowerer::CondTreePlan::Kind::Leaf;
                    n2->value = v;
                    return n2;
                };
                auto plan = build(condVal);
                if (plan && requireCmpI &&
                    !planHasCmpI(plan, planHasCmpI))
                    plan.reset();
                if (plan) {
                    for (mlir::Op* eop : toElide)
                        l.elidedOps.insert(eop);
                    l.condTreePlans[target] = plan;
                }
            };
            mlir::Op* ct = b.lastOp();
            // wait_until の条件ブロックは emitWaitUntil が loadBool で
            // 直接読むため、ここで tree node を elide/condTreePlans に
            // 置くと bnot 等の結果スロットが未書込になる。専用の
            // walkNotNot/walkBnot/slot 併合だけに任せる。
            if (ct && ct->name == "xyo.condition" && !ct->operands.empty() &&
                (!regionOwner || regionOwner->name != "xyo.wait_until"))
                makePlan(ct, ct->operands[0]);
            for (mlir::Op* op : b.ops) {
                if (op->name == "xyo.if" && !op->operands.empty() &&
                    op->operands[0].valid() &&
                    op->operands[0].type == mlir::Type::boolean())
                    makePlan(op, op->operands[0], true);
            }
            for (mlir::Op* op : b.ops)
                for (auto& r : op->regions)
                    if (r)
                        for (auto& rb : r->blocks) walkCond(*rb, op);
        };
        walkCond(body, nullptr);
    }
    // bnot(bnot(x)) は x に等しい。内側 bnot が outer からのみ使われて
    // いれば両方 elide し、outer の結果スロットを x の結果へ併合する
    // （quicksort の until 条件 bnot(bnot(cmp)) の xor/store を消す）。
    {
        std::function<void(mlir::Block&)> walkNotNot =
            [&](mlir::Block& b) {
                for (mlir::Op* op : b.ops) {
                    if (l.elidedOps.count(op)) continue;
                    if (op->name == "xyo.bnot" && op->operands.size() == 1 &&
                        op->result(0).valid()) {
                        const mlir::Value& in = op->operands[0];
                        if (in.valid() && in.op &&
                            in.op->name == "xyo.bnot" &&
                            in.op->operands.size() == 1 &&
                            useCount[in.op] == 1) {
                            const mlir::Value& base = in.op->operands[0];
                            // bnot(bnot(x)) は x が bool のときだけ x と等しい。
                            // 非 bool の x では truthy 化された bool が必要で、
                            // x の slot をそのまま併合すると slot 未書込の
                            // ゴミを読む（tw-comparison-matrix で発覚）。
                            if (base.valid() &&
                                base.type == mlir::Type::boolean() &&
                                (!base.op ||
                                 !l.elidedOps.count(base.op)) &&
                                !l.elidedOps.count(in.op)) {
                                l.elidedOps.insert(in.op);
                                l.elidedOps.insert(op);
                                l.slots[keyOf(op->result(0))] = l.slotOf(base);
                            }
                        }
                    }
                    for (auto& r : op->regions)
                        if (r)
                            for (auto& rb : r->blocks) walkNotNot(*rb);
                }
            };
        walkNotNot(body);
    }
    // xyo.bnot(xyo.cmp.guarded/cmp.i) で比較結果の use が bnot だけなら、
    // 比較側で条件を反転し bnot を省く（until ループ条件で毎反復 xor +
    // bool store を消す）。bnot 結果は比較結果スロットへ併合する。
    {
        std::function<void(mlir::Block&)> walkBnot = [&](mlir::Block& b) {
            for (mlir::Op* op : b.ops) {
                if (l.elidedOps.count(op)) continue;
                if (op->name == "xyo.bnot" && op->operands.size() == 1) {
                    const mlir::Value& in = op->operands[0];
                    if (in.valid() && in.op &&
                        !l.elidedOps.count(in.op) &&
                        (in.op->name == "xyo.cmp.guarded" ||
                         in.op->name == "xyo.cmp.i") &&
                        useCount[in.op] == 1 && op->result(0).valid()) {
                        l.invertedCmpOps.insert(in.op);
                        l.elidedOps.insert(op);
                        l.slots[keyOf(op->result(0))] = l.slotOf(in);
                    }
                }
                for (auto& r : op->regions)
                    if (r)
                        for (auto& rb : r->blocks) walkBnot(*rb);
            }
        };
        walkBnot(body);
    }
    // region を持たない葉/ラッパー手続きでは、単一使用（または未使用）の
    // 定数を prologue でスロットへ materialize せず使用点で即値展開する。
    // パラメータ多数の sha256 の小関数で const 初期化が数十命令に及ぶ。
    // （region 関数では制御 op の入口コピーが slot を生読みする経路が
    //  残るため対象外。）
    {
        bool hasRegions = false;
        std::function<void(mlir::Block&)> scanReg =
            [&](mlir::Block& b) {
                for (mlir::Op* op : b.ops) {
                    if (!op->regions.empty()) hasRegions = true;
                    for (auto& r : op->regions)
                        if (r)
                            for (auto& rb : r->blocks) scanReg(*rb);
                }
            };
        scanReg(body);
        if (!hasRegions) {
            std::function<void(mlir::Block&)> scanC =
                [&](mlir::Block& b) {
                    for (mlir::Op* op : b.ops) {
                        if (op->name == "xyo.const" ||
                            op->name == "xyo.const.f64" ||
                            op->name == "xyo.const.i") {
                            auto it = useCount.find(op);
                            const int uc =
                                it == useCount.end() ? 0 : it->second;
                            if (uc <= 1) l.elidedOps.insert(op);
                        }
                    }
                };
            scanC(body);
        }
    }
    // リスト索引としてだけ使われる xyo.from_int は、list fast path が
    // i32 オペランドから直接 offset を作るため emission を省ける
    // （slow path は i32 から boxed bits を再構成する）。
    static const bool noFromIntElide = [] {
        const char* e = std::getenv("XYO_NATIVE_NOINTELIDE");
        return e && e[0] == '1';
    }();
    if (!noFromIntElide) {
        for (const mlir::Op* fi : foldedFromInt) {
            if (!otherFromInt.count(fi)) l.elidedOps.insert(fi);
        }
    }

    // 全 consumer が numeric-only の boxed 算術結果を特定し、producer で
    // NaN→+0 正規化して素の非 NaN 数値 bits を保証する。downstream の
    // タグ検査・box NaN 分岐・mathop の to_num 検査を消せる。
    {
        static const std::unordered_set<std::string> normOps = {
            "xyo.add", "xyo.sub", "xyo.mul", "xyo.div",
            "xyo.mod", "xyo.mathop", "xyo.round"};
        std::function<void(mlir::Block&)> scanNorm =
            [&](mlir::Block& b) {
                for (mlir::Op* op : b.ops) {
                    if (normOps.count(op->name) &&
                        !l.elidedOps.count(op) &&
                        op->resultTypes.size() == 1 &&
                        op->result(0).valid() &&
                        op->result(0).type == mlir::Type::value()) {
                        auto it = useCount.find(op);
                        if (it != useCount.end() && it->second > 0 &&
                            !nonNumericUse.count(op)) {
                            l.nonNanNumericKeys.insert(
                                keyOf(op->result(0)));
                        }
                    }
                    for (auto& r : op->regions)
                        if (r)
                            for (auto& rb : r->blocks) scanNorm(*rb);
                }
            };
        scanNorm(body);
    }
    // リスト読み/書きの値・索引としてだけ使われる xyo.box.f は、
    // fast path が数値影 f64 を直接使う/loadAsBits が elided box.f を
    // 元の f64 から再構成するため emission を省ける。
    {
        auto isListBoxConsumer = [](const std::string& n, size_t oi) {
            if ((n == "xyo.list.item" || n == "xyo.list.item.i" ||
                 n == "xyo.list.item.num" ||
                 n == "xyo.list.item.num.i") && oi == 1)
                return true;
            if (n == "xyo.list.add" && oi == 1) return true;
            if ((n == "xyo.list.replace" || n == "xyo.list.replace.i") &&
                oi == 2)
                return true;
            if (n == "xyo.list.insert" && oi == 2) return true;
            if (n == "xyo.list.contains" && oi == 1) return true;
            return false;
        };
        std::function<void(mlir::Block&)> walkBoxIdx =
            [&](mlir::Block& b) {
                for (mlir::Op* op : b.ops) {
                    for (size_t oi = 0; oi < op->operands.size(); ++oi) {
                        if (!isListBoxConsumer(op->name, oi)) continue;
                        const mlir::Value& v = op->operands[oi];
                        if (!v.valid() || !v.op ||
                            v.op->name != "xyo.box.f")
                            continue;
                        mlir::Op* bop = v.op;
                        if (useCount[bop] == 1 &&
                            !l.elidedOps.count(bop) &&
                            bop->operands.size() == 1 &&
                            bop->operands[0].valid())
                            l.elidedOps.insert(bop);
                    }
                    for (auto& r : op->regions)
                        if (r)
                            for (auto& rb : r->blocks) walkBoxIdx(*rb);
                }
            };
        walkBoxIdx(body);
    }
    l.varPtrSlots = std::move(varSlots);
    {
        std::map<uint32_t, char> listIdx;
        for (const auto& kv : listPtrs) {
            if (nonDirect.count(kv.first)) continue;
            l.directListPtr.emplace(kv.first, kv.second);
            listIdx[kv.second] = 1;
        }
        // direct list.ptr が参照する各リスト変数について SList* の
        // フレームスロットを 1 つ確保する（昇順で決定的に割付）。
        for (const auto& kv : listIdx)
            l.listDataSlots.emplace(kv.first, l.allocSlot());
    }
    for (mlir::Op* op : argOrder) {
        l.hoistedOps.insert(op);
        if (numericArgOps.count(op)) l.numericArgOps.insert(op);
    }
    for (mlir::Op* op : numOrder) l.hoistedOps.insert(op);

    // ---- Variable* preload（entry では varslot_init の後）----
    if (!l.varPtrSlots.empty()) {
        l.e().movMR(Reg::rax, Reg::rbx,
                    static_cast<int32_t>(offsetof(JitCtx, varSlotData)));
        for (const auto& kv : l.varPtrSlots) {
            l.e().movMR(Reg::rcx, Reg::rax,
                        static_cast<int32_t>(kv.first) * 8);
            l.e().movRM(Reg::rbp, kv.second, Reg::rcx);
        }
    }
    // ---- SList* preload（list.ptr の fast path 用）----
    for (const auto& kv : l.listDataSlots) {
        auto vit = l.varPtrSlots.find(kv.first);
        if (vit == l.varPtrSlots.end()) continue;
        l.e().movMR(Reg::rcx, Reg::rbp, vit->second);
        l.e().movMR(Reg::rcx, Reg::rcx,
                    static_cast<int32_t>(offsetof(xyo::Variable, list)));
        l.e().movRM(Reg::rbp, kv.second, Reg::rcx);
    }
    // ---- 不変 arg / to_num(arg) を 1 回だけ計算 ----
    if (!argOrder.empty() || !numOrder.empty()) {
        // 同じパラメータ index を読む複数の xyo.arg を 1 組にまとめ、
        // パラメータロード（と数値正準化）を 1 回だけ行う。source が
        // パラメータ変数を複数回参照すると xyo.arg op がその都度
        // 生成されるため、sha256 の小さな手続きでは同じ index の arg が
        // 多数重複する。同一 index/型の全 arg op が数値 consumer 限定なら
        // 正準化した 1 スロットを共有し、そうでなければ raw のまま共有する。
        struct ArgGroup {
            uint32_t index;
            mlir::Type type;
            bool numeric;
            std::vector<mlir::Op*> ops;
        };
        std::vector<ArgGroup> groups;
        std::map<std::tuple<uint32_t, int, int>, size_t> groupOf;
        for (mlir::Op* op : argOrder) {
            const uint32_t ai =
                static_cast<uint32_t>(op->attrInt("index"));
            const mlir::Type ty = op->resultTypes.empty()
                                      ? mlir::Type()
                                      : op->resultTypes[0];
            const int num = numericArgOps.count(op) ? 1 : 0;
            const auto key =
                std::make_tuple(ai, static_cast<int>(ty.kind), num);
            auto it = groupOf.find(key);
            if (it == groupOf.end()) {
                groupOf.emplace(key, groups.size());
                groups.push_back(
                    ArgGroup{ai, ty, num != 0, {op}});
            } else {
                groups[it->second].ops.push_back(op);
            }
        }
        l.emittingHoist = true;
        for (ArgGroup& g : groups) {
            const size_t pi = g.index + l.argBase;
            if (g.type != mlir::Type::value() ||
                pi >= l.paramSlots.size()) {
                // 非 value 型（通常存在しない）は従来どおり個別 emit。
                for (mlir::Op* op : g.ops) l.emitOp(*op);
                continue;
            }
            l.e().movMR(Reg::rax, Reg::rbp, l.paramSlots[pi]);
            if (g.numeric) {
                // 数値は helper を呼ばず 1 回の tag 検査で高速通過。
                Emitter::Label slow = l.e().newLabel();
                Emitter::Label done = l.e().newLabel();
                l.e().movImm64(Reg::rcx,
                               static_cast<int64_t>(kNumBitsLimit));
                l.e().cmpRR(Reg::rax, Reg::rcx);
                l.e().jcc(Cond::l, done);
                l.e().movRR(Reg::rdi, Reg::rax);
                l.callSym((void*)&xyo_native_canonical_number);
                l.e().bind(done);
            }
            // 同じ (index, 型, numeric/raw) の arg op は同じ値なので
            // 結果スロットも共有する（prologue の store を 1 回に）。
            const int32_t slot = l.slotOf(g.ops[0]->result(0));
            l.e().movRM(Reg::rbp, slot, Reg::rax);
            for (size_t k = 1; k < g.ops.size(); ++k)
                l.slots[keyOf(g.ops[k]->result(0))] = slot;
        }
        for (mlir::Op* op : numOrder) l.emitOp(*op);
        l.emittingHoist = false;
    }
    // ---- 関数単位のリストヘッダキャッシュ ----
    // 構造変更（add/insert/delete/deleteall、inline 展開される呼出し先を
    // 含む）の無いリストについて len/items/ok をフレームにキャッシュする。
    // 呼出し戻り（callSym/callRel32）と yield ハンドオフで reload する。
    {
        // 関数単位リストヘッダキャッシュ（既定 ON、XYO_NATIVE_HDR=0 で
        // 無効化）。reload を callSym 全箇所から yield/compat/parfor/wait/
        // callRel32 等へ絞った結果、bubblesort で ~6ms の改善。
        static const bool hdrOff = [] {
            const char* v = std::getenv("XYO_NATIVE_HDR");
            return v && v[0] == '0';
        }();
        if (!hdrOff && !l.listDataSlots.empty()) {
            std::unordered_set<std::string> mutated;
            std::function<void(mlir::Block&, int)> scanMut;
            std::function<void(const std::string&, int)> scanFn;
            scanMut = [&](mlir::Block& b, int depth) {
                if (depth > 8) return;
                for (mlir::Op* op : b.ops) {
                    const std::string& n = op->name;
                    if (n == "xyo.list.add" || n == "xyo.list.insert" ||
                        n == "xyo.list.delete" ||
                        n == "xyo.list.deleteall") {
                        if (!op->operands.empty() && op->operands[0].valid() &&
                            op->operands[0].op &&
                            op->operands[0].op->name == "xyo.list.ptr")
                            mutated.insert(std::string(
                                op->operands[0].op->attrStr("id")));
                    }
                    if (n == "xyo.call" && callWillInline(*op, l.sh, 0))
                        scanFn(std::string(op->attrStr("callee")), depth + 1);
                    for (auto& r : op->regions)
                        if (r)
                            for (auto& rb : r->blocks) scanMut(*rb, depth);
                }
            };
            scanFn = [&](const std::string& name, int depth) {
                if (depth > 8 || !l.sh || !l.sh->mod) return;
                mlir::Module::Function* cf = l.sh->mod->function(name);
                if (cf && cf->body) scanMut(*cf->body, depth);
            };
            scanMut(body, 0);
            for (const auto& kv : l.listDataSlots) {
                const uint32_t varIdx = kv.first;
                const std::string id =
                    varIdx < l.sh->slotDefs.size()
                        ? l.sh->slotDefs[varIdx].id
                        : std::string();
                if (mutated.count(id)) continue;
                Lowerer::ListHdrSlots hs;
                hs.okSlot = l.allocSlot();
                hs.lenSlot = l.allocSlot();
                hs.itemsSlot = l.allocSlot();
                l.funcListHdr.emplace(varIdx, hs);
            }
            if (!l.funcListHdr.empty()) l.reloadFuncListHdr();
        }
    }
}

} // namespace

namespace {

} // namespace

// 1 関数を prologue/param spill/本体/epilogue まで emit する。
// 失敗時は error へ理由を入れて false を返す。
bool emitOneFunction(
    Emitter& e, Shared& sh,
    const std::unordered_map<std::string, Emitter::Label>& labels,
    const std::unordered_map<std::string, Emitter::Label>& resumeLabels,
    const mlir::Module::Function& mf, bool emitSlotInits, bool isEntry,
    std::string* error, bool* outMayYield, bool* outVoluntary,
    EmitFrameInfo* outFrame) {
    auto lit = labels.find(mf.name);
    if (lit != labels.end()) e.bind(lit->second);

    Lowerer l;
    l.ep = &e;
    l.sh = &sh;
    l.curFn = const_cast<mlir::Module::Function*>(&mf);
    l.fnLabels = &labels;
    l.fnResumeLabels = &resumeLabels;
    l.pfBodyLabels = sh.pfLabelVec;
    l.warpFn = mf.warp();
    {
        auto cfit = sh.coroFn.find(mf.name);
        l.coroFn = sh.coroEntry && !l.aotMode() &&
                   cfit != sh.coroFn.end() && cfit->second;
    }
    l.coroIsEntry = l.coroFn && isEntry;
    {
        auto fit = sh.fnFrameSize.find(mf.name);
        l.coroFrameBytes = fit != sh.fnFrameSize.end() ? fit->second : 0;
    }
    if (mf.op && mf.op->attrInt("ret") != 0) l.argBase = 2;

    // ---- 関数特性の静的判定（prologue/epilogue の trimming） ----
    // r12-r14 は loop 内の pin/LSA/gpr 割付でしか使わない。関数内に
    // region（loop/if 等）が無ければ push/pop を省ける。
    // r15 は loop_yield/warp_yield の yield カウンタでしか使わない。
    // isWarp は yield/stop/compat/parfor や非 warp callee への継承でしか
    // 観測されないので、それらが無い純粋な warp 手続きでは save/set/restore
    // を省く。
    bool hasRegions = false;
    bool usesR15 = false;
    bool observesWarp = false;
    bool callsNonWarp = false;
    std::vector<char> usedArg(mf.argTypes.size(), 0);
    std::function<void(mlir::Block&)> scanFlags;
    scanFlags = [&](mlir::Block& b) {
        for (mlir::Op* op : b.ops) {
            const std::string& on = op->name;
            if (!op->regions.empty()) {
                hasRegions = true;
                observesWarp = true;
            }
            if (on == "xyo.arg") {
                const uint32_t ai =
                    static_cast<uint32_t>(op->attrInt("index"));
                const size_t pi = static_cast<size_t>(ai) + l.argBase;
                if (pi < usedArg.size()) usedArg[pi] = 1;
            }
            if (on == "xyo.loop_yield" || on == "xyo.warp_yield")
                usesR15 = true;
            if (on == "xyo.yield" || on == "xyo.loop_yield" ||
                on == "xyo.warp_yield" || on == "xyo.stop" ||
                on == "xyo.wait" || on == "xyo.wait_until" ||
                on == "xyo.bcastwait" || on == "xyo.empty_repeat" ||
                on == "xyo.compat.call" || on == "xyo.compat.get" ||
                on == "xyo.direct" || on == "xyo.direct.get" ||
                on == "xyo.parfor.try" || on == "xyo.matpow.try")
                observesWarp = true;
            if (on == "xyo.call" && !callWillInline(*op, &sh, 0) && sh.mod) {
                mlir::Module::Function* cf =
                    sh.mod->function(std::string(op->attrStr("callee")));
                if (cf && !cf->warp()) callsNonWarp = true;
            }
            for (auto& r : op->regions)
                if (r)
                    for (auto& rb : r->blocks) scanFlags(*rb);
        }
    };
    if (mf.body) scanFlags(*mf.body);
    const bool needWarpSet = l.warpFn && (observesWarp || callsNonWarp);
    const int32_t nPush = 1 + (hasRegions ? 3 : 0) + (usesR15 ? 1 : 0);
    l.coroHasRegions = hasRegions;
    l.coroUsesR15 = usesR15;

    // ---- prologue ----
    e.push(Reg::rbp);
    e.movRR(Reg::rbp, Reg::rsp);
    e.push(Reg::rbx);
    if (hasRegions) {
        e.push(Reg::r12);
        e.push(Reg::r13);
        e.push(Reg::r14);
    }
    if (usesR15) e.push(Reg::r15);
    // rsp アライン用フレーム。imm32 形式（0x81）で発行し、本体 emit 後に
    // 確定サイズを書き込む（1024 は imm32 エンコードを強制する仮置き）。
    e.subImm(Reg::rsp, 1024);
    const size_t framePatchPos = e.offset() - 4;
    // rbx = ctx（rdi）、r15 = yield カウンタ（使う関数のみ）。
    e.movRR(Reg::rbx, Reg::rdi);
    if (usesR15) {
        e.movMR(Reg::rax, Reg::rbx,
                static_cast<int32_t>(offsetof(JitCtx, yieldCheckN)));
        e.movRR(Reg::r15, Reg::rax);
    }

    // ---- 仮引数の spill: SysV 引数位置（rdi..r9, その後 rbp+16 〜）を
    // スロットへ写す。ctx 等の argBase 未満と、xyo.arg で参照されない
    // 引数は保存しない（paramSlots には -1 のプレースホルダを置く）。----
    static const Reg argRegs[6] = {Reg::rdi, Reg::rsi, Reg::rdx,
                                   Reg::rcx, Reg::r8, Reg::r9};
    const size_t nArgs = mf.argTypes.size();
    for (size_t i = 0; i < nArgs; ++i) {
        if (i < l.argBase || !usedArg[i]) {
            l.paramSlots.push_back(-1);
            continue;
        }
        const int32_t s = l.allocSlot();
        l.paramSlots.push_back(s);
        if (i < 6) {
            e.movRM(Reg::rbp, s, argRegs[i]);
        } else {
            e.movMR(Reg::rax, Reg::rbp,
                    static_cast<int32_t>(16 + (i - 6) * 8));
            e.movRM(Reg::rbp, s, Reg::rax);
        }
    }

    // reporter 手続きのデフォルト戻り値は undefined。procret が
    // 実行されない経路（本体を抜ける return）でも rax が不定値に
    // ならないよう prologue で初期化する（out スロットを kUndefinedBits
    // で初期化していた旧 ABI の対応部分）。
    if (l.argBase == 2)
        e.movImm64(Reg::rax, static_cast<int64_t>(kUndefinedBits));

    // ---- warp 手続きは呼出し中 isWarp=1（戻りで復元）----
    if (needWarpSet) {
        l.warpSaveSlot = l.allocSlot();
        e.movMR32(Reg::rax, Reg::rbx,
                  static_cast<int32_t>(offsetof(JitCtx, isWarp)));
        e.movRM32(Reg::rbp, l.warpSaveSlot, Reg::rax);
        e.movImm32signext(Reg::rax, 1);
        e.movRM32(Reg::rbx, static_cast<int32_t>(offsetof(JitCtx, isWarp)),
                  Reg::rax);
    }

    // ---- stackless coroutine: 先頭で resume/初回を判定する ----
    // 解決ブロック（復元）は本体・epilogue の後ろに out-of-line で置く。
    // entry は初回でも handle を先に確保する（scheduler 契約）。手続きは
    // 初回 suspend まで遅延確保するため、通常呼出しは prologue の
    // active==null チェックだけを通って本体へ落ちる。
    if (l.coroFn) {
        l.coroResumeBB = e.newLabel();
        l.coroBodyStart = e.newLabel();
        l.coroSuspendRet = e.newLabel();
        l.coroSelfSlot = l.allocSlot();
        if (l.coroIsEntry) {
            e.jmp(l.coroResumeBB);
            e.bind(l.coroBodyStart);
        } else {
            e.movMR(Reg::rax, Reg::rbx,
                    static_cast<int32_t>(offsetof(JitCtx, nativeCoroActive)));
            e.testRR(Reg::rax, Reg::rax);
            e.jcc(Cond::ne, l.coroResumeBB);
            e.movImm32signext(Reg::rcx, 0);
            e.movRM(Reg::rbp, l.coroSelfSlot, Reg::rcx);
            e.movRM(Reg::rbx,
                    static_cast<int32_t>(offsetof(JitCtx,
                                                  nativeCoroSuspended)),
                    Reg::rcx);
            e.bind(l.coroBodyStart);
        }
    }

    // ---- 変数スロット初期化（entry 関数のみ・先頭で 1 回）----
    if (emitSlotInits) {
        if (l.aotMode()) {
            // AOT: id/name はデータ blob への relocation、init 呼出しは
            // helper シンボルへの relocation。ポインタはロード時に解決。
            const uint32_t initSym = l.aotSymForAddr((const void*)&xyo_varslot_init);
            if (initSym == UINT32_MAX) {
                *error = "aot: xyo_varslot_init not registered";
                return false;
            }
            for (size_t i = 0; i < sh.slotDefs.size(); ++i) {
                const uint32_t idSym =
                    l.aotSymForCStr(sh.slotDefs[i].id);
                const uint32_t nmSym =
                    l.aotSymForU16(sh.slotDefs[i].name);
                if (idSym == UINT32_MAX || nmSym == UINT32_MAX) {
                    *error = "aot: varslot string intern failed";
                    return false;
                }
                e.movRR(Reg::rdi, Reg::rbx);
                e.movImm64(Reg::rsi, static_cast<int64_t>(i));
                l.emitAotPtr(Reg::rdx, idSym);
                l.emitAotPtr(Reg::rcx, nmSym);
                e.movImm32signext(Reg::r8, sh.slotDefs[i].isList ? 1 : 0);
                l.callAbsAot(initSym);
            }
        } else {
            std::lock_guard<std::mutex> lock(g_strPoolMtx);
            const size_t base = g_idPool.size();
            for (const SlotDef& sd : sh.slotDefs) {
                g_idPool.push_back(sd.id);
                g_namePool.push_back(sd.name);
            }
            for (size_t i = 0; i < sh.slotDefs.size(); ++i) {
                const char* idp = g_idPool[base + i].c_str();
                const char16_t* np = g_namePool[base + i].c_str();
                e.movRR(Reg::rdi, Reg::rbx);
                e.movImm64(Reg::rsi, static_cast<int64_t>(i));
                e.movImm64(Reg::rdx, reinterpret_cast<int64_t>(idp));
                e.movImm64(Reg::rcx, reinterpret_cast<int64_t>(np));
                e.movImm32signext(Reg::r8, sh.slotDefs[i].isList ? 1 : 0);
                e.callAbs((void*)&xyo_varslot_init);
            }
        }
    }

    // ---- prologue 準備（変数ポインタ preload / list.ptr 直結 / 不変 arg）----
    if (mf.body) preparePrologue(l, *mf.body);

    // ---- 本体 ----
    if (mf.body) l.lowerBlock(*mf.body);
    if (!l.error.empty()) {
        *error = std::move(l.error);
        return false;
    }
    // 本体末尾（return/stop で終わっていない場合の安全網）。
    e.jmp(l.ret());

    // ---- epilogue ----
    e.bind(l.ret());
    // stackless coroutine: 正常完了（ret/stop/procret 経由）をマークする。
    // suspend 経路は別 epilogue（coroSuspendRet）を使うので done にならない。
    // rax（reporter 戻り値）は保持し、rcx/rdx のみをスクラッチにする。
    // ctx->nativeCoroSuspended = 0 は「通常完了」をネイティブ呼出し元へ
    // 伝える（suspend 時は suspend 列が handle を書く）。
    if (l.coroFn) {
        e.movMR(Reg::rcx, Reg::rbp, l.coroSelfSlot);
        Emitter::Label noHandle = e.newLabel();
        e.testRR(Reg::rcx, Reg::rcx);
        e.jcc(Cond::e, noHandle);
        e.movImm32signext(Reg::rdx, 1);
        e.movRM(Reg::rcx, static_cast<int32_t>(NativeCoroFrame::kDoneOff),
                Reg::rdx);
        e.bind(noHandle);
        e.movImm32signext(Reg::rcx, 0);
        e.movRM(Reg::rbx,
                static_cast<int32_t>(offsetof(JitCtx, nativeCoroSuspended)),
                Reg::rcx);
    }
    // warp 復元。スクラッチは rcx を使う: reporter 手続きの戻り値は
    // rax に乗ったまま epilogue を通過させる（out スロット廃止）。
    if (needWarpSet) {
        e.movMR32(Reg::rcx, Reg::rbp, l.warpSaveSlot);
        e.movRM32(Reg::rbx, static_cast<int32_t>(offsetof(JitCtx, isWarp)),
                  Reg::rcx);
    }
    if (usesR15)
        e.movRM(Reg::rbx, static_cast<int32_t>(offsetof(JitCtx, yieldCheckN)),
                Reg::r15);
    e.lea(Reg::rsp, Reg::rbp, -8 * nPush);
    if (usesR15) e.pop(Reg::r15);
    if (hasRegions) {
        e.pop(Reg::r14);
        e.pop(Reg::r13);
        e.pop(Reg::r12);
    }
    e.pop(Reg::rbx);
    e.pop(Reg::rbp);
    e.ret();

    if (l.coroFn) {
        // ---- coroutine resolution (resume entry / entry first-run) ----
        // epilogue は ret で終わるのでここへは fallthrough しない。
        e.bind(l.coroResumeBB);
        Emitter::Label firstRun = e.newLabel();
        if (l.coroIsEntry) {
            // entry の prologue は無条件にここへ来る。active が null なら初回。
            e.movMR(Reg::rax, Reg::rbx,
                    static_cast<int32_t>(offsetof(JitCtx, nativeCoroActive)));
            e.testRR(Reg::rax, Reg::rax);
            e.jcc(Cond::e, firstRun);
        } else {
            // 手続きは prologue で active != null のときだけここへ来る。
            e.movMR(Reg::rax, Reg::rbx,
                    static_cast<int32_t>(offsetof(JitCtx, nativeCoroActive)));
        }
        // resume: rax = handle。active/suspended をクリアしてフレーム復元。
        e.movImm32signext(Reg::rcx, 0);
        e.movRM(Reg::rbx,
                static_cast<int32_t>(offsetof(JitCtx, nativeCoroActive)),
                Reg::rcx);
        e.movRM(Reg::rbx,
                static_cast<int32_t>(offsetof(JitCtx, nativeCoroSuspended)),
                Reg::rcx);
        e.movRM(Reg::rbp, l.coroSelfSlot, Reg::rax);
        // 保存済みの局所フレーム [rsp, rsp+frameBytes) を復元し、
        // 保存した callee-saved レジスタと resume 先へ飛ぶ。
        e.movRR(Reg::rdi, Reg::rsp);
        e.lea(Reg::rsi, Reg::rax,
              static_cast<int32_t>(NativeCoroFrame::kFrameOff));
        e.movImm32signext(Reg::rcx,
                          static_cast<int32_t>(l.coroFrameBytes / 8));
        e.repMovsq();
        if (hasRegions) {
            e.movMR(Reg::r12, Reg::rax,
                    static_cast<int32_t>(NativeCoroFrame::kR12Off));
            e.movMR(Reg::r13, Reg::rax,
                    static_cast<int32_t>(NativeCoroFrame::kR13Off));
            e.movMR(Reg::r14, Reg::rax,
                    static_cast<int32_t>(NativeCoroFrame::kR14Off));
        }
        if (usesR15)
            e.movMR(Reg::r15, Reg::rax,
                    static_cast<int32_t>(NativeCoroFrame::kR15Off));
        e.movMR(Reg::rax, Reg::rax,
                static_cast<int32_t>(NativeCoroFrame::kResumeOff));
        e.jmpReg(Reg::rax);
        if (l.coroIsEntry) {
            // 初回: entry/root handle を確保して本体へ。
            e.bind(firstRun);
            // selfSlot を 0 で初期化（確保失敗時の epilogue が安全に
            // スキップできるように）。
            e.movImm32signext(Reg::rcx, 0);
            e.movRM(Reg::rbp, l.coroSelfSlot, Reg::rcx);
            e.movRR(Reg::rdi, Reg::rbx);
            e.movImm32signext(
                Reg::rsi, static_cast<int32_t>(
                              NativeCoroFrame::totalBytes(l.coroFrameBytes)));
            e.movImm32signext(Reg::rdx,
                              static_cast<int32_t>(l.coroFrameBytes));
            e.movImm32signext(Reg::rcx, 1);  // flags: entry/root
            l.callSym((void*)&xyo_native_coro_create);
            // ハンドル確保に失敗したら本体を走らせず epilogue へ。
            // scheduler は coroHandle==null を見て fail-closed する。
            e.testRR(Reg::rax, Reg::rax);
            e.jcc(Cond::e, l.ret());
            e.movRM(Reg::rbp, l.coroSelfSlot, Reg::rax);
            e.movImm32signext(Reg::rcx, 0);
            e.movRM(Reg::rbx,
                    static_cast<int32_t>(offsetof(JitCtx,
                                                  nativeCoroSuspended)),
                    Reg::rcx);
            e.jmp(l.coroBodyStart);
        }
        // ---- suspend return epilogue (done を立てない) ----
        e.bind(l.coroSuspendRet);
        if (needWarpSet) {
            e.movMR32(Reg::rcx, Reg::rbp, l.warpSaveSlot);
            e.movRM32(Reg::rbx, static_cast<int32_t>(offsetof(JitCtx, isWarp)),
                      Reg::rcx);
        }
        if (usesR15)
            e.movRM(Reg::rbx,
                    static_cast<int32_t>(offsetof(JitCtx, yieldCheckN)),
                    Reg::r15);
        e.lea(Reg::rsp, Reg::rbp, -8 * nPush);
        if (usesR15) e.pop(Reg::r15);
        if (hasRegions) {
            e.pop(Reg::r14);
            e.pop(Reg::r13);
            e.pop(Reg::r12);
        }
        e.pop(Reg::rbx);
        e.pop(Reg::rbp);
        e.ret();
    }

    // フレームサイズを確定して prologue を patch。
    // push×5 後 rsp ≡ 8 (mod 16) なので、frame ≡ 8 (mod 16) で rsp が
    // 16 アラインになる。
    const int32_t used = -l.minOff;
    // rbp を基準に push したレジスタ数で rsp の mod16 が変わるため、
    // nPush が奇数のときだけ 8 を足して 16 アラインを保つ。
    int32_t frame =
        static_cast<int32_t>((used + 15) & ~15) + ((nPush & 1) ? 8 : 0);
    e.patchU32(framePatchPos, static_cast<uint32_t>(frame));

    if (l.coroFn) {
        auto fit = sh.fnFrameSize.find(mf.name);
        if (fit != sh.fnFrameSize.end() &&
            frame != static_cast<int32_t>(fit->second)) {
            *error = "coro frame size mismatch: " + mf.name +
                     " probe=" + std::to_string(fit->second) +
                     " real=" + std::to_string(frame);
            return false;
        }
    }
    if (outFrame) {
        outFrame->frame = frame;
        outFrame->nPush = nPush;
        outFrame->hasRegions = hasRegions;
        outFrame->usesR15 = usesR15;
    }
    *outMayYield = l.mayYield;
    *outVoluntary = l.voluntaryYield;
    return true;
}

// ---------------- lowering 時インライン化の適格性解析 ----------------
//
// 対象は保守的に: 単一平坦ブロックで、構造化制御フロー/yield/stop/
// compat/parfor/list/direct など複雑な op を含まず、命令数が小さく、
// 再帰でない（call を含むものは全ての宛先が適格のときだけ適格 —
// fixpoint で収束させ、循環は永久に非適格のまま）。
// 純粋手続き限定なので warp 属性は見ない（warp 手続きは isWarp 昇格
// 意味論があるのでそもそもインラインしない）。procret は本体末尾の
// 1 回だけ許す（中間 return は制御フローの退避が要るので不適格）。

namespace {

static bool opInlineSafe(const mlir::Op& op) {
    const std::string& n = op.name;
    if (!op.regions.empty()) return false;
    if (n == "xyo.call" || n == "xyo.arg" || n == "xyo.procret" ||
        n == "func.return")
        return true;
    static const std::unordered_map<std::string, bool> banned = {
        {"xyo.compat.call", true}, {"xyo.compat.get", true},
        {"xyo.direct", true},      {"xyo.direct.get", true},
        {"xyo.loop_yield", true},  {"xyo.warp_yield", true},
        {"xyo.stop", true},        {"xyo.empty_repeat", true},
        {"xyo.wait", true},        {"xyo.wait_until", true},
        {"xyo.bcastwait", true},   {"xyo.parfor.try", true},
        {"xyo.pfctr", true},       {"xyo.pfwrite", true},
        {"xyo.yield", true},       {"xyo.condition", true},
        {"xyo.timer", true},
        {"xyo.days2000", true},
    };
    if (banned.count(n)) return false;
    // リスト系 helper はフレームをまたぐ純粋さが疑わしいものは外すが、
    // 読み系は callee-saved 前提で安全 — 保守的に全部禁止しない。
    return true;
}

} // namespace

// stopped を立て得ない関数の fixpoint。直接の stop 系 op を含まず、
// かつ全ての call 宛先が noStop なら true。再帰は false のまま残る
// （保守的に stopped 検査を残すだけで誤判定にはならない）。
void computeNoStop(mlir::Module& m, Shared& sh) {
    struct Info {
        bool direct = false;  // 直接の stop 系 op を含む
        std::vector<std::string> callees;
    };
    std::unordered_map<std::string, Info> infos;
    std::function<void(mlir::Block&, Info&)> scan = [&](mlir::Block& b,
                                                        Info& info) {
        for (mlir::Op* op : b.ops) {
            const std::string& n = op->name;
            if (n == "xyo.stop" || n == "xyo.compat.call" ||
                n == "xyo.compat.get" || n == "xyo.direct" ||
                n == "xyo.direct.get" || n == "xyo.wait" ||
                n == "xyo.wait_until" || n == "xyo.bcastwait" ||
                n == "xyo.empty_repeat")
                info.direct = true;
            if (n == "xyo.call")
                info.callees.push_back(std::string(op->attrStr("callee")));
            for (auto& r : op->regions)
                if (r)
                    for (auto& rb : r->blocks) scan(*rb, info);
        }
    };
    for (auto& f : m.functions()) {
        Info info;
        if (f.body) scan(*f.body, info);
        infos.emplace(f.name, std::move(info));
    }
    // 直接 stop を含まない関数から始めて、call 宛先が全て noStop の
    // ものを広げる。循環は初期値 false のまま残る（検査を残すだけ）。
    for (int round = 0; round < 64; ++round) {
        bool progress = false;
        for (const auto& kv : infos) {
            if (kv.second.direct) continue;
            if (sh.noStop[kv.first]) continue;
            bool ok = true;
            for (const std::string& cn : kv.second.callees) {
                auto it = sh.noStop.find(cn);
                if (it == sh.noStop.end() || !it->second) {
                    ok = false;
                    break;
                }
            }
            if (ok) {
                sh.noStop[kv.first] = true;
                progress = true;
            }
        }
        if (!progress) break;
    }
}

void computeInlineEligibility(mlir::Module& m, Shared& sh) {
    if (!inlineEnabledEnv()) return;
    static const size_t kMaxOps = [] {
        const char* v = std::getenv("XYO_NATIVE_INLINE_MAX");
        return v ? static_cast<size_t>(std::atoi(v)) : size_t{40};
    }();
    // 構造的な一次条件（call の意味は後で解決する）。
    struct Cand {
        bool structural = false;
        std::vector<std::string> callees;
    };
    std::unordered_map<std::string, Cand> cands;
    for (auto& f : m.functions()) {
        Cand c;
        if (!f.body) {
            cands.emplace(f.name, c);
            continue;
        }
        // warp 手続きでもインラインしてよい: 適格本体は yield 系・
        // wait/stop/compat・非適格 call を一切含まない純粋な計算だけ
        // なので、prologue の isWarp 昇格は本体のどの観測にも影響
        // しない（isWarp を読むのは yield/手続き境界の機構だけ）。
        // 入れ子の call は全てインライン展開されるため、prologue/
        // epilogue が実行される機会自体が消える。
        if (f.body->ops.size() > kMaxOps) {
            cands.emplace(f.name, c);
            continue;
        }
        bool ok = true;
        size_t nprocret = 0;
        for (size_t i = 0; i < f.body->ops.size(); ++i) {
            mlir::Op* op = f.body->ops[i];
            if (!opInlineSafe(*op)) { ok = false; break; }
            if (op->name == "xyo.procret") {
                // procret は末尾（終端の func.return だけ後ろに許す）のみ。
                bool tail = true;
                for (size_t j = i + 1; j < f.body->ops.size(); ++j)
                    if (f.body->ops[j]->name != "func.return") tail = false;
                if (!tail) { ok = false; break; }
                ++nprocret;
            }
            if (op->name == "func.return" && i + 1 != f.body->ops.size()) {
                ok = false;
                break;
            }
            if (op->name == "xyo.call")
                c.callees.push_back(std::string(op->attrStr("callee")));
        }
        if (ok && nprocret <= 1) c.structural = true;
        cands.emplace(f.name, c);
    }
    // fixpoint: 全ての call 宛先が適格なら適格。自己/相互再帰は
    // 初期値 false のまま残る（到達不能）。エントリ関数など巨大な
    // 関数は structural=false なので広がらない。
    for (int round = 0; round < 64; ++round) {
        bool progress = false;
        for (auto& kv : cands) {
            if (!kv.second.structural) continue;
            if (sh.inlineOk[kv.first]) continue;
            bool ok = true;
            for (const std::string& cn : kv.second.callees) {
                auto it = sh.inlineOk.find(cn);
                if (it == sh.inlineOk.end() || !it->second) {
                    ok = false;
                    break;
                }
            }
            if (ok) {
                sh.inlineOk[kv.first] = true;
                progress = true;
            }
        }
        if (!progress) break;
    }
    if (const char* d = std::getenv("XYO_NATIVE_VERBOSE"); d && d[0] == '1') {
        for (const auto& kv : sh.inlineOk)
            if (kv.second)
                std::fprintf(stderr, "[native] inline-eligible %s\n",
                             kv.first.c_str());
    }
}

// モジュール内の xyo.parfor.try を走査順に採番して Shared へ登録する。
void collectParFors(mlir::Module& m, Shared& sh) {
    std::function<void(mlir::Block&)> walk = [&](mlir::Block& b) {
        for (mlir::Op* op : b.ops) {
            if (op->name == "xyo.parfor.try") {
                if (sh.parforIndex.find(op) == sh.parforIndex.end()) {
                    const uint32_t idx =
                        static_cast<uint32_t>(sh.parforRegions.size());
                    sh.parforIndex.emplace(op, idx);
                    sh.parforRegions.push_back(
                        op->regions.empty() ? nullptr : op->regions[0].get());
                    sh.parforInvalid.push_back(0);
                }
            }
            for (auto& r : op->regions)
                if (r)
                    for (auto& rb : r->blocks) walk(*rb);
        }
    };
    for (auto& f : m.functions())
        if (f.body) walk(*f.body);
}

// xyo.const/const.f64/const.i を関数 entry block の先頭へ hoist する。
// 定数は純粋（operand なし）なので支配関係は保たれ、ループ内で毎反復
// 即値の materialize + スロット store を繰り返すのを 1 回実行に変える。
// parfor 本体 region は別関数として emit されるため触らない（const を
// 抜くと本体側が値を得られなくなる）。
static bool isConstOpName(const std::string& n) {
    return n == "xyo.const" || n == "xyo.const.f64" || n == "xyo.const.i";
}
static void hoistNativeConstants(mlir::Module& m) {
    for (auto& f : m.functions()) {
        if (!f.body) continue;
        std::vector<mlir::Op*> hoisted;
        std::function<void(mlir::Block&)> strip = [&](mlir::Block& blk) {
            std::vector<mlir::Op*> keep;
            keep.reserve(blk.ops.size());
            for (mlir::Op* op : blk.ops) {
                if (isConstOpName(op->name)) {
                    hoisted.push_back(op);
                    continue;
                }
                keep.push_back(op);
            }
            blk.ops.swap(keep);
            for (mlir::Op* op : blk.ops) {
                if (op->name == "xyo.parfor.try") continue;
                for (auto& r : op->regions)
                    if (r)
                        for (auto& rb : r->blocks) strip(*rb);
            }
        };
        // entry block 自身の const も先頭へ寄せる（順序維持）。
        std::vector<mlir::Op*> entryKeep;
        for (mlir::Op* op : f.body->ops) {
            if (isConstOpName(op->name)) {
                hoisted.push_back(op);
                continue;
            }
            entryKeep.push_back(op);
        }
        f.body->ops.swap(entryKeep);
        for (mlir::Op* op : f.body->ops) {
            if (op->name == "xyo.parfor.try") continue;
            for (auto& r : op->regions)
                if (r)
                    for (auto& rb : r->blocks) strip(*rb);
        }
        if (!hoisted.empty()) {
            f.body->ops.insert(f.body->ops.begin(), hoisted.begin(),
                               hoisted.end());
        }
    }
}

// ---------------- native stackless coroutine plan ----------------
//
// Phase 2: any acyclic call graph reachable from the entry can be lowered
// as stackless coroutines.  Functions with direct suspension sites suspend
// directly; their callers propagate suspension at each call site (and
// resume the child frame thereafter), mirroring the LLVM yield-from
// protocol.  Functions that neither yield nor call a yielding function stay
// ordinary native functions (synchronous calls, no handle).
//
// Direct suspension sites are loop_yield/warp_yield, wait/wait_until/
// bcastwait/empty_repeat, snd volume changes, and blocking direct helpers
// expanded to begin/step/(suspend) form (glide, say/think for secs, ask and
// wait, play until done, music notes, sound effect setters).  xyo.parfor.try
// is synchronous (worker bodies never yield) so it is allowed too.
//
// Rejected (fall back to the Fiber lowering):
//  * xyo.compat.call/get (the C++ compat resume loop can yield internally);
//  * recursive calls (`rec` attribute) or any call-graph cycle reachable
//    from the entry;
//  * unknown callees, or a reporter as entry;
//  * no reachable suspension point at all (nothing to gain).
namespace {

bool nativeCoroEnvEnabled() {
    const char* v = std::getenv("XYO_NATIVE_CORO");
    if (v && v[0] == '1' && v[1] == '\0') return true;
    if (v && v[0] == '0' && v[1] == '\0') return false;
    // 未指定: LLVM general coroutine と同じゲート（Mega preset）に従う。
    const char* g = std::getenv("XYO_JIT_CORO_GENERAL");
    return g && g[0] == '1' && g[1] == '\0';
}

struct CoroFnFacts {
    bool directYield = false;
    bool badOp = false;
    std::vector<std::string> callees;
};

void collectCoroBlockFacts(const mlir::Block& b, CoroFnFacts& f) {
    for (mlir::Op* op : b.ops) {
        if (!op) continue;
        const std::string& n = op->name;
        bool skipRegions = false;
        if (n == "xyo.loop_yield" || n == "xyo.warp_yield" ||
            n == "xyo.wait" || n == "xyo.wait_until" ||
            n == "xyo.bcastwait" || n == "xyo.empty_repeat" ||
            n == "xyo.snd.setvolume" || n == "xyo.snd.changevolume") {
            f.directYield = true;
        } else if (n == "xyo.parfor.try") {
            // The parallel worker region only runs pure arithmetic and
            // pfctr/pfwrite stores (no yield sites).  The sequential
            // fallback loop lives in the sibling xyo.if else-region and is
            // scanned normally, so skip just the worker body here.
            skipRegions = true;
        } else if (n == "xyo.compat.call" || n == "xyo.compat.get" ||
                   n == "xyo.pfwrite" || n == "xyo.pfctr") {
            f.badOp = true;
        } else if (n == "xyo.direct" || n == "xyo.direct.get") {
            const std::string sym(op->attrStr("sym"));
            const bool blocking =
                coroBlockingDirectOf(sym) != CoroBlockingDirect::None;
            const bool markedYield = op->attrInt("yields") != 0;
            if (markedYield || blocking) {
                if (n == "xyo.direct.get" || !blocking)
                    f.badOp = true;
                else
                    f.directYield = true;
            }
        } else if (n == "xyo.call") {
            if (op->attrInt("rec") != 0)
                f.badOp = true;
            else
                f.callees.push_back(std::string(op->attrStr("callee")));
        }
        if (!skipRegions) {
            for (const auto& r : op->regions)
                if (r)
                    for (const auto& rb : r->blocks)
                        if (rb) collectCoroBlockFacts(*rb, f);
        }
    }
}

bool computeCoroPlan(mlir::Module& m, const std::string& entryName,
                     Shared& sh) {
    if (!nativeCoroEnvEnabled()) return false;
    mlir::Module::Function* entry = m.function(entryName);
    if (!entry || !entry->body) return false;
    // entry は hat スクリプト（void 関数）のみ。reporter は対象外。
    if (entry->op && entry->op->attrInt("ret") != 0) return false;

    std::unordered_map<std::string, CoroFnFacts> facts;
    for (auto& f : m.functions()) {
        if (!f.body) continue;
        CoroFnFacts ff;
        collectCoroBlockFacts(*f.body, ff);
        facts.emplace(f.name, std::move(ff));
    }
    if (facts.find(entryName) == facts.end()) return false;

    // Reachability + cycle detection + bad-op check on the reachable set.
    std::unordered_map<std::string, int> color;  // 1=visiting, 2=done
    std::vector<std::string> reachable;
    bool ok = true;
    std::function<void(const std::string&)> visit =
        [&](const std::string& fn) {
            auto cit = color.find(fn);
            if (cit != color.end()) {
                if (cit->second == 1) ok = false;  // cycle
                return;
            }
            auto fit = facts.find(fn);
            if (fit == facts.end()) {
                // unknown callee (or declaration without body): reject.
                ok = false;
                return;
            }
            color[fn] = 1;
            reachable.push_back(fn);
            if (fit->second.badOp) ok = false;
            for (const std::string& callee : fit->second.callees)
                visit(callee);
            color[fn] = 2;
        };
    visit(entryName);
    if (!ok) return false;

    // Bottom-up (acyclic) fixpoint: which reachable functions must be
    // coroutine-ized.
    std::unordered_map<std::string, bool> suspendable;
    for (const std::string& fn : reachable)
        suspendable[fn] = facts[fn].directYield;
    bool changed = true;
    for (int iter = 0; changed && iter < 256; ++iter) {
        changed = false;
        for (const std::string& fn : reachable) {
            if (suspendable[fn]) continue;
            for (const std::string& callee : facts[fn].callees) {
                auto it = suspendable.find(callee);
                if (it != suspendable.end() && it->second) {
                    suspendable[fn] = true;
                    changed = true;
                    break;
                }
            }
        }
    }
    if (!suspendable[entryName]) return false;
    sh.coroEntry = true;
    for (const std::string& fn : reachable)
        if (suspendable[fn]) sh.coroFn[fn] = true;
    return true;
}

} // namespace

NativeLowered lowerNative(mlir::Module& source, const std::string& entryName,
                          ExecMem& mem, AotBuild* aotBuild,
                          AotScriptOut* aotOut, uint32_t aotTargetIndex) {
    hoistNativeConstants(source);
    NativeLowered out;
    mlir::Module::Function* mf = source.function(entryName);
    if (!mf || !mf->body) {
        out.error = "entry function not found";
        return out;
    }

    Shared sh;
    sh.mod = &source;
    sh.aotTargetIndex = aotTargetIndex;
    // AOT: probe パスでは relocation を記録しない（破棄されるコードに
    // 対する記録は無意味）。本番 emit の直前にだけ有効化する。
    const bool wantAot = aotBuild && aotOut;
    if (!wantAot && !aotOut) computeCoroPlan(source, entryName, sh);
    computeNoStop(source, sh);
    computeInlineEligibility(source, sh);
    bool anyYield = false;
    bool anyVoluntary = false;

    // ---- parfor 本体の採番とプローブ ----
    // 本体 region は別関数へ emit する。未対応 op を含む本体は invalid
    // として callsite を常に false（逐次フォールバック）にする。
    // probe は本体に出てくる変数スロット（slotFor）を確定させる役割も
    // あるので、関数本体の probe より先に行う。
    collectParFors(source, sh);
    {
        Emitter probeE;
        for (size_t i = 0; i < sh.parforRegions.size(); ++i) {
            std::string err;
            if (!emitParForBody(probeE, sh, sh.parforRegions[i], &err)) {
                sh.parforInvalid[i] = 1;
                if (const char* d = std::getenv("XYO_NATIVE_VERBOSE");
                    d && d[0] == '1')
                    std::fprintf(stderr, "[native] parfor body %zu invalid: %s\n",
                                 i, err.c_str());
            }
        }
    }

    // ---- probe パス: 変数スロット index の全集と op の対応可否を確定
    // する。emit は破棄する（スロットオフセットは決定的に再現される）。
    // 未対応 op はここで検出してコンパイル全体を fallback させる ----
    {
        Emitter probeE;
        std::unordered_map<std::string, Emitter::Label> probeLabels;
        for (auto& f : source.functions())
            probeLabels.emplace(f.name, probeE.newLabel());
        std::unordered_map<std::string, Emitter::Label> probeResumeLabels;
        for (auto& f : source.functions())
            if (sh.coroEntry &&
                sh.coroFn.find(f.name) != sh.coroFn.end() &&
                sh.coroFn.at(f.name))
                probeResumeLabels.emplace(f.name, probeE.newLabel());
        // Probe must take the same slot-allocation path for supported
        // xyo.parfor.try sites as the real emit.  Only the label vector
        // identity/size is inspected during emission; the labels themselves
        // are never resolved in the throwaway probe emitter.
        std::vector<Emitter::Label> probePfLabels;
        for (size_t i = 0; i < sh.parforRegions.size(); ++i)
            probePfLabels.push_back(probeE.newLabel());
        sh.pfLabelVec = &probePfLabels;
        std::unordered_map<std::string, uint32_t> probeFrames;
        int32_t probeEntryNpush = 0;
        for (auto& f : source.functions()) {
            if (!f.body) continue;
            std::string err;
            bool my = false, vy = false;
            EmitFrameInfo fi;
            if (!emitOneFunction(probeE, sh, probeLabels, probeResumeLabels,
                                 f, false, f.name == entryName, &err, &my,
                                 &vy, &fi)) {
                out.error = std::move(err);
                return out;
            }
            if (sh.coroEntry &&
                sh.coroFn.find(f.name) != sh.coroFn.end() &&
                sh.coroFn.at(f.name)) {
                if (fi.frame <= 0) {
                    out.error = "coro: invalid frame size";
                    return out;
                }
                probeFrames[f.name] = static_cast<uint32_t>(fi.frame);
                if (f.name == entryName) probeEntryNpush = fi.nPush;
            }
        }
        sh.pfLabelVec = nullptr;
        if (sh.coroEntry) {
            // 実 emit と同じスロット配置（probe は slot を増やさない）に
            // 基づくフレームサイズ。suspend/resume のコピー量と handle
            // 確保サイズに使う。
            sh.fnFrameSize = std::move(probeFrames);
            if (const char* dbg = std::getenv("XYO_NATIVE_VERBOSE");
                dbg && dbg[0] == '1') {
                auto eit = sh.fnFrameSize.find(entryName);
                std::fprintf(stderr,
                             "[native] coro entry=%s frame=%u nPush=%d "
                             "coro_fns=%zu\n",
                             entryName.c_str(),
                             eit == sh.fnFrameSize.end() ? 0u : eit->second,
                             probeEntryNpush, sh.coroFn.size());
            }
        }
    }

    // ---- 本番 emit ----
    if (wantAot) {
        sh.aotBuild = aotBuild;
        sh.aotScript = aotOut;
        aotOut->relocs.clear();
        aotOut->fnOffsets.clear();
    }
    Emitter e;
    std::unordered_map<std::string, Emitter::Label> labels;
    for (auto& f : source.functions())
        labels.emplace(f.name, e.newLabel());
    std::unordered_map<std::string, Emitter::Label> resumeLabels;
    for (auto& f : source.functions())
        if (sh.coroEntry &&
            sh.coroFn.find(f.name) != sh.coroFn.end() &&
            sh.coroFn.at(f.name))
            resumeLabels.emplace(f.name, e.newLabel());
    // parfor 本体関数のラベル（採番順）。
    std::vector<Emitter::Label> pfLabels;
    for (size_t i = 0; i < sh.parforRegions.size(); ++i)
        pfLabels.push_back(e.newLabel());
    sh.pfLabelVec = &pfLabels;
    size_t entryOff = 0;
    for (auto& f : source.functions()) {
        if (!f.body) continue;
        std::string err;
        bool my = false, vy = false;
        // emitOneFunction は先頭でラベルを bind するため、呼ぶ直前の
        // offset がその関数のエントリ位置になる。
        if (f.name == entryName) entryOff = e.offset();
        const size_t fStart = e.offset();
        if (wantAot)
            aotOut->fnOffsets.emplace_back(f.name,
                                           static_cast<uint32_t>(fStart));
        if (!emitOneFunction(e, sh, labels, resumeLabels, f,
                             f.name == entryName, f.name == entryName, &err,
                             &my, &vy, nullptr)) {
            out.error = std::move(err);
            return out;
        }
        anyYield |= my;
        anyVoluntary |= vy;
        if (const char* lay = std::getenv("XYO_NATIVE_LAYOUT");
            lay && lay[0] == '1')
            std::fprintf(stderr, "[native] layout %s 0x%zx..0x%zx (%zu)\n",
                         f.name.c_str(), fStart, e.offset(),
                         e.offset() - fStart);
    }
    // parfor 本体関数（valid なものだけ）。
    for (size_t i = 0; i < sh.parforRegions.size(); ++i) {
        if (sh.parforInvalid[i]) continue;
        e.bind(pfLabels[i]);
        std::string err;
        if (!emitParForBody(e, sh, sh.parforRegions[i], &err)) {
            out.error = std::move(err);
            return out;
        }
    }
    // ---- coroutine wrappers ----
    // 各 coroutine 関数の resume wrapper: rdi = handle を受け取り、
    // ctx->nativeCoroActive = handle を立てて関数先頭へ tail-jump する。
    // 関数 prologue が active を消費してフレームを復元する。
    // entry には更に scheduler 契約の _done / _destroy wrapper も置く。
    size_t coroResumeOff = 0, coroDoneOff = 0, coroDestroyOff = 0;
    if (sh.coroEntry) {
        for (auto& f : source.functions()) {
            auto cfit = sh.coroFn.find(f.name);
            if (cfit == sh.coroFn.end() || !cfit->second) continue;
            auto lit = labels.find(f.name);
            if (lit == labels.end()) {
                out.error = "coro: function label missing";
                return out;
            }
            auto rit = resumeLabels.find(f.name);
            if (rit == resumeLabels.end()) {
                out.error = "coro: resume label missing";
                return out;
            }
            e.bind(rit->second);
            if (f.name == entryName) coroResumeOff = e.offset();
            e.movMR(Reg::rax, Reg::rdi,
                    static_cast<int32_t>(NativeCoroFrame::kCtxOff));
            e.movRM(Reg::rax,
                    static_cast<int32_t>(offsetof(JitCtx, nativeCoroActive)),
                    Reg::rdi);
            e.movRR(Reg::rdi, Reg::rax);
            e.jmp(lit->second);
        }
        auto doneL = e.newLabel();
        auto destroyL = e.newLabel();
        e.bind(doneL);
        coroDoneOff = e.offset();
        e.movMR(Reg::rax, Reg::rdi,
                static_cast<int32_t>(NativeCoroFrame::kDoneOff));
        e.ret();
        e.bind(destroyL);
        coroDestroyOff = e.offset();
        e.push(Reg::rbp);
        e.movRR(Reg::rbp, Reg::rsp);
        e.movImm64(Reg::rax,
                   reinterpret_cast<int64_t>(&xyo_native_coro_destroy));
        e.call(Reg::rax);
        e.pop(Reg::rbp);
        e.ret();
    }
    e.resolve();

    const std::vector<uint8_t>& code = e.code();
    if (const char* dis = std::getenv("XYO_NATIVE_DISASM"); dis && dis[0]) {
        std::string path = std::string(dis) + "." + entryName + ".bin";
        if (FILE* f = std::fopen(path.c_str(), "wb")) {
            std::fwrite(code.data(), 1, code.size(), f);
            std::fclose(f);
        }
    }
    if (wantAot) {
        // AOT: 生コードをベクタへ（ExecMem へのコピーはドライバが
        // オブジェクト全体で 1 回だけ行う）。reloc の codeOff はこの
        // ブロブ先頭からの相対。
        aotOut->code.assign(code.begin(), code.end());
        aotOut->entryOff = static_cast<uint32_t>(entryOff);
        aotOut->mayYield = anyYield;
        aotOut->voluntaryYield = anyVoluntary;
        out.ok = true;
        out.mayYield = anyYield;
        out.voluntaryYield = anyVoluntary;
        return out;
    }
    uint8_t* dst = mem.alloc(code.size());
    if (!dst) {
        out.error = "exec mem alloc failed";
        return out;
    }
    std::memcpy(dst, code.data(), code.size());
    out.entry = dst + entryOff;
    if (sh.coroEntry) {
        out.coro = true;
        out.coroResume = dst + coroResumeOff;
        out.coroDone = dst + coroDoneOff;
        out.coroDestroy = dst + coroDestroyOff;
    }
    out.mayYield = anyYield;
    out.voluntaryYield = anyVoluntary;
    out.ok = true;
    return out;
}

} // namespace xyo::native
