use std::collections::HashMap;

use crate::ir::{EffectMask, Module, Op, Region, ValueId};

fn is_region_op(op: &Op) -> bool {
    matches!(
        op,
        Op::CtrlIf { .. }
            | Op::CtrlRepeat { .. }
            | Op::CtrlForEach { .. }
            | Op::CtrlWhile { .. }
            | Op::CtrlForever { .. }
    )
}

fn is_terminator(op: &Op) -> bool {
    matches!(
        op,
        Op::CtrlYieldValues(_)
            | Op::CtrlContinue(_)
            | Op::CtrlReturn(_)
            | Op::CtrlStop(_)
    )
}

fn resolve(mut id: ValueId, aliases: &HashMap<ValueId, ValueId>) -> ValueId {
    while let Some(next) = aliases.get(&id) {
        if *next == id {
            break;
        }
        id = *next;
    }
    id
}

fn remap_id(id: &mut ValueId, aliases: &HashMap<ValueId, ValueId>) {
    *id = resolve(*id, aliases);
}

fn remap_ids(ids: &mut [ValueId], aliases: &HashMap<ValueId, ValueId>) {
    for id in ids.iter_mut() {
        remap_id(id, aliases);
    }
}

fn remap_op(op: &mut Op, aliases: &HashMap<ValueId, ValueId>) {
    match op {
        Op::ConstF64(_)
        | Op::ConstI64(_)
        | Op::ConstBool(_)
        | Op::ConstStr(_)
        | Op::VarGet(_)
        | Op::VarGetF64(_)
        | Op::ListLen(_)
        | Op::ListContents(_)
        | Op::ListDeleteAll { .. }
        | Op::CtrlStop(_) => {}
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
        | Op::ListGetF64 { index: v, .. }
        | Op::I64ToF64(v)
        | Op::F64ToI64(v)
        | Op::BoolNot(v)
        | Op::CtrlReturn(Some(v)) => remap_id(v, aliases),
        Op::CtrlReturn(None) | Op::Yield(_) => {}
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
        | Op::BoolOr(a, b) => {
            remap_id(a, aliases);
            remap_id(b, aliases);
        }
        Op::VarSet { var: _, value } | Op::VarSetF64 { var: _, value } => {
            remap_id(value, aliases)
        }
        Op::ListGet { index, .. } | Op::ListDelete { index, .. } => remap_id(index, aliases),
        Op::ListIndexOf { item, .. } | Op::ListContains { item, .. } => {
            remap_id(item, aliases)
        }
        Op::ListReplace { index, value, .. } | Op::ListReplaceF64 { index, value, .. } => {
            remap_id(index, aliases);
            remap_id(value, aliases);
        }
        Op::ListInsert { index, value, .. } => {
            remap_id(index, aliases);
            remap_id(value, aliases);
        }
        Op::ListPush { value, .. } => remap_id(value, aliases),
        Op::Host { args, .. } | Op::ExtCall { args, .. } => remap_ids(args, aliases),
        Op::ListZip { len, .. } => remap_id(len, aliases),
        Op::ListMapScalar { len, scalar, .. } => {
            remap_id(len, aliases);
            remap_id(scalar, aliases);
        }
        Op::CtrlIf { cond, .. } => remap_id(cond, aliases),
        Op::CtrlRepeat {
            count, init_args, ..
        }
        | Op::CtrlForEach {
            count, init_args, ..
        } => {
            remap_id(count, aliases);
            remap_ids(init_args, aliases);
        }
        Op::CtrlWhile { init_args, .. } | Op::CtrlForever { init_args, .. } => {
            remap_ids(init_args, aliases);
        }
        Op::CtrlYieldValues(vs) | Op::CtrlContinue(vs) => remap_ids(vs, aliases),
        Op::CtrlCall { args, .. } => remap_ids(args, aliases),
        Op::HostCall { args, .. } => remap_ids(args, aliases),
    }
}

fn child_regions(op: &mut Op) -> Vec<*mut Region> {
    match op {
        Op::CtrlIf {
            then_region,
            else_region,
            ..
        } => {
            let mut v = vec![then_region as *mut Region];
            if let Some(er) = else_region {
                v.push(er as *mut Region);
            }
            v
        }
        Op::CtrlRepeat { body, .. }
        | Op::CtrlForEach { body, .. }
        | Op::CtrlForever { body, .. } => vec![body as *mut Region],
        Op::CtrlWhile {
            cond_region,
            body_region,
            ..
        } => vec![
            cond_region as *mut Region,
            body_region as *mut Region,
        ],
        _ => Vec::new(),
    }
}

fn cse_region(region: &mut Region, inherited: &HashMap<ValueId, ValueId>, count: &mut usize) {
    let mut active: HashMap<ValueId, ValueId> = inherited.clone();
    let mut seen: HashMap<String, ValueId> = HashMap::new();
    let mut remove: Vec<bool> = vec![false; region.ops.len()];

    for (idx, node) in region.ops.iter_mut().enumerate() {
        remap_op(&mut node.op, &active);
        let pure = node.effects == EffectMask::PURE;
        if pure && node.results.len() == 1 && !is_region_op(&node.op) && !is_terminator(&node.op)
        {
            let key = format!("{:?}", node.op);
            if let Some(canonical) = seen.get(&key).copied() {
                active.insert(node.results[0].id, canonical);
                remove[idx] = true;
                *count += 1;
                continue;
            }
            seen.insert(key, node.results[0].id);
        }
    }

    let mut kept: Vec<_> = Vec::with_capacity(region.ops.len());
    for (idx, node) in region.ops.drain(..).enumerate() {
        if !remove[idx] {
            kept.push(node);
        }
    }
    region.ops = kept;
    for node in region.ops.iter_mut() {
        remap_op(&mut node.op, &active);
    }

    for node in region.ops.iter_mut() {
        let children = child_regions(&mut node.op);
        for ptr in children {
            // SAFETY: pointer derives from `node` which is borrowed mutably and
            // not moved during this loop; each region is visited once.
            unsafe {
                cse_region(&mut *ptr, &active, count);
            }
        }
    }
}

