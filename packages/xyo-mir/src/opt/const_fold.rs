//! Constant folding for XYO IR.
//!
//! Replaces pure scalar ops over known constants with the corresponding
//! `Const*` op, using exact Scratch 3.0 semantics from [`crate::ir::cast`]
//! (float mod, degree-based trig with Scratch rounding, `CastToNum` with
//! `NaN -> 0`). Also simplifies `CtrlIf` with a constant condition and
//! drops `CtrlRepeat` with a non-positive constant count.

use std::collections::HashMap;

use crate::ir::cast::{self, ScratchVal};
use crate::ir::model::{Module, Op, OpNode, Region, ValueId};
use crate::ir::types::{EffectMask, TypeMask};

/// A statically known scalar value flowing through SSA.
#[derive(Debug, Clone, Copy)]
enum ConstVal {
    F64(f64),
    I64(i64),
    Bool(bool),
    Str(u32),
}

/// Fold constants throughout `module`. Returns the number of folded ops /
/// simplified control nodes.
pub fn run_const_fold(module: &mut Module) -> usize {
    // Clone the string table so we can borrow targets mutably below.
    let strings = module.strings.clone();
    let mut total = 0;
    loop {
        let mut changed = 0;
        for target in &mut module.targets {
            for proc in &mut target.procedures {
                changed += fold_region(&mut proc.body, &strings, &mut HashMap::new());
            }
            for script in &mut target.scripts {
                changed += fold_region(&mut script.body, &strings, &mut HashMap::new());
            }
        }
        total += changed;
        if changed == 0 {
            break;
        }
    }
    total
}

/// Per-region action decided for one op node.
enum Step {
    /// Replace the op with a constant op carrying this value + mask.
    Replace(Op, ConstVal, TypeMask),
    /// Constant `CtrlIf` condition value: splice the taken branch inline.
    TakeBranch(bool),
    /// Drop the node entirely (`CtrlRepeat` with count <= 0).
    Remove,
    /// Leave the node as is.
    Keep,
}

fn fold_region(
    region: &mut Region,
    strings: &[String],
    consts: &mut HashMap<ValueId, ConstVal>,
) -> usize {
    // Region params are fresh definitions, never constants.
    for p in &region.params {
        consts.remove(&p.id);
    }
    let mut folded = 0usize;
    let mut i = 0usize;
    while i < region.ops.len() {
        // Fold nested regions first with a scoped copy of the constant map.
        folded += fold_child_regions(&mut region.ops[i].op, strings, consts);
        match plan(&region.ops[i], consts, strings) {
            Step::Replace(op, val, mask) => {
                let node = &mut region.ops[i];
                node.op = op;
                node.effects = EffectMask::PURE;
                if let Some(r) = node.results.first_mut() {
                    r.mask = mask;
                    consts.insert(r.id, val);
                }
                folded += 1;
                i += 1;
            }
            Step::TakeBranch(taken) => {
                let node = region.ops.remove(i);
                if let Op::CtrlIf {
                    then_region,
                    else_region,
                    ..
                } = node.op
                {
                    let branch = if taken {
                        then_region
                    } else {
                        else_region.unwrap_or_default()
                    };
                    let n = branch.ops.len();
                    for (k, op) in branch.ops.into_iter().enumerate() {
                        region.ops.insert(i + k, op);
                    }
                    for j in 0..n {
                        record_if_const(&region.ops[i + j], consts);
                    }
                    folded += 1;
                    i += n;
                }
            }
            Step::Remove => {
                region.ops.remove(i);
                folded += 1;
            }
            Step::Keep => {
                record_if_const(&region.ops[i], consts);
                i += 1;
            }
        }
    }
    folded
}

