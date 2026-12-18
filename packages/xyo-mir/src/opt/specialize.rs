use std::collections::{HashMap, HashSet};

use crate::ir::{Module, Op, Region, TypeMask, ValType, ValueId, VarId};

/// Specialize numeric variables to `F64` fast paths.
///
/// Returns the number of rewritten ops / eliminated casts.
pub fn run_specialize(module: &mut Module) -> usize {
    let mut total = 0;
    for target in &mut module.targets {
        let mut candidates: HashSet<VarId> = HashSet::new();
        for decl in &target.variables {
            if decl.facts.type_mask.always(TypeMask::NUMBER_OR_NAN)
                && decl.initial_number.is_finite()
                && !decl.facts.is_cloud
                && !decl.facts.is_monitored_slider
            {
                candidates.insert(decl.id);
            }
        }
        for proc_ in &mut target.procedures {
            total += specialize_root(&mut proc_.body, &candidates);
        }
        for script in &mut target.scripts {
            total += specialize_root(&mut script.body, &candidates);
        }
    }
    total
}

fn specialize_root(root: &mut Region, candidates: &HashSet<VarId>) -> usize {
    let mut count = 0;

    // 1. VarGet -> VarGetF64 where every use accepts F64.
    let mut def_ty: HashMap<ValueId, ValType> = HashMap::new();
    let mut def_mask: HashMap<ValueId, TypeMask> = HashMap::new();
    collect_defs(root, &mut def_ty, &mut def_mask);
    let convertible = collect_convertible_vargets(root, candidates);
    if !convertible.is_empty() {
        count += rewrite_vargets(root, candidates, &convertible, &mut def_ty);
    }

    // 2. Sc{Add,Sub,Mul,Div,Eq,Lt,Gt} -> F64* when both operands are F64.
    //    Arithmetic ops additionally require all uses of the result to accept F64.
    loop {
        let mut ty: HashMap<ValueId, ValType> = HashMap::new();
        let mut mask: HashMap<ValueId, TypeMask> = HashMap::new();
        collect_defs(root, &mut ty, &mut mask);
        let to_convert = collect_convertible_sc(root, &ty);
        if to_convert.is_empty() {
            break;
        }
        count += rewrite_sc_results(root, &to_convert);
    }

    // 3. VarSet -> VarSetF64 when var is a candidate and value is F64.
    {
        let mut ty: HashMap<ValueId, ValType> = HashMap::new();
        let mut mask: HashMap<ValueId, TypeMask> = HashMap::new();
        collect_defs(root, &mut ty, &mut mask);
        count += rewrite_varsets(root, candidates, &ty);
    }

    // 4. Redundant cast elimination.
    count += eliminate_redundant_casts(root);

    count
}

fn collect_defs(
    region: &Region,
    ty: &mut HashMap<ValueId, ValType>,
    mask: &mut HashMap<ValueId, TypeMask>,
) {
    for p in &region.params {
        ty.insert(p.id, p.ty);
        mask.insert(p.id, p.mask);
    }
    for node in &region.ops {
        for r in &node.results {
            ty.insert(r.id, r.ty);
            mask.insert(r.id, r.mask);
        }
        match &node.op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                collect_defs(then_region, ty, mask);
                if let Some(er) = else_region {
                    collect_defs(er, ty, mask);
                }
            }
            Op::CtrlRepeat { body, .. }
            | Op::CtrlForever { body, .. }
            | Op::CtrlForEach { body, .. } => collect_defs(body, ty, mask),
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                collect_defs(cond_region, ty, mask);
                collect_defs(body_region, ty, mask);
            }
            _ => {}
        }
    }
}

fn collect_convertible_vargets(root: &Region, candidates: &HashSet<VarId>) -> HashSet<ValueId> {
    let mut out = HashSet::new();
    collect_vargets_inner(root, candidates, root, &mut out);
    out
}

