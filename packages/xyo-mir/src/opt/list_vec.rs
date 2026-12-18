use std::collections::{HashMap, HashSet};

use crate::ir::{
    EffectMask, ListBinOp, Module, Op, OpNode, Region, TypeMask, ValType, ValueId, VarId,
};

/// Loops whose bodies touch any of these effects can never be vectorized.
const FORBIDDEN_BODY_EFFECTS: EffectMask = EffectMask({
    EffectMask::MAY_YIELD.0
        | EffectMask::SPAWNS_OR_STOPS.0
        | EffectMask::WRITES_VAR.0
        | EffectMask::WRITES_HOST.0
});

enum LiftKind {
    Zip {
        dst: u32,
        lhs: u32,
        rhs: u32,
        op: ListBinOp,
    },
    MapScalar {
        dst: u32,
        src: u32,
        scalar: ValueId,
        hoisted_const: Option<f64>,
        op: ListBinOp,
    },
}

struct LiftPlan {
    kind: LiftKind,
    /// True when `count` is `F64` and needs an `F64ToI64` conversion node.
    /// False when `count` is already `I64` and can be reused as `len` directly.
    needs_len_conv: bool,
}

fn map_binop(op: &Op) -> Option<(ListBinOp, ValueId, ValueId)> {
    match op {
        Op::F64Add(a, b) => Some((ListBinOp::Add, *a, *b)),
        Op::F64Sub(a, b) => Some((ListBinOp::Sub, *a, *b)),
        Op::F64Mul(a, b) => Some((ListBinOp::Mul, *a, *b)),
        Op::F64Div(a, b) => Some((ListBinOp::Div, *a, *b)),
        _ => None,
    }
}

/// Recursively reject bodies with scheduler/host/var-write effects or list
/// resizing ops. `WRITES_LIST` itself is allowed (the element store is the
/// point); only `ListPush`/`ListDelete`/`ListDeleteAll` are rejected.
fn body_is_clean(region: &Region) -> bool {
    for node in &region.ops {
        if node.effects.intersects(FORBIDDEN_BODY_EFFECTS) {
            return false;
        }
        match &node.op {
            Op::ListPush { .. }
            | Op::ListInsert { .. }
            | Op::ListDelete { .. }
            | Op::ListDeleteAll { .. } => {
                return false;
            }
            Op::Yield(_)
            | Op::CtrlStop(_)
            | Op::CtrlCall { .. }
            | Op::HostCall { .. }
            | Op::Host { .. }
            | Op::ExtCall { .. }
            | Op::VarSet { .. }
            | Op::VarSetF64 { .. } => {
                return false;
            }
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                if !body_is_clean(then_region) {
                    return false;
                }
                if let Some(er) = else_region {
                    if !body_is_clean(er) {
                        return false;
                    }
                }
            }
            Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
                if !body_is_clean(body) {
                    return false;
                }
            }
            Op::CtrlForEach { body, .. } => {
                if !body_is_clean(body) {
                    return false;
                }
            }
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                if !body_is_clean(cond_region) || !body_is_clean(body_region) {
                    return false;
                }
            }
            _ => {}
        }
    }
    true
}

fn is_empty_terminator(op: &Op) -> bool {
    matches!(op, Op::CtrlContinue(v) | Op::CtrlYieldValues(v) if v.is_empty())
}

/// Try to recognize a vectorizable `CtrlForEach` body.
///
/// `env` maps every SSA value defined *before* the loop (same region plus all
/// lexically outer scopes) to its `ValType`, used to type-check `count` and
/// loop-invariant scalars.
fn try_lift(
    var: VarId,
    count: ValueId,
    body: &Region,
    loop_results_empty: bool,
    env: &HashMap<ValueId, ValType>,
) -> Option<LiftPlan> {
    if !body.params.is_empty() || !loop_results_empty {
        return None;
    }
    if body.ops.is_empty() {
        return None;
    }
    if !body_is_clean(body) {
        return None;
    }

    // Strip an optional empty terminator; loops without one also verify when
    // there are no iter args, so accept both shapes.
    let stmts: &[OpNode] = if is_empty_terminator(&body.ops[body.ops.len() - 1].op) {
        &body.ops[..body.ops.len() - 1]
    } else {
        // A non-empty terminator with iter args would already fail verification
        // for empty params; any other trailing op must be part of the pattern.
        // Reject trailing loop-control ops carrying values.
        match &body.ops[body.ops.len() - 1].op {
            Op::CtrlContinue(v) | Op::CtrlYieldValues(v) if !v.is_empty() => return None,
            _ => &body.ops[..],
        }
    };
    if stmts.is_empty() {
        return None;
    }

    // Index derivation: values produced from the loop variable.
    // `f64_vals` holds F64-typed values derived from `var`;
    // `idx_vals` holds I64 indices derived via `F64ToI64`.
    let mut f64_vals: HashSet<ValueId> = HashSet::new();
    let mut idx_vals: HashSet<ValueId> = HashSet::new();
    // Map every result id defined in the body to its defining op index.
    let mut def_op: HashMap<ValueId, usize> = HashMap::new();
    for (i, node) in stmts.iter().enumerate() {
        for r in &node.results {
            // Duplicate defs are invalid IR; stay conservative.
            if !def_op.insert(r.id, i).is_none() {
                return None;
            }
        }
    }
    // First pass: loop-var reads (support both typed and boxed reads).
    // `VarGet(var)` (Any) followed by `CastToNum*` also yields an F64.
    let mut varget_any: HashSet<ValueId> = HashSet::new();
    for node in stmts {
        match &node.op {
            Op::VarGetF64(v) if *v == var => {
                for r in &node.results {
                    f64_vals.insert(r.id);
                }
            }
            Op::VarGet(v) if *v == var => {
                for r in &node.results {
                    varget_any.insert(r.id);
                }
            }
            _ => {}
        }
    }
    for node in stmts {
        match &node.op {
            Op::CastToNum(a) | Op::CastToNumOrNan(a) if varget_any.contains(a) => {
                for r in &node.results {
                    f64_vals.insert(r.id);
                }
            }
            _ => {}
        }
    }
    for node in stmts {
        if let Op::F64ToI64(a) = &node.op {
            if f64_vals.contains(a) {
                for r in &node.results {
                    idx_vals.insert(r.id);
                }
            }
        }
    }
    if idx_vals.is_empty() {
        return None;
    }

    // Collect loads, stores, and F64 binary ops.
    let mut loads: Vec<(ValueId, u32)> = Vec::new();
    let mut stores: Vec<(u32, ValueId, ValueId)> = Vec::new();
    let mut binops: Vec<(ValueId, ListBinOp, ValueId, ValueId)> = Vec::new();
    let mut scalar_const_defs: HashMap<ValueId, f64> = HashMap::new();
    for node in stmts {
        match &node.op {
            Op::ListGetF64 { list, index: _ } => {
                if node.results.len() != 1 || node.results[0].ty != ValType::F64 {
                    return None;
                }
                loads.push((node.results[0].id, *list));
            }
            Op::ListReplaceF64 { list, index, value } => {
                stores.push((*list, *index, *value));
            }
            _ => {
                if let Some((bop, a, b)) = map_binop(&node.op) {
                    if node.results.len() != 1 || node.results[0].ty != ValType::F64 {
                        return None;
                    }
                    binops.push((node.results[0].id, bop, a, b));
                } else if let Op::ConstF64(c) = &node.op {
                    if node.results.len() == 1 {
                        scalar_const_defs.insert(node.results[0].id, *c);
                    }
                }
            }
        }
    }

    // Every load/store index must be derived from the loop variable.
    for node in stmts {
        match &node.op {
            Op::ListGetF64 { index, .. } => {
                if !idx_vals.contains(index) {
                    return None;
                }
            }
            Op::ListReplaceF64 { index, .. } => {
                if !idx_vals.contains(index) {
                    return None;
                }
            }
            _ => {}
        }
    }

    if stores.len() != 1 || binops.len() != 1 {
        return None;
    }
    let (dst, _store_idx, stored_val) = stores[0];
    let (binop_res, binop, bin_a, bin_b) = binops[0];
    if stored_val != binop_res {
        return None;
    }

    // `count` determines `len`: reuse directly when already I64, else convert.
    let needs_len_conv = match env.get(&count) {
        Some(ValType::I64) => false,
        Some(ValType::F64) => true,
        _ => return None,
    };

    // Strict shape check: every statement must be part of the pattern.
    // Allowed: var reads, casts of var reads, index conversions, the loads,
    // the single binop, the single store, and (pattern B) one scalar const.
    let load_list: HashMap<ValueId, u32> = loads.iter().copied().collect();
    if loads.len() == 2 {
        // ---- Pattern A: elementwise binary list op ----
        // Map operands back to lists in operand order so Sub/Div keep their
        // direction regardless of load order in the body.
        let lhs = *load_list.get(&bin_a)?;
        let rhs = *load_list.get(&bin_b)?;
        for node in stmts {
            match &node.op {
                Op::VarGetF64(v) if *v == var => {}
                Op::VarGet(v) if *v == var => {}
                Op::CastToNum(a) | Op::CastToNumOrNan(a)
                    if varget_any.contains(a) => {}
                Op::F64ToI64(a) if f64_vals.contains(a) => {}
                Op::ListGetF64 { .. } => {}
                Op::ListReplaceF64 { .. } => {}
                op if map_binop(op).is_some() => {}
                _ => return None,
            }
        }
        // Loads beyond the two (already counted) or extra stores/binops were
        // rejected above by exact counts.
        return Some(LiftPlan {
            kind: LiftKind::Zip {
                dst,
                lhs,
                rhs,
                op: binop,
            },
            needs_len_conv,
        });
    } else if loads.len() == 1 {
        // ---- Pattern B: list-scalar map op ----
        let (loaded, src) = loads[0];
        let scalar: ValueId = if bin_a == loaded {
            bin_b
        } else if bin_b == loaded {
            bin_a
        } else {
            return None;
        };
        // `ListMapScalar` computes `src[i] <op> scalar`: the scalar must be the
        // right operand, except for commutative Add/Mul where either side is
        // equivalent.
        let scalar_on_left = bin_a != loaded;
        match binop {
            ListBinOp::Add | ListBinOp::Mul => {}
            ListBinOp::Sub | ListBinOp::Div if scalar_on_left => return None,
            _ => {}
        }
        // The scalar must be loop-invariant: either a constant defined inside
        // the body (hoisted) or an F64 value defined before the loop.
        let hoisted_const: Option<f64> = if let Some(c) = scalar_const_defs.get(&scalar) {
            Some(*c)
        } else {
            if def_op.contains_key(&scalar) {
                // Non-constant value computed inside the loop: variant.
                return None;
            }
            match env.get(&scalar) {
                Some(ValType::F64) => None,
                _ => return None,
            }
        };
        // Scalar must not be one of the loop-index temporaries or the load.
        if f64_vals.contains(&scalar)
            || idx_vals.contains(&scalar)
            || load_list.contains_key(&scalar)
        {
            return None;
        }
        for node in stmts {
            match &node.op {
                Op::VarGetF64(v) if *v == var => {}
                Op::VarGet(v) if *v == var => {}
                Op::CastToNum(a) | Op::CastToNumOrNan(a)
                    if varget_any.contains(a) => {}
                Op::F64ToI64(a) if f64_vals.contains(a) => {}
                Op::ListGetF64 { .. } => {}
                Op::ListReplaceF64 { .. } => {}
                op if map_binop(op).is_some() => {}
                Op::ConstF64(_) => {}
                _ => return None,
            }
        }
        // If the scalar const is defined inside the body it must be the scalar
        // operand itself; no other constants are allowed (strictness keeps the
        // transform side-effect free w.r.t. dropped defs).
        for (id, _) in &scalar_const_defs {
            if Some(*id) != (if hoisted_const.is_some() { Some(scalar) } else { None }) {
                return None;
            }
        }
        return Some(LiftPlan {
            kind: LiftKind::MapScalar {
                dst,
                src,
                scalar,
                hoisted_const,
                op: binop,
            },
            needs_len_conv,
        });
    }

    None
}

