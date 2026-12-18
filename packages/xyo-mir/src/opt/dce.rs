//! Dead-code elimination for XYO IR.
//!
//! Removes `EffectMask::PURE` ops whose results are never used (recursively
//! across nested regions, iterated to a fixed point) and drops ops that are
//! unreachable after `CtrlReturn` / `CtrlStop` within a region.

use std::collections::HashSet;

use crate::ir::model::{Module, Op, Region, ValueId};

/// Eliminate dead code throughout `module`. Returns the number of removed ops.
pub fn run_dce(module: &mut Module) -> usize {
    let mut total = 0;
    loop {
        let mut changed = 0;
        for target in &mut module.targets {
            for proc in &mut target.procedures {
                changed += dce_region(&mut proc.body);
            }
            for script in &mut target.scripts {
                changed += dce_region(&mut script.body);
            }
        }
        total += changed;
        if changed == 0 {
            break;
        }
    }
    total
}

fn dce_region(region: &mut Region) -> usize {
    let mut removed = 0;

    // 1. Recurse into nested regions first, then refresh the derived
    // effects of control ops so newly-pure wrappers can be eliminated.
    for node in &mut region.ops {
        removed += dce_child_regions(&mut node.op);
        match &node.op {
            Op::CtrlIf { .. }
            | Op::CtrlRepeat { .. }
            | Op::CtrlForEach { .. }
            | Op::CtrlWhile { .. }
            | Op::CtrlForever { .. } => {
                node.effects = node.op.default_effects();
            }
            _ => {}
        }
    }

    // 2. Drop ops unreachable after the first terminator in this region.
    if let Some(pos) = region
        .ops
        .iter()
        .position(|n| matches!(n.op, Op::CtrlReturn(_) | Op::CtrlStop(_)))
    {
        let tail = region.ops.len() - (pos + 1);
        if tail > 0 {
            region.ops.truncate(pos + 1);
            removed += tail;
        }
    }

    // 3. Sweep pure ops whose results are all unused.
    let mut used = HashSet::new();
    for node in &region.ops {
        collect_uses(&node.op, &mut used);
    }
    let before = region.ops.len();
    region.ops.retain(|node| {
        if is_terminator(&node.op) {
            return true;
        }
        if !node.effects.is_pure() {
            return true;
        }
        if node.results.is_empty() {
            // Pure with no results: no dataflow, no effects.
            return false;
        }
        node.results.iter().any(|r| used.contains(&r.id))
    });
    removed += before - region.ops.len();

    removed
}

fn dce_child_regions(op: &mut Op) -> usize {
    match op {
        Op::CtrlIf {
            then_region,
            else_region,
            ..
        } => {
            let mut n = dce_region(then_region);
            if let Some(er) = else_region {
                n += dce_region(er);
            }
            n
        }
        Op::CtrlRepeat { body, .. }
        | Op::CtrlForEach { body, .. }
        | Op::CtrlForever { body, .. } => dce_region(body),
        Op::CtrlWhile {
            cond_region,
            body_region,
            ..
        } => dce_region(cond_region) + dce_region(body_region),
        _ => 0,
    }
}

/// Control terminators are never eliminated, even when pure.
fn is_terminator(op: &Op) -> bool {
    matches!(
        op,
        Op::CtrlReturn(_) | Op::CtrlStop(_) | Op::CtrlContinue(_) | Op::CtrlYieldValues(_)
    )
}

