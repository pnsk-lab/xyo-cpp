//! Integer promotion & interval analysis.
//!
//! Tracks known integer intervals `(min, max)` for SSA values and folds them
//! into [`VarDecl`](crate::ir::VarDecl) / [`ListDecl`](crate::ir::ListDecl)
//! facts. Redundant `F64Floor` / `F64Ceil` / `F64Round` ops over proven
//! integers are eliminated by remapping their uses to the operand.
//!
//! Interval sources (inspired by `xyo-cpp/src/mlir/ir.hpp`):
//! `ConstF64` with an exact integer value, `ConstI64`, `I64Add` / `Sub` /
//! `Mul`, `F64Add` / `Sub` / `Mul` on integer-ranged operands, `I64ToF64`,
//! `F64ToI64`, `ListLen` -> `[0, i64::MAX]`, and `VarGetF64` when the variable
//! already has a proven range.

use std::collections::{HashMap, HashSet};

use crate::ir::{ListId, Module, Op, Region, TypeMask, ValueId, VarId};

type Interval = (i64, i64);

fn as_exact_int(v: f64) -> Option<i64> {
    if !v.is_finite() || v.fract() != 0.0 {
        return None;
    }
    if v < i64::MIN as f64 || v > i64::MAX as f64 {
        return None;
    }
    Some(v as i64)
}

fn add_iv(a: Interval, b: Interval) -> Interval {
    (
        a.0.saturating_add(b.0),
        a.1.saturating_add(b.1),
    )
}

fn sub_iv(a: Interval, b: Interval) -> Interval {
    (
        a.0.saturating_sub(b.1),
        a.1.saturating_sub(b.0),
    )
}

fn mul_iv(a: Interval, b: Interval) -> Interval {
    let p = [
        a.0.saturating_mul(b.0),
        a.0.saturating_mul(b.1),
        a.1.saturating_mul(b.0),
        a.1.saturating_mul(b.1),
    ];
    (*p.iter().min().unwrap(), *p.iter().max().unwrap())
}

fn infer_op(
    op: &Op,
    env: &HashMap<ValueId, Interval>,
    var_ranges: &HashMap<VarId, Interval>,
) -> Option<Interval> {
    match op {
        Op::ConstF64(f) => as_exact_int(*f).map(|i| (i, i)),
        Op::ConstI64(i) => Some((*i, *i)),
        Op::I64Add(a, b) | Op::F64Add(a, b) => {
            let x = env.get(a)?;
            let y = env.get(b)?;
            Some(add_iv(*x, *y))
        }
        Op::I64Sub(a, b) | Op::F64Sub(a, b) => {
            let x = env.get(a)?;
            let y = env.get(b)?;
            Some(sub_iv(*x, *y))
        }
        Op::I64Mul(a, b) | Op::F64Mul(a, b) => {
            let x = env.get(a)?;
            let y = env.get(b)?;
            Some(mul_iv(*x, *y))
        }
        Op::I64ToF64(v) | Op::F64ToI64(v) => env.get(v).copied(),
        // `floor` / `ceil` / `round` of a proven integer is the identity.
        Op::F64Floor(v) | Op::F64Ceil(v) | Op::F64Round(v) => env.get(v).copied(),
        Op::ListLen(_) => Some((0, i64::MAX)),
        Op::VarGetF64(var) => var_ranges.get(var).copied(),
        _ => None,
    }
}

fn walk_infer(
    region: &Region,
    env: &mut HashMap<ValueId, Interval>,
    var_ranges: &HashMap<VarId, Interval>,
) {
    for node in &region.ops {
        if let Some(iv) = infer_op(&node.op, env, var_ranges) {
            for res in &node.results {
                env.insert(res.id, iv);
            }
        }
        match &node.op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                let mut child = env.clone();
                walk_infer(then_region, &mut child, var_ranges);
                if let Some(er) = else_region {
                    let mut child = env.clone();
                    walk_infer(er, &mut child, var_ranges);
                }
            }
            Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
                let mut child = env.clone();
                walk_infer(body, &mut child, var_ranges);
            }
            Op::CtrlForEach { body, .. } => {
                let mut child = env.clone();
                walk_infer(body, &mut child, var_ranges);
            }
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                let mut child = env.clone();
                walk_infer(cond_region, &mut child, var_ranges);
                let mut child = env.clone();
                walk_infer(body_region, &mut child, var_ranges);
            }
            _ => {}
        }
    }
}