fn fold_child_regions(
    op: &mut Op,
    strings: &[String],
    consts: &HashMap<ValueId, ConstVal>,
) -> usize {
    match op {
        Op::CtrlIf {
            then_region,
            else_region,
            ..
        } => {
            let mut n = fold_region(then_region, strings, &mut consts.clone());
            if let Some(er) = else_region {
                n += fold_region(er, strings, &mut consts.clone());
            }
            n
        }
        Op::CtrlRepeat { body, .. }
        | Op::CtrlForEach { body, .. }
        | Op::CtrlForever { body, .. } => fold_region(body, strings, &mut consts.clone()),
        Op::CtrlWhile {
            cond_region,
            body_region,
            ..
        } => {
            fold_region(cond_region, strings, &mut consts.clone())
                + fold_region(body_region, strings, &mut consts.clone())
        }
        _ => 0,
    }
}

fn record_if_const(node: &OpNode, consts: &mut HashMap<ValueId, ConstVal>) {
    let Some(r) = node.results.first() else {
        return;
    };
    let v = match node.op {
        Op::ConstF64(f) => ConstVal::F64(f),
        Op::ConstI64(n) => ConstVal::I64(n),
        Op::ConstBool(b) => ConstVal::Bool(b),
        Op::ConstStr(s) => ConstVal::Str(s),
        _ => return,
    };
    consts.insert(r.id, v);
}

fn mk_f64(v: f64) -> Step {
    Step::Replace(Op::ConstF64(v), ConstVal::F64(v), TypeMask::from_f64(v))
}

fn mk_i64(v: i64) -> Step {
    Step::Replace(Op::ConstI64(v), ConstVal::I64(v), TypeMask::NUMBER_INT)
}

fn mk_bool(v: bool) -> Step {
    Step::Replace(Op::ConstBool(v), ConstVal::Bool(v), TypeMask::BOOLEAN)
}

/// Scratch `round`: JS `Math.round` semantics (half towards +inf), so
/// e.g. `-2.5 -> -2`, unlike Rust `f64::round` (half away from zero).
fn scratch_round(x: f64) -> f64 {
    if !x.is_finite() { x } else { (x + 0.5).floor() }
}

fn contains_ctrl_continue(region: &Region) -> bool {
    region.ops.iter().any(|n| match &n.op {
        Op::CtrlContinue(_) => true,
        Op::CtrlIf {
            then_region,
            else_region,
            ..
        } => {
            contains_ctrl_continue(then_region)
                || else_region.as_ref().is_some_and(contains_ctrl_continue)
        }
        Op::CtrlRepeat { body, .. }
        | Op::CtrlForEach { body, .. }
        | Op::CtrlForever { body, .. } => contains_ctrl_continue(body),
        Op::CtrlWhile {
            cond_region,
            body_region,
            ..
        } => contains_ctrl_continue(cond_region) || contains_ctrl_continue(body_region),
        _ => false,
    })
}