fn collect_vargets_inner(
    region: &Region,
    candidates: &HashSet<VarId>,
    root: &Region,
    out: &mut HashSet<ValueId>,
) {
    for node in &region.ops {
        if let Op::VarGet(v) = &node.op {
            if candidates.contains(v) {
                if let Some(r) = node.results.first() {
                    if all_uses_accept_f64(root, r.id) {
                        out.insert(r.id);
                    }
                }
            }
        }
        match &node.op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                collect_vargets_inner(then_region, candidates, root, out);
                if let Some(er) = else_region {
                    collect_vargets_inner(er, candidates, root, out);
                }
            }
            Op::CtrlRepeat { body, .. }
            | Op::CtrlForever { body, .. }
            | Op::CtrlForEach { body, .. } => collect_vargets_inner(body, candidates, root, out),
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                collect_vargets_inner(cond_region, candidates, root, out);
                collect_vargets_inner(body_region, candidates, root, out);
            }
            _ => {}
        }
    }
}

fn rewrite_vargets(
    region: &mut Region,
    candidates: &HashSet<VarId>,
    convertible: &HashSet<ValueId>,
    def_ty: &mut HashMap<ValueId, ValType>,
) -> usize {
    let mut n = 0;
    for node in &mut region.ops {
        match &mut node.op {
            Op::VarGet(v) => {
                let rid = node.results.first().map(|r| r.id);
                if let Some(id) = rid {
                    if candidates.contains(v) && convertible.contains(&id) {
                        node.op = Op::VarGetF64(*v);
                        if let Some(r) = node.results.first_mut() {
                            r.ty = ValType::F64;
                        }
                        node.effects = node.op.default_effects();
                        def_ty.insert(id, ValType::F64);
                        n += 1;
                    }
                }
            }
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                n += rewrite_vargets(then_region, candidates, convertible, def_ty);
                if let Some(er) = else_region {
                    n += rewrite_vargets(er, candidates, convertible, def_ty);
                }
            }
            Op::CtrlRepeat { body, .. }
            | Op::CtrlForever { body, .. }
            | Op::CtrlForEach { body, .. } => {
                n += rewrite_vargets(body, candidates, convertible, def_ty);
            }
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                n += rewrite_vargets(cond_region, candidates, convertible, def_ty);
                n += rewrite_vargets(body_region, candidates, convertible, def_ty);
            }
            _ => {}
        }
    }
    n
}

fn collect_convertible_sc(root: &Region, ty: &HashMap<ValueId, ValType>) -> HashSet<ValueId> {
    let mut out = HashSet::new();
    collect_sc_inner(root, root, ty, &mut out);
    out
}

fn collect_sc_inner(
    region: &Region,
    root: &Region,
    ty: &HashMap<ValueId, ValType>,
    out: &mut HashSet<ValueId>,
) {
    for node in &region.ops {
        let rid = node.results.first().map(|r| r.id);
        let is_arith = matches!(
            &node.op,
            Op::ScAdd(_, _) | Op::ScSub(_, _) | Op::ScMul(_, _) | Op::ScDiv(_, _)
        );
        let is_cmp = matches!(&node.op, Op::ScEq(_, _) | Op::ScLt(_, _) | Op::ScGt(_, _));
        if (is_arith || is_cmp) && rid.is_some() {
            let (a, b) = match &node.op {
                Op::ScAdd(a, b)
                | Op::ScSub(a, b)
                | Op::ScMul(a, b)
                | Op::ScDiv(a, b)
                | Op::ScEq(a, b)
                | Op::ScLt(a, b)
                | Op::ScGt(a, b) => (*a, *b),
                _ => unreachable!(),
            };
            if ty.get(&a) == Some(&ValType::F64) && ty.get(&b) == Some(&ValType::F64) {
                let id = rid.unwrap();
                if is_cmp || all_uses_accept_f64(root, id) {
                    out.insert(id);
                }
            }
        }
        match &node.op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                collect_sc_inner(then_region, root, ty, out);
                if let Some(er) = else_region {
                    collect_sc_inner(er, root, ty, out);
                }
            }
            Op::CtrlRepeat { body, .. }
            | Op::CtrlForever { body, .. }
            | Op::CtrlForEach { body, .. } => collect_sc_inner(body, root, ty, out),
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                collect_sc_inner(cond_region, root, ty, out);
                collect_sc_inner(body_region, root, ty, out);
            }
            _ => {}
        }
    }
}

