// xyo-cpp: native lowering — 構造化制御フロー（if/while/repeat/forever）.
// lower_native.cpp からの機械的分割（意味論は変更しない）。
#include <cstdlib>
#include "lower_native_internal.hpp"

namespace xyo::native {

// ---------------- 構造化制御フロー ----------------

// control_all_at_once: 本体を isWarp=1 で実行し、終了時に復元する。
// yield を挟んで中断しても復元値はスタックフレームのスロットに残る。
void Lowerer::emitAllAtOnce(mlir::Op& op) {
    if (op.regions.size() != 1 || !op.region(0)->entry()) {
        failOp(op, "malformed xyo.all_at_once");
        return;
    }
    const int32_t saved = allocSlot();
    e().movMR(Reg::rax, Reg::rbx,
              static_cast<int32_t>(offsetof(JitCtx, isWarp)));
    e().movRM(Reg::rbp, saved, Reg::rax);
    e().movImm32signext(Reg::rax, 1);
    e().movRM(Reg::rbx, static_cast<int32_t>(offsetof(JitCtx, isWarp)),
              Reg::rax);
    lowerBlock(*op.region(0)->entry());
    if (!error.empty()) return;
    e().movMR(Reg::rax, Reg::rbp, saved);
    e().movRM(Reg::rbx, static_cast<int32_t>(offsetof(JitCtx, isWarp)),
              Reg::rax);
}



void Lowerer::emitIf(mlir::Op& op) {
    if (op.regions.size() != 2 || !op.region(0)->entry() ||
        !op.region(1)->entry()) {
        failOp(op, "malformed xyo.if");
        return;
    }
    Emitter::Label elseBB = e().newLabel();
    Emitter::Label merge = e().newLabel();
    auto cit = condTreePlans.find(&op);
    if (cit != condTreePlans.end() && cit->second) {
        emitCondJump(*cit->second, false, elseBB);
    } else {
        loadBool(op.operands[0]);
        e().testRR(Reg::rax, Reg::rax);
        e().jcc(Cond::e, elseBB);
    }
    std::vector<int32_t> dst;
    for (size_t i = 0; i < op.resultTypes.size(); ++i)
        dst.push_back(slotOf(op.result(static_cast<uint32_t>(i))));
    // then
    lowerBlock(*op.region(0)->entry());
    if (!error.empty()) return;
    {
        mlir::Op* term = op.region(0)->entry()->lastOp();
        std::vector<mlir::Value> ys;
        if (term && term->name == "xyo.yield") ys = term->operands;
        edgeCopyVals(ys, dst);
    }
    e().jmp(merge);
    // else
    e().bind(elseBB);
    lowerBlock(*op.region(1)->entry());
    if (!error.empty()) return;
    {
        mlir::Op* term = op.region(1)->entry()->lastOp();
        std::vector<mlir::Value> ys;
        if (term && term->name == "xyo.yield") ys = term->operands;
        edgeCopyVals(ys, dst);
    }
    e().jmp(merge);
    e().bind(merge);
    // 合流コピーはメモリ直書きなので、xmm 割付された結果は復元が要る。
    xaReloadResults(op);
}

// ループ block argument の f64 非 NaN 証明。仮定集合を単調に削って
// 固定点を求め、残った引数を nonNanAssumed に登録する（呼出し側が
// 関数退出で save/restore する）。
void Lowerer::assumeLoopArgsNonNan2(
    const std::vector<mlir::Value>& args1,
    const std::vector<std::vector<mlir::Value>>& incomingSets1,
    const std::vector<mlir::Value>& args2,
    const std::vector<std::vector<mlir::Value>>& incomingSets2) {
    const size_t n1 = args1.size(), n2 = args2.size();
    std::vector<char> ok1(n1, 0), ok2(n2, 0);
    for (size_t i = 0; i < n1; ++i)
        if (args1[i].type == mlir::Type::f64()) ok1[i] = 1;
    for (size_t i = 0; i < n2; ++i)
        if (args2[i].type == mlir::Type::f64()) ok2[i] = 1;
    for (size_t it = 0; it <= n1 + n2 + 1; ++it) {
        for (size_t i = 0; i < n1; ++i)
            if (ok1[i]) nonNanAssumed.insert(keyOf(args1[i]));
        for (size_t i = 0; i < n2; ++i)
            if (ok2[i]) nonNanAssumed.insert(keyOf(args2[i]));
        bool changed = false;
        for (size_t i = 0; i < n1; ++i) {
            if (!ok1[i]) continue;
            bool good = true;
            for (const auto& set : incomingSets1)
                if (i >= set.size() || !set[i].valid() ||
                    !f64IsNonNan(set[i])) {
                    good = false;
                    break;
                }
            if (!good) {
                ok1[i] = 0;
                nonNanAssumed.erase(keyOf(args1[i]));
                changed = true;
            }
        }
        for (size_t i = 0; i < n2; ++i) {
            if (!ok2[i]) continue;
            bool good = true;
            for (const auto& set : incomingSets2)
                if (i >= set.size() || !set[i].valid() ||
                    !f64IsNonNan(set[i])) {
                    good = false;
                    break;
                }
            if (!good) {
                ok2[i] = 0;
                nonNanAssumed.erase(keyOf(args2[i]));
                changed = true;
            }
        }
        if (!changed) break;
    }
    for (size_t i = 0; i < n1; ++i)
        if (ok1[i]) nonNanAssumed.insert(keyOf(args1[i]));
    for (size_t i = 0; i < n2; ++i)
        if (ok2[i]) nonNanAssumed.insert(keyOf(args2[i]));
}

void Lowerer::assumeLoopArgsNonNan(
    const std::vector<mlir::Value>& args,
    const std::vector<std::vector<mlir::Value>>& incomingSets) {
    const size_t n = args.size();
    std::vector<char> ok(n, 0);
    for (size_t i = 0; i < n; ++i)
        if (args[i].type == mlir::Type::f64()) ok[i] = 1;
    for (size_t it = 0; it <= n + 1; ++it) {
        for (size_t i = 0; i < n; ++i)
            if (ok[i]) nonNanAssumed.insert(keyOf(args[i]));
        bool changed = false;
        for (size_t i = 0; i < n; ++i) {
            if (!ok[i]) continue;
            bool good = true;
            for (const auto& set : incomingSets) {
                if (i >= set.size() || !set[i].valid() ||
                    !f64IsNonNan(set[i])) {
                    good = false;
                    break;
                }
            }
            if (!good) {
                ok[i] = 0;
                nonNanAssumed.erase(keyOf(args[i]));
                changed = true;
            }
        }
        if (!changed) break;
    }
    for (size_t i = 0; i < n; ++i)
        if (ok[i]) nonNanAssumed.insert(keyOf(args[i]));
}

void Lowerer::emitCondJump(const CondTreePlan& plan, bool whenTrue,
                           Emitter::Label target) {
    auto invert = [](Cond c) -> Cond {
        switch (c) {
            case Cond::e: return Cond::ne;
            case Cond::ne: return Cond::e;
            case Cond::l: return Cond::ge;
            case Cond::ge: return Cond::l;
            case Cond::le: return Cond::g;
            case Cond::g: return Cond::le;
            case Cond::b: return Cond::ae;
            case Cond::ae: return Cond::b;
            case Cond::be: return Cond::a;
            case Cond::a: return Cond::be;
            case Cond::s: return Cond::ns;
            case Cond::ns: return Cond::s;
            case Cond::p: return Cond::np;
            case Cond::np: return Cond::p;
            default: return c;
        }
    };
    switch (plan.kind) {
        case CondTreePlan::Kind::AlwaysTrue: {
            if (whenTrue) e().jmp(target);
            return;
        }
        case CondTreePlan::Kind::Leaf: {
            if (!plan.value.valid()) return;
            loadBool(plan.value);
            e().testRR(Reg::rax, Reg::rax);
            e().jcc(whenTrue ? Cond::ne : Cond::e, target);
            return;
        }
        case CondTreePlan::Kind::CmpGuarded: {
            if (plan.cmpOp)
                emitCmpGuardedBranch(*plan.cmpOp, whenTrue, target);
            return;
        }
        case CondTreePlan::Kind::CmpI: {
            const int64_t pred = plan.pred;
            if (pred < 0 || pred >= 7) return;
            static const Cond kC[7] = {Cond::l,  Cond::g,  Cond::le,
                                       Cond::ge, Cond::e,  Cond::ne,
                                       Cond::be};
            bool imm = false;
            int32_t iv = 0;
            if (plan.b.valid() && plan.b.op &&
                plan.b.op->name == "xyo.const.i") {
                const int64_t v = plan.b.op->attrInt("v");
                if (v >= -2147483648LL && v <= 2147483647LL) {
                    imm = true;
                    iv = static_cast<int32_t>(v);
                }
            }
            loadIntNorm(plan.a, Reg::rax);
            if (imm) {
                e().cmpImm(Reg::rax, iv);
            } else {
                loadIntNorm(plan.b, Reg::rcx);
                e().cmpRR(Reg::rax, Reg::rcx);
            }
            Cond cc = kC[pred];
            if (!whenTrue) cc = invert(cc);
            e().jcc(cc, target);
            return;
        }
        case CondTreePlan::Kind::Not:
            if (plan.l) emitCondJump(*plan.l, !whenTrue, target);
            return;
        case CondTreePlan::Kind::And:
            if (!plan.l || !plan.r) return;
            if (whenTrue) {
                Emitter::Label cont = e().newLabel();
                emitCondJump(*plan.l, false, cont);
                emitCondJump(*plan.r, true, target);
                e().bind(cont);
            } else {
                emitCondJump(*plan.l, false, target);
                emitCondJump(*plan.r, false, target);
            }
            return;
        case CondTreePlan::Kind::Or:
            if (!plan.l || !plan.r) return;
            if (whenTrue) {
                emitCondJump(*plan.l, true, target);
                emitCondJump(*plan.r, true, target);
            } else {
                Emitter::Label cont = e().newLabel();
                emitCondJump(*plan.l, true, cont);
                emitCondJump(*plan.r, false, target);
                e().bind(cont);
            }
            return;
    }
}

void Lowerer::emitCmpGuardedBranch(mlir::Op& op, bool whenTrue,
                                      Emitter::Label target) {
    auto fit = cmpFromIntFuse.find(&op);
    if (fit == cmpFromIntFuse.end() || op.operands.size() < 4) {
        // フォールバック（通常は tree に CmpGuarded を作らない）。
        loadBool(op.result(0));
        e().testRR(Reg::rax, Reg::rax);
        e().jcc(whenTrue ? Cond::ne : Cond::e, target);
        return;
    }
    const CmpFromIntFuse& f = fit->second;
    const int64_t pred = op.attrInt("pred");
    const bool invCmp = invertedCmpOps.count(&op) != 0;
    auto invert = [](Cond c) -> Cond {
        switch (c) {
            case Cond::e: return Cond::ne;
            case Cond::ne: return Cond::e;
            case Cond::l: return Cond::ge;
            case Cond::ge: return Cond::l;
            case Cond::le: return Cond::g;
            case Cond::g: return Cond::le;
            case Cond::b: return Cond::ae;
            case Cond::ae: return Cond::b;
            case Cond::be: return Cond::a;
            case Cond::a: return Cond::be;
            case Cond::s: return Cond::ns;
            case Cond::ns: return Cond::s;
            case Cond::p: return Cond::np;
            case Cond::np: return Cond::p;
            default: return c;
        }
    };
    const bool g0 = boxedNumericBitsGuaranteed(op.operands[0]);
    const bool g1 = boxedNumericBitsGuaranteed(op.operands[1]);
    Emitter::Label slow = e().newLabel();
    Emitter::Label done = e().newLabel();
    if (f.x0) {
        loadIntNorm(*f.x0, Reg::rax);
        e().cvtsi2sd(Xmm::xmm0, Reg::rax);
    }
    if (f.x1) {
        loadIntNorm(*f.x1, Reg::rax);
        e().cvtsi2sd(Xmm::xmm1, Reg::rax);
    }
    if (!g0 || !g1) {
        e().movImm64(Reg::rcx, kNumBitsLimit);
        if (!g0 && !f.x0) {
            ldBitsConstNumeric(op.operands[0], Reg::rax);
            e().cmpRR(Reg::rax, Reg::rcx);
            e().jcc(Cond::ge, slow);
        }
        if (!g1 && !f.x1) {
            ldBitsConstNumeric(op.operands[1], Reg::rax);
            e().cmpRR(Reg::rax, Reg::rcx);
            e().jcc(Cond::ge, slow);
        }
    }
    if (!f.x0) {
        if (f.s0) {
            ldBitsConstNumeric(op.operands[0], Reg::rax);
            e().movqToXmm(Xmm::xmm0, Reg::rax);
        } else {
            loadF64Healed(op.operands[2], Xmm::xmm0);
        }
    }
    if (!f.x1) {
        if (f.s1) {
            ldBitsConstNumeric(op.operands[1], Reg::rax);
            e().movqToXmm(Xmm::xmm1, Reg::rax);
        } else {
            loadF64Healed(op.operands[3], Xmm::xmm1);
        }
    }
    e().ucomisd(Xmm::xmm0, Xmm::xmm1);
    static const Cond kC[5] = {Cond::b, Cond::a, Cond::be, Cond::ae,
                               Cond::e};
    Cond cc = pred >= 0 && pred < 5 ? kC[pred] : Cond::e;
    // res = invCmp ? !cc : cc。whenTrue と一致するとき target へ。
    e().jcc((whenTrue != invCmp) ? cc : invert(cc), target);
    e().jmp(done);
    e().bind(slow);
    void* sym = pred == 0 ? (void*)&xyo_lt
              : pred == 1 ? (void*)&xyo_gt
              : (void*)&xyo_eq;
    if (f.x0) {
        loadIntNorm(*f.x0, Reg::rax);
        e().cvtsi2sd(Xmm::xmm0, Reg::rax);
        e().movqFromXmm(Reg::rdi, Xmm::xmm0);
    } else {
        ldI(op.operands[0], Reg::rdi);
    }
    if (f.x1) {
        loadIntNorm(*f.x1, Reg::rax);
        e().cvtsi2sd(Xmm::xmm0, Reg::rax);
        e().movqFromXmm(Reg::rsi, Xmm::xmm0);
    } else {
        ldI(op.operands[1], Reg::rsi);
    }
    callSym(sym);
    e().movsxd(Reg::rax, Reg::rax);
    e().testRR(Reg::rax, Reg::rax);
    e().jcc((whenTrue != invCmp) ? Cond::ne : Cond::e, target);
    e().bind(done);
}

void Lowerer::emitWhile(mlir::Op& op) {
    if (op.regions.size() != 2 || !op.region(0)->entry() ||
        !op.region(1)->entry()) {
        failOp(op, "malformed xyo.while");
        return;
    }
    mlir::Block* before = op.region(0)->entry();
    mlir::Block* body = op.region(1)->entry();
    std::unordered_set<uint32_t> aliasedBefore;
    if (mlir::Op* ct = before->lastOp(); ct && ct->name == "xyo.condition") {
        if (mlir::Op* bt = body->lastOp(); bt && bt->name == "xyo.yield")
            aliasWhileBackedgeSlots(*before, *ct, *body, *bt,
                                    &aliasedBefore);
    }
    // 入口辺: operands → cond phi スロット。
    {
        std::vector<int32_t> dst;
        for (size_t i = 0; i < before->args.size(); ++i)
            dst.push_back(slotOf(before->args[i]));
        edgeCopyVals(op.operands, dst);
    }
    // ---- cond 不変式の preheader ホイスト ----
    // before region の純粋 op のうち、全オペランドがループ不変（不変な
    // before arg・定数・プロローグ/外側の値）ならループ前に 1 回だけ
    // 計算してスロットに置く。bubble の内側 while 条件 (n-i の box や
    // from_int(i) 等) を毎反復計算しないためのもの。
    std::vector<mlir::Op*> hoistOps;
    std::set<Key> invCmpResultKeys;
    std::vector<mlir::Value> precheckConds;
    std::unordered_set<uint32_t> invariantBefore;
    std::unordered_set<uint32_t> invariantBody;
    std::vector<std::pair<uint32_t, uint32_t>> invPairs;  // (beforeI, bodyJ)
    {
        mlir::Op* ct = before->lastOp();
        mlir::Op* bt = body->lastOp();
        if (ct && ct->name == "xyo.condition" && bt && bt->name == "xyo.yield") {
            for (size_t j = 0; j < body->args.size(); ++j) {
                if (j + 1 >= ct->operands.size()) break;
                const mlir::Value& inc = ct->operands[j + 1];
                if (!inc.valid() || !inc.isBlockArg() || inc.block != before)
                    continue;
                mlir::Value v = j < bt->operands.size() ? bt->operands[j]
                                                        : mlir::Value{};
                if (v.valid() && v.op && v.op->name == "xyo.warp_yield" &&
                    v.index < v.op->operands.size())
                    v = v.op->operands[v.index];
                if (v.valid() && v.isBlockArg() && v.block == body &&
                    v.argIndex == j) {
                    invariantBefore.insert(inc.argIndex);
                    invariantBody.insert(static_cast<uint32_t>(j));
                    invPairs.emplace_back(inc.argIndex,
                                          static_cast<uint32_t>(j));
                }
            }
            std::unordered_set<const mlir::Op*> beforeSet;
            for (mlir::Op* bop : before->ops)
                if (bop != ct) beforeSet.insert(bop);
            std::unordered_set<const mlir::Op*> bodySet;
            for (size_t bi = 0; bi + 1 < body->ops.size(); ++bi)
                bodySet.insert(body->ops[bi]);
            auto pureHoistable = [](const std::string& n) {
                static const std::unordered_set<std::string> ok = {
                    "xyo.to_num", "xyo.to_num.d", "xyo.from_int",
                    "xyo.box.f", "xyo.from_num",
                    "xyo.add.f", "xyo.sub.f", "xyo.mul.f", "xyo.div.f",
                    "xyo.mod.f", "xyo.round.f", "xyo.mathop.f",
                    "xyo.add.i", "xyo.sub.i", "xyo.mul.i", "xyo.div.i",
                    "xyo.mod.i", "xyo.cmp.i", "xyo.cmp.f",
                    "xyo.cmp.guarded", "xyo.lt", "xyo.gt", "xyo.eq",
                    "xyo.bnot", "xyo.not", "xyo.and", "xyo.or",
                    "xyo.band", "xyo.bor", "xyo.select", "xyo.select.f64",
                    "xyo.boolval", "xyo.truthy", "xyo.num_ok",
                    "xyo.int_exact_ok",
                };
                return ok.count(n) != 0;
            };
            std::unordered_map<const mlir::Op*, char> memo;
            std::function<bool(const mlir::Value&)> invVal;
            std::function<bool(const mlir::Op*)> invOp;
            invVal = [&](const mlir::Value& v) -> bool {
                if (!v.valid()) return false;
                if (v.isBlockArg()) {
                    if (v.block == before)
                        return invariantBefore.count(v.argIndex) != 0;
                    if (v.block == body)
                        return invariantBody.count(v.argIndex) != 0;
                    return true;  // outer arg はこのループ内で不変
                }
                if (!v.op) return false;
                // プロローグで 1 回だけ計算済みの arg / to_num(arg)。
                if (hoistedOps.count(v.op)) return true;
                if (beforeSet.count(v.op) || bodySet.count(v.op))
                    return invOp(v.op);
                return true;  // 外側/プロローグ
            };
            invOp = [&](const mlir::Op* hop) -> bool {
                auto it = memo.find(hop);
                if (it != memo.end()) return it->second == 1;
                memo[hop] = 0;
                bool ok = true;
                if (!hop->regions.empty() || !pureHoistable(hop->name))
                    ok = false;
                else
                    for (const mlir::Value& v : hop->operands)
                        if (!invVal(v)) {
                            ok = false;
                            break;
                        }
                memo[hop] = ok ? 1 : 2;
                return ok;
            };
            // 条件 tree の cmp.i のうちオペランドがループ不変なものは
            // preheader へ hoist する（quicksort の pivot 境界検査、
            // bubble の上限検査など）。tree node は cmp 結果を読む Leaf
            // に置き換える。elidedOps から外すと下の通常収集で hoistOps
            // に載り、loopHoistedOps として本体/条件からは省かれる。
            auto pit = condTreePlans.find(ct);
            if (pit != condTreePlans.end() && pit->second) {
                std::function<void(CondTreePlan&)> hoistInvCmp =
                    [&](CondTreePlan& node) {
                        if (node.kind == CondTreePlan::Kind::CmpI &&
                            node.cmpOp) {
                            if (invOp(node.cmpOp)) {
                                elidedOps.erase(node.cmpOp);
                                invCmpResultKeys.insert(
                                    keyOf(node.cmpOp->result(0)));
                                node.kind = CondTreePlan::Kind::Leaf;
                                node.value = node.cmpOp->result(0);
                            }
                            return;
                        }
                        if (node.kind == CondTreePlan::Kind::Not &&
                            node.l)
                            hoistInvCmp(*node.l);
                        if ((node.kind == CondTreePlan::Kind::And ||
                             node.kind == CondTreePlan::Kind::Or) &&
                            node.l && node.r) {
                            hoistInvCmp(*node.l);
                            hoistInvCmp(*node.r);
                        }
                    };
                hoistInvCmp(*pit->second);
                // 正の And 連鎖から不変 cmp の Leaf を外し、preheader で
                // 一度だけ検査して偽なら exitBB へ飛ばす（本体条件から
                // load/test/jcc を消す）。
                if (!invCmpResultKeys.empty()) {
                    std::function<CondTreePtr(CondTreePtr)> simplifyPos =
                        [&](CondTreePtr nd) -> CondTreePtr {
                        if (!nd) return nullptr;
                        if (nd->kind == CondTreePlan::Kind::Leaf &&
                            nd->value.valid() &&
                            invCmpResultKeys.count(keyOf(nd->value))) {
                            precheckConds.push_back(nd->value);
                            return nullptr;
                        }
                        if (nd->kind == CondTreePlan::Kind::And) {
                            CondTreePtr l = simplifyPos(nd->l);
                            CondTreePtr r = simplifyPos(nd->r);
                            if (!l) return r;
                            if (!r) return l;
                            nd->l = l;
                            nd->r = r;
                            return nd;
                        }
                        if (nd->kind == CondTreePlan::Kind::Not && nd->l &&
                            nd->l->kind == CondTreePlan::Kind::Not &&
                            nd->l->l)
                            return simplifyPos(nd->l->l);
                        return nd;
                    };
                    CondTreePtr nr = simplifyPos(pit->second);
                    if (!nr) {
                        nr = std::make_shared<CondTreePlan>();
                        nr->kind = CondTreePlan::Kind::AlwaysTrue;
                    }
                    pit->second = nr;
                }
            }
            for (mlir::Op* bop : before->ops) {
                if (bop == ct || !bop->regions.empty()) continue;
                if (hoistedOps.count(bop) || elidedOps.count(bop) ||
                    loopHoistedOps.count(bop))
                    continue;
                if (invOp(bop)) hoistOps.push_back(bop);
            }
            // body 側のトップレベル純粋 op もオペランドが不変なら hoist。
            for (size_t bi = 0; bi + 1 < body->ops.size(); ++bi) {
                mlir::Op* bop = body->ops[bi];
                if (!bop->regions.empty()) continue;
                if (hoistedOps.count(bop) || elidedOps.count(bop) ||
                    loopHoistedOps.count(bop))
                    continue;
                if (invOp(bop)) hoistOps.push_back(bop);
            }
        }
    }
    // 不変な body arg は対応する before arg とスロットを共有する
    // （preheader で hoist した body op が body arg を読めるようにする）。
    for (const auto& pr : invPairs) {
        if (pr.first < before->args.size() && pr.second < body->args.size())
            slots[keyOf(body->args[pr.second])] =
                slotOf(before->args[pr.first]);
    }
    // cond→body が before arg をそのまま渡す組もここでスロット併合する
    // （regalloc/unify より前に決めることで、body arg と before arg が
    // 同じ xmm を得て body 入口の重複 reload が消える）。pin された
    // before arg は、バックエッジ値と併合済み/不変の場合のみ共有可。
    {
        static const bool aliasOff = [] {
            const char* v = std::getenv("XYO_NATIVE_NOALIAS");
            return v && v[0] == '1';
        }();
        mlir::Op* ct0 = before->lastOp();
        if (!aliasOff && ct0 && ct0->name == "xyo.condition") {
            for (size_t i = 0;
                 i + 1 < ct0->operands.size() && i < body->args.size();
                 ++i) {
                const mlir::Value& src = ct0->operands[i + 1];
                if (!src.valid() || !src.isBlockArg() || src.block != before)
                    continue;
                if (srcReadsFromReg(src) &&
                    !aliasedBefore.count(src.argIndex) &&
                    !invariantBefore.count(src.argIndex))
                    continue;
                slots[keyOf(body->args[i])] = slotOf(src);
            }
        }
    }
    for (mlir::Op* hop : hoistOps) emitOp(*hop);
    if (!error.empty()) return;
    for (mlir::Op* hop : hoistOps) loopHoistedOps.insert(hop);
    // ---- ループ運搬 phi の pin（最内ループのみ。cond phi を pin する） ----
    static const Reg kPinRegsW[3] = {Reg::r12, Reg::r13, Reg::r14};
    const bool innermost = !regionHasLoop(before, 0) && !regionHasLoop(body, 0);
    // f64 ループローカル値の xmm 割付（最内ループのみ）。
    std::map<Key, Xmm> xaSave;
    std::map<Key, Reg> gaSave;
    std::map<Key, Reg> lgSave;
    std::map<Key, Xmm> lxSave;
    const size_t pinBase = pins.size();
    if (innermost) {
        std::vector<size_t> order(before->args.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return pinPriority(before->args[a].type) <
                   pinPriority(before->args[b].type);
        });
        size_t regIdx = 0;
        for (size_t oi = 0; oi < order.size(); ++oi) {
            const mlir::Value& a = before->args[order[oi]];
            if (pinPriority(a.type) > 1) continue;
            while (regIdx < 3 && pinRegInUse(kPinRegsW[regIdx])) ++regIdx;
            if (regIdx >= 3) break;
            if (tryPin(a, kPinRegsW[regIdx])) ++regIdx;
        }
        // pin が確定してから LSA（スロットなし線形スキャン）、その残りへ
        // write-through xmm/gpr を割り付ける。
        lgSave.swap(lsaGpr);
        lxSave.swap(lsaXmm);
        computeLsaAlloc(curFn, op, this, &lsaGpr, &lsaXmm, sh);
        aliasWarpYieldSlots(*before);
        aliasWarpYieldSlots(*body);
        std::vector<mlir::Value> phis;
        for (const mlir::Value& a : before->args) phis.push_back(a);
        for (const mlir::Value& a : body->args) phis.push_back(a);
        std::vector<mlir::Value> defs;
        collectTopLevelDefs(*before, &defs, sh);
        collectTopLevelDefs(*body, &defs, sh);
        xaSave.swap(xmmAlloc);
        computeXmmAlloc(curFn, op, phis, defs, &xmmAlloc, sh, this);
        unifyXaSlots();
        // phi 初期値（入口辺のコピー直後）を xmm へ。
        xaReloadPhis();
        std::vector<mlir::Value> idefs;
        collectTopLevelDefsI(*before, &idefs, sh);
        collectTopLevelDefsI(*body, &idefs, sh);
        gaSave.swap(gprAlloc);
        computeGprAlloc(curFn, op, idefs, *this, &gprAlloc, sh);
        eraseElidedKeys();
        // ホイスト済み cond 不変式はスロットのみに置く（レジスタ割付の
        // 対象から外す）。
        for (mlir::Op* hop : hoistOps) {
            for (uint32_t ri = 0; ri < hop->resultTypes.size(); ++ri) {
                const mlir::Value hv = hop->result(ri);
                if (!hv.valid()) continue;
                const Key hk = keyOf(hv);
                xmmAlloc.erase(hk);
                gprAlloc.erase(hk);
                lsaGpr.erase(hk);
                lsaXmm.erase(hk);
            }
        }
    }
    const auto nonNanSaveW = nonNanAssumed;
    {
        std::vector<mlir::Value> init(before->args.size());
        std::vector<mlir::Value> back(before->args.size());
        std::vector<mlir::Value> passed(body->args.size());
        for (size_t i = 0; i < init.size() && i < op.operands.size(); ++i)
            init[i] = op.operands[i];
        if (mlir::Op* ct = before->lastOp();
            ct && ct->name == "xyo.condition") {
            for (size_t i = 0; i < passed.size() && i + 1 < ct->operands.size();
                 ++i)
                passed[i] = ct->operands[i + 1];
        }
        if (mlir::Op* bt = body->lastOp(); bt && bt->name == "xyo.yield") {
            for (size_t i = 0; i < back.size() && i < bt->operands.size(); ++i)
                back[i] = bt->operands[i];
        }
        assumeLoopArgsNonNan2(before->args, {init, back}, body->args,
                              {passed});
    }
    Emitter::Label condBB = e().newLabel();
    Emitter::Label bodyBB = e().newLabel();
    Emitter::Label exitBB = e().newLabel();
    for (const mlir::Value& v : precheckConds) {
        loadBool(v);
        e().testRR(Reg::rax, Reg::rax);
        e().jcc(Cond::e, exitBB);
    }
    e().jmp(condBB);
    e().bind(condBB);
    lowerBlock(*before);
    if (!error.empty()) return;
    mlir::Op* term = before->lastOp();
    if (!term || term->name != "xyo.condition" || term->operands.empty()) {
        failOp(op, "while before-region must end with xyo.condition");
        return;
    }
    {
        auto cpit = condTreePlans.find(term);
        if (cpit != condTreePlans.end() && cpit->second) {
            emitCondJump(*cpit->second, false, exitBB);
        } else {
            loadBool(term->operands[0]);
            e().testRR(Reg::rax, Reg::rax);
            e().jcc(Cond::e, exitBB);
        }
    }
    // body 入口: condition の残りの operand → body phi。
    {
        std::vector<mlir::Value> srcs;
        for (size_t i = 1; i < term->operands.size(); ++i)
            srcs.push_back(term->operands[i]);
        edgeCopyPhis(srcs, body->args);
        if (xaPhiNeedsReloadOnEdge(srcs, body->args)) xaReloadPhis();
    }
    e().jmp(bodyBB);
    e().bind(bodyBB);
    lowerBlock(*body);
    if (!error.empty()) return;
    mlir::Op* bodyTerm = body->lastOp();
    if (!bodyTerm || bodyTerm->name != "xyo.yield") {
        failOp(op, "while body must end with xyo.yield");
        return;
    }
    // バックエッジ: yield operand → cond phi。ループ不変の phi は
    // スロットが同一で pin も変わらないためコピー・pin reload を省く。
    edgeCopyPhis(bodyTerm->operands, before->args, &invariantBefore);
    if (xaPhiNeedsReloadOnEdge(bodyTerm->operands, before->args))
        xaReloadPhis();
    e().jmp(condBB);
    // 出口: pin を解除（スロットへ spill）してから cond phi → op 結果。
    e().bind(exitBB);
    while (pins.size() > pinBase) unpin(pins.size() - 1);
    xmmAlloc.swap(xaSave);
    gprAlloc.swap(gaSave);
    lsaGpr.swap(lgSave);
    lsaXmm.swap(lxSave);
    {
        std::vector<CopyItem> items;
        const size_t n = op.resultTypes.size() < before->args.size()
                             ? op.resultTypes.size()
                             : before->args.size();
        for (size_t i = 0; i < n; ++i)
            items.push_back({slotOf(before->args[i]),
                             slotOf(op.result(static_cast<uint32_t>(i)))});
        edgeCopy(items);
    }
    for (mlir::Op* hop : hoistOps) loopHoistedOps.erase(hop);
    nonNanSaveW;
}