fn plan(node: &OpNode, consts: &HashMap<ValueId, ConstVal>, strings: &[String]) -> Step {
    let c = |id: &ValueId| consts.get(id).copied();
    let f2 = |a: &ValueId, b: &ValueId| match (c(a), c(b)) {
        (Some(ConstVal::F64(x)), Some(ConstVal::F64(y))) => Some((x, y)),
        _ => None,
    };
    let f1 = |a: &ValueId| match c(a) {
        Some(ConstVal::F64(x)) => Some(x),
        _ => None,
    };
    let i2 = |a: &ValueId, b: &ValueId| match (c(a), c(b)) {
        (Some(ConstVal::I64(x)), Some(ConstVal::I64(y))) => Some((x, y)),
        _ => None,
    };
    let b2 = |a: &ValueId, b: &ValueId| match (c(a), c(b)) {
        (Some(ConstVal::Bool(x)), Some(ConstVal::Bool(y))) => Some((x, y)),
        _ => None,
    };

    match &node.op {
        Op::F64Add(a, b) => match f2(a, b) {
            Some((x, y)) => mk_f64(x + y),
            None => Step::Keep,
        },
        Op::F64Sub(a, b) => match f2(a, b) {
            Some((x, y)) => mk_f64(x - y),
            None => Step::Keep,
        },
        Op::F64Mul(a, b) => match f2(a, b) {
            Some((x, y)) => mk_f64(x * y),
            None => Step::Keep,
        },
        Op::F64Div(a, b) => match f2(a, b) {
            Some((x, y)) => mk_f64(x / y),
            None => Step::Keep,
        },
        // Exact Scratch 3.0 floored-modulo semantics.
        Op::F64Mod(a, b) => match f2(a, b) {
            Some((x, y)) => mk_f64(cast::scratch_mod(x, y)),
            None => Step::Keep,
        },
        Op::F64Neg(a) => match f1(a) {
            Some(x) => mk_f64(-x),
            None => Step::Keep,
        },
        Op::F64Abs(a) => match f1(a) {
            Some(x) => mk_f64(x.abs()),
            None => Step::Keep,
        },
        Op::F64Floor(a) => match f1(a) {
            Some(x) => mk_f64(x.floor()),
            None => Step::Keep,
        },
        Op::F64Ceil(a) => match f1(a) {
            Some(x) => mk_f64(x.ceil()),
            None => Step::Keep,
        },
        Op::F64Round(a) => match f1(a) {
            Some(x) => mk_f64(scratch_round(x)),
            None => Step::Keep,
        },
        Op::F64Sqrt(a) => match f1(a) {
            Some(x) => mk_f64(x.sqrt()),
            None => Step::Keep,
        },
        Op::F64Sin(a) => match f1(a) {
            Some(x) => mk_f64(cast::scratch_sin(x)),
            None => Step::Keep,
        },
        Op::F64Cos(a) => match f1(a) {
            Some(x) => mk_f64(cast::scratch_cos(x)),
            None => Step::Keep,
        },
        Op::F64Tan(a) => match f1(a) {
            Some(x) => mk_f64(cast::scratch_tan(x)),
            None => Step::Keep,
        },
        Op::F64Asin(a) => match f1(a) {
            Some(x) => mk_f64(x.asin().to_degrees()),
            None => Step::Keep,
        },
        Op::F64Acos(a) => match f1(a) {
            Some(x) => mk_f64(x.acos().to_degrees()),
            None => Step::Keep,
        },
        Op::F64Atan(a) => match f1(a) {
            Some(x) => mk_f64(x.atan().to_degrees()),
            None => Step::Keep,
        },
        Op::F64Ln(a) => match f1(a) {
            Some(x) => mk_f64(x.ln()),
            None => Step::Keep,
        },
        Op::F64Log10(a) => match f1(a) {
            Some(x) => mk_f64(x.log10()),
            None => Step::Keep,
        },
        Op::F64Exp(a) => match f1(a) {
            Some(x) => mk_f64(x.exp()),
            None => Step::Keep,
        },
        Op::F64Pow10(a) => match f1(a) {
            Some(x) => mk_f64(10f64.powf(x)),
            None => Step::Keep,
        },
        Op::F64Eq(a, b) => match f2(a, b) {
            Some((x, y)) => mk_bool(x == y),
            None => Step::Keep,
        },
        Op::F64Lt(a, b) => match f2(a, b) {
            Some((x, y)) => mk_bool(x < y),
            None => Step::Keep,
        },
        Op::F64Gt(a, b) => match f2(a, b) {
            Some((x, y)) => mk_bool(x > y),
            None => Step::Keep,
        },
        Op::I64Add(a, b) => match i2(a, b) {
            Some((x, y)) => mk_i64(x.wrapping_add(y)),
            None => Step::Keep,
        },
        Op::I64Sub(a, b) => match i2(a, b) {
            Some((x, y)) => mk_i64(x.wrapping_sub(y)),
            None => Step::Keep,
        },
        Op::I64Mul(a, b) => match i2(a, b) {
            Some((x, y)) => mk_i64(x.wrapping_mul(y)),
            None => Step::Keep,
        },
        Op::I64Eq(a, b) => match i2(a, b) {
            Some((x, y)) => mk_bool(x == y),
            None => Step::Keep,
        },
        Op::I64Lt(a, b) => match i2(a, b) {
            Some((x, y)) => mk_bool(x < y),
            None => Step::Keep,
        },
        Op::I64Gt(a, b) => match i2(a, b) {
            Some((x, y)) => mk_bool(x > y),
            None => Step::Keep,
        },
        Op::I64ToF64(a) => match c(a) {
            Some(ConstVal::I64(n)) => mk_f64(n as f64),
            _ => Step::Keep,
        },
        Op::F64ToI64(a) => match c(a) {
            // Saturating truncation, matching Rust `as` semantics.
            Some(ConstVal::F64(x)) => mk_i64(x as i64),
            _ => Step::Keep,
        },
        Op::BoolNot(a) => match c(a) {
            Some(ConstVal::Bool(b)) => mk_bool(!b),
            _ => Step::Keep,
        },
        Op::BoolAnd(a, b) => match b2(a, b) {
            Some((x, y)) => mk_bool(x && y),
            None => Step::Keep,
        },
        Op::BoolOr(a, b) => match b2(a, b) {
            Some((x, y)) => mk_bool(x || y),
            None => Step::Keep,
        },
        // Exact Scratch 3.0 cast: NaN -> 0.
        Op::CastToNum(a) => match c(a) {
            Some(ConstVal::F64(x)) => mk_f64(x),
            Some(ConstVal::I64(n)) => mk_f64(n as f64),
            Some(ConstVal::Bool(b)) => mk_f64(if b { 1.0 } else { 0.0 }),
            Some(ConstVal::Str(sid)) => match strings.get(sid as usize) {
                Some(s) => mk_f64(cast::to_number(&ScratchVal::String(s.clone()))),
                None => Step::Keep,
            },
            None => Step::Keep,
        },
        Op::CtrlIf {
            cond,
            then_region,
            else_region,
        } => {
            // Only reshape when no values flow out; otherwise the dead
            // branch cannot be dropped without breaking verifier arity.
            if !node.results.is_empty() {
                return Step::Keep;
            }
            let taken = match c(cond) {
                Some(ConstVal::Bool(b)) => b,
                _ => return Step::Keep,
            };
            if !then_region.params.is_empty() {
                return Step::Keep;
            }
            if else_region.as_ref().is_some_and(|r| !r.params.is_empty()) {
                return Step::Keep;
            }
            // A `CtrlContinue` spliced outside its loop would change
            // meaning, so only inline continue-free branches.
            let branch = if taken {
                Some(then_region)
            } else {
                else_region.as_ref()
            };
            if branch.is_some_and(contains_ctrl_continue) {
                return Step::Keep;
            }
            Step::TakeBranch(taken)
        }
        Op::CtrlRepeat { count, .. } => {
            // A repeat that never executes can be dropped only when it
            // produces no values (otherwise SSA defs would dangle).
            if !node.results.is_empty() {
                return Step::Keep;
            }
            let n = match c(count) {
                Some(ConstVal::F64(x)) => {
                    if x.is_nan() {
                        0.0
                    } else {
                        x
                    }
                }
                Some(ConstVal::I64(k)) => k as f64,
                Some(ConstVal::Bool(b)) => {
                    if b {
                        1.0
                    } else {
                        0.0
                    }
                }
                Some(ConstVal::Str(sid)) => match strings.get(sid as usize) {
                    Some(s) => cast::to_number(&ScratchVal::String(s.clone())),
                    None => return Step::Keep,
                },
                None => return Step::Keep,
            };
            if n <= 0.0 { Step::Remove } else { Step::Keep }
        }
        _ => Step::Keep,
    }
}