/// Try to recognize a vectorizable `CtrlRepeat` with an affine induction
/// variable `i`.
///
/// Shape:
/// ```text
/// %one = ConstF64(1.0)
/// VarSetF64 { var: i, value: %one }   (or VarSet)
/// CtrlRepeat { count, init_args: [], body }
/// ```
/// where `body` reads `i` via `VarGetF64(i)` -> `F64ToI64` for
/// `ListGetF64`/`ListReplaceF64` indices and updates `i` exactly once via
/// `i = i + 1.0` (`F64Add(cur_i, ConstF64(1.0))` -> `VarSetF64`).
/// `init_one` is the `ValueId` holding `1.0` from the preceding `VarSet`.
/// `outer_consts` holds `ConstF64` values defined before the loop (same
/// region prefix plus all lexically outer scopes).
#[allow(clippy::too_many_arguments)]
fn try_lift_repeat(
    var: VarId,
    count: ValueId,
    body: &Region,
    loop_results_empty: bool,
    init_one: ValueId,
    env: &HashMap<ValueId, ValType>,
    outer_consts: &HashMap<ValueId, f64>,
) -> Option<LiftPlan> {
    if !body.params.is_empty() || !loop_results_empty {
        return None;
    }
    if body.ops.is_empty() {
        return None;
    }

    let stmts: &[OpNode] = if is_empty_terminator(&body.ops[body.ops.len() - 1].op) {
        &body.ops[..body.ops.len() - 1]
    } else {
        match &body.ops[body.ops.len() - 1].op {
            Op::CtrlContinue(v) | Op::CtrlYieldValues(v) if !v.is_empty() => return None,
            _ => &body.ops[..],
        }
    };
    if stmts.is_empty() {
        return None;
    }

    // Reject nested control / yields / calls / resizes up front. The affine
    // pattern must be flat; nested regions must be trivially absent.
    for node in stmts {
        match &node.op {
            Op::CtrlIf { .. }
            | Op::CtrlRepeat { .. }
            | Op::CtrlForEach { .. }
            | Op::CtrlWhile { .. }
            | Op::CtrlForever { .. }
            | Op::Yield(_)
            | Op::CtrlStop(_)
            | Op::CtrlCall { .. }
            | Op::HostCall { .. }
            | Op::Host { .. }
            | Op::ExtCall { .. }
            | Op::ListPush { .. }
            | Op::ListInsert { .. }
            | Op::ListDelete { .. }
            | Op::ListDeleteAll { .. }
            | Op::CtrlContinue(_)
            | Op::CtrlYieldValues(_) => return None,
            Op::VarSet { var: v, .. } | Op::VarSetF64 { var: v, .. } if *v != var => {
                return None
            }
            Op::VarGet(v) | Op::VarGetF64(v) if *v != var => return None,
            Op::ListGet { .. } | Op::ListReplace { .. } => return None,
            _ => {}
        }
    }

    let mut def_op: HashMap<ValueId, usize> = HashMap::new();
    for (i, node) in stmts.iter().enumerate() {
        for r in &node.results {
            if !def_op.insert(r.id, i).is_none() {
                return None;
            }
        }
    }

    // Loop-var reads.
    let mut f64_vals: HashSet<ValueId> = HashSet::new();
    let mut varget_any: HashSet<ValueId> = HashSet::new();
    for node in stmts {
        match &node.op {
            Op::VarGetF64(v) if *v == var => {
                for r in &node.results {
                    f64_vals.insert(r.id);
                }
            }
            Op::VarGet(v) if *v == var => {
                for r in &node.results {
                    varget_any.insert(r.id);
                }
            }
            _ => {}
        }
    }
    for node in stmts {
        match &node.op {
            Op::CastToNum(a) | Op::CastToNumOrNan(a) if varget_any.contains(a) => {
                for r in &node.results {
                    f64_vals.insert(r.id);
                }
            }
            _ => {}
        }
    }
    let mut idx_vals: HashSet<ValueId> = HashSet::new();
    for node in stmts {
        if let Op::F64ToI64(a) = &node.op {
            if f64_vals.contains(a) {
                for r in &node.results {
                    idx_vals.insert(r.id);
                }
            }
        }
    }
    if idx_vals.is_empty() {
        return None;
    }

    // Collect loads, stores, binop candidates, consts.
    let mut loads: Vec<(ValueId, u32)> = Vec::new();
    let mut stores: Vec<(u32, ValueId, ValueId)> = Vec::new();
    let mut binop_cands: Vec<(ValueId, ListBinOp, ValueId, ValueId)> = Vec::new();
    let mut const_defs: HashMap<ValueId, f64> = HashMap::new();
    // Exactly one increment VarSet expected.
    let mut incr_sets: Vec<ValueId> = Vec::new();
    for node in stmts {
        match &node.op {
            Op::ListGetF64 { list, index: _ } => {
                if node.results.len() != 1 || node.results[0].ty != ValType::F64 {
                    return None;
                }
                loads.push((node.results[0].id, *list));
            }
            Op::ListReplaceF64 { list, index, value } => {
                stores.push((*list, *index, *value));
            }
            Op::VarSet { var: v, value } | Op::VarSetF64 { var: v, value }
                if *v == var =>
            {
                incr_sets.push(*value);
            }
            _ => {
                if let Some((bop, a, b)) = map_binop(&node.op) {
                    if node.results.len() != 1 || node.results[0].ty != ValType::F64 {
                        return None;
                    }
                    binop_cands.push((node.results[0].id, bop, a, b));
                } else if let Op::ConstF64(c) = &node.op {
                    if node.results.len() == 1 {
                        const_defs.insert(node.results[0].id, *c);
                    }
                }
            }
        }
    }

    if incr_sets.len() != 1 {
        return None;
    }
    let incr_val = incr_sets[0];
    let incr_def_idx = *def_op.get(&incr_val)?;
    let (incr_a, incr_b) = match &stmts[incr_def_idx].op {
        Op::F64Add(a, b) => (*a, *b),
        _ => return None,
    };
    // One side must be the loop var, the other must be 1.0.
    let (cur_side, one_side) = if f64_vals.contains(&incr_a) {
        (incr_a, incr_b)
    } else if f64_vals.contains(&incr_b) {
        (incr_b, incr_a)
    } else {
        return None;
    };
    let _ = cur_side;
    let one_is_init = one_side == init_one;
    let one_is_body_const =
        const_defs.get(&one_side).map(|c| *c == 1.0).unwrap_or(false);
    let one_is_outer_const =
        outer_consts.get(&one_side).map(|c| *c == 1.0).unwrap_or(false);
    if !(one_is_init || one_is_body_const || one_is_outer_const) {
        return None;
    }
    // Remove the increment add from binop candidates.
    let mut binops: Vec<(ValueId, ListBinOp, ValueId, ValueId)> = Vec::new();
    for cand in binop_cands {
        if cand.0 == incr_val {
            continue;
        }
        binops.push(cand);
    }

    for node in stmts {
        match &node.op {
            Op::ListGetF64 { index, .. } => {
                if !idx_vals.contains(index) {
                    return None;
                }
            }
            Op::ListReplaceF64 { index, .. } => {
                if !idx_vals.contains(index) {
                    return None;
                }
            }
            _ => {}
        }
    }

    if stores.len() != 1 || binops.len() != 1 {
        return None;
    }
    let (dst, _store_idx, stored_val) = stores[0];
    let (binop_res, binop, bin_a, bin_b) = binops[0];
    if stored_val != binop_res {
        return None;
    }

    let needs_len_conv = match env.get(&count) {
        Some(ValType::I64) => false,
        Some(ValType::F64) => true,
        _ => return None,
    };

    let load_list: HashMap<ValueId, u32> = loads.iter().copied().collect();
    if loads.len() == 2 {
        let lhs = *load_list.get(&bin_a)?;
        let rhs = *load_list.get(&bin_b)?;
        for node in stmts {
            match &node.op {
                Op::VarGetF64(v) if *v == var => {}
                Op::VarGet(v) if *v == var => {}
                Op::CastToNum(a) | Op::CastToNumOrNan(a)
                    if varget_any.contains(a) => {}
                Op::F64ToI64(a) if f64_vals.contains(a) => {}
                Op::ListGetF64 { .. } => {}
                Op::ListReplaceF64 { .. } => {}
                Op::VarSet { var: v, .. } | Op::VarSetF64 { var: v, .. }
                    if *v == var => {}
                op if map_binop(op).is_some() => {}
                Op::ConstF64(_) => {}
                _ => return None,
            }
        }
        // Only consts allowed are the increment's 1.0 (if defined in body).
        for (id, c) in &const_defs {
            if *id == one_side && *c == 1.0 {
                continue;
            }
            return None;
        }
        return Some(LiftPlan {
            kind: LiftKind::Zip {
                dst,
                lhs,
                rhs,
                op: binop,
            },
            needs_len_conv,
        });
    } else if loads.len() == 1 {
        let (loaded, src) = loads[0];
        let scalar: ValueId = if bin_a == loaded {
            bin_b
        } else if bin_b == loaded {
            bin_a
        } else {
            return None;
        };
        let scalar_on_left = bin_a != loaded;
        match binop {
            ListBinOp::Add | ListBinOp::Mul => {}
            ListBinOp::Sub | ListBinOp::Div if scalar_on_left => return None,
            _ => {}
        }
        // Scalar must not be the increment value or index temporaries.
        if scalar == incr_val || f64_vals.contains(&scalar) || idx_vals.contains(&scalar) {
            return None;
        }
        // If scalar is the increment's 1.0 const reused as compute scalar,
        // that's only valid when it is genuinely loop-invariant (it is, 1.0 is
        // constant) — but keep strictness: allow it as hoisted const.
        let hoisted_const: Option<f64> = if let Some(c) = const_defs.get(&scalar) {
            Some(*c)
        } else {
            if def_op.contains_key(&scalar) {
                return None;
            }
            match env.get(&scalar) {
                Some(ValType::F64) => None,
                _ => return None,
            }
        };
        if load_list.contains_key(&scalar) {
            return None;
        }
        for node in stmts {
            match &node.op {
                Op::VarGetF64(v) if *v == var => {}
                Op::VarGet(v) if *v == var => {}
                Op::CastToNum(a) | Op::CastToNumOrNan(a)
                    if varget_any.contains(a) => {}
                Op::F64ToI64(a) if f64_vals.contains(a) => {}
                Op::ListGetF64 { .. } => {}
                Op::ListReplaceF64 { .. } => {}
                Op::VarSet { var: v, .. } | Op::VarSetF64 { var: v, .. }
                    if *v == var => {}
                op if map_binop(op).is_some() => {}
                Op::ConstF64(_) => {}
                _ => return None,
            }
        }
        for (id, _) in &const_defs {
            let is_scalar =
                hoisted_const.is_some() && Some(*id) == Some(scalar);
            let is_one = *id == one_side;
            if !(is_scalar || is_one) {
                return None;
            }
        }
        return Some(LiftPlan {
            kind: LiftKind::MapScalar {
                dst,
                src,
                scalar,
                hoisted_const,
                op: binop,
            },
            needs_len_conv,
        });
    }

    None
}