/// Collect every SSA value read by `op`, including inside nested regions.
fn collect_uses(op: &Op, used: &mut HashSet<ValueId>) {
    match op {
        Op::ConstF64(_)
        | Op::ConstI64(_)
        | Op::ConstBool(_)
        | Op::ConstStr(_)
        | Op::VarGet(_)
        | Op::VarGetF64(_)
        | Op::ListDeleteAll { .. }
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
        | Op::VarSet { value: v, .. }
        | Op::VarSetF64 { value: v, .. }
        | Op::ListGetF64 { index: v, .. }
        | Op::CtrlReturn(Some(v)) => {
            used.insert(*v);
        }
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
            used.insert(*a);
            used.insert(*b);
        }
        Op::ListGet { index, .. } | Op::ListDelete { index, .. } => {
            used.insert(*index);
        }
        Op::ListReplace { index, value, .. } | Op::ListReplaceF64 { index, value, .. } => {
            used.insert(*index);
            used.insert(*value);
        }
        Op::ListPush { value, .. } => {
            used.insert(*value);
        }
        Op::ListInsert { index, value, .. } => {
            used.insert(*index);
            used.insert(*value);
        }
        Op::ListIndexOf { item, .. } | Op::ListContains { item, .. } => {
            used.insert(*item);
        }
        Op::ListContents(_) => {}
        Op::ListZip { len, .. } => {
            used.insert(*len);
        }
        Op::ListMapScalar { scalar, len, .. } => {
            used.insert(*scalar);
            used.insert(*len);
        }
        Op::CtrlIf {
            cond,
            then_region,
            else_region,
        } => {
            used.insert(*cond);
            collect_region_uses(then_region, used);
            if let Some(er) = else_region {
                collect_region_uses(er, used);
            }
        }
        Op::CtrlRepeat {
            count,
            init_args,
            body,
            ..
        }
        | Op::CtrlForEach {
            count,
            init_args,
            body,
            ..
        } => {
            used.insert(*count);
            used.extend(init_args.iter().copied());
            collect_region_uses(body, used);
        }
        Op::CtrlWhile {
            init_args,
            cond_region,
            body_region,
        } => {
            used.extend(init_args.iter().copied());
            collect_region_uses(cond_region, used);
            collect_region_uses(body_region, used);
        }
        Op::CtrlForever { init_args, body } => {
            used.extend(init_args.iter().copied());
            collect_region_uses(body, used);
        }
        Op::CtrlYieldValues(vals) | Op::CtrlContinue(vals) => {
            used.extend(vals.iter().copied());
        }
        Op::CtrlCall { args, .. } => {
            used.extend(args.iter().copied());
        }
        Op::CtrlReturn(None) => {}
        Op::HostCall { args, .. } => {
            used.extend(args.iter().copied());
        }
        Op::Host { args, .. } | Op::ExtCall { args, .. } => {
            used.extend(args.iter().copied());
        }
    }
}

fn collect_region_uses(region: &Region, used: &mut HashSet<ValueId>) {
    for node in &region.ops {
        collect_uses(&node.op, used);
    }
}

#[cfg(test)]
mod tests {
    use crate::ir::model::{
        HatKind, Module, Op, OpNode, Region, Script, Target, TargetKind, VarDecl, VariableScope,
    };
    use crate::ir::types::{TypeMask, ValType, VarFacts};
    use crate::ir::verifier::verify_module;

    use super::run_dce;

    fn module_with_body(body: Region, variables: Vec<VarDecl>) -> Module {
        let mut m = Module::empty("dce_test");
        m.targets.push(Target {
            id: 0,
            kind: TargetKind::Stage,
            name: "Stage".to_string(),
            variables,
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

    fn var0() -> VarDecl {
        VarDecl {
            id: 0,
            scratch_id: "v".to_string(),
            name: "v".to_string(),
            scope: VariableScope::Global,
            initial_number: 0.0,
            facts: VarFacts {
                type_mask: TypeMask::NUMBER_REAL,
                ..Default::default()
            },
        }
    }

    #[test]
    fn removes_unused_pure_ops_but_keeps_live_chain() {
        let body = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ConstF64(1.0), 0, ValType::F64, TypeMask::NUMBER_POS_INT),
                OpNode::single(Op::ConstF64(2.0), 1, ValType::F64, TypeMask::NUMBER_POS_INT),
                // Dead: pure, result never used.
                OpNode::single(Op::F64Add(0, 0), 2, ValType::F64, TypeMask::NUMBER_REAL),
                // Live: feeds the VarSet below.
                OpNode::single(Op::F64Add(0, 1), 3, ValType::F64, TypeMask::NUMBER_REAL),
                OpNode::void(Op::VarSetF64 { var: 0, value: 3 }),
            ],
        };
        let mut m = module_with_body(body, vec![var0()]);
        let n = run_dce(&mut m);
        // Only the dead add rooted at %2 is removed; %0 stays live.
        assert!(n >= 1);
        let ops = &m.targets[0].scripts[0].body.ops;
        assert!(
            ops.iter()
                .all(|node| !node.results.iter().any(|r| r.id == 2))
        );
        assert!(
            ops.iter()
                .any(|node| node.results.iter().any(|r| r.id == 3))
        );
        verify_module(&m).expect("DCE result verifies");
    }