namespace {

// 64 反復チャンク展開してよい葉 op。lower_llvm.cpp:3382-3398 の
// kChunkOk 踏襲 — 入れ子 region なし・呼出し系なし・純粋 op のみの
// 小さな平坦本体に限る（大きいとコードが膨らむ）。
bool chunkLeafOk(const std::string& n) {
    static const std::vector<const char*> kOk = {
        "xyo.const",   "xyo.const.f64", "xyo.getvar",  "xyo.setvar",
        "xyo.add",     "xyo.sub",       "xyo.mul",     "xyo.div",
        "xyo.mod",     "xyo.round",     "xyo.to_num",  "xyo.from_num",
        "xyo.lt",      "xyo.gt",        "xyo.eq",      "xyo.cmp.f",
        "xyo.select",  "xyo.box.f",     "xyo.truthy",  "xyo.and",
        "xyo.or",      "xyo.not",       "xyo.band",    "xyo.bor",
        "xyo.bnot",    "xyo.boolval",   "xyo.num_ok",  "xyo.loop_yield",
        "xyo.warp_yield", "xyo.yield",  "xyo.select.f64", "xyo.from_int",
        "xyo.to_int",
        "xyo.const.i",  "xyo.add.i",    "xyo.sub.i",   "xyo.mul.i",
        "xyo.mod.i",    "xyo.cmp.i",    "xyo.add.f",   "xyo.sub.f",
        "xyo.mul.f",    "xyo.div.f",    "xyo.mod.f",   "xyo.mathop.f",
        "xyo.round.f",
        // リスト op は決定的で yield しないので warp 平坦 repeat の
        // 64 反復チャンクに含めてよい（yield 検査の間引きはチャンク
        // 機構が 64 反復位相を保つ）。sieve の init/verify ループ等。
        "xyo.list.ptr",       "xyo.list.add",     "xyo.list.item",
        "xyo.list.item.i",    "xyo.list.item.num", "xyo.list.item.num.i",
        "xyo.list.replace",   "xyo.list.replace.i", "xyo.list.insert",
        "xyo.list.delete",    "xyo.list.deleteall", "xyo.list.length",
        "xyo.list.contains",  "xyo.list.contents", "xyo.list.itemnum",
        "xyo.arg",
    };
    for (const char* s : kOk)
        if (n == s) return true;
    return false;
}

// repeat 回数がコンパイル時定数で 64.5 未満なら chunk 分岐は決して
// 取られないので、64 コピーの dead code を emit しない（sha256 の
// W-fill repeat 16 が 160KB の dead chunk を生んでいた）。
static bool repeatCountNeverChunks(const mlir::Value& v) {
    if (!v.valid() || !v.op) return false;
    const std::string& n = v.op->name;
    double d = 0.0;
    if (n == "xyo.const.f64") {
        const mlir::Attr* a = v.op->attr("d");
        if (!a) return false;
        if (a->isDouble()) d = a->d;
        else if (a->isInt()) d = static_cast<double>(a->i);
        else return false;
    } else if (n == "xyo.const.i") {
        d = static_cast<double>(v.op->attrInt("v"));
    } else if (n == "xyo.const") {
        const uint64_t bits =
            static_cast<uint64_t>(v.op->attrInt("bits"));
        if (static_cast<int64_t>(bits) < kNumBitsLimit) {
            std::memcpy(&d, &bits, 8);
        } else {
            // 文字列/真偽値など boxed 定数は runtime の toNumber と同じ
            // 値へ畳む（Scratch の cast::toNumber 意味論）。
            Value val;
            val.bits = bits;
            d = cast::toNumber(val);
        }
    } else {
        return false;
    }
    if (std::isnan(d)) return true;
    return d < 64.5;
}

// warp かつ平坦な repeat 本体なら 64 反復チャンク化の対象。
// 判定は IR のみの決定論的関数（probe/emit で一致が必須）。
bool repeatChunkEligible(const mlir::Op& op, mlir::Block* body) {
    static const bool chunkOn = [] {
        const char* e = std::getenv("XYO_NATIVE_NOCHUNK");
        return !(e && e[0] == '1');
    }();
    if (!chunkOn) return false;
    if (op.attrInt("warp") == 0) return false;
    if (op.operands.empty() || repeatCountNeverChunks(op.operands[0]))
        return false;
    static const size_t kMaxChunkOps = [] {
        const char* v = std::getenv("XYO_NATIVE_CHUNK_MAXOPS");
        return v ? static_cast<size_t>(std::atoi(v)) : size_t{9};
    }();
    if (body->ops.size() > kMaxChunkOps) return false;
    bool hasListItem = false, hasListLen = false;
    for (mlir::Op* bop : body->ops) {
        if (!bop->regions.empty() || !chunkLeafOk(bop->name)) return false;
        if (bop->name == "xyo.list.item" || bop->name == "xyo.list.item.i" ||
            bop->name == "xyo.list.item.num" ||
            bop->name == "xyo.list.item.num.i")
            hasListItem = true;
        if (bop->name == "xyo.list.length") hasListLen = true;
    }
    // list.length だけの安いループは 64 コピー化の固定費（コピー境界の
    // 値移動）が yield 検査削減を上回るため chunk しない。
    if (hasListLen && !hasListItem) return false;
    return true;
}

} // namespace

