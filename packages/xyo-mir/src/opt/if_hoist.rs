//! Hoist identical leading pure ops out of `CtrlIf` branches.
//!
//! For a [`Op::CtrlIf`] with both `then_region` and `else_region`, the
//! leading ops of the two branches are compared head by head. A pair is
//! hoisted immediately before the `CtrlIf` when both ops:
//!
//! * produce exactly one result of the same [`ValType`],
//! * carry an [`EffectMask::PURE`] effect mask,
//! * hold structurally identical [`Op`]s (hence identical operands), and
//! * only use values defined outside either branch.
//!
//! The hoisted op gets a fresh result id and every use of the two removed
//! result ids is remapped to it inside the corresponding branch. Hoisting
//! repeats while the new heads still match, so chains of identical leading
//! ops (including ops that consume previously hoisted values) all move out.

use std::collections::{HashMap, HashSet};

use crate::ir::{Module, Op, OpNode, Region, ValType, ValueId};

/// Hoist identical leading pure ops out of every two-sided `CtrlIf`.
///
/// Returns the number of hoisted ops.
pub fn run_if_hoist(module: &mut Module) -> usize {
    let mut next = max_value_id(module).map(|id| id + 1).unwrap_or(0);
    let mut hoisted = 0;
    for target in &mut module.targets {
        for proc_ in &mut target.procedures {
            hoisted += hoist_in_region(&mut proc_.body, &mut next);
        }
        for script in &mut target.scripts {
            hoisted += hoist_in_region(&mut script.body, &mut next);
        }
    }
    hoisted
}

fn hoist_in_region(region: &mut Region, next: &mut ValueId) -> usize {
    let mut hoisted = 0;
    let mut i = 0;
    while i < region.ops.len() {
        let is_two_sided_if = matches!(
            &region.ops[i].op,
            Op::CtrlIf {
                else_region: Some(_),
                ..
            }
        );
        if is_two_sided_if {
            // Hoist one op at a time so later heads can match once earlier
            // results have been unified under the hoisted id.
            while hoist_one_at(region, i, next) {
                hoisted += 1;
            }
            // `hoist_one_at` inserts hoisted ops before index `i`, so the
            // `CtrlIf` now sits at `i + hoisted_since_entry`; recompute it.
            let mut if_idx = i;
            while !matches!(&region.ops[if_idx].op, Op::CtrlIf { .. }) {
                if_idx += 1;
            }
            if let Op::CtrlIf {
                then_region,
                else_region,
                ..
            } = &mut region.ops[if_idx].op
            {
                hoisted += hoist_in_region(then_region, next);
                if let Some(else_region) = else_region {
                    hoisted += hoist_in_region(else_region, next);
                }
            }
            i = if_idx + 1;
        } else {
            hoisted += hoist_in_op(&mut region.ops[i].op, next);
            i += 1;
        }
    }
    hoisted
}

fn hoist_in_op(op: &mut Op, next: &mut ValueId) -> usize {
    match op {
        Op::CtrlIf {
            then_region,
            else_region,
            ..
        } => {
            let mut n = hoist_in_region(then_region, next);
            if let Some(else_region) = else_region {
                n += hoist_in_region(else_region, next);
            }
            n
        }
        Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
            hoist_in_region(body, next)
        }
        Op::CtrlForEach { body, .. } => hoist_in_region(body, next),
        Op::CtrlWhile {
            cond_region,
            body_region,
            ..
        } => {
            let mut n = hoist_in_region(cond_region, next);
            n += hoist_in_region(body_region, next);
            n
        }
        _ => 0,
    }
}