fn max_defined_in_region(region: &Region, max: &mut u32) {
    for p in &region.params {
        *max = (*max).max(p.id);
    }
    for node in &region.ops {
        for r in &node.results {
            *max = (*max).max(r.id);
        }
        match &node.op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                max_defined_in_region(then_region, max);
                if let Some(er) = else_region {
                    max_defined_in_region(er, max);
                }
            }
            Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
                max_defined_in_region(body, max);
            }
            Op::CtrlForEach { body, .. } => {
                max_defined_in_region(body, max);
            }
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                max_defined_in_region(cond_region, max);
                max_defined_in_region(body_region, max);
            }
            _ => {}
        }
    }
}

fn emit_lift_replacement(
    plan: LiftPlan,
    count: ValueId,
    env: &mut HashMap<ValueId, ValType>,
    const_vals: &mut HashMap<ValueId, f64>,
    next_id: &mut u32,
) -> Vec<OpNode> {
    let mut fresh = || {
        let id = *next_id;
        *next_id = next_id.saturating_add(1);
        id
    };
    let mut replacement: Vec<OpNode> = Vec::new();
    let len_id = if plan.needs_len_conv {
        let id = fresh();
        replacement.push(OpNode::single(
            Op::F64ToI64(count),
            id,
            ValType::I64,
            TypeMask::NUMBER_INT,
        ));
        env.insert(id, ValType::I64);
        id
    } else {
        count
    };
    match plan.kind {
        LiftKind::Zip { dst, lhs, rhs, op } => {
            replacement.push(OpNode::void(Op::ListZip {
                dst,
                lhs,
                rhs,
                op,
                len: len_id,
            }));
        }
        LiftKind::MapScalar {
            dst,
            src,
            scalar,
            hoisted_const,
            op,
        } => {
            let scalar_id = if let Some(c) = hoisted_const {
                let id = fresh();
                replacement.push(OpNode::single(
                    Op::ConstF64(c),
                    id,
                    ValType::F64,
                    TypeMask::from_f64(c),
                ));
                env.insert(id, ValType::F64);
                const_vals.insert(id, c);
                id
            } else {
                scalar
            };
            replacement.push(OpNode::void(Op::ListMapScalar {
                dst,
                src,
                scalar: scalar_id,
                op,
                len: len_id,
            }));
        }
    }
    replacement
}