void Lowerer::emitRepeat(mlir::Op& op) {
    if (op.operands.empty() || op.regions.size() != 1 ||
        !op.region(0)->entry()) {
        failOp(op, "malformed xyo.repeat");
        return;
    }
    mlir::Block* body = op.region(0)->entry();
    if (repeatChunkEligible(op, body)) {
        emitChunkedRepeat(op);
        return;
    }
    const auto nonNanSaveR = nonNanAssumed;
    if (mlir::Op* bt = body->lastOp(); bt && bt->name == "xyo.yield") {
        std::vector<mlir::Value> entry(body->args.size());
        std::vector<mlir::Value> back(body->args.size());
        for (size_t i = 0; i < entry.size() && i + 1 < op.operands.size(); ++i)
            entry[i] = op.operands[i + 1];
        for (size_t i = 0; i < back.size() && i < bt->operands.size(); ++i)
            back[i] = bt->operands[i];
        assumeLoopArgsNonNan(body->args, {entry, back});
    }
    // remaining = toNumber(count)（f64 型なら直接使用）。
    if (mlir::Op* yterm = body->lastOp();
        yterm && yterm->name == "xyo.yield")
        aliasRepeatPhiSlots(*body, *yterm);
    const int32_t remSlot = allocSlot();
    if (op.operands[0].type == mlir::Type::f64()) {
        ldD(op.operands[0], Xmm::xmm0);
        healXmm(Xmm::xmm0);
    } else {
        ldI(op.operands[0], Reg::rdi);
        callSym((void*)&xyo_to_num);
    }
    e().movsdStore(Reg::rbp, remSlot, Xmm::xmm0);
    // ループ運搬引数: operands[1..] → body phi（入口辺）。
    {
        std::vector<mlir::Value> srcs;
        for (size_t i = 1; i < op.operands.size(); ++i)
            srcs.push_back(op.operands[i]);
        std::vector<int32_t> dst;
        for (size_t i = 0; i < body->args.size(); ++i)
            dst.push_back(slotOf(body->args[i]));
        edgeCopyVals(srcs, dst);
    }
    // ---- ループ運搬 phi の pin（最内ループのみ） ----
    static const Reg kPinRegs[3] = {Reg::r12, Reg::r13, Reg::r14};
    const bool innermost = !regionHasLoop(body, 0);
    // f64 ループローカル値の xmm 割付（最内ループのみ）。
    std::map<Key, Xmm> xaSave;
    std::map<Key, Reg> gaSave;
    std::map<Key, Reg> lgSave;
    std::map<Key, Xmm> lxSave;
    const size_t pinBase = pins.size();
    if (innermost) {
        std::vector<size_t> order(body->args.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return pinPriority(body->args[a].type) <
                   pinPriority(body->args[b].type);
        });
        size_t regIdx = 0;
        for (size_t oi = 0; oi < order.size(); ++oi) {
            const mlir::Value& a = body->args[order[oi]];
            if (pinPriority(a.type) > 1) continue;
            while (regIdx < 3 && pinRegInUse(kPinRegs[regIdx])) ++regIdx;
            if (regIdx >= 3) break;
            if (tryPin(a, kPinRegs[regIdx])) ++regIdx;
        }
        // pin 確定後に LSA（スロットなし線形スキャン）→ write-through
        // xmm/gpr の順で割り付ける（レジスタを分け合う）。
        lgSave.swap(lsaGpr);
        lxSave.swap(lsaXmm);
        computeLsaAlloc(curFn, op, this, &lsaGpr, &lsaXmm, sh);
        aliasWarpYieldSlots(*body);
        std::vector<mlir::Value> phis;
        for (const mlir::Value& a : body->args) phis.push_back(a);
        std::vector<mlir::Value> defs;
        collectTopLevelDefs(*body, &defs, sh);
        xaSave.swap(xmmAlloc);
        computeXmmAlloc(curFn, op, phis, defs, &xmmAlloc, sh, this);
        unifyXaSlots();
        xaReloadPhis();
        // pin が決まってから、残りの callee-saved へ非 phi SSA 値を割付。
        std::vector<mlir::Value> idefs;
        collectTopLevelDefsI(*body, &idefs, sh);
        gaSave.swap(gprAlloc);
        computeGprAlloc(curFn, op, idefs, *this, &gprAlloc, sh);
        eraseElidedKeys();
    }
    Emitter::Label head = e().newLabel();
    Emitter::Label bodyBB = e().newLabel();
    Emitter::Label exitBB = e().newLabel();
    e().jmp(head);
    e().bind(head);
    e().movsdLoad(Xmm::xmm0, Reg::rbp, remSlot);
    loadDConst(Xmm::xmm1, 0.5);
    e().ucomisd(Xmm::xmm0, Xmm::xmm1);
    e().jcc(Cond::ae, bodyBB);
    e().jmp(exitBB);
    e().bind(bodyBB);
    lowerBlock(*body);
    if (!error.empty()) return;
    mlir::Op* term = body->lastOp();
    if (!term || term->name != "xyo.yield") {
        failOp(op, "repeat body must end with xyo.yield");
        return;
    }
    // remaining -= 1.0
    e().movsdLoad(Xmm::xmm0, Reg::rbp, remSlot);
    loadDConst(Xmm::xmm1, 1.0);
    e().subsd(Xmm::xmm0, Xmm::xmm1);
    e().movsdStore(Reg::rbp, remSlot, Xmm::xmm0);
    // バックエッジ: yield operand → body phi。
    edgeCopyPhis(term->operands, body->args);
    if (xaPhiNeedsReloadOnEdge(term->operands, body->args))
        xaReloadPhis();
    e().jmp(head);
    // 出口: pin を解除（スロットへ確定）してから body phi → op 結果。
    e().bind(exitBB);
    while (pins.size() > pinBase) unpin(pins.size() - 1);
    xmmAlloc.swap(xaSave);
    gprAlloc.swap(gaSave);
    lsaGpr.swap(lgSave);
    lsaXmm.swap(lxSave);
    {
        std::vector<CopyItem> items;
        const size_t n = op.resultTypes.size() < body->args.size()
                             ? op.resultTypes.size()
                             : body->args.size();
        for (size_t i = 0; i < n; ++i)
            items.push_back({slotOf(body->args[i]),
                             slotOf(op.result(static_cast<uint32_t>(i)))});
        edgeCopy(items);
    }
    nonNanSaveR;
}

