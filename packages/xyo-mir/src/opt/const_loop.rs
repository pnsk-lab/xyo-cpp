//! Constant warp-loop closed-form folding for [`Op::CtrlRepeat`].
//!
//! Inspired by `xyo-cpp/src/mlir/passes.cpp::foldConstantRepeatLoops`: when a
//! `CtrlRepeat` loop has a statically known trip count, fully constant
//! loop-carried inputs, and a side-effect-free body made only of evaluable
//! scalar ops, the whole loop is interpreted at compile time with exact
//! Scratch 3.0 semantics from [`crate::ir::cast`] and replaced by `Const*`
//! nodes defining the same result [`ValueId`]s.

use std::collections::HashMap;

use crate::ir::cast;
use crate::ir::{Module, Op, OpNode, Region, TypeMask, ValType, ValueId, region_effects};

/// Maximum Scratch trip count eligible for folding (`0..=10_000`).
const MAX_TRIPS: f64 = 10_000.0;

/// A statically known scalar SSA value.
#[derive(Debug, Clone, Copy)]
enum ConstVal {
    F64(f64),
    I64(i64),
    Bool(bool),
}

impl ConstVal {
    fn matches_ty(self, ty: ValType) -> bool {
        matches!(
            (self, ty),
            (Self::F64(_), ValType::F64)
                | (Self::I64(_), ValType::I64)
                | (Self::Bool(_), ValType::Bool)
        )
    }
}

/// Fold constant [`Op::CtrlRepeat`] loops throughout `module`.
///
/// Runs up to 4 inner-to-outer rounds over every script and procedure body so
/// that an outer loop becomes foldable once the constant loops nested inside
/// it have been replaced. Returns the number of folded loops.
pub fn run_const_loop_fold(module: &mut Module) -> usize {
    let mut total = 0;
    for _ in 0..4 {
        let mut changed = 0;
        for target in &mut module.targets {
            for proc_ in &mut target.procedures {
                changed += fold_region(&mut proc_.body, &HashMap::new());
            }
            for script in &mut target.scripts {
                changed += fold_region(&mut script.body, &HashMap::new());
            }
        }
        total += changed;
        if changed == 0 {
            break;
        }
    }
    total
}

/// Scratch `round`: JS `Math.round` semantics (half towards +inf), matching
/// `const_fold::scratch_round` and `repeatTripCount` (`floor(c + 0.5)`).
fn scratch_round(x: f64) -> f64 {
    if !x.is_finite() { x } else { (x + 0.5).floor() }
}

/// Scratch trip count for a known constant count, or `None` when the count is
/// not a foldable `F64`/`I64` or its rounded trip count is outside
/// `0..=10_000`.
fn trip_count(count: ConstVal) -> Option<i64> {
    match count {
        ConstVal::F64(f) => {
            let trips = scratch_round(f);
            if !trips.is_finite() || trips < 0.0 || trips > MAX_TRIPS {
                return None;
            }
            Some(trips as i64)
        }
        ConstVal::I64(n) => {
            if !(0..=10_000).contains(&n) {
                return None;
            }
            Some(n)
        }
        ConstVal::Bool(_) => None,
    }
}

/// Fold constant loops in `region`, innermost first.
///
/// `seed` holds the constants visible at the region entry (outer-scope
/// values); region params shadow it and are never treated as constants.
fn fold_region(region: &mut Region, seed: &HashMap<ValueId, ConstVal>) -> usize {
    let mut consts = seed.clone();
    for p in &region.params {
        consts.remove(&p.id);
    }
    let mut folded = 0;
    let mut i = 0;
    while i < region.ops.len() {
        // Fold nested loops first so an outer loop sees constant bodies.
        folded += fold_children(&mut region.ops[i].op, &consts);
        if let Some(replacement) = try_fold_loop(&region.ops[i], &consts) {
            let node = region.ops.remove(i);
            let source = node.source.clone();
            let n_new = replacement.len();
            for (k, (mut new_node, val)) in replacement.into_iter().enumerate() {
                new_node.source = if k == 0 { source.clone() } else { None };
                if let Some(r) = new_node.results.first() {
                    consts.insert(r.id, val);
                }
                region.ops.insert(i + k, new_node);
            }
            folded += 1;
            if n_new > 0 {
                i += n_new;
            }
            // A zero-result loop folds away to nothing; the op that shifted
            // into `i` is visited next without advancing.
        } else {
            record_if_const(&region.ops[i], &mut consts);
            i += 1;
        }
    }
    folded
}