fn rewrite_sc_results(region: &mut Region, targets: &HashSet<ValueId>) -> usize {
    let mut n = 0;
    for node in &mut region.ops {
        let rid = node.results.first().map(|r| r.id);
        if let Some(id) = rid {
            if targets.contains(&id) {
                let new_op = match &node.op {
                    Op::ScAdd(a, b) => Some(Op::F64Add(*a, *b)),
                    Op::ScSub(a, b) => Some(Op::F64Sub(*a, *b)),
                    Op::ScMul(a, b) => Some(Op::F64Mul(*a, *b)),
                    Op::ScDiv(a, b) => Some(Op::F64Div(*a, *b)),
                    Op::ScEq(a, b) => Some(Op::F64Eq(*a, *b)),
                    Op::ScLt(a, b) => Some(Op::F64Lt(*a, *b)),
                    Op::ScGt(a, b) => Some(Op::F64Gt(*a, *b)),
                    _ => None,
                };
                if let Some(op) = new_op {
                    let is_cmp = matches!(op, Op::F64Eq(_, _) | Op::F64Lt(_, _) | Op::F64Gt(_, _));
                    node.op = op;
                    if !is_cmp {
                        if let Some(r) = node.results.first_mut() {
                            r.ty = ValType::F64;
                        }
                    }
                    node.effects = node.op.default_effects();
                    n += 1;
                }
            }
        }
        match &mut node.op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                n += rewrite_sc_results(then_region, targets);
                if let Some(er) = else_region {
                    n += rewrite_sc_results(er, targets);
                }
            }
            Op::CtrlRepeat { body, .. }
            | Op::CtrlForever { body, .. }
            | Op::CtrlForEach { body, .. } => {
                n += rewrite_sc_results(body, targets);
            }
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                n += rewrite_sc_results(cond_region, targets);
                n += rewrite_sc_results(body_region, targets);
            }
            _ => {}
        }
    }
    n
}

fn rewrite_varsets(
    region: &mut Region,
    candidates: &HashSet<VarId>,
    ty: &HashMap<ValueId, ValType>,
) -> usize {
    let mut n = 0;
    for node in &mut region.ops {
        match &mut node.op {
            Op::VarSet { var, value } => {
                if candidates.contains(var) && ty.get(value) == Some(&ValType::F64) {
                    let v = *value;
                    let vv = *var;
                    node.op = Op::VarSetF64 { var: vv, value: v };
                    node.effects = node.op.default_effects();
                    n += 1;
                }
            }
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                n += rewrite_varsets(then_region, candidates, ty);
                if let Some(er) = else_region {
                    n += rewrite_varsets(er, candidates, ty);
                }
            }
            Op::CtrlRepeat { body, .. }
            | Op::CtrlForever { body, .. }
            | Op::CtrlForEach { body, .. } => {
                n += rewrite_varsets(body, candidates, ty);
            }
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                n += rewrite_varsets(cond_region, candidates, ty);
                n += rewrite_varsets(body_region, candidates, ty);
            }
            _ => {}
        }
    }
    n
}

/// True when every use of `target` in `root` would still verify if `target`
/// changed from `Any` to `F64`.
fn all_uses_accept_f64(root: &Region, target: ValueId) -> bool {
    check_region_uses(root, None, target)
}

