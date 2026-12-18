//! Promote scalar loop variables into `CtrlRepeat` loop-carried values.
//!
//! For a non-yielding, call-free [`Op::CtrlRepeat`] loop with empty
//! `init_args`, every [`VarId`] that is read through [`Op::VarGetF64`] and
//! written exactly once through [`Op::VarSetF64`] (at the top level of the
//! loop body) is promoted into an `F64` iter-arg:
//!
//! * one [`Op::VarGetF64`] per promoted variable is hoisted immediately
//!   before the loop and feeds the new `init_args`,
//! * every top-level [`Op::VarGetF64`] of a promoted variable is replaced by
//!   the current loop-carried SSA value (the iter param, or the value of the
//!   single write once it has been seen while walking the body in order),
//! * the single [`Op::VarSetF64`] is removed and its value becomes the
//!   corresponding yielded value of the loop terminator,
//! * one [`Op::VarSetF64`] per promoted variable is emitted immediately after
//!   the loop to write the final carried value back to memory.
//!
//! Loops are skipped when the body may yield, contains a call
//! ([`Op::CtrlCall`] / [`Op::HostCall`]), contains [`Op::CtrlStop`] or
//! [`Op::CtrlReturn`] (which would bypass the trailing write-back), has
//! non-empty `init_args`, or lacks an empty
//! [`Op::CtrlContinue`] / [`Op::CtrlYieldValues`] terminator. A variable is
//! skipped when it is touched through the generic [`Op::VarGet`] /
//! [`Op::VarSet`] ops or from inside any nested region.

use std::collections::{HashMap, HashSet};

use crate::ir::{
    BlockParam, EffectMask, Module, Op, OpNode, OpResult, Region, TypeMask, ValType, ValueId, VarId,
    region_effects,
};

/// Promote eligible scalar variables of every `CtrlRepeat` loop in `module`.
///
/// Returns the number of promoted variables (one new iter-arg each).
pub fn run_loop_promote(module: &mut Module) -> usize {
    let mut next = max_value_id(module).map(|id| id + 1).unwrap_or(0);
    let mut promoted = 0;
    for target in &mut module.targets {
        for proc_ in &mut target.procedures {
            promoted += promote_in_region(&mut proc_.body, &mut next);
        }
        for script in &mut target.scripts {
            promoted += promote_in_region(&mut script.body, &mut next);
        }
    }
    promoted
}

fn promote_in_region(region: &mut Region, next: &mut ValueId) -> usize {
    let mut promoted = 0;
    let mut i = 0;
    while i < region.ops.len() {
        if let Some(vars) = try_promote_loop_at(region, i, next) {
            // Splice inserted `vars` hoisted gets before the loop and `vars`
            // write-backs after it; the loop itself now sits at `i + vars`.
            let loop_idx = i + vars;
            if let Op::CtrlRepeat { body, .. } = &mut region.ops[loop_idx].op {
                promoted += promote_in_region(body, next);
            }
            promoted += vars;
            i = loop_idx + 1 + vars;
        } else {
            promoted += promote_in_op(&mut region.ops[i].op, next);
            i += 1;
        }
    }
    promoted
}

fn promote_in_op(op: &mut Op, next: &mut ValueId) -> usize {
    match op {
        Op::CtrlIf {
            then_region,
            else_region,
            ..
        } => {
            let mut n = promote_in_region(then_region, next);
            if let Some(else_region) = else_region {
                n += promote_in_region(else_region, next);
            }
            n
        }
        Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
            promote_in_region(body, next)
        }
        Op::CtrlForEach { body, .. } => promote_in_region(body, next),
        Op::CtrlWhile {
            cond_region,
            body_region,
            ..
        } => {
            let mut n = promote_in_region(cond_region, next);
            n += promote_in_region(body_region, next);
            n
        }
        _ => 0,
    }
}