// warp かつ平坦な repeat を 64 反復チャンクへ展開する
// （lower_llvm.cpp emitChunkedRepeat の native 版）。
// 構造:
//   head:  rem >= 64.5 → chunkBB / else tail
//   chunkBB: 本体を 64 コピー並べ、63 コピーは yield 検査を完全消去、
//            最終コピーだけ検査（カウンタ +64）。各コピー後に
//            yield operand → body phi の edge copy を行う。
//            rem -= 64 → head へ。
//   tail:  端数を 1 反復ずつ（検査は通常通り）。
// 正しさの支点: native lowering の SSA 値はすべて rbp スロットを
// write-through で正とするメモリモデルなので、同じ op を 64 回
// lower しても各コピーが同じスロットを「再定義」するだけで、コピー内
// 直線コードの意味論は保たれる。phi 受けは各コピー境界の edge copy
// （2 相並行代入）が行い、pin は xmm/gpr 割付に関わらずスロットが
// 常に正である設計と整合する（pin reg は edge copy 相3で更新）。
// 検査の位相: 64 反復でカウンタ増分の総和が +64（最終コピーだけ
// warpChunkStep=64 で +64、63 コピーは +0）— 非チャンクと一致。
void Lowerer::emitChunkedRepeat(mlir::Op& op) {
    static const bool dbg = std::getenv("XYO_NATIVE_CHUNKDBG") != nullptr;
    if (dbg)
        std::fprintf(stderr, "[native] chunked repeat: ops=%zu\n",
                     op.region(0)->entry()->ops.size());
    constexpr int kChunk = 64;
    mlir::Block* body = op.region(0)->entry();
    mlir::Op* term = body->lastOp();
    if (!term || term->name != "xyo.yield") {
        failOp(op, "repeat body must end with xyo.yield");
        return;
    }
    const auto nonNanSaveC = nonNanAssumed;
    {
        std::vector<mlir::Value> entry(body->args.size());
        std::vector<mlir::Value> back(body->args.size());
        for (size_t i = 0; i < entry.size() && i + 1 < op.operands.size(); ++i)
            entry[i] = op.operands[i + 1];
        for (size_t i = 0; i < back.size() && i < term->operands.size(); ++i)
            back[i] = term->operands[i];
        assumeLoopArgsNonNan(body->args, {entry, back});
    }
    aliasRepeatPhiSlots(*body, *term);
    // remaining = toNumber(count)（f64 型なら直接使用）。
    const int32_t remSlot = allocSlot();
    if (op.operands[0].type == mlir::Type::f64()) {
        ldD(op.operands[0], Xmm::xmm0);
        healXmm(Xmm::xmm0);
    } else {
        ldI(op.operands[0], Reg::rdi);
        callSym((void*)&xyo_to_num);
    }
    e().movsdStore(Reg::rbp, remSlot, Xmm::xmm0);
    // 入口辺: operands[1..] → body phi。
    {
        std::vector<mlir::Value> srcs;
        for (size_t i = 1; i < op.operands.size(); ++i)
            srcs.push_back(op.operands[i]);
        std::vector<int32_t> dst;
        for (size_t i = 0; i < body->args.size(); ++i)
            dst.push_back(slotOf(body->args[i]));
        edgeCopyVals(srcs, dst);
    }
    // 最内ループのメタ割付（pin/xmm/gpr/lsa）はメモリ write-through が
    // 正の設計なのでチャンク構造でもそのまま適用できる（phi スロットは
    // head 到達時に常に確定している）。非チャンク経路と同じ解析を使う。
    static const Reg kPinRegs[3] = {Reg::r12, Reg::r13, Reg::r14};
    std::map<Key, Xmm> xaSave;
    std::map<Key, Reg> gaSave;
    std::map<Key, Reg> lgSave;
    std::map<Key, Xmm> lxSave;
    const size_t pinBase = pins.size();
    {
        std::vector<size_t> order(body->args.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return pinPriority(body->args[a].type) <
                   pinPriority(body->args[b].type);
        });
        size_t regIdx = 0;
        for (size_t oi = 0; oi < order.size(); ++oi) {
            const mlir::Value& a = body->args[order[oi]];
            if (pinPriority(a.type) > 1) continue;
            while (regIdx < 3 && pinRegInUse(kPinRegs[regIdx])) ++regIdx;
            if (regIdx >= 3) break;
            if (tryPin(a, kPinRegs[regIdx])) ++regIdx;
        }
        lgSave.swap(lsaGpr);
        lxSave.swap(lsaXmm);
        computeLsaAlloc(curFn, op, this, &lsaGpr, &lsaXmm, sh);
        aliasWarpYieldSlots(*body);
        std::vector<mlir::Value> phis;
        for (const mlir::Value& a : body->args) phis.push_back(a);
        std::vector<mlir::Value> defs;
        collectTopLevelDefs(*body, &defs, sh);
        xaSave.swap(xmmAlloc);
        computeXmmAlloc(curFn, op, phis, defs, &xmmAlloc, sh, this);
        unifyXaSlots();
        xaReloadPhis();
        std::vector<mlir::Value> idefs;
        collectTopLevelDefsI(*body, &idefs, sh);
        gaSave.swap(gprAlloc);
        computeGprAlloc(curFn, op, idefs, *this, &gprAlloc, sh);
        eraseElidedKeys();
    }
    // chunk 内で不変なリスト読み（定数 index の item.num）を chunk 先頭へ
    // 1 回だけ hoist する。条件:
    //  - 本体にリストを変更する op が無い
    //  - 終端以外に yield/loop_yield が無い（chunk 途中で他スレッドが
    //    割り込んでリストを変更できない）
    //  - ptr が直接 list.ptr、index がコンパイル時定数
    //  - 結果が f64（item.num）。GC ポインタを保持しない。
    // chunk 境界では head から chunkBB へ再入するので、yield 後に別
    // スレッドがリストを変更しても次の chunk 先頭で読み直す。
    std::vector<mlir::Op*> chunkHoist;
    {
        bool listMutated = false;
        bool earlyYield = false;
        for (size_t bi = 0; bi < body->ops.size(); ++bi) {
            const std::string& bn = body->ops[bi]->name;
            if (bn == "xyo.list.add" || bn == "xyo.list.insert" ||
                bn == "xyo.list.delete" || bn == "xyo.list.deleteall" ||
                bn == "xyo.list.replace" || bn == "xyo.list.replace.i" ||
                bn == "xyo.list.insert.i")
                listMutated = true;
            if (bn == "xyo.yield" || bn == "xyo.warp_yield" ||
                bn == "xyo.loop_yield") {
                // 末尾の yield 群（warp_yield + yield 等）は途中 yield と
                // みなさない。それ以降に計算 op が残っていれば途中 yield。
                for (size_t k = bi + 1; k < body->ops.size(); ++k) {
                    const std::string& kn = body->ops[k]->name;
                    if (kn != "xyo.yield" && kn != "xyo.warp_yield" &&
                        kn != "xyo.loop_yield") {
                        earlyYield = true;
                        break;
                    }
                }
            }
        }
        if (!listMutated && !earlyYield) {
            std::unordered_map<const mlir::Op*, int> bodyUses;
            std::unordered_set<const mlir::Op*> bodyOps;
            for (mlir::Op* bop : body->ops) {
                bodyOps.insert(bop);
                for (const mlir::Value& v : bop->operands)
                    if (v.valid() && v.op) ++bodyUses[v.op];
            }
            for (size_t bi = 0; bi + 1 < body->ops.size(); ++bi) {
                mlir::Op* bop = body->ops[bi];
                if (bop->name == "xyo.list.item.num" ||
                    bop->name == "xyo.list.item.num.i") {
                    if (bop->operands.size() < 2) continue;
                    if (!bop->operands[0].valid() || !bop->operands[0].op ||
                        bop->operands[0].op->name != "xyo.list.ptr")
                        continue;
                    if (bop->resultTypes.empty() ||
                        bop->resultTypes[0] != mlir::Type::f64())
                        continue;
                    bool constIdx = false;
                    if (bop->name == "xyo.list.item.num.i") {
                        constIdx =
                            bop->operands[1].valid() &&
                            bop->operands[1].op &&
                            bop->operands[1].op->name == "xyo.const.i";
                    } else {
                        constIdx = planListIndex(bop->operands[1]).kind ==
                                   ListIndexPlan::Const;
                    }
                    if (!constIdx) continue;
                    chunkHoist.push_back(bop);
                } else if (bop->name == "xyo.to_num" &&
                           bop->operands.size() == 1 &&
                           bop->operands[0].valid() &&
                           bop->operands[0].op) {
                    // list.item(const index) + to_num の組も f64 結果だけ
                    // 使うので chunk 先頭へ hoist（abl_read_str 等）。
                    mlir::Op* item = bop->operands[0].op;
                    if (!bodyOps.count(item) || bodyUses[item] != 1)
                        continue;
                    if (item->name != "xyo.list.item" &&
                        item->name != "xyo.list.item.i")
                        continue;
                    if (item->operands.size() < 2 ||
                        !item->operands[0].valid() ||
                        !item->operands[0].op ||
                        item->operands[0].op->name != "xyo.list.ptr")
                        continue;
                    if (!item->resultTypes.empty() &&
                        item->resultTypes[0] != mlir::Type::value())
                        continue;
                    bool constIdx = false;
                    if (item->operands[1].valid() &&
                        item->operands[1].op &&
                        item->operands[1].op->name == "xyo.const.i" &&
                        item->name == "xyo.list.item.i")
                        constIdx = true;
                    else
                        constIdx =
                            planListIndex(item->operands[1]).kind ==
                            ListIndexPlan::Const;
                    if (!constIdx) continue;
                    chunkHoist.push_back(item);
                    chunkHoist.push_back(bop);
                }
            }
        }
    }
    Emitter::Label head = e().newLabel();
    Emitter::Label chunkBB = e().newLabel();
    Emitter::Label tailHead = e().newLabel();
    Emitter::Label tailBody = e().newLabel();
    Emitter::Label exitBB = e().newLabel();
    e().jmp(head);
    // ---- head: rem >= 64.5 ならチャンク、それ以外は tail へ ----
    e().bind(head);
    e().movsdLoad(Xmm::xmm0, Reg::rbp, remSlot);
    loadDConst(Xmm::xmm1, double(kChunk) + 0.5);
    e().ucomisd(Xmm::xmm0, Xmm::xmm1);
    e().jcc(Cond::ae, chunkBB);
    e().jmp(tailHead);
    // ---- chunk: 本体 64 コピー ----
    e().bind(chunkBB);
    for (mlir::Op* hop : chunkHoist) emitOp(*hop);
    if (!error.empty()) return;
    for (mlir::Op* hop : chunkHoist) chunkSkipOps.insert(hop);
    for (int c = 0; c < kChunk; ++c) {
        warpChunkSuppress = (c != kChunk - 1) ? 1 : 0;
        warpChunkStep = (c == kChunk - 1) ? kChunk : 1;
        lowerBlock(*body);
        warpChunkSuppress = 0;
        warpChunkStep = 1;
        if (!error.empty()) return;
        // 各コピーの境界で phi を更新（最終コピーでも同じ — head へ
        // 戻るので次のチャンクの入力になる）。
        edgeCopyPhis(term->operands, body->args);
        if (xaPhiNeedsReloadOnEdge(term->operands, body->args))
            xaReloadPhis();
    }
    for (mlir::Op* hop : chunkHoist) chunkSkipOps.erase(hop);
    // rem -= 64
    e().movsdLoad(Xmm::xmm0, Reg::rbp, remSlot);
    loadDConst(Xmm::xmm1, double(kChunk));
    e().subsd(Xmm::xmm0, Xmm::xmm1);
    e().movsdStore(Reg::rbp, remSlot, Xmm::xmm0);
    e().jmp(head);
    // ---- tail: 端数を 1 反復ずつ（検査は通常の位相のまま） ----
    e().bind(tailHead);
    e().movsdLoad(Xmm::xmm0, Reg::rbp, remSlot);
    loadDConst(Xmm::xmm1, 0.5);
    e().ucomisd(Xmm::xmm0, Xmm::xmm1);
    e().jcc(Cond::ae, tailBody);
    e().jmp(exitBB);
    e().bind(tailBody);
    lowerBlock(*body);
    if (!error.empty()) return;
    e().movsdLoad(Xmm::xmm0, Reg::rbp, remSlot);
    loadDConst(Xmm::xmm1, 1.0);
    e().subsd(Xmm::xmm0, Xmm::xmm1);
    e().movsdStore(Reg::rbp, remSlot, Xmm::xmm0);
    edgeCopyPhis(term->operands, body->args);
    if (xaPhiNeedsReloadOnEdge(term->operands, body->args))
        xaReloadPhis();
    e().jmp(tailHead);
    // ---- 出口: pin 解除 → body phi → op 結果 ----
    e().bind(exitBB);
    while (pins.size() > pinBase) unpin(pins.size() - 1);
    xmmAlloc.swap(xaSave);
    gprAlloc.swap(gaSave);
    lsaGpr.swap(lgSave);
    lsaXmm.swap(lxSave);
    {
        std::vector<CopyItem> items;
        const size_t n = op.resultTypes.size() < body->args.size()
                             ? op.resultTypes.size()
                             : body->args.size();
        for (size_t i = 0; i < n; ++i)
            items.push_back({slotOf(body->args[i]),
                             slotOf(op.result(static_cast<uint32_t>(i)))});
        edgeCopy(items);
    }
    nonNanSaveC;
}