fn check_region_uses(region: &Region, expected: Option<&[ValType]>, target: ValueId) -> bool {
    for node in &region.ops {
        match &node.op {
            Op::CtrlYieldValues(vals) | Op::CtrlContinue(vals) => {
                if let Some(exp) = expected {
                    for (i, v) in vals.iter().enumerate() {
                        if *v == target && exp.get(i) != Some(&ValType::F64) {
                            return false;
                        }
                    }
                }
            }
            Op::CtrlIf {
                then_region,
                else_region,
                cond,
            } => {
                if *cond == target {
                    return false;
                }
                let exp: Vec<ValType> = node.results.iter().map(|r| r.ty).collect();
                if !check_region_uses(then_region, Some(&exp), target) {
                    return false;
                }
                if let Some(er) = else_region {
                    if !check_region_uses(er, Some(&exp), target) {
                        return false;
                    }
                }
            }
            Op::CtrlRepeat {
                init_args, body, ..
            } => {
                for (i, v) in init_args.iter().enumerate() {
                    if *v == target && body.params.get(i).map(|p| p.ty) != Some(ValType::F64) {
                        return false;
                    }
                }
                let pt: Vec<ValType> = body.params.iter().map(|p| p.ty).collect();
                if !check_region_uses(body, Some(&pt), target) {
                    return false;
                }
            }
            Op::CtrlForEach {
                init_args, body, ..
            } => {
                for (i, v) in init_args.iter().enumerate() {
                    if *v == target && body.params.get(i).map(|p| p.ty) != Some(ValType::F64) {
                        return false;
                    }
                }
                let pt: Vec<ValType> = body.params.iter().map(|p| p.ty).collect();
                if !check_region_uses(body, Some(&pt), target) {
                    return false;
                }
            }
            Op::CtrlWhile {
                init_args,
                cond_region,
                body_region,
            } => {
                for (i, v) in init_args.iter().enumerate() {
                    if *v == target {
                        let c = cond_region.params.get(i).map(|p| p.ty);
                        let b = body_region.params.get(i).map(|p| p.ty);
                        if c != Some(ValType::F64) || b != Some(ValType::F64) {
                            return false;
                        }
                    }
                }
                if !check_region_uses(cond_region, Some(&[ValType::Bool]), target) {
                    return false;
                }
                let pt: Vec<ValType> = body_region.params.iter().map(|p| p.ty).collect();
                if !check_region_uses(body_region, Some(&pt), target) {
                    return false;
                }
            }
            Op::CtrlForever { init_args, body } => {
                for (i, v) in init_args.iter().enumerate() {
                    if *v == target && body.params.get(i).map(|p| p.ty) != Some(ValType::F64) {
                        return false;
                    }
                }
                let pt: Vec<ValType> = body.params.iter().map(|p| p.ty).collect();
                if !check_region_uses(body, Some(&pt), target) {
                    return false;
                }
            }
            _ => {
                if !direct_operands_accept(&node.op, target) {
                    return false;
                }
            }
        }
    }
    true
}

/// False only when `target` appears in a position that requires `I64` or `Bool`.
fn direct_operands_accept(op: &Op, target: ValueId) -> bool {
    match op {
        Op::I64Add(a, b)
        | Op::I64Sub(a, b)
        | Op::I64Mul(a, b)
        | Op::I64Eq(a, b)
        | Op::I64Lt(a, b)
        | Op::I64Gt(a, b)
        | Op::BoolAnd(a, b)
        | Op::BoolOr(a, b) => *a != target && *b != target,
        Op::BoolNot(v) | Op::I64ToF64(v) => *v != target,
        Op::ListGetF64 { index, .. } => *index != target,
        Op::ListReplaceF64 { index, .. } => *index != target,
        Op::ListZip { len, .. } => *len != target,
        Op::ListMapScalar { len, .. } => *len != target,
        Op::CtrlIf { cond, .. } => *cond != target,
        _ => true,
    }
}

fn eliminate_redundant_casts(root: &mut Region) -> usize {
    let mut ty: HashMap<ValueId, ValType> = HashMap::new();
    let mut mask: HashMap<ValueId, TypeMask> = HashMap::new();
    collect_defs(root, &mut ty, &mut mask);
    let mut remap: HashMap<ValueId, ValueId> = HashMap::new();
    collect_cast_remaps(root, &ty, &mask, &mut remap);
    if remap.is_empty() {
        return 0;
    }
    // Resolve chains.
    let keys: Vec<ValueId> = remap.keys().copied().collect();
    for k in keys {
        let mut cur = remap[&k];
        let mut seen = HashSet::new();
        seen.insert(k);
        while let Some(nxt) = remap.get(&cur).copied() {
            if !seen.insert(cur) {
                break;
            }
            cur = nxt;
        }
        remap.insert(k, cur);
    }
    remap_operands_in_region(root, &remap);
    let eliminated: HashSet<ValueId> = remap.keys().copied().collect();
    remove_cast_nodes(root, &eliminated)
}