fn collect_var_stores(region: &Region, out: &mut Vec<(VarId, ValueId)>) {
    for node in &region.ops {
        match &node.op {
            Op::VarSet { var, value } | Op::VarSetF64 { var, value } => {
                out.push((*var, *value));
            }
            _ => {}
        }
        match &node.op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                collect_var_stores(then_region, out);
                if let Some(er) = else_region {
                    collect_var_stores(er, out);
                }
            }
            Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
                collect_var_stores(body, out);
            }
            Op::CtrlForEach { body, .. } => collect_var_stores(body, out),
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                collect_var_stores(cond_region, out);
                collect_var_stores(body_region, out);
            }
            _ => {}
        }
    }
}

fn collect_list_stores(region: &Region, out: &mut Vec<(ListId, ValueId)>) {
    for node in &region.ops {
        match &node.op {
            Op::ListReplace { list, value, .. }
            | Op::ListReplaceF64 { list, value, .. }
            | Op::ListPush { list, value } => {
                out.push((*list, *value));
            }
            Op::ListInsert { list, value, .. } => {
                out.push((*list, *value));
            }
            _ => {}
        }
        match &node.op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                collect_list_stores(then_region, out);
                if let Some(er) = else_region {
                    collect_list_stores(er, out);
                }
            }
            Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
                collect_list_stores(body, out);
            }
            Op::CtrlForEach { body, .. } => collect_list_stores(body, out),
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                collect_list_stores(cond_region, out);
                collect_list_stores(body_region, out);
            }
            _ => {}
        }
    }
}

/// Per script/procedure SSA interval environment.
struct BodyEnvs {
    proc_envs: Vec<HashMap<ValueId, Interval>>,
    script_envs: Vec<HashMap<ValueId, Interval>>,
}

fn compute_envs(
    procs: &[crate::ir::Procedure],
    scripts: &[crate::ir::Script],
    var_ranges: &HashMap<VarId, Interval>,
) -> BodyEnvs {
    let mut proc_envs = Vec::with_capacity(procs.len());
    let mut script_envs = Vec::with_capacity(scripts.len());
    for proc_ in procs {
        let mut env = HashMap::new();
        walk_infer(&proc_.body, &mut env, var_ranges);
        proc_envs.push(env);
    }
    for script in scripts {
        let mut env = HashMap::new();
        walk_infer(&script.body, &mut env, var_ranges);
        script_envs.push(env);
    }
    BodyEnvs {
        proc_envs,
        script_envs,
    }
}