/// Eliminate duplicate pure single-result ops within each `Region`.
///
/// Duplicates are detected per region in order; later duplicates are removed
/// and all uses (including in nested regions) are remapped to the first
/// definition. Region-carrying ops and terminators are never eliminated but
/// their operands and bodies are still rewritten. Returns the number of
/// removed ops.
pub fn run_cse(module: &mut Module) -> usize {
    let mut count = 0;
    let empty: HashMap<ValueId, ValueId> = HashMap::new();
    for target in &mut module.targets {
        for proc in &mut target.procedures {
            cse_region(&mut proc.body, &empty, &mut count);
        }
        for script in &mut target.scripts {
            cse_region(&mut script.body, &empty, &mut count);
        }
    }
    count
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::ir::{
        HatKind, OpNode, Script, Target, TargetKind, TypeMask, ValType,
    };
    use crate::ir::verify_module;

    fn test_module(body: Region) -> Module {
        let mut m = Module::empty("cse_test");
        m.targets.push(Target {
            id: 0,
            kind: TargetKind::Stage,
            name: "Stage".to_string(),
            variables: Vec::new(),
            lists: Vec::new(),
            procedures: Vec::new(),
            scripts: vec![Script {
                id: 0,
                hat: HatKind::GreenFlag,
                restart_existing: false,
                edge_activated: false,
                single_spawn: false,
                warp: false,
                may_yield: false,
                body,
                source: None,
            }],
        });
        m
    }

    #[test]
    fn removes_duplicate_pure_ops() {
        let body = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ConstF64(1.0), 0, ValType::F64, TypeMask::NUMBER_POS_INT),
                OpNode::single(Op::ConstF64(1.0), 1, ValType::F64, TypeMask::NUMBER_POS_INT),
                OpNode::single(Op::F64Add(0, 0), 2, ValType::F64, TypeMask::NUMBER_OR_NAN),
                OpNode::single(Op::F64Add(1, 1), 3, ValType::F64, TypeMask::NUMBER_OR_NAN),
            ],
        };
        let mut m = test_module(body);
        let n = run_cse(&mut m);
        assert_eq!(n, 2, "two duplicates should be removed");
        assert_eq!(m.targets[0].scripts[0].body.ops.len(), 2);
        verify_module(&m).expect("verifies");
    }

    #[test]
    fn preserves_impure_ops() {
        let body = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ConstF64(1.0), 0, ValType::F64, TypeMask::NUMBER_POS_INT),
                OpNode::single(Op::VarGet(0), 1, ValType::Any, TypeMask::ANY),
                OpNode::single(Op::VarGet(0), 2, ValType::Any, TypeMask::ANY),
            ],
        };
        let mut m = test_module(body);
        m.targets[0].variables.push(crate::ir::VarDecl {
            id: 0,
            scratch_id: "v".to_string(),
            name: "v".to_string(),
            scope: crate::ir::VariableScope::Global,
            initial_number: 0.0,
            facts: Default::default(),
        });
        // VarGet reads vars: not PURE, force effects to match constructor.
        for node in m.targets[0].scripts[0].body.ops.iter_mut() {
            node.effects = node.op.default_effects();
        }
        let n = run_cse(&mut m);
        assert_eq!(n, 0, "impure reads must be preserved");
        assert_eq!(m.targets[0].scripts[0].body.ops.len(), 3);
        verify_module(&m).expect("verifies");
    }

    #[test]
    fn remaps_uses_in_nested_regions() {
        let body = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ConstBool(true), 0, ValType::Bool, TypeMask::BOOLEAN),
                OpNode::single(Op::ConstBool(true), 1, ValType::Bool, TypeMask::BOOLEAN),
                OpNode::new(
                    Op::CtrlIf {
                        cond: 1,
                        then_region: Region {
                            params: Vec::new(),
                            ops: vec![OpNode::single(
                                Op::BoolAnd(1, 1),
                                10,
                                ValType::Bool,
                                TypeMask::BOOLEAN,
                            )],
                        },
                        else_region: None,
                    },
                    Vec::new(),
                ),
            ],
        };
        let mut m = test_module(body);
        // Fix the if-node effects to region effects (pure branch).
        for node in m.targets[0].scripts[0].body.ops.iter_mut() {
            node.effects = node.op.default_effects();
        }
        let n = run_cse(&mut m);
        assert_eq!(n, 1);
        let ops = &m.targets[0].scripts[0].body.ops;
        assert_eq!(ops.len(), 2);
        match &ops[1].op {
            Op::CtrlIf { cond, then_region, .. } => {
                assert_eq!(*cond, 0);
                match &then_region.ops[0].op {
                    Op::BoolAnd(a, b) => {
                        assert_eq!((*a, *b), (0, 0));
                    }
                    _ => panic!("expected bool.and"),
                }
            }
            _ => panic!("expected if"),
        }
        verify_module(&m).expect("verifies");
    }
}