fn collect_cast_remaps(
    region: &Region,
    ty: &HashMap<ValueId, ValType>,
    mask: &HashMap<ValueId, TypeMask>,
    remap: &mut HashMap<ValueId, ValueId>,
) {
    for node in &region.ops {
        match &node.op {
            Op::CastToBool(v) => {
                if ty.get(v) == Some(&ValType::Bool) {
                    if let Some(r) = node.results.first() {
                        remap.insert(r.id, *v);
                    }
                }
            }
            Op::CastToNum(x) => {
                if ty.get(x) == Some(&ValType::F64) {
                    if let Some(m) = mask.get(x) {
                        if m.always(TypeMask::NUMBER) {
                            if let Some(r) = node.results.first() {
                                remap.insert(r.id, *x);
                            }
                        }
                    }
                }
            }
            _ => {}
        }
        match &node.op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                collect_cast_remaps(then_region, ty, mask, remap);
                if let Some(er) = else_region {
                    collect_cast_remaps(er, ty, mask, remap);
                }
            }
            Op::CtrlRepeat { body, .. }
            | Op::CtrlForever { body, .. }
            | Op::CtrlForEach { body, .. } => collect_cast_remaps(body, ty, mask, remap),
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                collect_cast_remaps(cond_region, ty, mask, remap);
                collect_cast_remaps(body_region, ty, mask, remap);
            }
            _ => {}
        }
    }
}

fn remap_value(v: &mut ValueId, remap: &HashMap<ValueId, ValueId>) {
    if let Some(r) = remap.get(v) {
        *v = *r;
    }
}

fn remap_many(vals: &mut Vec<ValueId>, remap: &HashMap<ValueId, ValueId>) {
    for v in vals.iter_mut() {
        remap_value(v, remap);
    }
}

fn remap_op(op: &mut Op, remap: &HashMap<ValueId, ValueId>) {
    if remap.is_empty() {
        return;
    }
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
        | Op::CtrlReturn(Some(v)) => remap_value(v, remap),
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
        | Op::ListReplace {
            index: a, value: b, ..
        }
        | Op::ListReplaceF64 {
            index: a, value: b, ..
        } => {
            remap_value(a, remap);
            remap_value(b, remap);
        }
        Op::VarSet { value, .. } | Op::VarSetF64 { value, .. } => remap_value(value, remap),
        Op::ListPush { value, .. } => remap_value(value, remap),
        Op::ListInsert {
            index: a, value: b, ..
        } => {
            remap_value(a, remap);
            remap_value(b, remap);
        }
        Op::Host { args, .. } | Op::ExtCall { args, .. } => remap_many(args, remap),
        Op::ListZip { len, .. } => remap_value(len, remap),
        Op::ListMapScalar { scalar, len, .. } => {
            remap_value(scalar, remap);
            remap_value(len, remap);
        }
        Op::CtrlIf { cond, .. } => remap_value(cond, remap),
        Op::CtrlRepeat {
            count, init_args, ..
        } => {
            remap_value(count, remap);
            remap_many(init_args, remap);
        }
        Op::CtrlForEach {
            count, init_args, ..
        } => {
            remap_value(count, remap);
            remap_many(init_args, remap);
        }
        Op::CtrlWhile { init_args, .. } | Op::CtrlForever { init_args, .. } => {
            remap_many(init_args, remap);
        }
        Op::CtrlYieldValues(vals) | Op::CtrlContinue(vals) => remap_many(vals, remap),
        Op::CtrlCall { args, .. } | Op::HostCall { args, .. } => remap_many(args, remap),
    }
}

fn remap_operands_in_region(region: &mut Region, remap: &HashMap<ValueId, ValueId>) {
    for node in &mut region.ops {
        remap_op(&mut node.op, remap);
        match &mut node.op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                remap_operands_in_region(then_region, remap);
                if let Some(er) = else_region {
                    remap_operands_in_region(er, remap);
                }
            }
            Op::CtrlRepeat { body, .. }
            | Op::CtrlForever { body, .. }
            | Op::CtrlForEach { body, .. } => remap_operands_in_region(body, remap),
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                remap_operands_in_region(cond_region, remap);
                remap_operands_in_region(body_region, remap);
            }
            _ => {}
        }
    }
}