/// Try to promote variables of the `CtrlRepeat` loop at `region.ops[idx]`.
///
/// On success the parent op list is spliced to
/// `[hoisted gets, loop, write-backs]` and the number of promoted variables
/// is returned.
fn try_promote_loop_at(region: &mut Region, idx: usize, next: &mut ValueId) -> Option<usize> {
    let plan = plan_promotion(&region.ops[idx])?;
    let vars = plan.vars.len();

    // Allocate fresh SSA ids: hoisted get, iter param, and loop result per var.
    let mut hoist_ids = Vec::with_capacity(vars);
    let mut param_ids = Vec::with_capacity(vars);
    let mut result_ids = Vec::with_capacity(vars);
    for _ in 0..vars {
        hoist_ids.push(fresh(next));
        param_ids.push(fresh(next));
        result_ids.push(fresh(next));
    }

    // Take ownership of the loop node so the parent list can be spliced.
    let mut node = region.ops.remove(idx);
    if !matches!(
        &node.op,
        Op::CtrlRepeat {
            init_args: _,
            body: _,
            ..
        }
    ) {
        region.ops.insert(idx, node);
        return None;
    }
    // Single match so `init_args` and `body` borrow disjoint fields.
    if let Op::CtrlRepeat {
        init_args: args,
        body,
        ..
    } = &mut node.op
    {
        *args = hoist_ids.clone();

    // Rewrite the body: drop var traffic, thread the carried values.
    let mut carried: HashMap<VarId, ValueId> = plan
        .vars
        .iter()
        .zip(param_ids.iter())
        .map(|(&var, &param)| (var, param))
        .collect();
    let mut sub: HashMap<ValueId, ValueId> = HashMap::new();
    let mut new_ops = Vec::with_capacity(body.ops.len());
    for mut body_node in std::mem::take(&mut body.ops) {
        match &body_node.op {
            Op::VarGetF64(var) if carried.contains_key(var) => {
                let result = body_node.results.first().map(|r| r.id);
                if let Some(id) = result {
                    sub.insert(id, carried[var]);
                }
            }
            Op::VarSetF64 { var, value } if carried.contains_key(var) => {
                let value = sub.get(value).copied().unwrap_or(*value);
                carried.insert(*var, value);
            }
            _ => {
                remap_operands(&mut body_node.op, &sub);
                new_ops.push(body_node);
            }
        }
    }
    // Extend the (previously empty) terminator with the carried values.
    if let Some(last) = new_ops.last_mut() {
        let done = match &mut last.op {
            Op::CtrlContinue(vals) | Op::CtrlYieldValues(vals) => Some(vals),
            _ => None,
        };
        if let Some(vals) = done {
            for &var in &plan.vars {
                let v = carried[&var];
                vals.push(sub.get(&v).copied().unwrap_or(v));
            }
        }
    }
    body.ops = new_ops;
    body.params = plan
        .vars
        .iter()
        .zip(param_ids.iter())
        .zip(plan.masks.iter())
        .map(|((_, &id), &mask)| BlockParam {
            id,
            ty: ValType::F64,
            mask,
        })
        .collect();
    }
    node.results = plan
        .vars
        .iter()
        .zip(result_ids.iter())
        .zip(plan.masks.iter())
        .map(|((_, &id), &mask)| OpResult {
            id,
            ty: ValType::F64,
            mask,
        })
        .collect();
    if let Op::CtrlRepeat { body, .. } = &node.op {
        node.effects = region_effects(body);
    }

    // Hoisted loads before the loop, write-backs after it.
    let mut hoisted: Vec<OpNode> = plan
        .vars
        .iter()
        .zip(hoist_ids.iter())
        .zip(plan.masks.iter())
        .zip(plan.sources.iter())
        .map(|(((&var, &id), &mask), source)| {
            let mut load = OpNode::single(Op::VarGetF64(var), id, ValType::F64, mask);
            load.source = source.clone();
            load
        })
        .collect();
    let mut writebacks: Vec<OpNode> = plan
        .vars
        .iter()
        .zip(result_ids.iter())
        .map(|(&var, &value)| OpNode::void(Op::VarSetF64 { var, value }))
        .collect();

    let mut splice = Vec::with_capacity(hoisted.len() + 1 + writebacks.len());
    splice.append(&mut hoisted);
    splice.push(node);
    splice.append(&mut writebacks);
    region.ops.splice(idx..idx, splice);
    Some(vars)
}