fn process_region(
    region: &mut Region,
    env: &mut HashMap<ValueId, ValType>,
    const_vals: &mut HashMap<ValueId, f64>,
    next_id: &mut u32,
    lifted: &mut usize,
) {
    for p in &region.params {
        env.insert(p.id, p.ty);
    }
    let mut i = 0;
    while i < region.ops.len() {
        // Attempt lift for empty-carry `CtrlForEach`.
        let plan: Option<LiftPlan> = match &region.ops[i].op {
            Op::CtrlForEach {
                var,
                count,
                init_args,
                body,
            } if init_args.is_empty() => {
                let empty = region.ops[i].results.is_empty();
                try_lift(*var, *count, body, empty, env)
            }
            _ => None,
        };
        if let Some(plan) = plan {
            let count = match &region.ops[i].op {
                Op::CtrlForEach { count, .. } => *count,
                _ => unreachable!(),
            };
            let replacement = emit_lift_replacement(plan, count, env, const_vals, next_id);
            let n_new = replacement.len();
            region.ops.splice(i..i + 1, replacement);
            *lifted += 1;
            i += n_new;
            continue;
        }

        // Attempt affine-induction lift for `CtrlRepeat` preceded by `i = 1.0`.
        // Shape: `VarSet[F64] { var: i, value: %one }` with `%one == 1.0`,
        // immediately followed by `CtrlRepeat { count, init_args: [], body }`.
        let repeat_plan: Option<(LiftPlan, ValueId, VarId, bool, ValueId)> = match &region
            .ops[i]
            .op
        {
            Op::CtrlRepeat {
                count,
                init_args,
                body,
            } if init_args.is_empty() && i > 0 => {
                let empty = region.ops[i].results.is_empty();
                if !empty {
                    None
                } else {
                    match &region.ops[i - 1].op {
                        Op::VarSetF64 { var, value } | Op::VarSet { var, value } => {
                            let is_f64 =
                                matches!(&region.ops[i - 1].op, Op::VarSetF64 { .. });
                            if const_vals.get(value).map(|c| *c == 1.0).unwrap_or(false) {
                                try_lift_repeat(
                                    *var, *count, body, true, *value, env, const_vals,
                                )
                                .map(|plan| (plan, *count, *var, is_f64, *value))
                            } else {
                                None
                            }
                        }
                        _ => None,
                    }
                }
            }
            _ => None,
        };
        if let Some((plan, count, var, init_is_f64, one_id)) = repeat_plan {
            let count_ty = env.get(&count).copied();
            let mut replacement =
                emit_lift_replacement(plan, count, env, const_vals, next_id);
            // Epilogue preserving `i = 1.0 + count` semantics.
            let mut fresh = || {
                let id = *next_id;
                *next_id = next_id.saturating_add(1);
                id
            };
            match count_ty {
                Some(ValType::F64) => {
                    let final_id = fresh();
                    replacement.push(OpNode::single(
                        Op::F64Add(count, one_id),
                        final_id,
                        ValType::F64,
                        TypeMask::NUMBER_REAL,
                    ));
                    env.insert(final_id, ValType::F64);
                    if init_is_f64 {
                        replacement.push(OpNode::void(Op::VarSetF64 {
                            var,
                            value: final_id,
                        }));
                    } else {
                        replacement.push(OpNode::void(Op::VarSet {
                            var,
                            value: final_id,
                        }));
                    }
                }
                Some(ValType::I64) => {
                    let tmp_id = fresh();
                    replacement.push(OpNode::single(
                        Op::I64ToF64(count),
                        tmp_id,
                        ValType::F64,
                        TypeMask::NUMBER_REAL,
                    ));
                    env.insert(tmp_id, ValType::F64);
                    let final_id = fresh();
                    replacement.push(OpNode::single(
                        Op::F64Add(tmp_id, one_id),
                        final_id,
                        ValType::F64,
                        TypeMask::NUMBER_REAL,
                    ));
                    env.insert(final_id, ValType::F64);
                    if init_is_f64 {
                        replacement.push(OpNode::void(Op::VarSetF64 {
                            var,
                            value: final_id,
                        }));
                    } else {
                        replacement.push(OpNode::void(Op::VarSet {
                            var,
                            value: final_id,
                        }));
                    }
                }
                _ => {}
            }
            let n_new = replacement.len();
            region.ops.splice(i..i + 1, replacement);
            *lifted += 1;
            i += n_new;
            continue;
        }

        // Recurse into nested regions (child defs never escape).
        match &mut region.ops[i].op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                let mut child = env.clone();
                let mut child_consts = const_vals.clone();
                process_region(then_region, &mut child, &mut child_consts, next_id, lifted);
                if let Some(er) = else_region {
                    let mut child = env.clone();
                    let mut child_consts = const_vals.clone();
                    process_region(er, &mut child, &mut child_consts, next_id, lifted);
                }
            }
            Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
                let mut child = env.clone();
                let mut child_consts = const_vals.clone();
                process_region(body, &mut child, &mut child_consts, next_id, lifted);
            }
            Op::CtrlForEach { body, .. } => {
                let mut child = env.clone();
                let mut child_consts = const_vals.clone();
                process_region(body, &mut child, &mut child_consts, next_id, lifted);
            }
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                let mut child = env.clone();
                let mut child_consts = const_vals.clone();
                process_region(cond_region, &mut child, &mut child_consts, next_id, lifted);
                let mut child = env.clone();
                let mut child_consts = const_vals.clone();
                process_region(body_region, &mut child, &mut child_consts, next_id, lifted);
            }
            _ => {}
        }
        // Record defs (and constant values) for subsequent induction checks.
        let op_clone = region.ops[i].op.clone();
        let results: Vec<(ValueId, ValType)> =
            region.ops[i].results.iter().map(|r| (r.id, r.ty)).collect();
        for (id, ty) in results {
            env.insert(id, ty);
        }
        if let Op::ConstF64(c) = op_clone {
            if region.ops[i].results.len() == 1 {
                const_vals.insert(region.ops[i].results[0].id, c);
            }
        }
        i += 1;
    }
}