/// Fold loops nested inside any child region of `op` (inner-to-outer).
fn fold_children(op: &mut Op, consts: &HashMap<ValueId, ConstVal>) -> usize {
    match op {
        Op::CtrlIf {
            then_region,
            else_region,
            ..
        } => {
            let mut n = fold_region(then_region, consts);
            if let Some(er) = else_region {
                n += fold_region(er, consts);
            }
            n
        }
        Op::CtrlRepeat { body, .. }
        | Op::CtrlForever { body, .. }
        | Op::CtrlForEach { body, .. } => fold_region(body, consts),
        Op::CtrlWhile {
            cond_region,
            body_region,
            ..
        } => fold_region(cond_region, consts) + fold_region(body_region, consts),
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
        _ => return,
    };
    consts.insert(r.id, v);
}

/// Try to evaluate one `CtrlRepeat` node to constant result nodes.
///
/// Returns the replacement `(node, value)` pairs on success; an empty vector
/// means the loop folds away entirely (no results).
fn try_fold_loop(
    node: &OpNode,
    consts: &HashMap<ValueId, ConstVal>,
) -> Option<Vec<(OpNode, ConstVal)>> {
    let (count, init_args, body) = match &node.op {
        Op::CtrlRepeat {
            count,
            init_args,
            body,
        } => (*count, init_args, body),
        _ => return None,
    };
    let trips = trip_count(*consts.get(&count)?)?;
    if init_args.len() != body.params.len() || node.results.len() != body.params.len() {
        return None;
    }
    for (res, param) in node.results.iter().zip(body.params.iter()) {
        if res.ty != param.ty {
            return None;
        }
    }
    let mut carried = Vec::with_capacity(init_args.len());
    for (arg, param) in init_args.iter().zip(body.params.iter()) {
        let v = *consts.get(arg)?;
        if !v.matches_ty(param.ty) {
            return None;
        }
        carried.push(v);
    }
    if !region_effects(body).is_pure() {
        return None;
    }
    let finals = eval_loop(body, trips, &carried, consts)?;
    let mut out = Vec::with_capacity(node.results.len());
    for (res, val) in node.results.iter().zip(finals.iter()) {
        if !val.matches_ty(res.ty) {
            return None;
        }
        let (op, mask) = const_op(*val);
        out.push((
            OpNode::single(op, res.id, res.ty, mask),
            *val,
        ));
    }
    Some(out)
}

fn const_op(val: ConstVal) -> (Op, TypeMask) {
    match val {
        ConstVal::F64(f) => (Op::ConstF64(f), TypeMask::from_f64(f)),
        ConstVal::I64(n) => (Op::ConstI64(n), TypeMask::NUMBER_INT),
        ConstVal::Bool(b) => (Op::ConstBool(b), TypeMask::BOOLEAN),
    }
}

fn define(node: &OpNode, val: ConstVal, env: &mut HashMap<ValueId, ConstVal>) -> Option<()> {
    let r = node.results.first()?;
    env.insert(r.id, val);
    Some(())
}

fn lookup_f(env: &HashMap<ValueId, ConstVal>, id: ValueId) -> Option<f64> {
    match env.get(&id) {
        Some(ConstVal::F64(x)) => Some(*x),
        _ => None,
    }
}

fn lookup_i(env: &HashMap<ValueId, ConstVal>, id: ValueId) -> Option<i64> {
    match env.get(&id) {
        Some(ConstVal::I64(n)) => Some(*n),
        _ => None,
    }
}