struct PromotionPlan {
    vars: Vec<VarId>,
    masks: Vec<TypeMask>,
    sources: Vec<Option<crate::ir::SourceRef>>,
}

/// Check eligibility and collect the promotable variables of a loop node.
fn plan_promotion(node: &OpNode) -> Option<PromotionPlan> {
    let (body, init_empty, params_empty) = match &node.op {
        Op::CtrlRepeat {
            init_args, body, ..
        } => (body, init_args.is_empty(), body.params.is_empty()),
        _ => return None,
    };
    if !init_empty || !params_empty {
        return None;
    }
    // The terminator must carry zero values today so it can be extended.
    match body.ops.last().map(|n| &n.op) {
        Some(Op::CtrlContinue(vals)) | Some(Op::CtrlYieldValues(vals)) if vals.is_empty() => {}
        _ => return None,
    }
    if body_blocked(body) {
        return None;
    }

    let mut gets: HashMap<VarId, Vec<(ValueId, TypeMask, Option<crate::ir::SourceRef>)>> =
        HashMap::new();
    let mut sets: HashMap<VarId, usize> = HashMap::new();
    let mut generic_access = HashSet::new();
    for body_node in &body.ops {
        match &body_node.op {
            Op::VarGetF64(var) => {
                if let Some(result) = body_node.results.first() {
                    gets.entry(*var)
                        .or_default()
                        .push((result.id, result.mask, body_node.source.clone()));
                }
            }
            Op::VarSetF64 { var, .. } => {
                *sets.entry(*var).or_default() += 1;
            }
            Op::VarGet(var) | Op::VarSet { var, .. } => {
                generic_access.insert(*var);
            }
            _ => {}
        }
    }

    let mut vars = Vec::new();
    let mut masks = Vec::new();
    let mut sources = Vec::new();
    for (var, occurrences) in &gets {
        if sets.get(var).copied().unwrap_or(0) != 1 {
            continue;
        }
        if generic_access.contains(var) {
            continue;
        }
        if body.ops.iter().any(|n| subregion_uses_var(&n.op, *var)) {
            continue;
        }
        vars.push(*var);
        masks.push(occurrences[0].1);
        sources.push(occurrences[0].2.clone());
    }
    if vars.is_empty() {
        return None;
    }
    // Deterministic order regardless of hash iteration.
    let mut order: Vec<usize> = (0..vars.len()).collect();
    order.sort_by_key(|&k| vars[k]);
    Some(PromotionPlan {
        vars: order.iter().map(|&k| vars[k]).collect(),
        masks: order.iter().map(|&k| masks[k]).collect(),
        sources: order.iter().map(|&k| sources[k].clone()).collect(),
    })
}

/// True when the loop body must disqualify promotion: scheduler yields,
/// calls, or escaping control flow that would bypass the trailing write-back.
fn body_blocked(body: &Region) -> bool {
    fn walk(op: &Op) -> bool {
        match op {
            Op::Yield(_)
            | Op::CtrlCall { .. }
            | Op::HostCall { .. }
            | Op::ExtCall { .. }
            | Op::CtrlStop(_)
            | Op::CtrlReturn(_) => true,
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                region_walk(then_region)
                    || else_region.as_ref().is_some_and(region_walk)
            }
            Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => region_walk(body),
            Op::CtrlForEach { body, .. } => region_walk(body),
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => region_walk(cond_region) || region_walk(body_region),
            _ => false,
        }
    }
    fn region_walk(region: &Region) -> bool {
        region.ops.iter().any(|n| {
            n.effects.intersects(EffectMask::MAY_YIELD)
                || matches!(&n.op, Op::ExtCall { .. })
                || matches!(&n.op, Op::Host { .. }
                    if n.effects.intersects(
                        EffectMask::MAY_YIELD | EffectMask::SPAWNS_OR_STOPS
                    ))
                || walk(&n.op)
        })
    }
    region_walk(body)
}