void Lowerer::emitForever(mlir::Op& op) {
    if (op.regions.size() != 1 || !op.region(0)->entry()) {
        failOp(op, "malformed xyo.forever");
        return;
    }
    mayYield = true;
    mlir::Block* entry = op.region(0)->entry();
    const bool innermost = !regionHasLoop(entry, 0);
    std::map<Key, Xmm> xaSave;
    std::map<Key, Reg> lgSave;
    std::map<Key, Xmm> lxSave;
    if (innermost) {
        lgSave.swap(lsaGpr);
        lxSave.swap(lsaXmm);
        computeLsaAlloc(curFn, op, this, &lsaGpr, &lsaXmm, sh);
        aliasWarpYieldSlots(*entry);
        std::vector<mlir::Value> defs;
        collectTopLevelDefs(*entry, &defs, sh);
        xaSave.swap(xmmAlloc);
        computeXmmAlloc(curFn, op, {}, defs, &xmmAlloc, sh, this);
        unifyXaSlots();
        eraseElidedKeys();
    }
    Emitter::Label body = e().newLabel();
    e().jmp(body);
    e().bind(body);
    lowerBlock(*entry);
    if (!error.empty()) {
        xmmAlloc.swap(xaSave);
        lsaGpr.swap(lgSave);
        lsaXmm.swap(lxSave);
        return;
    }
    e().jmp(body);
    xmmAlloc.swap(xaSave);
    lsaGpr.swap(lgSave);
    lsaXmm.swap(lxSave);
}