fn lookup_b(env: &HashMap<ValueId, ConstVal>, id: ValueId) -> Option<bool> {
    match env.get(&id) {
        Some(ConstVal::Bool(b)) => Some(*b),
        _ => None,
    }
}

/// Interpret a pure loop body `trips` times, threading `init` through the
/// loop-carried params. `outer` supplies loop-invariant constants.
fn eval_loop(
    body: &Region,
    trips: i64,
    init: &[ConstVal],
    outer: &HashMap<ValueId, ConstVal>,
) -> Option<Vec<ConstVal>> {
    if body.params.len() != init.len() {
        return None;
    }
    if !body.params.is_empty() {
        match body.ops.last().map(|n| &n.op) {
            Some(Op::CtrlContinue(vals)) if vals.len() == body.params.len() => {}
            _ => return None,
        }
    }
    let mut carried = init.to_vec();
    for _ in 0..trips {
        let mut env = outer.clone();
        for (p, v) in body.params.iter().zip(carried.iter()) {
            env.insert(p.id, *v);
        }
        let mut next: Option<Vec<ConstVal>> = None;
        for node in &body.ops {
            match &node.op {
                Op::ConstF64(f) => define(node, ConstVal::F64(*f), &mut env)?,
                Op::ConstI64(n) => define(node, ConstVal::I64(*n), &mut env)?,
                Op::ConstBool(b) => define(node, ConstVal::Bool(*b), &mut env)?,
                Op::F64Add(a, b) => {
                    let (x, y) = (lookup_f(&env, *a)?, lookup_f(&env, *b)?);
                    define(node, ConstVal::F64(x + y), &mut env)?;
                }
                Op::F64Sub(a, b) => {
                    let (x, y) = (lookup_f(&env, *a)?, lookup_f(&env, *b)?);
                    define(node, ConstVal::F64(x - y), &mut env)?;
                }
                Op::F64Mul(a, b) => {
                    let (x, y) = (lookup_f(&env, *a)?, lookup_f(&env, *b)?);
                    define(node, ConstVal::F64(x * y), &mut env)?;
                }
                Op::F64Div(a, b) => {
                    let (x, y) = (lookup_f(&env, *a)?, lookup_f(&env, *b)?);
                    define(node, ConstVal::F64(x / y), &mut env)?;
                }
                Op::F64Mod(a, b) => {
                    let (x, y) = (lookup_f(&env, *a)?, lookup_f(&env, *b)?);
                    define(node, ConstVal::F64(cast::scratch_mod(x, y)), &mut env)?;
                }
                Op::F64Neg(a) => define(node, ConstVal::F64(-lookup_f(&env, *a)?), &mut env)?,
                Op::F64Abs(a) => {
                    define(node, ConstVal::F64(lookup_f(&env, *a)?.abs()), &mut env)?;
                }
                Op::F64Floor(a) => {
                    define(node, ConstVal::F64(lookup_f(&env, *a)?.floor()), &mut env)?;
                }
                Op::F64Ceil(a) => {
                    define(node, ConstVal::F64(lookup_f(&env, *a)?.ceil()), &mut env)?;
                }
                Op::F64Round(a) => {
                    define(node, ConstVal::F64(scratch_round(lookup_f(&env, *a)?)), &mut env)?;
                }
                Op::F64Sqrt(a) => {
                    define(node, ConstVal::F64(lookup_f(&env, *a)?.sqrt()), &mut env)?;
                }
                Op::F64Sin(a) => {
                    define(node, ConstVal::F64(cast::scratch_sin(lookup_f(&env, *a)?)), &mut env)?;
                }
                Op::F64Cos(a) => {
                    define(node, ConstVal::F64(cast::scratch_cos(lookup_f(&env, *a)?)), &mut env)?;
                }
                Op::F64Tan(a) => {
                    define(node, ConstVal::F64(cast::scratch_tan(lookup_f(&env, *a)?)), &mut env)?;
                }
                Op::I64Add(a, b) => {
                    let (x, y) = (lookup_i(&env, *a)?, lookup_i(&env, *b)?);
                    define(node, ConstVal::I64(x.wrapping_add(y)), &mut env)?;
                }
                Op::I64Sub(a, b) => {
                    let (x, y) = (lookup_i(&env, *a)?, lookup_i(&env, *b)?);
                    define(node, ConstVal::I64(x.wrapping_sub(y)), &mut env)?;
                }
                Op::I64Mul(a, b) => {
                    let (x, y) = (lookup_i(&env, *a)?, lookup_i(&env, *b)?);
                    define(node, ConstVal::I64(x.wrapping_mul(y)), &mut env)?;
                }
                Op::I64Eq(a, b) => {
                    let (x, y) = (lookup_i(&env, *a)?, lookup_i(&env, *b)?);
                    define(node, ConstVal::Bool(x == y), &mut env)?;
                }
                Op::I64Lt(a, b) => {
                    let (x, y) = (lookup_i(&env, *a)?, lookup_i(&env, *b)?);
                    define(node, ConstVal::Bool(x < y), &mut env)?;
                }
                Op::I64Gt(a, b) => {
                    let (x, y) = (lookup_i(&env, *a)?, lookup_i(&env, *b)?);
                    define(node, ConstVal::Bool(x > y), &mut env)?;
                }
                Op::I64ToF64(a) => {
                    define(node, ConstVal::F64(lookup_i(&env, *a)? as f64), &mut env)?;
                }
                Op::F64ToI64(a) => {
                    // Saturating truncation, matching Rust `as` semantics.
                    define(node, ConstVal::I64(lookup_f(&env, *a)? as i64), &mut env)?;
                }
                Op::BoolNot(a) => {
                    define(node, ConstVal::Bool(!lookup_b(&env, *a)?), &mut env)?;
                }
                Op::BoolAnd(a, b) => {
                    let (x, y) = (lookup_b(&env, *a)?, lookup_b(&env, *b)?);
                    define(node, ConstVal::Bool(x && y), &mut env)?;
                }
                Op::BoolOr(a, b) => {
                    let (x, y) = (lookup_b(&env, *a)?, lookup_b(&env, *b)?);
                    define(node, ConstVal::Bool(x || y), &mut env)?;
                }
                Op::CtrlContinue(vals) => {
                    let mut nv = Vec::with_capacity(vals.len());
                    for v in vals {
                        nv.push(*env.get(v)?);
                    }
                    next = Some(nv);
                    break;
                }
                // Anything else (VarSet, Yield, Host, CtrlIf, nested loops,
                // ConstStr, F64 comparisons, ...) is not evaluable here.
                _ => return None,
            }
        }
        if body.params.is_empty() {
            continue;
        }
        carried = next?;
    }
    Some(carried)
}