/// Semantic list vectorization.
///
/// Lifts elementwise `CtrlForEach` loops over lists into `ListZip` /
/// `ListMapScalar` vector ops. Also lifts `CtrlRepeat` loops driven by an
/// affine induction variable (`i = 1.0; repeat N { ...; i = i + 1.0 }`).
/// Returns the number of lifted loops and records
/// the `"list_vec"` feature when at least one loop is lifted. Lifted modules
/// verify under `crate::ir::verify_module`.
pub fn run_list_vec(module: &mut Module) -> usize {
    let mut lifted = 0usize;
    for target in &mut module.targets {
        for proc in &mut target.procedures {
            let mut max: u32 = 0;
            for p in &proc.params {
                max = max.max(p.id);
            }
            max_defined_in_region(&proc.body, &mut max);
            let mut next_id = max.saturating_add(1);
            let mut env: HashMap<ValueId, ValType> = HashMap::new();
            for p in &proc.params {
                env.insert(p.id, p.ty);
            }
            let mut const_vals: HashMap<ValueId, f64> = HashMap::new();
            process_region(
                &mut proc.body,
                &mut env,
                &mut const_vals,
                &mut next_id,
                &mut lifted,
            );
        }
        for script in &mut target.scripts {
            let mut max: u32 = 0;
            max_defined_in_region(&script.body, &mut max);
            let mut next_id = max.saturating_add(1);
            let mut env: HashMap<ValueId, ValType> = HashMap::new();
            let mut const_vals: HashMap<ValueId, f64> = HashMap::new();
            process_region(
                &mut script.body,
                &mut env,
                &mut const_vals,
                &mut next_id,
                &mut lifted,
            );
        }
    }
    if lifted > 0 {
        module.add_feature("list_vec");
    }
    lifted
}

fn for_each_operand(op: &Op, f: &mut impl FnMut(ValueId)) {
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
        | Op::Yield(_)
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
        | Op::I64ToF64(v)
        | Op::F64ToI64(v)
        | Op::BoolNot(v)
        | Op::ListGet { index: v, .. }
        | Op::ListGetF64 { index: v, .. }
        | Op::ListDelete { index: v, .. }
        | Op::ListIndexOf { item: v, .. }
        | Op::ListContains { item: v, .. }
        | Op::ListPush { value: v, .. } => {
            f(*v);
        }
        Op::VarSet { value, .. } | Op::VarSetF64 { value, .. } => {
            f(*value);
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
        | Op::BoolOr(a, b)
        | Op::ListReplace { index: a, value: b, .. }
        | Op::ListReplaceF64 { index: a, value: b, .. }
        | Op::ListInsert { index: a, value: b, .. } => {
            f(*a);
            f(*b);
        }
        Op::ListZip { len, .. } => {
            f(*len);
        }
        Op::ListMapScalar { scalar, len, .. } => {
            f(*scalar);
            f(*len);
        }
        Op::CtrlIf { cond, .. } => {
            f(*cond);
        }
        Op::CtrlRepeat {
            count, init_args, ..
        } => {
            f(*count);
            for v in init_args {
                f(*v);
            }
        }
        Op::CtrlForEach {
            count, init_args, ..
        } => {
            f(*count);
            for v in init_args {
                f(*v);
            }
        }
        Op::CtrlWhile { init_args, .. } => {
            for v in init_args {
                f(*v);
            }
        }
        Op::CtrlForever { init_args, .. } => {
            for v in init_args {
                f(*v);
            }
        }
        Op::CtrlYieldValues(v) | Op::CtrlContinue(v) => {
            for x in v {
                f(*x);
            }
        }
        Op::CtrlCall { args, .. }
        | Op::Host { args, .. }
        | Op::ExtCall { args, .. }
        | Op::HostCall { args, .. } => {
            for x in args {
                f(*x);
            }
        }
        Op::CtrlReturn(opt) => {
            if let Some(v) = opt {
                f(*v);
            }
        }
    }
}

fn collect_types_recursive(region: &Region, env: &mut HashMap<ValueId, ValType>) {
    for p in &region.params {
        env.insert(p.id, p.ty);
    }
    for node in &region.ops {
        for r in &node.results {
            env.insert(r.id, r.ty);
        }
        match &node.op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                collect_types_recursive(then_region, env);
                if let Some(er) = else_region {
                    collect_types_recursive(er, env);
                }
            }
            Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
                collect_types_recursive(body, env);
            }
            Op::CtrlForEach { body, .. } => {
                collect_types_recursive(body, env);
            }
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                collect_types_recursive(cond_region, env);
                collect_types_recursive(body_region, env);
            }
            _ => {}
        }
    }
}

fn collect_uses_recursive(region: &Region, uses: &mut HashMap<ValueId, usize>) {
    for node in &region.ops {
        for_each_operand(&node.op, &mut |v| {
            *uses.entry(v).or_insert(0) += 1;
        });
        match &node.op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                collect_uses_recursive(then_region, uses);
                if let Some(er) = else_region {
                    collect_uses_recursive(er, uses);
                }
            }
            Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
                collect_uses_recursive(body, uses);
            }
            Op::CtrlForEach { body, .. } => {
                collect_uses_recursive(body, uses);
            }
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                collect_uses_recursive(cond_region, uses);
                collect_uses_recursive(body_region, uses);
            }
            _ => {}
        }
    }
    for p in &region.params {
        let _ = p;
    }
    // Terminator-carried values in nested regions are operands too, but the
    // loop-region params themselves are definitions, not uses.
}

fn fuse_region(
    region: &mut Region,
    dense: &HashSet<u32>,
    env: &HashMap<ValueId, ValType>,
    global_uses: &HashMap<ValueId, usize>,
    fused: &mut usize,
) {
    let mut i = 0;
    while i < region.ops.len() {
        // Recurse first so nested pairs fuse even if the outer scan removes
        // siblings.
        match &mut region.ops[i].op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                fuse_region(then_region, dense, env, global_uses, fused);
                if let Some(er) = else_region {
                    fuse_region(er, dense, env, global_uses, fused);
                }
            }
            Op::CtrlRepeat { body, .. }
            | Op::CtrlForever { body, .. }
            | Op::CtrlForEach { body, .. } => {
                fuse_region(body, dense, env, global_uses, fused);
            }
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                fuse_region(cond_region, dense, env, global_uses, fused);
                fuse_region(body_region, dense, env, global_uses, fused);
            }
            _ => {}
        }
        let candidate = match &region.ops[i].op {
            Op::ListGet { list, index }
                if dense.contains(list)
                    && env.get(index).copied() == Some(ValType::I64)
                    && region.ops[i].results.len() == 1 =>
            {
                Some((*list, *index, region.ops[i].results[0].id))
            }
            _ => None,
        };
        if let Some((list, index, get_id)) = candidate {
            if global_uses.get(&get_id).copied().unwrap_or(0) == 1 {
                // Find the single CastToNum user in the same region.
                let mut cast_pos: Option<usize> = None;
                for (j, node) in region.ops.iter().enumerate() {
                    if j == i {
                        continue;
                    }
                    if matches!(&node.op, Op::CastToNum(v) if *v == get_id)
                        && node.results.len() == 1
                        && node.results[0].ty == ValType::F64
                    {
                        cast_pos = Some(j);
                        break;
                    }
                }
                if let Some(j) = cast_pos {
                    let cast_results = region.ops[j].results.clone();
                    let cast_source = region.ops[j].source.clone();
                    let new_op = Op::ListGetF64 { list, index };
                    let new_effects = new_op.default_effects();
                    region.ops[j] = OpNode {
                        op: new_op,
                        results: cast_results,
                        effects: new_effects,
                        source: cast_source,
                    };
                    region.ops.remove(i);
                    *fused += 1;
                    // Do not advance `i`; the shifted element needs a scan.
                    continue;
                }
            }
        }
        i += 1;
    }
}