/// Hoist the single leading op pair of the `CtrlIf` at `region.ops[idx]`
/// when it qualifies. Returns whether anything was hoisted.
fn hoist_one_at(region: &mut Region, idx: usize, next: &mut ValueId) -> bool {
    // Phase 1 (immutable): check the heads and snapshot what to hoist.
    struct HoistOne {
        op: Op,
        ty: ValType,
        then_result: ValueId,
        else_result: ValueId,
        source: Option<crate::ir::SourceRef>,
    }
    let one = {
        let (then_region, else_region) = match &region.ops[idx].op {
            Op::CtrlIf {
                then_region,
                else_region: Some(else_region),
                ..
            } => (then_region, else_region),
            _ => return false,
        };
        let then_head = then_region.ops.first();
        let else_head = else_region.ops.first();
        let (then_head, else_head) = match (then_head, else_head) {
            (Some(a), Some(b)) => (a, b),
            _ => return false,
        };
        if then_head.results.len() != 1 || else_head.results.len() != 1 {
            return false;
        }
        if !then_head.effects.is_pure() || !else_head.effects.is_pure() {
            return false;
        }
        if then_head.op != else_head.op {
            return false;
        }
        if then_head.results[0].ty != else_head.results[0].ty {
            return false;
        }
        // Operands must come from outside either branch to stay dominant
        // after moving before the `CtrlIf`.
        let mut local_defs = HashSet::new();
        collect_defs(then_region, &mut local_defs);
        collect_defs(else_region, &mut local_defs);
        if operand_ids(&then_head.op)
            .iter()
            .any(|id| local_defs.contains(id))
        {
            return false;
        }
        HoistOne {
            op: then_head.op.clone(),
            ty: then_head.results[0].ty,
            then_result: then_head.results[0].id,
            else_result: else_head.results[0].id,
            source: then_head.source.clone(),
        }
    };

    // Phase 2 (mutable): drop the heads, remap the branches, insert before.
    let fresh_id = fresh(next);
    let mut node = region.ops.remove(idx);
    if let Op::CtrlIf {
        then_region,
        else_region: Some(else_region),
        ..
    } = &mut node.op
    {
        then_region.ops.remove(0);
        else_region.ops.remove(0);
        let mut map = HashMap::new();
        map.insert(one.then_result, fresh_id);
        remap_region(then_region, &map);
        let mut map = HashMap::new();
        map.insert(one.else_result, fresh_id);
        remap_region(else_region, &map);
    } else {
        region.ops.insert(idx, node);
        return false;
    }
    let mut hoisted = OpNode::new(
        one.op,
        vec![crate::ir::OpResult {
            id: fresh_id,
            ty: one.ty,
            mask: crate::ir::TypeMask::from_val_type(one.ty),
        }],
    );
    hoisted.source = one.source;
    debug_assert!(hoisted.effects.is_pure());
    region.ops.insert(idx, hoisted);
    region.ops.insert(idx + 1, node);
    true
}

fn collect_defs(region: &Region, defs: &mut HashSet<ValueId>) {
    for param in &region.params {
        defs.insert(param.id);
    }
    for node in &region.ops {
        for result in &node.results {
            defs.insert(result.id);
        }
        match &node.op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                collect_defs(then_region, defs);
                if let Some(else_region) = else_region {
                    collect_defs(else_region, defs);
                }
            }
            Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
                collect_defs(body, defs);
            }
            Op::CtrlForEach { body, .. } => collect_defs(body, defs),
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                collect_defs(cond_region, defs);
                collect_defs(body_region, defs);
            }
            _ => {}
        }
    }
}

fn remap_region(region: &mut Region, map: &HashMap<ValueId, ValueId>) {
    for node in &mut region.ops {
        remap_operands(&mut node.op, map);
        match &mut node.op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                remap_region(then_region, map);
                if let Some(else_region) = else_region {
                    remap_region(else_region, map);
                }
            }
            Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
                remap_region(body, map);
            }
            Op::CtrlForEach { body, .. } => remap_region(body, map),
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                remap_region(cond_region, map);
                remap_region(body_region, map);
            }
            _ => {}
        }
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