/// True when any nested region of `op` reads or writes `var`.
fn subregion_uses_var(op: &Op, var: VarId) -> bool {
    fn region_uses(region: &Region, var: VarId) -> bool {
        region.ops.iter().any(|n| {
            matches!(
                &n.op,
                Op::VarGet(v) | Op::VarGetF64(v) if *v == var
            ) || matches!(
                &n.op,
                Op::VarSet { var: v, .. } | Op::VarSetF64 { var: v, .. } if *v == var
            ) || subregion_uses_var(&n.op, var)
        })
    }
    match op {
        Op::CtrlIf {
            then_region,
            else_region,
            ..
        } => {
            region_uses(then_region, var)
                || else_region.as_ref().is_some_and(|r| region_uses(r, var))
        }
        Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => region_uses(body, var),
        Op::CtrlForEach { body, .. } => region_uses(body, var),
        Op::CtrlWhile {
            cond_region,
            body_region,
            ..
        } => region_uses(cond_region, var) || region_uses(body_region, var),
        _ => false,
    }
}

fn fresh(next: &mut ValueId) -> ValueId {
    let id = *next;
    *next = next.wrapping_add(1);
    id
}

fn max_value_id(module: &Module) -> Option<ValueId> {
    fn walk_region(region: &Region, max: &mut Option<ValueId>) {
        for param in &region.params {
            *max = Some(max.map_or(param.id, |m| m.max(param.id)));
        }
        for node in &region.ops {
            for result in &node.results {
                *max = Some(max.map_or(result.id, |m| m.max(result.id)));
            }
            walk_op(&node.op, max);
        }
    }
    fn walk_op(op: &Op, max: &mut Option<ValueId>) {
        match op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                walk_region(then_region, max);
                if let Some(else_region) = else_region {
                    walk_region(else_region, max);
                }
            }
            Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
                walk_region(body, max);
            }
            Op::CtrlForEach { body, .. } => walk_region(body, max),
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                walk_region(cond_region, max);
                walk_region(body_region, max);
            }
            _ => {}
        }
    }

    let mut max = None;
    for target in &module.targets {
        for proc_ in &target.procedures {
            walk_region(&proc_.body, &mut max);
        }
        for script in &target.scripts {
            walk_region(&script.body, &mut max);
        }
    }
    max
}