fn remap_region(region: &mut Region, map: &HashMap<ValueId, ValueId>) {
    if map.is_empty() {
        return;
    }
    for node in &mut region.ops {
        remap_op(&mut node.op, map);
        match &mut node.op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                remap_region(then_region, map);
                if let Some(er) = else_region {
                    remap_region(er, map);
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

fn remap_op(op: &mut Op, map: &HashMap<ValueId, ValueId>) {
    let one = |v: &mut ValueId| {
        if let Some(r) = map.get(v) {
            *v = *r;
        }
    };
    let many = |vals: &mut Vec<ValueId>| {
        for v in vals.iter_mut() {
            if let Some(r) = map.get(v) {
                *v = *r;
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
        | Op::ListLen(_)
        | Op::ListContents(_)
        | Op::ListDeleteAll { .. }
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
        | Op::ListDelete { index: v, .. }
        | Op::ListIndexOf { item: v, .. }
        | Op::ListContains { item: v, .. }
        | Op::ListGet { index: v, .. }
        | Op::ListGetF64 { index: v, .. } => one(v),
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
            one(a);
            one(b);
        }
        Op::VarSet { value, .. } | Op::VarSetF64 { value, .. } => one(value),
        Op::ListPush { value, .. } => one(value),
        Op::ListReplace { index, value, .. } | Op::ListReplaceF64 { index, value, .. } => {
            one(index);
            one(value);
        }
        Op::ListInsert { index, value, .. } => {
            one(index);
            one(value);
        }
        Op::Host { args, .. } | Op::ExtCall { args, .. } => many(args),
        Op::ListZip { len, .. } => one(len),
        Op::ListMapScalar { scalar, len, .. } => {
            one(scalar);
            one(len);
        }
        Op::CtrlIf { cond, .. } => one(cond),
        Op::CtrlRepeat {
            count, init_args, ..
        } => {
            one(count);
            many(init_args);
        }
        Op::CtrlForEach {
            count, init_args, ..
        } => {
            one(count);
            many(init_args);
        }
        Op::CtrlWhile { init_args, .. } | Op::CtrlForever { init_args, .. } => {
            many(init_args);
        }
        Op::CtrlYieldValues(vals) | Op::CtrlContinue(vals) => many(vals),
        Op::CtrlCall { args, .. } | Op::HostCall { args, .. } => many(args),
        Op::CtrlReturn(v) => {
            if let Some(v) = v {
                one(v);
            }
        }
    }
}

/// Collect `result -> operand` remaps for redundant Floor/Ceil/Round ops,
/// threading SSA intervals through the region tree exactly like `walk_infer`
/// so values defined inside nested regions are visible to later ops there.
fn collect_redundant(
    region: &Region,
    env: &mut HashMap<ValueId, Interval>,
    var_ranges: &HashMap<VarId, Interval>,
    out: &mut HashMap<ValueId, ValueId>,
) {
    for node in &region.ops {
        if let Op::F64Floor(x) | Op::F64Ceil(x) | Op::F64Round(x) = &node.op {
            if env.get(x).is_some() && node.results.len() == 1 {
                out.insert(node.results[0].id, *x);
            }
        }
        if let Some(iv) = infer_op(&node.op, env, var_ranges) {
            for res in &node.results {
                env.insert(res.id, iv);
            }
        }
        match &node.op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                let mut child = env.clone();
                collect_redundant(then_region, &mut child, var_ranges, out);
                if let Some(er) = else_region {
                    let mut child = env.clone();
                    collect_redundant(er, &mut child, var_ranges, out);
                }
            }
            Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
                let mut child = env.clone();
                collect_redundant(body, &mut child, var_ranges, out);
            }
            Op::CtrlForEach { body, .. } => {
                let mut child = env.clone();
                collect_redundant(body, &mut child, var_ranges, out);
            }
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                let mut child = env.clone();
                collect_redundant(cond_region, &mut child, var_ranges, out);
                let mut child = env.clone();
                collect_redundant(body_region, &mut child, var_ranges, out);
            }
            _ => {}
        }
    }
}

fn remove_redundant(region: &mut Region, redundant: &HashSet<ValueId>) -> usize {
    let mut removed = 0;
    region.ops.retain(|node| {
        let drop_it = matches!(
            &node.op,
            Op::F64Floor(_) | Op::F64Ceil(_) | Op::F64Round(_)
        ) && node.results.len() == 1
            && redundant.contains(&node.results[0].id);
        if drop_it {
            removed += 1;
            false
        } else {
            true
        }
    });
    for node in &mut region.ops {
        match &mut node.op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                removed += remove_redundant(then_region, redundant);
                if let Some(er) = else_region {
                    removed += remove_redundant(er, redundant);
                }
            }
            Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
                removed += remove_redundant(body, redundant);
            }
            Op::CtrlForEach { body, .. } => removed += remove_redundant(body, redundant),
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                removed += remove_redundant(cond_region, redundant);
                removed += remove_redundant(body_region, redundant);
            }
            _ => {}
        }
    }
    removed
}