#[cfg(test)]
mod tests {
    use crate::ir::model::{
        BlockParam, HatKind, Module, Op, OpNode, OpResult, Region, Script, Target, TargetKind,
    };
    use crate::ir::types::{TypeMask, ValType};
    use crate::ir::verifier::verify_module;

    use super::run_const_fold;

    fn module_with_body(body: Region) -> Module {
        let mut m = Module::empty("const_fold_test");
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

    fn fconst(id: u32, v: f64) -> OpNode {
        OpNode::single(Op::ConstF64(v), id, ValType::F64, TypeMask::from_f64(v))
    }

    #[test]
    fn folds_f64_arithmetic_exactly() {
        let body = Region {
            params: Vec::new(),
            ops: vec![
                fconst(0, 2.0),
                fconst(1, 3.0),
                OpNode::single(Op::F64Add(0, 1), 2, ValType::F64, TypeMask::NUMBER_REAL),
                OpNode::single(Op::F64Mul(0, 1), 3, ValType::F64, TypeMask::NUMBER_REAL),
                OpNode::single(Op::F64Gt(1, 0), 4, ValType::Bool, TypeMask::BOOLEAN),
            ],
        };
        let mut m = module_with_body(body);
        let n = run_const_fold(&mut m);
        assert_eq!(n, 3);
        let ops = &m.targets[0].scripts[0].body.ops;
        assert_eq!(ops[2].op, Op::ConstF64(5.0));
        assert_eq!(ops[3].op, Op::ConstF64(6.0));
        assert_eq!(ops[4].op, Op::ConstBool(true));
        verify_module(&m).expect("folded module verifies");
    }

    #[test]
    fn folds_scratch_specific_semantics() {
        let mut m = Module::empty("scratch_semantics");
        let body = Region {
            params: Vec::new(),
            ops: vec![
                fconst(0, -7.0),
                fconst(1, 3.0),
                OpNode::single(Op::F64Mod(0, 1), 2, ValType::F64, TypeMask::NUMBER_REAL),
                fconst(3, 30.0),
                OpNode::single(Op::F64Sin(3), 4, ValType::F64, TypeMask::NUMBER_REAL),
                fconst(5, -2.5),
                OpNode::single(Op::F64Round(5), 6, ValType::F64, TypeMask::NUMBER_REAL),
            ],
        };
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
        let n = run_const_fold(&mut m);
        assert_eq!(n, 3);
        let ops = &m.targets[0].scripts[0].body.ops;
        // Scratch floored modulo: -7 mod 3 == 2.
        assert_eq!(ops[2].op, Op::ConstF64(2.0));
        // Degree-based sin with Scratch rounding: sin(30deg) == 0.5.
        assert_eq!(ops[4].op, Op::ConstF64(0.5));
        // JS Math.round semantics: round(-2.5) == -2.
        assert_eq!(ops[6].op, Op::ConstF64(-2.0));
        verify_module(&m).expect("folded module verifies");
    }

    #[test]
    fn folds_casts_and_int_bool_ops() {
        let mut m = Module::empty("casts");
        let numeric = m.intern_string("12.5");
        let nan_str = m.intern_string("abc");
        let body = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ConstStr(numeric), 0, ValType::Str, TypeMask::STRING),
                OpNode::single(Op::CastToNum(0), 1, ValType::F64, TypeMask::NUMBER_OR_NAN),
                OpNode::single(Op::ConstStr(nan_str), 2, ValType::Str, TypeMask::STRING),
                OpNode::single(Op::CastToNum(2), 3, ValType::F64, TypeMask::NUMBER_OR_NAN),
                OpNode::single(Op::ConstI64(7), 4, ValType::I64, TypeMask::NUMBER_INT),
                OpNode::single(Op::ConstI64(6), 5, ValType::I64, TypeMask::NUMBER_INT),
                OpNode::single(Op::I64Mul(4, 5), 6, ValType::I64, TypeMask::NUMBER_INT),
                OpNode::single(Op::I64ToF64(4), 7, ValType::F64, TypeMask::NUMBER_REAL),
                OpNode::single(Op::ConstBool(true), 8, ValType::Bool, TypeMask::BOOLEAN),
                OpNode::single(Op::ConstBool(false), 9, ValType::Bool, TypeMask::BOOLEAN),
                OpNode::single(Op::BoolAnd(8, 9), 10, ValType::Bool, TypeMask::BOOLEAN),
            ],
        };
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
        let n = run_const_fold(&mut m);
        assert_eq!(n, 5);
        let ops = &m.targets[0].scripts[0].body.ops;
        assert_eq!(ops[1].op, Op::ConstF64(12.5));
        // Scratch CastToNum maps NaN -> 0.
        assert_eq!(ops[3].op, Op::ConstF64(0.0));
        assert_eq!(ops[6].op, Op::ConstI64(42));
        assert_eq!(ops[7].op, Op::ConstF64(7.0));
        assert_eq!(ops[10].op, Op::ConstBool(false));
        verify_module(&m).expect("folded module verifies");
    }

    #[test]
    fn simplifies_ctrl_if_with_constant_condition() {
        let body = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ConstBool(false), 0, ValType::Bool, TypeMask::BOOLEAN),
                OpNode::void(Op::CtrlIf {
                    cond: 0,
                    then_region: Region {
                        params: Vec::new(),
                        ops: vec![fconst(1, 1.0)],
                    },
                    else_region: Some(Region {
                        params: Vec::new(),
                        ops: vec![fconst(2, 9.0)],
                    }),
                }),
            ],
        };
        let mut m = module_with_body(body);
        let n = run_const_fold(&mut m);
        assert_eq!(n, 1);
        let ops = &m.targets[0].scripts[0].body.ops;
        assert_eq!(ops.len(), 2);
        assert_eq!(ops[1].op, Op::ConstF64(9.0));
        verify_module(&m).expect("simplified module verifies");
    }

    #[test]
    fn removes_ctrl_repeat_with_non_positive_count() {
        let body = Region {
            params: Vec::new(),
            ops: vec![
                fconst(0, 0.0),
                OpNode::new(
                    Op::CtrlRepeat {
                        count: 0,
                        init_args: Vec::new(),
                        body: Region {
                            params: Vec::new(),
                            ops: vec![fconst(1, 1.0), OpNode::void(Op::CtrlContinue(Vec::new()))],
                        },
                    },
                    Vec::new(),
                ),
            ],
        };
        let mut m = module_with_body(body);
        let n = run_const_fold(&mut m);
        assert_eq!(n, 1);
        let ops = &m.targets[0].scripts[0].body.ops;
        assert_eq!(ops.len(), 1);
        verify_module(&m).expect("simplified module verifies");
    }

    #[test]
    fn keeps_ctrl_repeat_with_positive_count() {
        let body = Region {
            params: vec![BlockParam {
                id: 10,
                ty: ValType::F64,
                mask: TypeMask::NUMBER_REAL,
            }],
            ops: vec![
                fconst(0, 2.0),
                fconst(1, 3.0),
                OpNode::single(Op::F64Add(0, 1), 2, ValType::F64, TypeMask::NUMBER_REAL),
                // Uses the loop-carried param, so it must NOT fold.
                OpNode::single(Op::F64Add(2, 10), 4, ValType::F64, TypeMask::NUMBER_REAL),
                OpNode::void(Op::CtrlContinue(vec![4])),
            ],
        };
        // Wrap the checked body in a script-level region; loop-carried
        // params must not be treated as constants.
        let outer = Region {
            params: Vec::new(),
            ops: vec![
                fconst(3, 4.0),
                OpNode::new(
                    Op::CtrlRepeat {
                        count: 3,
                        init_args: vec![3],
                        body,
                    },
                    vec![OpResult {
                        id: 11,
                        ty: ValType::F64,
                        mask: TypeMask::NUMBER_REAL,
                    }],
                ),
            ],
        };
        let mut m = module_with_body(outer);
        verify_module(&m).expect("fixture verifies before folding");
        let n = run_const_fold(&mut m);
        // Only the 2+3 add folds; the repeat itself is preserved.
        assert_eq!(n, 1);
        let ops = &m.targets[0].scripts[0].body.ops;
        assert!(matches!(ops[1].op, Op::CtrlRepeat { .. }));
        verify_module(&m).expect("folded module verifies");
    }
}