// xyo.for_each: Scratch "for each"。index 変数を 1..ceil(count) で回す。
// body は phi args を持たない（spill/reload 昇格の対象は repeat/while のみ
// で for_each は対象外）ので、emitForever と同じくレジスタ運搬なしの
// 直列 lowering でよい。index 変数は各反復の先頭で Variable::value へ書き、
// body は通常の getvar で読む（LLVM emitForEach と同じ意味論）。
void Lowerer::emitForEach(mlir::Op& op) {
    if (op.operands.size() != 1 || op.regions.size() != 1 ||
        !op.region(0)->entry()) {
        failOp(op, "malformed xyo.for_each");
        return;
    }
    mlir::Block* body = op.region(0)->entry();
    mlir::Op* term = body->lastOp();
    if (!term || term->name != "xyo.yield") {
        failOp(op, "for_each body must end with xyo.yield");
        return;
    }
    if (!body->args.empty()) {
        failOp(op, "for_each body args unsupported");
        return;
    }
    // n = toNumber(count)（f64 型なら直接）。上限として保持する。
    const int32_t nSlot = allocSlot();
    if (op.operands[0].type == mlir::Type::f64()) {
        ldD(op.operands[0], Xmm::xmm0);
        healXmm(Xmm::xmm0);
    } else {
        ldI(op.operands[0], Reg::rdi);
        callSym((void*)&xyo_to_num);
    }
    e().movsdStore(Reg::rbp, nSlot, Xmm::xmm0);
    // i = 1.0（for_each の index は 1 始まり）。
    const int32_t iSlot = allocSlot();
    loadDConst(Xmm::xmm0, 1.0);
    e().movsdStore(Reg::rbp, iSlot, Xmm::xmm0);
    const uint32_t varIdx =
        slotFor(std::string(op.attrStr("id")), std::string(op.attrStr("name")),
                false);
    // ---- 最内ループの SSA レジスタ割付（emitForever と同じ）----
    const bool innermost = !regionHasLoop(body, 0);
    std::map<Key, Xmm> xaSave;
    std::map<Key, Reg> lgSave;
    std::map<Key, Xmm> lxSave;
    if (innermost) {
        lgSave.swap(lsaGpr);
        lxSave.swap(lsaXmm);
        computeLsaAlloc(curFn, op, this, &lsaGpr, &lsaXmm, sh);
        aliasWarpYieldSlots(*body);
        std::vector<mlir::Value> defs;
        collectTopLevelDefs(*body, &defs, sh);
        xaSave.swap(xmmAlloc);
        computeXmmAlloc(curFn, op, {}, defs, &xmmAlloc, sh, this);
        unifyXaSlots();
        eraseElidedKeys();
    }
    Emitter::Label head = e().newLabel();
    Emitter::Label bodyBB = e().newLabel();
    Emitter::Label exitBB = e().newLabel();
    e().jmp(head);
    e().bind(head);
    // 継続条件: (i - 1.0) < n（LLVM emitForEach の FCmpOLT と同じ式）。
    // i は 1 始まりの正の整数で NaN にならず、n は to_num で NaN→0 済み
    // なので ucomisd は常に ordered。b（CF=1）は (i-1) < n を意味する。
    e().movsdLoad(Xmm::xmm0, Reg::rbp, iSlot);
    loadDConst(Xmm::xmm1, 1.0);
    e().subsd(Xmm::xmm0, Xmm::xmm1);
    e().movsdLoad(Xmm::xmm1, Reg::rbp, nSlot);
    e().ucomisd(Xmm::xmm0, Xmm::xmm1);
    e().jcc(Cond::b, bodyBB);
    e().jmp(exitBB);
    e().bind(bodyBB);
    // index 変数へ i を書く。i は有限の正整数なので boxing は生 f64
    // bits（movq）で済み、xyo_num 呼出しは不要。loadVarPtr が rax を
    // スクラッチに使う経路があるため、先に Variable* を r8 へ取ってから
    // bits を作る（callSym を挟まないので caller-saved も安全）。
    loadVarPtr(varIdx, Reg::r8);
    e().movsdLoad(Xmm::xmm0, Reg::rbp, iSlot);
    e().movqFromXmm(Reg::rax, Xmm::xmm0);
    e().movRM(Reg::r8, static_cast<int32_t>(offsetof(Variable, value)),
              Reg::rax);
    varFw.erase(varIdx);  // getvar はメモリを読む（転送キャッシュを無効化）
    lowerBlock(*body);
    if (!error.empty()) {
        xmmAlloc.swap(xaSave);
        lsaGpr.swap(lgSave);
        lsaXmm.swap(lxSave);
        return;
    }
    // i += 1.0 → head へ。
    e().movsdLoad(Xmm::xmm0, Reg::rbp, iSlot);
    loadDConst(Xmm::xmm1, 1.0);
    e().addsd(Xmm::xmm0, Xmm::xmm1);
    e().movsdStore(Reg::rbp, iSlot, Xmm::xmm0);
    e().jmp(head);
    e().bind(exitBB);
    xmmAlloc.swap(xaSave);
    lsaGpr.swap(lgSave);
    lsaXmm.swap(lxSave);
}