    #[test]
    fn collapses_dead_chain_to_fixed_point() {
        let body = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ConstF64(1.0), 0, ValType::F64, TypeMask::NUMBER_POS_INT),
                OpNode::single(Op::F64Neg(0), 1, ValType::F64, TypeMask::NUMBER_REAL),
                OpNode::single(Op::F64Neg(1), 2, ValType::F64, TypeMask::NUMBER_REAL),
            ],
        };
        let mut m = module_with_body(body, Vec::new());
        let n = run_dce(&mut m);
        assert_eq!(n, 3);
        assert!(m.targets[0].scripts[0].body.ops.is_empty());
        verify_module(&m).expect("DCE result verifies");
    }

    #[test]
    fn preserves_side_effects() {
        let mut m = Module::empty("dce_effects");
        let host = m.intern_string("ext.ping");
        let body = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ConstF64(1.0), 0, ValType::F64, TypeMask::NUMBER_POS_INT),
                OpNode::void(Op::VarSetF64 { var: 0, value: 0 }),
                OpNode::void(Op::HostCall {
                    name: host,
                    args: vec![0],
                }),
                // Dead pure op: must go.
                OpNode::single(Op::F64Neg(0), 1, ValType::F64, TypeMask::NUMBER_REAL),
            ],
        };
        m.targets.push(Target {
            id: 0,
            kind: TargetKind::Stage,
            name: "Stage".to_string(),
            variables: vec![var0()],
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
        let n = run_dce(&mut m);
        // The trailing VarGet is pure and unused, so exactly one op goes.
        assert_eq!(n, 1);
        let ops = &m.targets[0].scripts[0].body.ops;
        assert_eq!(ops.len(), 3);
        assert!(
            ops.iter()
                .any(|node| matches!(node.op, Op::VarSetF64 { var: 0, value: 0 }))
        );
        assert!(
            ops.iter()
                .any(|node| matches!(node.op, Op::HostCall { .. }))
        );
        verify_module(&m).expect("DCE result verifies");
    }

    #[test]
    fn truncates_unreachable_ops_after_return() {
        let body = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ConstF64(1.0), 0, ValType::F64, TypeMask::NUMBER_POS_INT),
                OpNode::void(Op::CtrlReturn(Some(0))),
                OpNode::single(Op::ConstF64(2.0), 1, ValType::F64, TypeMask::NUMBER_POS_INT),
                OpNode::single(Op::F64Neg(1), 2, ValType::F64, TypeMask::NUMBER_REAL),
            ],
        };
        let mut m = module_with_body(body, Vec::new());
        let n = run_dce(&mut m);
        assert_eq!(n, 2);
        let ops = &m.targets[0].scripts[0].body.ops;
        assert_eq!(ops.len(), 2);
        assert!(matches!(ops[1].op, Op::CtrlReturn(_)));
        verify_module(&m).expect("DCE result verifies");
    }

    #[test]
    fn eliminates_pure_ops_inside_nested_regions() {
        let body = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ConstBool(true), 0, ValType::Bool, TypeMask::BOOLEAN),
                OpNode::void(Op::CtrlIf {
                    cond: 0,
                    then_region: Region {
                        params: Vec::new(),
                        ops: vec![
                            OpNode::single(
                                Op::ConstF64(5.0),
                                1,
                                ValType::F64,
                                TypeMask::NUMBER_POS_INT,
                            ),
                            // Dead pure op inside the branch.
                            OpNode::single(Op::F64Neg(1), 2, ValType::F64, TypeMask::NUMBER_REAL),
                        ],
                    },
                    else_region: None,
                }),
            ],
        };
        let mut m = module_with_body(body, Vec::new());
        let n = run_dce(&mut m);
        // Branch op, then the pure `if` itself, then its orphaned condition.
        assert_eq!(n, 3);
        verify_module(&m).expect("DCE result verifies");
    }
}