/// Fuse `ListGet` + `CastToNum` into `ListGetF64` for dense numeric lists.
///
/// For lists whose `ListDecl.facts.dense_numeric == true`, rewrites
/// `Op::ListGet { list, index }` (where `index: I64`) followed by
/// `Op::CastToNum(get_res)` into `Op::ListGetF64 { list, index }` reusing the
/// `CastToNum` result id, deleting the `ListGet` when it has no other uses.
/// Returns the number of fused pairs.
pub fn run_fuse_list_numeric(module: &mut Module) -> usize {
    let mut fused = 0usize;
    for target in &mut module.targets {
        let dense: HashSet<u32> = target
            .lists
            .iter()
            .filter(|l| l.facts.dense_numeric)
            .map(|l| l.id)
            .collect();
        if dense.is_empty() {
            continue;
        }
        for proc in &mut target.procedures {
            let mut env: HashMap<ValueId, ValType> = HashMap::new();
            for p in &proc.params {
                env.insert(p.id, p.ty);
            }
            collect_types_recursive(&proc.body, &mut env);
            let mut uses: HashMap<ValueId, usize> = HashMap::new();
            collect_uses_recursive(&proc.body, &mut uses);
            fuse_region(&mut proc.body, &dense, &env, &uses, &mut fused);
        }
        for script in &mut target.scripts {
            let mut env: HashMap<ValueId, ValType> = HashMap::new();
            collect_types_recursive(&script.body, &mut env);
            let mut uses: HashMap<ValueId, usize> = HashMap::new();
            collect_uses_recursive(&script.body, &mut uses);
            fuse_region(&mut script.body, &dense, &env, &uses, &mut fused);
        }
    }
    fused
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::ir::{
        HatKind, ListDecl, Script, Target, TargetKind, VarDecl, VariableScope, VarFacts,
        YieldKind,
    };
    use crate::ir::{ListFacts, verify_module};

    fn var_decl(id: VarId) -> VarDecl {
        VarDecl {
            id,
            scratch_id: format!("v{id}"),
            name: format!("v{id}"),
            scope: VariableScope::Global,
            initial_number: 0.0,
            facts: VarFacts {
                type_mask: TypeMask::NUMBER_REAL,
                ..Default::default()
            },
        }
    }

    fn list_decl(id: u32, name: &str) -> ListDecl {
        ListDecl {
            id,
            scratch_id: format!("l_{name}"),
            name: name.to_string(),
            scope: VariableScope::Global,
            initial_numbers: vec![1.0, 2.0, 3.0, 4.0],
            facts: ListFacts {
                elem_mask: TypeMask::NUMBER_REAL,
                dense_numeric: true,
                ..Default::default()
            },
        }
    }

    fn script(body: Region, may_yield: bool) -> Script {
        Script {
            id: 0,
            hat: HatKind::GreenFlag,
            restart_existing: false,
            edge_activated: false,
            single_spawn: false,
            warp: false,
            may_yield,
            body,
            source: None,
        }
    }

    fn wrap_target(variables: Vec<VarDecl>, lists: Vec<ListDecl>, scripts: Vec<Script>) -> Module {
        let mut m = Module::empty("list_vec_test");
        m.targets.push(Target {
            id: 0,
            kind: TargetKind::Stage,
            name: "Stage".to_string(),
            variables,
            lists,
            procedures: Vec::new(),
            scripts,
        });
        m
    }

    fn foreach_body(ops: Vec<OpNode>) -> Region {
        Region {
            params: Vec::new(),
            ops,
        }
    }

    #[test]
    fn lifts_zip_add() {
        // C[i] = A[i] + B[i]
        let body = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ConstF64(4.0), 0, ValType::F64, TypeMask::NUMBER_POS_INT),
                OpNode::void(Op::CtrlForEach {
                    var: 0,
                    count: 0,
                    init_args: Vec::new(),
                    body: foreach_body(vec![
                        OpNode::single(
                            Op::VarGetF64(0),
                            1,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::single(
                            Op::F64ToI64(1),
                            2,
                            ValType::I64,
                            TypeMask::NUMBER_POS_INT,
                        ),
                        OpNode::single(
                            Op::ListGetF64 { list: 0, index: 2 },
                            3,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::single(
                            Op::ListGetF64 { list: 1, index: 2 },
                            4,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::single(
                            Op::F64Add(3, 4),
                            5,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::void(Op::ListReplaceF64 {
                            list: 2,
                            index: 2,
                            value: 5,
                        }),
                        OpNode::void(Op::CtrlContinue(Vec::new())),
                    ]),
                }),
            ],
        };
        let mut m = wrap_target(
            vec![var_decl(0)],
            vec![list_decl(0, "a"), list_decl(1, "b"), list_decl(2, "c")],
            vec![script(body, false)],
        );
        verify_module(&m).expect("precondition verifies");
        let n = run_list_vec(&mut m);
        assert_eq!(n, 1);
        assert!(m.features.iter().any(|f| f == "list_vec"));
        verify_module(&m).expect("lifted module verifies");
        let ops = &m.targets[0].scripts[0].body.ops;
        assert_eq!(ops.len(), 3, "const + len conv + zip, got {ops:?}");
        assert!(matches!(ops[1].op, Op::F64ToI64(0)));
        match &ops[2].op {
            Op::ListZip {
                dst,
                lhs,
                rhs,
                op,
                len,
            } => {
                assert_eq!((*dst, *lhs, *rhs), (2, 0, 1));
                assert_eq!(*op, ListBinOp::Add);
                assert_eq!(*len, ops[1].results[0].id);
            }
            other => panic!("expected ListZip, got {other:?}"),
        }
    }

    #[test]
    fn lifts_map_scalar_mul() {
        // C[i] = A[i] * 2.0, scalar hoisted before the loop.
        let body = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ConstF64(4.0), 0, ValType::F64, TypeMask::NUMBER_POS_INT),
                OpNode::single(Op::ConstF64(2.0), 1, ValType::F64, TypeMask::NUMBER_POS_INT),
                OpNode::void(Op::CtrlForEach {
                    var: 0,
                    count: 0,
                    init_args: Vec::new(),
                    body: foreach_body(vec![
                        OpNode::single(
                            Op::VarGetF64(0),
                            2,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::single(
                            Op::F64ToI64(2),
                            3,
                            ValType::I64,
                            TypeMask::NUMBER_POS_INT,
                        ),
                        OpNode::single(
                            Op::ListGetF64 { list: 0, index: 3 },
                            4,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::single(
                            Op::F64Mul(4, 1),
                            5,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::void(Op::ListReplaceF64 {
                            list: 1,
                            index: 3,
                            value: 5,
                        }),
                        OpNode::void(Op::CtrlContinue(Vec::new())),
                    ]),
                }),
            ],
        };
        let mut m = wrap_target(
            vec![var_decl(0)],
            vec![list_decl(0, "a"), list_decl(1, "c")],
            vec![script(body, false)],
        );
        verify_module(&m).expect("precondition verifies");
        let n = run_list_vec(&mut m);
        assert_eq!(n, 1);
        assert!(m.features.iter().any(|f| f == "list_vec"));
        verify_module(&m).expect("lifted module verifies");
        let ops = &m.targets[0].scripts[0].body.ops;
        assert_eq!(ops.len(), 4, "2 consts + len conv + map, got {ops:?}");
        match &ops[3].op {
            Op::ListMapScalar {
                dst,
                src,
                scalar,
                op,
                len,
            } => {
                assert_eq!((*dst, *src), (1, 0));
                assert_eq!(*op, ListBinOp::Mul);
                assert_eq!(*scalar, 1);
                assert_eq!(*len, ops[2].results[0].id);
            }
            other => panic!("expected ListMapScalar, got {other:?}"),
        }
    }

    #[test]
    fn does_not_lift_yield_or_push_loops() {
        // Loop 1: same zip shape but with a scheduler yield inside.
        let yield_loop = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ConstF64(4.0), 0, ValType::F64, TypeMask::NUMBER_POS_INT),
                OpNode::void(Op::CtrlForEach {
                    var: 0,
                    count: 0,
                    init_args: Vec::new(),
                    body: foreach_body(vec![
                        OpNode::single(
                            Op::VarGetF64(0),
                            1,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::single(
                            Op::F64ToI64(1),
                            2,
                            ValType::I64,
                            TypeMask::NUMBER_POS_INT,
                        ),
                        OpNode::single(
                            Op::ListGetF64 { list: 0, index: 2 },
                            3,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::single(
                            Op::ListGetF64 { list: 1, index: 2 },
                            4,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::single(
                            Op::F64Add(3, 4),
                            5,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::void(Op::Yield(YieldKind::Loop)),
                        OpNode::void(Op::ListReplaceF64 {
                            list: 2,
                            index: 2,
                            value: 5,
                        }),
                        OpNode::void(Op::CtrlContinue(Vec::new())),
                    ]),
                }),
            ],
        };
        // Loop 2: same zip shape but with a list resize (push) inside.
        let push_loop = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ConstF64(4.0), 10, ValType::F64, TypeMask::NUMBER_POS_INT),
                OpNode::void(Op::CtrlForEach {
                    var: 0,
                    count: 10,
                    init_args: Vec::new(),
                    body: foreach_body(vec![
                        OpNode::single(
                            Op::VarGetF64(0),
                            11,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::single(
                            Op::F64ToI64(11),
                            12,
                            ValType::I64,
                            TypeMask::NUMBER_POS_INT,
                        ),
                        OpNode::single(
                            Op::ListGetF64 { list: 0, index: 12 },
                            13,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::single(
                            Op::ListGetF64 { list: 1, index: 12 },
                            14,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::single(
                            Op::F64Add(13, 14),
                            15,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::void(Op::ListPush { list: 2, value: 15 }),
                        OpNode::void(Op::ListReplaceF64 {
                            list: 2,
                            index: 12,
                            value: 15,
                        }),
                        OpNode::void(Op::CtrlContinue(Vec::new())),
                    ]),
                }),
            ],
        };
        let mut s0 = script(yield_loop, true);
        s0.id = 0;
        let mut s1 = script(push_loop, false);
        s1.id = 1;
        let mut m = wrap_target(
            vec![var_decl(0)],
            vec![list_decl(0, "a"), list_decl(1, "b"), list_decl(2, "c")],
            vec![s0, s1],
        );
        verify_module(&m).expect("precondition verifies");
        let n = run_list_vec(&mut m);
        assert_eq!(n, 0, "yield/push loops must not lift");
        assert!(!m.features.iter().any(|f| f == "list_vec"));
        verify_module(&m).expect("unlifted module still verifies");
        for script in &m.targets[0].scripts {
            assert!(
                script
                    .body
                    .ops
                    .iter()
                    .any(|o| matches!(o.op, Op::CtrlForEach { .. })),
                "loop must remain a CtrlForEach"
            );
        }
    }

    #[test]
    fn lifts_inside_nested_control_and_reuses_i64_count() {
        // Count already I64 (ListLen) is reused directly as `len`.
        // The loop sits inside a CtrlIf to exercise recursive walking.
        let inner = foreach_body(vec![
            OpNode::single(Op::VarGetF64(0), 2, ValType::F64, TypeMask::NUMBER_REAL),
            OpNode::single(Op::F64ToI64(2), 3, ValType::I64, TypeMask::NUMBER_POS_INT),
            OpNode::single(
                Op::ListGetF64 { list: 0, index: 3 },
                4,
                ValType::F64,
                TypeMask::NUMBER_REAL,
            ),
            OpNode::single(
                Op::ListGetF64 { list: 1, index: 3 },
                5,
                ValType::F64,
                TypeMask::NUMBER_REAL,
            ),
            OpNode::single(Op::F64Sub(4, 5), 6, ValType::F64, TypeMask::NUMBER_REAL),
            OpNode::void(Op::ListReplaceF64 {
                list: 2,
                index: 3,
                value: 6,
            }),
            OpNode::void(Op::CtrlContinue(Vec::new())),
        ]);
        let foreach = OpNode::void(Op::CtrlForEach {
            var: 0,
            count: 1,
            init_args: Vec::new(),
            body: inner,
        });
        let then_region = Region {
            params: Vec::new(),
            ops: vec![
                foreach,
                OpNode::void(Op::CtrlYieldValues(Vec::new())),
            ],
        };
        let body = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ListLen(0), 1, ValType::I64, TypeMask::NUMBER_POS_INT),
                OpNode::single(Op::ConstBool(true), 7, ValType::Bool, TypeMask::BOOLEAN),
                OpNode::new(
                    Op::CtrlIf {
                        cond: 7,
                        then_region,
                        else_region: None,
                    },
                    Vec::new(),
                ),
            ],
        };
        let mut m = wrap_target(
            vec![var_decl(0)],
            vec![list_decl(0, "a"), list_decl(1, "b"), list_decl(2, "c")],
            vec![script(body, false)],
        );
        verify_module(&m).expect("precondition verifies");
        let n = run_list_vec(&mut m);
        assert_eq!(n, 1);
        verify_module(&m).expect("lifted module verifies");
        // I64 count reused: no F64ToI64 emitted, single ListZip in then_region.
        let outer = &m.targets[0].scripts[0].body.ops;
        let then_ops = match &outer[2].op {
            Op::CtrlIf { then_region, .. } => &then_region.ops,
            other => panic!("expected CtrlIf, got {other:?}"),
        };
        assert_eq!(then_ops.len(), 2, "zip + terminator, got {then_ops:?}");
        match &then_ops[0].op {
            Op::ListZip { len, op, .. } => {
                assert_eq!(*len, 1);
                assert_eq!(*op, ListBinOp::Sub);
            }
            other => panic!("expected ListZip, got {other:?}"),
        }
    }

    #[test]
    fn hoists_in_body_scalar_const() {
        // Scalar constant defined inside the loop body is hoisted.
        let body = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ConstF64(4.0), 0, ValType::F64, TypeMask::NUMBER_POS_INT),
                OpNode::void(Op::CtrlForEach {
                    var: 0,
                    count: 0,
                    init_args: Vec::new(),
                    body: foreach_body(vec![
                        OpNode::single(
                            Op::VarGetF64(0),
                            2,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::single(
                            Op::F64ToI64(2),
                            3,
                            ValType::I64,
                            TypeMask::NUMBER_POS_INT,
                        ),
                        OpNode::single(
                            Op::ListGetF64 { list: 0, index: 3 },
                            4,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::single(
                            Op::ConstF64(2.0),
                            8,
                            ValType::F64,
                            TypeMask::NUMBER_POS_INT,
                        ),
                        OpNode::single(
                            Op::F64Mul(4, 8),
                            5,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::void(Op::ListReplaceF64 {
                            list: 1,
                            index: 3,
                            value: 5,
                        }),
                        OpNode::void(Op::CtrlContinue(Vec::new())),
                    ]),
                }),
            ],
        };
        let mut m = wrap_target(
            vec![var_decl(0)],
            vec![list_decl(0, "a"), list_decl(1, "c")],
            vec![script(body, false)],
        );
        verify_module(&m).expect("precondition verifies");
        let n = run_list_vec(&mut m);
        assert_eq!(n, 1);
        verify_module(&m).expect("lifted module verifies");
        let ops = &m.targets[0].scripts[0].body.ops;
        assert_eq!(ops.len(), 4, "const + len + scalar + map, got {ops:?}");
        match &ops[3].op {
            Op::ListMapScalar { op, .. } => assert_eq!(*op, ListBinOp::Mul),
            other => panic!("expected ListMapScalar, got {other:?}"),
        }
    }

    #[test]
    fn rejects_variant_scalar_and_multi_store() {
        // Scalar computed from the loaded element is loop-variant: no lift.
        let variant = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ConstF64(4.0), 0, ValType::F64, TypeMask::NUMBER_POS_INT),
                OpNode::void(Op::CtrlForEach {
                    var: 0,
                    count: 0,
                    init_args: Vec::new(),
                    body: foreach_body(vec![
                        OpNode::single(
                            Op::VarGetF64(0),
                            1,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::single(
                            Op::F64ToI64(1),
                            2,
                            ValType::I64,
                            TypeMask::NUMBER_POS_INT,
                        ),
                        OpNode::single(
                            Op::ListGetF64 { list: 0, index: 2 },
                            3,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::single(
                            Op::F64Add(3, 3),
                            4,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::single(
                            Op::F64Add(4, 3),
                            5,
                            ValType::F64,
                            TypeMask::NUMBER_REAL,
                        ),
                        OpNode::void(Op::ListReplaceF64 {
                            list: 2,
                            index: 2,
                            value: 5,
                        }),
                        OpNode::void(Op::CtrlContinue(Vec::new())),
                    ]),
                }),
            ],
        };
        let mut m = wrap_target(
            vec![var_decl(0)],
            vec![list_decl(0, "a"), list_decl(1, "b"), list_decl(2, "c")],
            vec![script(variant, false)],
        );
        verify_module(&m).expect("precondition verifies");
        let n = run_list_vec(&mut m);
        assert_eq!(n, 0, "variant/multi-op loop must not lift");
        assert!(!m.features.iter().any(|f| f == "list_vec"));
        verify_module(&m).expect("still verifies");
    }

    #[test]
    fn lifts_repeat_affine_zip() {
        let repeat_body = foreach_body(vec![
            OpNode::single(
                Op::VarGetF64(0),
                1,
                ValType::F64,
                TypeMask::NUMBER_REAL,
            ),
            OpNode::single(
                Op::F64ToI64(1),
                2,
                ValType::I64,
                TypeMask::NUMBER_POS_INT,
            ),
            OpNode::single(
                Op::ListGetF64 { list: 0, index: 2 },
                3,
                ValType::F64,
                TypeMask::NUMBER_REAL,
            ),
            OpNode::single(
                Op::ListGetF64 { list: 1, index: 2 },
                4,
                ValType::F64,
                TypeMask::NUMBER_REAL,
            ),
            OpNode::single(
                Op::F64Add(3, 4),
                5,
                ValType::F64,
                TypeMask::NUMBER_REAL,
            ),
            OpNode::void(Op::ListReplaceF64 {
                list: 2,
                index: 2,
                value: 5,
            }),
            OpNode::single(
                Op::VarGetF64(0),
                6,
                ValType::F64,
                TypeMask::NUMBER_REAL,
            ),
            OpNode::single(
                Op::ConstF64(1.0),
                7,
                ValType::F64,
                TypeMask::NUMBER_POS_INT,
            ),
            OpNode::single(
                Op::F64Add(6, 7),
                8,
                ValType::F64,
                TypeMask::NUMBER_REAL,
            ),
            OpNode::void(Op::VarSetF64 { var: 0, value: 8 }),
            OpNode::void(Op::CtrlContinue(Vec::new())),
        ]);
        let body = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ConstF64(4.0), 0, ValType::F64, TypeMask::NUMBER_POS_INT),
                OpNode::single(Op::ConstF64(1.0), 10, ValType::F64, TypeMask::NUMBER_POS_INT),
                OpNode::void(Op::VarSetF64 { var: 0, value: 10 }),
                OpNode::void(Op::CtrlRepeat {
                    count: 0,
                    init_args: Vec::new(),
                    body: repeat_body,
                }),
            ],
        };
        let mut m = wrap_target(
            vec![var_decl(0)],
            vec![list_decl(0, "a"), list_decl(1, "b"), list_decl(2, "c")],
            vec![script(body, false)],
        );
        verify_module(&m).expect("precondition verifies");
        let n = run_list_vec(&mut m);
        assert_eq!(n, 1, "repeat affine loop must lift");
        verify_module(&m).expect("lifted module verifies");
        let ops = &m.targets[0].scripts[0].body.ops;
        assert!(
            !ops.iter().any(|o| matches!(o.op, Op::CtrlRepeat { .. })),
            "CtrlRepeat must be gone, got {ops:?}"
        );
        assert!(
            ops.iter()
                .any(|o| matches!(o.op, Op::ListZip { dst: 2, lhs: 0, rhs: 1, .. })),
            "expected ListZip dst=2 lhs=0 rhs=1, got {ops:?}"
        );
    }

    #[test]
    fn fuse_list_numeric_dense_only() {
        let mut lists = vec![list_decl(0, "dense"), list_decl(1, "sparse")];
        lists[1].facts.dense_numeric = false;
        let body = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ConstI64(1), 0, ValType::I64, TypeMask::NUMBER_POS_INT),
                OpNode::single(
                    Op::ListGet { list: 0, index: 0 },
                    1,
                    ValType::Any,
                    TypeMask::ANY,
                ),
                OpNode::single(Op::CastToNum(1), 2, ValType::F64, TypeMask::NUMBER_REAL),
                OpNode::single(
                    Op::ListGet { list: 1, index: 0 },
                    3,
                    ValType::Any,
                    TypeMask::ANY,
                ),
                OpNode::single(Op::CastToNum(3), 4, ValType::F64, TypeMask::NUMBER_REAL),
            ],
        };
        let mut m = wrap_target(vec![], lists, vec![script(body, false)]);
        verify_module(&m).expect("precondition verifies");
        let n = run_fuse_list_numeric(&mut m);
        assert_eq!(n, 1, "only dense pair fuses");
        verify_module(&m).expect("fused module verifies");
        let ops = &m.targets[0].scripts[0].body.ops;
        assert!(
            !ops.iter().any(|o| matches!(&o.op, Op::ListGet { list: 0, .. })),
            "dense ListGet must be gone, got {ops:?}"
        );
        assert!(
            ops.iter().any(|o| matches!(&o.op, Op::ListGetF64 { list: 0, .. })
                && o.results.iter().any(|r| r.id == 2)),
            "expected ListGetF64 defining %2, got {ops:?}"
        );
        assert!(
            ops.iter().any(|o| matches!(&o.op, Op::ListGet { list: 1, .. })),
            "non-dense ListGet must remain, got {ops:?}"
        );
        assert!(
            ops.iter().any(|o| matches!(&o.op, Op::CastToNum(3))),
            "non-dense CastToNum must remain, got {ops:?}"
        );
    }
}