/// Rewrite every SSA operand of `op` through `sub` (unmapped ids pass through).
fn remap_operands(op: &mut Op, sub: &HashMap<ValueId, ValueId>) {
    if sub.is_empty() {
        return;
    }
    let map = |v: &mut ValueId| {
        if let Some(&replacement) = sub.get(v) {
            *v = replacement;
        }
    };
    let map_many = |vals: &mut Vec<ValueId>| {
        for v in vals.iter_mut() {
            if let Some(&replacement) = sub.get(v) {
                *v = replacement;
            }
        }
    };
    match op {
        Op::ConstF64(_)
        | Op::ConstI64(_)
        | Op::ConstBool(_)
        | Op::ConstStr(_)
        | Op::VarGet(_)
        | Op::VarGetF64(_)
        | Op::ListDeleteAll { .. }
        | Op::ListContents(_)
        | Op::ListLen(_)
        | Op::CtrlStop(_)
        | Op::Yield(_) => {}
        Op::CastToNum(v)
        | Op::CastToNumOrNan(v)
        | Op::CastToBool(v)
        | Op::CastToStr(v)
        | Op::CastBox(v)
        | Op::ScStrLen(v)
        | Op::F64Neg(v)
        | Op::F64Abs(v)
        | Op::F64Floor(v)
        | Op::F64Ceil(v)
        | Op::F64Round(v)
        | Op::F64Sqrt(v)
        | Op::F64Sin(v)
        | Op::F64Cos(v)
        | Op::F64Tan(v)
        | Op::F64Asin(v)
        | Op::F64Acos(v)
        | Op::F64Atan(v)
        | Op::F64Ln(v)
        | Op::F64Log10(v)
        | Op::F64Exp(v)
        | Op::F64Pow10(v)
        | Op::I64ToF64(v)
        | Op::F64ToI64(v)
        | Op::BoolNot(v)
        | Op::ListGet { index: v, .. }
        | Op::ListGetF64 { index: v, .. }
        | Op::ListDelete { index: v, .. }
        | Op::ListIndexOf { item: v, .. }
        | Op::ListContains { item: v, .. }
        | Op::CtrlReturn(Some(v)) => map(v),
        Op::CtrlReturn(None) => {}
        Op::ScAdd(a, b)
        | Op::ScSub(a, b)
        | Op::ScMul(a, b)
        | Op::ScDiv(a, b)
        | Op::ScMod(a, b)
        | Op::ScEq(a, b)
        | Op::ScLt(a, b)
        | Op::ScGt(a, b)
        | Op::ScJoin(a, b)
        | Op::ScLetterOf(a, b)
        | Op::ScStrContains(a, b)
        | Op::ScRandom(a, b)
        | Op::F64Add(a, b)
        | Op::F64Sub(a, b)
        | Op::F64Mul(a, b)
        | Op::F64Div(a, b)
        | Op::F64Mod(a, b)
        | Op::F64Eq(a, b)
        | Op::F64Lt(a, b)
        | Op::F64Gt(a, b)
        | Op::I64Add(a, b)
        | Op::I64Sub(a, b)
        | Op::I64Mul(a, b)
        | Op::I64Eq(a, b)
        | Op::I64Lt(a, b)
        | Op::I64Gt(a, b)
        | Op::BoolAnd(a, b)
        | Op::BoolOr(a, b)
        | Op::ListReplace { index: a, value: b, .. }
        | Op::ListReplaceF64 { index: a, value: b, .. } => {
            map(a);
            map(b);
        }
        Op::VarSet { value, .. } | Op::VarSetF64 { value, .. } => map(value),
        Op::ListPush { value, .. } => map(value),
        Op::ListInsert { index: a, value: b, .. } => {
            map(a);
            map(b);
        }
        Op::Host { args, .. } | Op::ExtCall { args, .. } => map_many(args),
        Op::ListZip { len, .. } => map(len),
        Op::ListMapScalar { scalar, len, .. } => {
            map(scalar);
            map(len);
        }
        Op::CtrlIf { cond, .. } => map(cond),
        Op::CtrlRepeat {
            count, init_args, ..
        } => {
            map(count);
            map_many(init_args);
        }
        Op::CtrlForEach {
            count, init_args, ..
        } => {
            map(count);
            map_many(init_args);
        }
        Op::CtrlWhile { init_args, .. } | Op::CtrlForever { init_args, .. } => {
            map_many(init_args);
        }
        Op::CtrlYieldValues(vals) | Op::CtrlContinue(vals) => map_many(vals),
        Op::CtrlCall { args, .. } | Op::HostCall { args, .. } => map_many(args),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::ir::{
        HatKind, Script, Target, TargetKind, VarDecl, VarFacts, VariableScope, YieldKind,
    };
    use crate::ir::verify_module;

    fn var_module(body: Region, may_yield: bool) -> Module {
        let mut module = Module::empty("loop_promote_test");
        module.targets.push(Target {
            id: 0,
            kind: TargetKind::Stage,
            name: "Stage".to_string(),
            variables: vec![VarDecl {
                id: 0,
                scratch_id: "v".to_string(),
                name: "v".to_string(),
                scope: VariableScope::Global,
                initial_number: 0.0,
                facts: VarFacts::default(),
            }],
            lists: Vec::new(),
            procedures: Vec::new(),
            scripts: vec![Script {
                id: 0,
                hat: HatKind::GreenFlag,
                restart_existing: true,
                edge_activated: false,
                single_spawn: true,
                warp: true,
                may_yield,
                body,
                source: None,
            }],
        });
        module
    }

    fn repeat_body(extra: Vec<OpNode>) -> Region {
        let mut ops = vec![
            OpNode::single(Op::VarGetF64(0), 1, ValType::F64, TypeMask::NUMBER_REAL),
            OpNode::single(Op::ConstF64(1.0), 2, ValType::F64, TypeMask::NUMBER_POS_INT),
            OpNode::single(Op::F64Add(1, 2), 3, ValType::F64, TypeMask::NUMBER_REAL),
            OpNode::void(Op::VarSetF64 { var: 0, value: 3 }),
        ];
        ops.extend(extra);
        ops.push(OpNode::void(Op::CtrlContinue(Vec::new())));
        Region {
            params: Vec::new(),
            ops,
        }
    }

    fn repeat_script(extra: Vec<OpNode>, may_yield: bool) -> Module {
        var_module(
            Region {
                params: Vec::new(),
                ops: vec![
                    OpNode::single(
                        Op::ConstF64(10.0),
                        0,
                        ValType::F64,
                        TypeMask::NUMBER_POS_INT,
                    ),
                    OpNode::new(
                        Op::CtrlRepeat {
                            count: 0,
                            init_args: Vec::new(),
                            body: repeat_body(extra),
                        },
                        Vec::new(),
                    ),
                ],
            },
            may_yield,
        )
    }

    #[test]
    fn promotes_scalar_var_to_iter_arg() {
        let mut module = repeat_script(Vec::new(), false);
        verify_module(&module).expect("fixture verifies");

        assert_eq!(run_loop_promote(&mut module), 1);

        let body = &module.targets[0].scripts[0].body;
        assert_eq!(body.ops.len(), 4);
        assert!(matches!(body.ops[1].op, Op::VarGetF64(0)));
        let (init_args, params, results) = match &body.ops[2].op {
            Op::CtrlRepeat {
                init_args, body, ..
            } => (
                init_args.clone(),
                body.params.clone(),
                body.ops.last().map(|n| n.op.clone()),
            ),
            other => panic!("expected CtrlRepeat, got {other:?}"),
        };
        assert_eq!(init_args.len(), 1);
        assert_eq!(params.len(), 1);
        assert_eq!(params[0].ty, ValType::F64);
        assert!(matches!(
            results,
            Some(Op::CtrlContinue(ref vals)) if vals.len() == 1
        ));
        assert!(matches!(
            &body.ops[3].op,
            Op::VarSetF64 { var: 0, .. }
        ));
        verify_module(&module).expect("promoted module verifies");
    }

    #[test]
    fn skips_yielding_loop() {
        let mut module = repeat_script(
            vec![OpNode::void(Op::Yield(YieldKind::Loop))],
            true,
        );
        verify_module(&module).expect("fixture verifies");

        assert_eq!(run_loop_promote(&mut module), 0);
        match &module.targets[0].scripts[0].body.ops[1].op {
            Op::CtrlRepeat { init_args, .. } => assert!(init_args.is_empty()),
            other => panic!("expected CtrlRepeat, got {other:?}"),
        }
        verify_module(&module).expect("module still verifies");
    }

    #[test]
    fn skips_loop_with_call() {
        let mut module = repeat_script(
            vec![OpNode::void(Op::CtrlCall {
                proc_id: 0,
                args: Vec::new(),
            })],
            false,
        );
        verify_module(&module).expect("fixture verifies");

        assert_eq!(run_loop_promote(&mut module), 0);
        verify_module(&module).expect("module still verifies");
    }

    #[test]
    fn promoted_module_verifies() {
        let mut module = repeat_script(Vec::new(), false);
        run_loop_promote(&mut module);
        verify_module(&module).expect("promoted module verifies");
    }
}