fn remove_cast_nodes(region: &mut Region, eliminated: &HashSet<ValueId>) -> usize {
    let mut removed = 0;
    for node in &mut region.ops {
        match &mut node.op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                removed += remove_cast_nodes(then_region, eliminated);
                if let Some(er) = else_region {
                    removed += remove_cast_nodes(er, eliminated);
                }
            }
            Op::CtrlRepeat { body, .. }
            | Op::CtrlForever { body, .. }
            | Op::CtrlForEach { body, .. } => {
                removed += remove_cast_nodes(body, eliminated);
            }
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                removed += remove_cast_nodes(cond_region, eliminated);
                removed += remove_cast_nodes(body_region, eliminated);
            }
            _ => {}
        }
    }
    let before = region.ops.len();
    region.ops.retain(|n| match &n.op {
        Op::CastToBool(_) | Op::CastToNum(_) => {
            if let Some(r) = n.results.first() {
                !eliminated.contains(&r.id)
            } else {
                true
            }
        }
        _ => true,
    });
    removed + (before - region.ops.len())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::ir::{verify_module, VarFacts};
    use crate::ir::{HatKind, OpNode, Script, Target, TargetKind, VarDecl, VariableScope};

    fn var_module(body: Region, mask: TypeMask) -> Module {
        let mut m = Module::empty("specialize_test");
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
                facts: VarFacts {
                    type_mask: mask,
                    ..Default::default()
                },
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
                may_yield: false,
                body,
                source: None,
            }],
        });
        m
    }

    fn numeric_body() -> Region {
        Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::VarGet(0), 0, ValType::Any, TypeMask::NUMBER),
                OpNode::single(Op::ConstF64(1.0), 1, ValType::F64, TypeMask::NUMBER_POS_INT),
                OpNode::single(Op::ScAdd(0, 1), 2, ValType::Any, TypeMask::ANY),
                OpNode::void(Op::VarSet { var: 0, value: 2 }),
            ],
        }
    }

    #[test]
    fn specializes_numeric_var_get_add_set() {
        let mut m = var_module(numeric_body(), TypeMask::NUMBER);
        verify_module(&m).expect("fixture verifies");
        let n = run_specialize(&mut m);
        assert!(n >= 3, "expected >=3 rewrites, got {n}");
        let ops = &m.targets[0].scripts[0].body.ops;
        assert!(matches!(ops[0].op, Op::VarGetF64(0)), "got {:?}", ops[0].op);
        assert_eq!(ops[0].results[0].ty, ValType::F64);
        assert!(matches!(ops[2].op, Op::F64Add(_, _)), "got {:?}", ops[2].op);
        assert_eq!(ops[2].results[0].ty, ValType::F64);
        assert!(
            matches!(ops[3].op, Op::VarSetF64 { var: 0, .. }),
            "got {:?}",
            ops[3].op
        );
        verify_module(&m).expect("specialized module verifies");
    }

    #[test]
    fn mixed_var_stays_generic() {
        let mut m = var_module(numeric_body(), TypeMask::ANY);
        verify_module(&m).expect("fixture verifies");
        let n = run_specialize(&mut m);
        let ops = &m.targets[0].scripts[0].body.ops;
        assert!(matches!(ops[0].op, Op::VarGet(0)), "got {:?}", ops[0].op);
        assert_eq!(ops[0].results[0].ty, ValType::Any);
        assert!(matches!(ops[2].op, Op::ScAdd(_, _)), "got {:?}", ops[2].op);
        assert!(
            matches!(ops[3].op, Op::VarSet { .. }),
            "got {:?}",
            ops[3].op
        );
        verify_module(&m).expect("module still verifies");
        let _ = n;
    }

    #[test]
    fn eliminates_redundant_casts() {
        let body = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ConstBool(true), 0, ValType::Bool, TypeMask::BOOLEAN),
                OpNode::single(Op::CastToBool(0), 1, ValType::Bool, TypeMask::BOOLEAN),
                OpNode::single(Op::ConstF64(2.0), 2, ValType::F64, TypeMask::NUMBER_POS_INT),
                OpNode::single(Op::CastToNum(2), 3, ValType::F64, TypeMask::NUMBER),
                OpNode::void(Op::VarSet { var: 0, value: 3 }),
            ],
        };
        let mut m = var_module(body, TypeMask::ANY);
        // Fix result mask of the CastToNum operand to NUMBER (no NaN) via explicit mask above.
        verify_module(&m).expect("fixture verifies");
        let n = run_specialize(&mut m);
        assert!(n >= 2, "expected cast eliminations, got {n}");
        verify_module(&m).expect("cast-eliminated module verifies");
    }
}