#[cfg(test)]
mod tests {
    use crate::ir::host_ops::HostOp;
    use crate::ir::model::{
        BlockParam, HatKind, Module, Op, OpNode, OpResult, Region, Script, Target, TargetKind,
        VarDecl, VariableScope,
    };
    use crate::ir::types::{TypeMask, ValType};
    use crate::ir::verifier::verify_module;
    use crate::ir::{VarFacts, YieldKind};

    use super::run_const_loop_fold;

    fn module_with_body(body: Region) -> Module {
        module_with_var_and_body(body, false)
    }

    fn module_with_var_and_body(body: Region, may_yield: bool) -> Module {
        let mut m = Module::empty("const_loop_test");
        m.targets.push(Target {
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
                restart_existing: false,
                edge_activated: false,
                single_spawn: false,
                warp: false,
                may_yield,
                body,
                source: None,
            }],
        });
        m
    }

    fn fconst(id: u32, v: f64) -> OpNode {
        OpNode::single(Op::ConstF64(v), id, ValType::F64, TypeMask::from_f64(v))
    }

    fn repeat_node(
        count: u32,
        init_args: Vec<u32>,
        body: Region,
        results: Vec<(u32, ValType)>,
    ) -> OpNode {
        OpNode::new(
            Op::CtrlRepeat {
                count,
                init_args,
                body,
            },
            results
                .into_iter()
                .map(|(id, ty)| OpResult {
                    id,
                    ty,
                    mask: TypeMask::from_val_type(ty),
                })
                .collect(),
        )
    }

    fn fparam(id: u32) -> BlockParam {
        BlockParam {
            id,
            ty: ValType::F64,
            mask: TypeMask::NUMBER_REAL,
        }
    }

    #[test]
    fn folds_repeat_100_sum_to_constant() {
        // acc = 0; i = 1; repeat 100 { acc += i; i += 1 }  =>  acc = 5050.
        let body = Region {
            params: Vec::new(),
            ops: vec![
                fconst(0, 100.0),
                fconst(1, 0.0),
                fconst(2, 1.0),
                repeat_node(
                    0,
                    vec![1, 2],
                    Region {
                        params: vec![fparam(10), fparam(11)],
                        ops: vec![
                            OpNode::single(
                                Op::F64Add(10, 11),
                                20,
                                ValType::F64,
                                TypeMask::NUMBER_REAL,
                            ),
                            fconst(21, 1.0),
                            OpNode::single(
                                Op::F64Add(11, 21),
                                22,
                                ValType::F64,
                                TypeMask::NUMBER_REAL,
                            ),
                            OpNode::void(Op::CtrlContinue(vec![20, 22])),
                        ],
                    },
                    vec![(30, ValType::F64), (31, ValType::F64)],
                ),
            ],
        };
        let mut m = module_with_body(body);
        verify_module(&m).expect("fixture verifies");

        assert_eq!(run_const_loop_fold(&mut m), 1);

        let ops = &m.targets[0].scripts[0].body.ops;
        assert_eq!(ops.len(), 5);
        assert_eq!(ops[3].op, Op::ConstF64(5050.0));
        assert_eq!(ops[3].results[0].id, 30);
        assert_eq!(ops[4].op, Op::ConstF64(101.0));
        assert_eq!(ops[4].results[0].id, 31);
        verify_module(&m).expect("folded module verifies");
    }

    #[test]
    fn folds_nested_constant_loops_inner_to_outer() {
        // Outer: acc = 0; repeat 3 { acc += inner } where
        // inner: t = 10; repeat 2 { t += 1 }  =>  inner = 12, acc = 36.
        let inner_body = Region {
            params: vec![fparam(20)],
            ops: vec![
                fconst(21, 1.0),
                OpNode::single(Op::F64Add(20, 21), 23, ValType::F64, TypeMask::NUMBER_REAL),
                OpNode::void(Op::CtrlContinue(vec![23])),
            ],
        };
        let outer_body = Region {
            params: vec![fparam(10)],
            ops: vec![
                fconst(11, 2.0),
                fconst(12, 10.0),
                repeat_node(11, vec![12], inner_body, vec![(14, ValType::F64)]),
                OpNode::single(Op::F64Add(10, 14), 16, ValType::F64, TypeMask::NUMBER_REAL),
                OpNode::void(Op::CtrlContinue(vec![16])),
            ],
        };
        let body = Region {
            params: Vec::new(),
            ops: vec![
                fconst(0, 3.0),
                fconst(1, 0.0),
                repeat_node(0, vec![1], outer_body, vec![(3, ValType::F64)]),
            ],
        };
        let mut m = module_with_body(body);
        verify_module(&m).expect("fixture verifies");

        assert_eq!(run_const_loop_fold(&mut m), 2);

        let ops = &m.targets[0].scripts[0].body.ops;
        assert_eq!(ops.len(), 3);
        assert_eq!(ops[2].op, Op::ConstF64(36.0));
        assert_eq!(ops[2].results[0].id, 3);
        verify_module(&m).expect("folded module verifies");
    }

    fn pure_carried_loop(count_id: u32, count_val: f64, result_id: u32) -> Region {
        Region {
            params: Vec::new(),
            ops: vec![
                fconst(count_id, count_val),
                fconst(1, 0.0),
                {
                    let body = Region {
                        params: vec![fparam(10)],
                        ops: vec![
                            fconst(11, 1.0),
                            OpNode::single(
                                Op::F64Add(10, 11),
                                12,
                                ValType::F64,
                                TypeMask::NUMBER_REAL,
                            ),
                            OpNode::void(Op::CtrlContinue(vec![12])),
                        ],
                    };
                    repeat_node(count_id, vec![1], body, vec![(result_id, ValType::F64)])
                },
            ],
        }
    }

    #[test]
    fn does_not_fold_loops_with_side_effects() {
        // VarSet body: writes a variable.
        let var_body = Region {
            params: Vec::new(),
            ops: vec![
                fconst(0, 10.0),
                OpNode::new(
                    Op::CtrlRepeat {
                        count: 0,
                        init_args: Vec::new(),
                        body: Region {
                            params: Vec::new(),
                            ops: vec![
                                fconst(1, 1.0),
                                OpNode::void(Op::VarSetF64 { var: 0, value: 1 }),
                                OpNode::void(Op::CtrlContinue(Vec::new())),
                            ],
                        },
                    },
                    Vec::new(),
                ),
            ],
        };
        let mut m = module_with_var_and_body(var_body, false);
        verify_module(&m).expect("var fixture verifies");
        assert_eq!(run_const_loop_fold(&mut m), 0);
        assert!(matches!(
            m.targets[0].scripts[0].body.ops[1].op,
            Op::CtrlRepeat { .. }
        ));
        verify_module(&m).expect("unfolded module still verifies");

        // Yield body: scheduler yield point.
        let yield_body = Region {
            params: Vec::new(),
            ops: vec![
                fconst(0, 10.0),
                OpNode::new(
                    Op::CtrlRepeat {
                        count: 0,
                        init_args: Vec::new(),
                        body: Region {
                            params: Vec::new(),
                            ops: vec![
                                OpNode::void(Op::Yield(YieldKind::Loop)),
                                OpNode::void(Op::CtrlContinue(Vec::new())),
                            ],
                        },
                    },
                    Vec::new(),
                ),
            ],
        };
        let mut m = module_with_var_and_body(yield_body, true);
        verify_module(&m).expect("yield fixture verifies");
        assert_eq!(run_const_loop_fold(&mut m), 0);
        assert!(matches!(
            m.targets[0].scripts[0].body.ops[1].op,
            Op::CtrlRepeat { .. }
        ));

        // Host body: host call with side effects.
        let host_body = Region {
            params: Vec::new(),
            ops: vec![
                fconst(0, 10.0),
                OpNode::new(
                    Op::CtrlRepeat {
                        count: 0,
                        init_args: Vec::new(),
                        body: Region {
                            params: Vec::new(),
                            ops: vec![
                                fconst(1, 10.0),
                                OpNode::void(Op::Host {
                                    op: HostOp::MotionMoveSteps,
                                    args: vec![1],
                                }),
                                OpNode::void(Op::CtrlContinue(Vec::new())),
                            ],
                        },
                    },
                    Vec::new(),
                ),
            ],
        };
        let mut m = module_with_var_and_body(host_body, false);
        verify_module(&m).expect("host fixture verifies");
        assert_eq!(run_const_loop_fold(&mut m), 0);
        assert!(matches!(
            m.targets[0].scripts[0].body.ops[1].op,
            Op::CtrlRepeat { .. }
        ));
    }

    #[test]
    fn does_not_fold_count_above_limit() {
        let mut m = module_with_body(pure_carried_loop(0, 10_001.0, 30));
        verify_module(&m).expect("fixture verifies");
        assert_eq!(run_const_loop_fold(&mut m), 0);
        assert!(matches!(
            m.targets[0].scripts[0].body.ops[2].op,
            Op::CtrlRepeat { .. }
        ));
        verify_module(&m).expect("unfolded module still verifies");
    }
}