/// Integer promotion & interval analysis.
///
/// See the module docs for the tracked ops. Sets `VarDecl.facts.int_range`
/// (+ narrows the type mask to `NUMBER_INT`), `ListDecl.facts.elem_int_range`
/// (+ `dense_numeric`), and eliminates redundant `F64Floor` / `F64Ceil` /
/// `F64Round` ops. Returns the number of fact updates plus eliminated ops.
pub fn run_int_range(module: &mut Module) -> usize {
    let mut count = 0;
    for target in &mut module.targets {
        // Seed ranges from facts already present on the module.
        let mut var_ranges: HashMap<VarId, Interval> = HashMap::new();
        for decl in &target.variables {
            if let Some(iv) = decl.facts.int_range {
                var_ranges.insert(decl.id, iv);
            }
        }

        // Pass 1: SSA intervals without newly proven var ranges.
        let pass1 = compute_envs(&target.procedures, &target.scripts, &var_ranges);

        // Per-body store ownership: recompute per-body store lists so a
        // ValueId is always resolved in the body that defines it.
        let mut var_store_lists: Vec<Vec<(VarId, ValueId)>> = Vec::new();
        for proc_ in &target.procedures {
            let mut s = Vec::new();
            collect_var_stores(&proc_.body, &mut s);
            var_store_lists.push(s);
        }
        for script in &target.scripts {
            let mut s = Vec::new();
            collect_var_stores(&script.body, &mut s);
            var_store_lists.push(s);
        }
        let all_envs: Vec<&HashMap<ValueId, Interval>> = pass1
            .proc_envs
            .iter()
            .chain(pass1.script_envs.iter())
            .collect();

        // Prove variable ranges.
        let mut proven_vars: Vec<(VarId, Interval)> = Vec::new();
        for decl in &target.variables {
            if decl.facts.is_cloud || decl.facts.is_monitored_slider {
                continue;
            }
            let init = match as_exact_int(decl.initial_number) {
                Some(i) => i,
                None => continue,
            };
            let mut lo = init;
            let mut hi = init;
            let mut ok = true;
            // Every store to this var across the whole target must be a
            // known integer.
            for (bi, stores) in var_store_lists.iter().enumerate() {
                let env = all_envs[bi];
                for (var, value) in stores {
                    if *var != decl.id {
                        continue;
                    }
                    match env.get(value) {
                        Some((a, b)) => {
                            lo = lo.min(*a);
                            hi = hi.max(*b);
                        }
                        None => {
                            ok = false;
                            break;
                        }
                    }
                }
                if !ok {
                    break;
                }
            }
            if !ok {
                continue;
            }
            proven_vars.push((decl.id, (lo, hi)));
        }
        for (var, iv) in proven_vars {
            if let Some(decl) = target.variables.iter_mut().find(|v| v.id == var) {
                let changed_range = decl.facts.int_range != Some(iv);
                if changed_range {
                    decl.facts.int_range = Some(iv);
                    count += 1;
                }
                let narrowed = if decl.facts.type_mask == TypeMask::NONE {
                    TypeMask::NUMBER_INT
                } else {
                    decl.facts.type_mask & TypeMask::NUMBER_INT
                };
                if narrowed != TypeMask::NONE && narrowed != decl.facts.type_mask {
                    decl.facts.type_mask = narrowed;
                    if !changed_range {
                        count += 1;
                    }
                } else if changed_range && decl.facts.type_mask == TypeMask::NONE {
                    decl.facts.type_mask = TypeMask::NUMBER_INT;
                }
                var_ranges.insert(var, iv);
            }
        }

        // Pass 2: SSA intervals with proven var ranges (for lists + floor).
        let pass2 = compute_envs(&target.procedures, &target.scripts, &var_ranges);
        let all_envs2: Vec<&HashMap<ValueId, Interval>> = pass2
            .proc_envs
            .iter()
            .chain(pass2.script_envs.iter())
            .collect();
        let mut list_store_lists: Vec<Vec<(ListId, ValueId)>> = Vec::new();
        for proc_ in &target.procedures {
            let mut s = Vec::new();
            collect_list_stores(&proc_.body, &mut s);
            list_store_lists.push(s);
        }
        for script in &target.scripts {
            let mut s = Vec::new();
            collect_list_stores(&script.body, &mut s);
            list_store_lists.push(s);
        }

        // Prove list element ranges.
        let mut proven_lists: Vec<(ListId, Interval)> = Vec::new();
        for decl in &target.lists {
            let mut inits = Vec::new();
            let mut ok = true;
            for f in &decl.initial_numbers {
                match as_exact_int(*f) {
                    Some(i) => inits.push(i),
                    None => {
                        ok = false;
                        break;
                    }
                }
            }
            if !ok {
                continue;
            }
            let mut lo = inits.iter().copied().min().unwrap_or(0);
            let mut hi = inits.iter().copied().max().unwrap_or(0);
            for (bi, stores) in list_store_lists.iter().enumerate() {
                let env = all_envs2[bi];
                for (list, value) in stores {
                    if *list != decl.id {
                        continue;
                    }
                    match env.get(value) {
                        Some((a, b)) => {
                            lo = lo.min(*a);
                            hi = hi.max(*b);
                        }
                        None => {
                            ok = false;
                            break;
                        }
                    }
                }
                if !ok {
                    break;
                }
            }
            if !ok {
                continue;
            }
            // Out-of-bounds reads yield `""` -> 0, so always widen with 0.
            lo = lo.min(0);
            hi = hi.max(0);
            proven_lists.push((decl.id, (lo, hi)));
        }
        for (list, iv) in proven_lists {
            if let Some(decl) = target.lists.iter_mut().find(|l| l.id == list) {
                let changed = decl.facts.elem_int_range != Some(iv) || !decl.facts.dense_numeric;
                if changed {
                    decl.facts.elem_int_range = Some(iv);
                    decl.facts.dense_numeric = true;
                    count += 1;
                }
            }
        }

        // Redundant floor / ceil / round elimination per body. Re-walk each
        // body threading intervals (seeded with proven var ranges) so values
        // defined inside nested regions are visible to later ops there.
        let n_bodies = target.procedures.len() + target.scripts.len();
        for bi in 0..n_bodies {
            let mut redundant: HashMap<ValueId, ValueId> = HashMap::new();
            if bi < target.procedures.len() {
                let mut env = HashMap::new();
                collect_redundant(&target.procedures[bi].body, &mut env, &var_ranges, &mut redundant);
            } else {
                let mut env = HashMap::new();
                collect_redundant(
                    &target.scripts[bi - target.procedures.len()].body,
                    &mut env,
                    &var_ranges,
                    &mut redundant,
                );
            }
            if redundant.is_empty() {
                continue;
            }
            let dead: HashSet<ValueId> = redundant.keys().copied().collect();
            if bi < target.procedures.len() {
                remap_region(&mut target.procedures[bi].body, &redundant);
                count += remove_redundant(&mut target.procedures[bi].body, &dead);
            } else {
                let si = bi - target.procedures.len();
                remap_region(&mut target.scripts[si].body, &redundant);
                count += remove_redundant(&mut target.scripts[si].body, &dead);
            }
        }
    }
    count
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::ir::{
        HatKind, ListDecl, OpNode, Script, Target, TargetKind, ValType, VarDecl,
        VarFacts, VariableScope,
    };
    use crate::ir::ListFacts;
    use crate::ir::verify_module;

    fn stage_with(
        variables: Vec<VarDecl>,
        lists: Vec<ListDecl>,
        ops: Vec<OpNode>,
    ) -> Module {
        let mut m = Module::empty("int_range_test");
        m.targets.push(Target {
            id: 0,
            kind: TargetKind::Stage,
            name: "Stage".to_string(),
            variables,
            lists,
            procedures: Vec::new(),
            scripts: vec![Script {
                id: 0,
                hat: HatKind::GreenFlag,
                restart_existing: false,
                edge_activated: false,
                single_spawn: false,
                warp: false,
                may_yield: false,
                body: Region { params: Vec::new(), ops },
                source: None,
            }],
        });
        m
    }

    fn var_decl(id: VarId, initial: f64) -> VarDecl {
        VarDecl {
            id,
            scratch_id: format!("v{id}"),
            name: format!("v{id}"),
            scope: VariableScope::Global,
            initial_number: initial,
            facts: VarFacts::default(),
        }
    }

    #[test]
    fn proves_variable_int_range() {
        let ops = vec![
            OpNode::single(Op::ConstF64(2.0), 0, ValType::F64, TypeMask::NUMBER_OR_NAN),
            OpNode::single(Op::ConstF64(3.0), 1, ValType::F64, TypeMask::NUMBER_OR_NAN),
            OpNode::single(Op::F64Add(0, 1), 2, ValType::F64, TypeMask::NUMBER_OR_NAN),
            OpNode::void(Op::VarSetF64 { var: 0, value: 2 }),
        ];
        let mut m = stage_with(vec![var_decl(0, 0.0)], Vec::new(), ops);
        verify_module(&m).expect("fixture verifies");
        let n = run_int_range(&mut m);
        assert!(n >= 1, "expected a var refinement, got {n}");
        assert_eq!(
            m.targets[0].variables[0].facts.int_range,
            Some((0, 5)),
            "initial 0 widened with store 2+3=5"
        );
        assert_eq!(
            m.targets[0].variables[0].facts.type_mask,
            TypeMask::NUMBER_INT
        );
        verify_module(&m).expect("verifies after int_range");
    }

    #[test]
    fn proves_list_elem_range_with_zero_widening() {
        let lists = vec![ListDecl {
            id: 0,
            scratch_id: "l".to_string(),
            name: "l".to_string(),
            scope: VariableScope::Global,
            initial_numbers: vec![1.0, 2.0],
            facts: ListFacts::default(),
        }];
        let ops = vec![
            OpNode::single(Op::ConstF64(5.0), 0, ValType::F64, TypeMask::NUMBER_OR_NAN),
            OpNode::void(Op::ListPush { list: 0, value: 0 }),
        ];
        let mut m = stage_with(Vec::new(), lists, ops);
        verify_module(&m).expect("fixture verifies");
        let n = run_int_range(&mut m);
        assert!(n >= 1, "expected a list refinement, got {n}");
        let facts = &m.targets[0].lists[0].facts;
        assert_eq!(facts.elem_int_range, Some((0, 5)));
        assert!(facts.dense_numeric);
        verify_module(&m).expect("verifies after int_range");
    }

    #[test]
    fn eliminates_redundant_floor() {
        let ops = vec![
            OpNode::single(Op::ConstF64(4.0), 0, ValType::F64, TypeMask::NUMBER_OR_NAN),
            OpNode::single(Op::F64Floor(0), 1, ValType::F64, TypeMask::NUMBER_OR_NAN),
            OpNode::single(
                Op::F64Add(1, 0),
                2,
                ValType::F64,
                TypeMask::NUMBER_OR_NAN,
            ),
        ];
        let mut m = stage_with(Vec::new(), Vec::new(), ops);
        verify_module(&m).expect("fixture verifies");
        let n = run_int_range(&mut m);
        assert!(n >= 1, "expected floor elimination, got {n}");
        let ops = &m.targets[0].scripts[0].body.ops;
        assert!(
            ops.iter().all(|node| !matches!(node.op, Op::F64Floor(_))),
            "no F64Floor should remain: {ops:?}"
        );
        match &ops.last().unwrap().op {
            Op::F64Add(a, b) => assert_eq!((*a, *b), (0, 0)),
            other => panic!("expected F64Add, got {other:?}"),
        }
        // Result ids must stay unique and use-defs valid.
        let mut seen: HashSet<ValueId> = HashSet::new();
        for node in ops {
            for res in &node.results {
                assert!(seen.insert(res.id), "duplicate result id");
            }
        }
        verify_module(&m).expect("verifies after elimination");
    }

    #[test]
    fn int_range_module_still_verifies() {
        let ops = vec![
            OpNode::single(Op::ConstI64(7), 0, ValType::I64, TypeMask::NUMBER_INT),
            OpNode::single(Op::I64ToF64(0), 1, ValType::F64, TypeMask::NUMBER_OR_NAN),
            OpNode::single(Op::F64Ceil(1), 2, ValType::F64, TypeMask::NUMBER_OR_NAN),
            OpNode::void(Op::VarSetF64 { var: 0, value: 2 }),
            OpNode::single(Op::ListLen(0), 3, ValType::I64, TypeMask::NUMBER_INT),
            OpNode::single(Op::F64Round(1), 4, ValType::F64, TypeMask::NUMBER_OR_NAN),
        ];
        let lists = vec![ListDecl {
            id: 0,
            scratch_id: "l".to_string(),
            name: "l".to_string(),
            scope: VariableScope::Global,
            initial_numbers: vec![3.0],
            facts: ListFacts::default(),
        }];
        let mut m = stage_with(vec![var_decl(0, 1.0)], lists, ops);
        verify_module(&m).expect("fixture verifies");
        run_int_range(&mut m);
        verify_module(&m).expect("verifies after int_range");
        // Ceil/round over a proven integer are redundant.
        assert!(
            m.targets[0].scripts[0]
                .body
                .ops
                .iter()
                .all(|node| !matches!(node.op, Op::F64Ceil(_) | Op::F64Round(_))),
            "ceil/round should be eliminated"
        );
    }
}