// ---------------- matpow.try（線形漸化式ループの行列累乗） ----------------
// LLVM backend の emitMatPowTry と同じ意味論:
//   ret=0 → 逐次ループへ（結果 false）
//   ret=1 → out[] を書き戻してループをスキップ（結果 true）
//   ret=2 → 0 反復（書き戻し無し）でループをスキップ（結果 true）
// 非 warp では helper を呼ばず false。行列/型情報は読み取り専用の定数
// データとして internConstWords() に固定アドレスで置く。
void Lowerer::emitMatPowTry(mlir::Op& op) {
    if (op.resultTypes.empty()) {
        failOp(op, "matpow.try without result");
        return;
    }
    const int64_t condKind = op.attrInt("cond", 0);
    const int64_t cmpKind = op.attrInt("cmp", 0);
    const int64_t stmtBound = op.attrInt("bound", 1);
    const int32_t flags = static_cast<int32_t>(op.attrInt("flags", 0) & 1);

    std::vector<std::pair<std::string, std::string>> vars;
    {
        const std::string raw(op.attrStr("vars"));
        size_t pos = 0;
        while (pos < raw.size()) {
            const size_t sep = raw.find('\x1e', pos);
            const std::string part = raw.substr(
                pos, sep == std::string::npos ? std::string::npos
                                              : sep - pos);
            if (part.empty()) break;
            const size_t mid = part.find('\x1f');
            if (mid == std::string::npos) {
                failOp(op, "matpow: bad vars attr");
                return;
            }
            vars.emplace_back(part.substr(0, mid), part.substr(mid + 1));
            if (sep == std::string::npos) break;
            pos = sep + 1;
        }
    }
    const int64_t kv = static_cast<int64_t>(vars.size());
    const int64_t dim = op.attrInt("dim", kv + 1);
    if (kv <= 0 || dim != kv + 1 || dim > 64) {
        failOp(op, "matpow: bad attrs");
        return;
    }
    auto unhex = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
        return -1;
    };
    auto parseHex64 = [&](const std::string& hex, size_t idx,
                          uint64_t* out) -> bool {
        if ((idx + 1) * 16 > hex.size()) return false;
        uint64_t v = 0;
        for (int h = 0; h < 16; ++h) {
            const int dg = unhex(hex[idx * 16 + size_t(h)]);
            if (dg < 0) return false;
            v = (v << 4) | uint64_t(dg);
        }
        *out = v;
        return true;
    };

    const std::string matHex(op.attrStr("mat"));
    const std::string postHex(op.attrStr("post"));
    const std::string writRaw(op.attrStr("writ"));
    if (matHex.size() != size_t(dim * dim * 16)) {
        failOp(op, "matpow: bad mat size");
        return;
    }
    if (int64_t(postHex.size()) != kv * 8 || int64_t(writRaw.size()) != kv) {
        failOp(op, "matpow: bad post/writ size");
        return;
    }
    std::string diffHex;
    if (condKind != 0) {
        diffHex = std::string(op.attrStr("diff"));
        if (int64_t(diffHex.size()) != dim * 16) {
            failOp(op, "matpow: bad diff attr");
            return;
        }
    }

    // 定数データを 1 つの 8 バイト整列 blob に詰める。
    const size_t matOff = 0;
    const size_t matBytes = size_t(dim * dim) * 8;
    const size_t diffOff = matOff + matBytes;
    const size_t diffBytes = condKind != 0 ? size_t(dim) * 8 : 0;
    const size_t postOff = diffOff + diffBytes;
    const size_t postBytes = size_t(kv) * 4;
    const size_t writOff = postOff + postBytes;
    const size_t totalBytes = writOff + size_t(kv);
    const size_t totalWords = (totalBytes + 7) / 8;
    std::vector<uint64_t> words(totalWords, 0);
    uint8_t* blob = reinterpret_cast<uint8_t*>(words.data());
    for (int64_t r = 0; r < dim; ++r) {
        for (int64_t c = 0; c < dim; ++c) {
            uint64_t v = 0;
            if (!parseHex64(matHex, size_t(r * dim + c), &v)) {
                failOp(op, "matpow: bad mat hex");
                return;
            }
            std::memcpy(blob + matOff + size_t(r * dim + c) * 8, &v, 8);
        }
    }
    if (condKind != 0) {
        for (int64_t i = 0; i < dim; ++i) {
            uint64_t dv = 0;
            if (!parseHex64(diffHex, size_t(i), &dv)) {
                failOp(op, "matpow: bad diff hex");
                return;
            }
            std::memcpy(blob + diffOff + size_t(i) * 8, &dv, 8);
        }
    }
    for (int64_t i = 0; i < kv; ++i) {
        uint32_t pv = 0;
        for (int h = 0; h < 8; ++h) {
            const int dg = unhex(postHex[size_t(i) * 8 + size_t(h)]);
            if (dg < 0) {
                failOp(op, "matpow: bad post hex");
                return;
            }
            pv = (pv << 4) | uint32_t(dg);
        }
        std::memcpy(blob + postOff + size_t(i) * 4, &pv, 4);
        blob[writOff + size_t(i)] = writRaw[size_t(i)] == '1' ? 1 : 0;
    }
    const bool aot = aotMode();
    const uint8_t* constData = nullptr;
    uint32_t constSym = UINT32_MAX;
    if (aot) {
        // AOT: 定数ブロブはデータセクションへ。mat/post/writ/diff は
        // ブロブ先頭からのオフセットを addend に持つ relocation。
        constSym = aotSymForData(2, words.data(), words.size() * sizeof(uint64_t));
        if (constSym == UINT32_MAX) {
            failOp(op, "aot: matpow const intern failed");
            return;
        }
    } else {
        constData = internConstWords(words);
    }
    const uint8_t* matPtr = constData ? constData + matOff : nullptr;
    const uint8_t* postPtr = constData ? constData + postOff : nullptr;
    const uint8_t* writPtr = constData ? constData + writOff : nullptr;
    const uint8_t* diffPtr =
        (condKind != 0 && constData) ? constData + diffOff : nullptr;

    std::vector<uint32_t> varSlots;
    varSlots.reserve(size_t(kv));
    for (const auto& v : vars)
        varSlots.push_back(slotFor(v.first, v.second, false));

    // ---- フレームスロット（probe/real で同一順）----
    const int32_t nSlot = allocSlot();
    const int32_t varsFirst = allocSlot();
    for (int64_t i = 1; i < kv; ++i) allocSlot();
    const int32_t varsLow =
        varsFirst - static_cast<int32_t>(8 * (kv - 1));
    const int32_t outFirst = allocSlot();
    for (int64_t i = 1; i < kv; ++i) allocSlot();
    const int32_t outLow =
        outFirst - static_cast<int32_t>(8 * (kv - 1));

    Emitter::Label failBB = e().newLabel();
    Emitter::Label applyBB = e().newLabel();
    Emitter::Label doneBB = e().newLabel();
    Emitter::Label mergeBB = e().newLabel();

    // 非 warp では適用しない（LLVM lowering と同じゲート）。
    e().movMR32(Reg::rax, Reg::rbx,
                static_cast<int32_t>(offsetof(JitCtx, isWarp)));
    e().testRR(Reg::rax, Reg::rax);
    e().jcc(Cond::e, failBB);

    // n = toNumber(operand)。条件付きループは operand を持たない。
    if (!op.operands.empty()) {
        ldI(op.operands[0], Reg::rdi);
        callSym((void*)&xyo_to_num);
    } else {
        loadDConst(Xmm::xmm0, 0.0);
    }
    e().movsdStore(Reg::rbp, nSlot, Xmm::xmm0);

    // vars[i] = &Variable::value
    for (int64_t i = 0; i < kv; ++i) {
        loadVarPtr(varSlots[size_t(i)], Reg::rax);
        e().lea(Reg::rax, Reg::rax,
                static_cast<int32_t>(offsetof(Variable, value)));
        e().movRM(Reg::rbp,
                  varsLow + static_cast<int32_t>(8 * i), Reg::rax);
    }

    // ---- xyo_matpow(ctx, n, vars, k, mat, dim, bound, out, post, writ,
    //                flags, condKind, cmpKind, diff) 呼び出し ----
    // GP: ctx=rdi, vars=rsi, k=rdx, mat=rcx, dim=r8, bound=r9。n は xmm0。
    // 残り 7 引数は 8 バイト×7=56B を 16B アラインに揃えるため 64B 積む。
    e().subImm(Reg::rsp, 64);
    {
        // ptr は (constData+off) か nullptr。AOT では constSym+off の
        // relocation で同じアドレスを得る。
        auto storeStack = [&](int32_t off, const void* ptr, bool rawImm,
                              int64_t aotAddend) {
            if (aot) {
                emitAotPtr(Reg::rax, constSym, aotAddend);
            } else {
                e().movImm64(Reg::rax, static_cast<int64_t>(
                                           reinterpret_cast<intptr_t>(ptr)));
            }
            e().movRM(Reg::rsp, off, Reg::rax);
        };
        e().lea(Reg::rax, Reg::rbp, outLow);
        e().movRM(Reg::rsp, 0, Reg::rax);
        storeStack(8, postPtr, false, postOff);
        storeStack(16, writPtr, false, writOff);
        e().movImm64(Reg::rax, static_cast<int64_t>(flags));
        e().movRM(Reg::rsp, 24, Reg::rax);
        e().movImm64(Reg::rax, condKind);
        e().movRM(Reg::rsp, 32, Reg::rax);
        e().movImm64(Reg::rax, cmpKind);
        e().movRM(Reg::rsp, 40, Reg::rax);
        if (aot) {
            if (condKind != 0)
                emitAotPtr(Reg::rax, constSym, diffOff);
            else
                e().movImm64(Reg::rax, 0);
        } else if (diffPtr) {
            e().movImm64(Reg::rax,
                         static_cast<int64_t>(reinterpret_cast<intptr_t>(diffPtr)));
        } else {
            e().movImm64(Reg::rax, 0);
        }
        e().movRM(Reg::rsp, 48, Reg::rax);
    }
    e().movRR(Reg::rdi, Reg::rbx);
    e().lea(Reg::rsi, Reg::rbp, varsLow);
    e().movImm64(Reg::rdx, kv);
    if (aot) {
        emitAotPtr(Reg::rcx, constSym, matOff);
    } else {
        e().movImm64(Reg::rcx,
                     static_cast<int64_t>(reinterpret_cast<intptr_t>(matPtr)));
    }
    e().movImm64(Reg::r8, dim);
    e().movImm64(Reg::r9, stmtBound);
    e().movsdLoad(Xmm::xmm0, Reg::rbp, nSlot);
    callSym((void*)&xyo_matpow);
    e().addImm(Reg::rsp, 64);

    // ret: 0=fallback, 1=apply, 2=done
    e().testRR(Reg::rax, Reg::rax);
    e().jcc(Cond::e, failBB);
    e().cmpImm(Reg::rax, 1);
    e().jcc(Cond::e, applyBB);
    e().cmpImm(Reg::rax, 2);
    e().jcc(Cond::e, doneBB);
    e().jmp(failBB);

    // out[i] を Variable::value へ書き戻す（out は生 f64 ビット）。
    e().bind(applyBB);
    for (int64_t i = 0; i < kv; ++i) {
        if (writRaw[size_t(i)] != '1') continue;
        e().movMR(Reg::rcx, Reg::rbp,
                  outLow + static_cast<int32_t>(8 * i));
        loadVarPtr(varSlots[size_t(i)], Reg::r8);
        e().movRM(Reg::r8,
                  static_cast<int32_t>(offsetof(Variable, value)), Reg::rcx);
    }
    e().bind(doneBB);
    e().movImm32signext(Reg::rax, 1);
    e().jmp(mergeBB);
    e().bind(failBB);
    e().xorRR(Reg::rax, Reg::rax);
    e().bind(mergeBB);
    storeResult(op.result(0));
}

} // namespace xyo::native