/// Rewrite every SSA operand of `op` through `map` (unmapped ids pass through).
fn remap_operands(op: &mut Op, map: &HashMap<ValueId, ValueId>) {
    if map.is_empty() {
        return;
    }
    let rename = |v: &mut ValueId| {
        if let Some(&replacement) = map.get(v) {
            *v = replacement;
        }
    };
    let rename_many = |vals: &mut Vec<ValueId>| {
        for v in vals.iter_mut() {
            if let Some(&replacement) = map.get(v) {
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
        | Op::CtrlReturn(Some(v)) => rename(v),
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
            rename(a);
            rename(b);
        }
        Op::VarSet { value, .. } | Op::VarSetF64 { value, .. } => rename(value),
        Op::ListPush { value, .. } => rename(value),
        Op::ListInsert { index: a, value: b, .. } => {
            rename(a);
            rename(b);
        }
        Op::Host { args, .. } | Op::ExtCall { args, .. } => rename_many(args),
        Op::ListZip { len, .. } => rename(len),
        Op::ListMapScalar { scalar, len, .. } => {
            rename(scalar);
            rename(len);
        }
        Op::CtrlIf { cond, .. } => rename(cond),
        Op::CtrlRepeat {
            count, init_args, ..
        } => {
            rename(count);
            rename_many(init_args);
        }
        Op::CtrlForEach {
            count, init_args, ..
        } => {
            rename(count);
            rename_many(init_args);
        }
        Op::CtrlWhile { init_args, .. } | Op::CtrlForever { init_args, .. } => {
            rename_many(init_args);
        }
        Op::CtrlYieldValues(vals) | Op::CtrlContinue(vals) => rename_many(vals),
        Op::CtrlCall { args, .. } | Op::HostCall { args, .. } => rename_many(args),
    }
}

/// Collect the SSA operand ids used by `op` (destinations excluded).
fn operand_ids(op: &Op) -> Vec<ValueId> {
    let mut ids = Vec::new();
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
        | Op::Yield(_)
        | Op::CtrlReturn(None) => {}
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
        | Op::CtrlReturn(Some(v))
        | Op::VarSet { value: v, .. }
        | Op::VarSetF64 { value: v, .. }
        | Op::ListPush { value: v, .. }
        | Op::ListZip { len: v, .. }
        | Op::CtrlIf { cond: v, .. } => ids.push(*v),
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
        | Op::ListReplaceF64 { index: a, value: b, .. }
        | Op::ListInsert { index: a, value: b, .. }
        | Op::ListMapScalar {
            scalar: a, len: b, ..
        } => {
            ids.push(*a);
            ids.push(*b);
        }
        Op::CtrlRepeat {
            count, init_args, ..
        }
        | Op::CtrlForEach {
            count, init_args, ..
        } => {
            ids.push(*count);
            ids.extend(init_args.iter().copied());
        }
        Op::CtrlWhile { init_args, .. } | Op::CtrlForever { init_args, .. } => {
            ids.extend(init_args.iter().copied());
        }
        Op::CtrlYieldValues(vals) | Op::CtrlContinue(vals) => {
            ids.extend(vals.iter().copied())
        }
        Op::CtrlCall { args, .. }
        | Op::HostCall { args, .. }
        | Op::Host { args, .. }
        | Op::ExtCall { args, .. } => {
            ids.extend(args.iter().copied())
        }
    }
    ids
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::ir::{
        HatKind, Script, Target, TargetKind, TypeMask, ValType, VarDecl, VariableScope,
    };
    use crate::ir::{OpNode, verify_module};

    fn if_module(else_first: Op) -> Module {
        // %0, %1: F64 consts; %2: bool cond;
        // then: %3 = F64Add(0,1); VarSetF64(0, 3)
        // else: %4 = <else_first>; VarSetF64(0, 4)
        let mut module = Module::empty("if_hoist_test");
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
                facts: crate::ir::VarFacts::default(),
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
                may_yield: false,
                body: Region {
                    params: Vec::new(),
                    ops: vec![
                        OpNode::single(
                            Op::ConstF64(2.0),
                            0,
                            ValType::F64,
                            TypeMask::NUMBER_POS_INT,
                        ),
                        OpNode::single(
                            Op::ConstF64(3.0),
                            1,
                            ValType::F64,
                            TypeMask::NUMBER_POS_INT,
                        ),
                        OpNode::single(
                            Op::ConstBool(true),
                            2,
                            ValType::Bool,
                            TypeMask::BOOLEAN,
                        ),
                        OpNode::new(
                            Op::CtrlIf {
                                cond: 2,
                                then_region: Region {
                                    params: Vec::new(),
                                    ops: vec![
                                        OpNode::single(
                                            Op::F64Add(0, 1),
                                            3,
                                            ValType::F64,
                                            TypeMask::NUMBER_REAL,
                                        ),
                                        OpNode::void(Op::VarSetF64 { var: 0, value: 3 }),
                                    ],
                                },
                                else_region: Some(Region {
                                    params: Vec::new(),
                                    ops: vec![
                                        OpNode::single(
                                            else_first,
                                            4,
                                            ValType::F64,
                                            TypeMask::NUMBER_REAL,
                                        ),
                                        OpNode::void(Op::VarSetF64 { var: 0, value: 4 }),
                                    ],
                                }),
                            },
                            Vec::new(),
                        ),
                    ],
                },
                source: None,
            }],
        });
        module
    }

    fn if_node(module: &Module) -> &OpNode {
        module.targets[0].scripts[0]
            .body
            .ops
            .iter()
            .find(|n| matches!(n.op, Op::CtrlIf { .. }))
            .expect("CtrlIf present")
    }

    #[test]
    fn hoists_identical_leading_pure_op() {
        let mut module = if_module(Op::F64Add(0, 1));
        verify_module(&module).expect("fixture verifies");

        assert_eq!(run_if_hoist(&mut module), 1);

        let body = &module.targets[0].scripts[0].body;
        let if_pos = body
            .ops
            .iter()
            .position(|n| matches!(n.op, Op::CtrlIf { .. }))
            .expect("CtrlIf present");
        assert!(matches!(body.ops[if_pos - 1].op, Op::F64Add(0, 1)));
        let hoisted_id = body.ops[if_pos - 1].results[0].id;
        match if_node(&module).op.clone() {
            Op::CtrlIf {
                then_region,
                else_region: Some(else_region),
                ..
            } => {
                assert_eq!(then_region.ops.len(), 1);
                assert_eq!(else_region.ops.len(), 1);
                assert!(matches!(
                    &then_region.ops[0].op,
                    Op::VarSetF64 { value, .. } if *value == hoisted_id
                ));
                assert!(matches!(
                    &else_region.ops[0].op,
                    Op::VarSetF64 { value, .. } if *value == hoisted_id
                ));
            }
            other => panic!("expected CtrlIf, got {other:?}"),
        }
        verify_module(&module).expect("hoisted module verifies");
    }

    #[test]
    fn skips_mismatched_heads() {
        let mut module = if_module(Op::F64Sub(0, 1));
        verify_module(&module).expect("fixture verifies");

        assert_eq!(run_if_hoist(&mut module), 0);
        match if_node(&module).op.clone() {
            Op::CtrlIf {
                then_region,
                else_region: Some(else_region),
                ..
            } => {
                assert!(matches!(then_region.ops[0].op, Op::F64Add(0, 1)));
                assert!(matches!(else_region.ops[0].op, Op::F64Sub(0, 1)));
            }
            other => panic!("expected CtrlIf, got {other:?}"),
        }
        verify_module(&module).expect("module still verifies");
    }

    #[test]
    fn hoisted_module_verifies() {
        let mut module = if_module(Op::F64Add(0, 1));
        run_if_hoist(&mut module);
        verify_module(&module).expect("hoisted module verifies");
    }
}
