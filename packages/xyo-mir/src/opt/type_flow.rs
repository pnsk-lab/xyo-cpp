use std::collections::HashMap;

use crate::ir::{Module, Op, Region, TypeMask, ValueId, VarId};

fn inferred_mask(op: &Op, env: &HashMap<ValueId, TypeMask>) -> Option<TypeMask> {
    match op {
        Op::ConstF64(v) => Some(TypeMask::from_f64(*v)),
        Op::ConstI64(i) => Some(if *i == 0 {
            TypeMask::NUMBER_ZERO
        } else if *i > 0 {
            TypeMask::NUMBER_POS_INT
        } else {
            TypeMask::NUMBER_NEG_INT
        }),
        Op::ConstBool(_) => Some(TypeMask::BOOLEAN),
        Op::ConstStr(_) => Some(TypeMask::STRING),
        Op::F64Add(_, _)
        | Op::F64Sub(_, _)
        | Op::F64Mul(_, _)
        | Op::F64Div(_, _)
        | Op::F64Mod(_, _)
        | Op::F64Neg(_)
        | Op::F64Abs(_)
        | Op::F64Floor(_)
        | Op::F64Ceil(_)
        | Op::F64Round(_)
        | Op::F64Sqrt(_)
        | Op::F64Sin(_)
        | Op::F64Cos(_)
        | Op::F64Tan(_)
        | Op::F64Asin(_)
        | Op::F64Acos(_)
        | Op::F64Atan(_)
        | Op::F64Ln(_)
        | Op::F64Log10(_)
        | Op::F64Exp(_)
        | Op::F64Pow10(_) => Some(TypeMask::NUMBER_OR_NAN),
        Op::F64Eq(_, _) | Op::F64Lt(_, _) | Op::F64Gt(_, _) => Some(TypeMask::BOOLEAN),
        Op::I64Add(_, _) | Op::I64Sub(_, _) | Op::I64Mul(_, _) => Some(TypeMask::NUMBER_INT),
        Op::I64Eq(_, _) | Op::I64Lt(_, _) | Op::I64Gt(_, _) => Some(TypeMask::BOOLEAN),
        Op::I64ToF64(_) | Op::F64ToI64(_) => Some(TypeMask::NUMBER_INT),
        Op::BoolNot(_) | Op::BoolAnd(_, _) | Op::BoolOr(_, _) => Some(TypeMask::BOOLEAN),
        Op::CastToNum(_) => Some(TypeMask::NUMBER),
        Op::CastToNumOrNan(_) => Some(TypeMask::NUMBER_OR_NAN),
        Op::CastToBool(_) => Some(TypeMask::BOOLEAN),
        Op::CastToStr(_) => Some(TypeMask::STRING),
        Op::ScStrLen(_) => Some(TypeMask::NUMBER_WHOLE),
        Op::ScStrContains(_, _) => Some(TypeMask::BOOLEAN),
        Op::ScRandom(_, _) => Some(TypeMask::NUMBER_REAL),
        Op::ListIndexOf { .. } => Some(TypeMask::NUMBER_WHOLE),
        Op::ListContains { .. } => Some(TypeMask::BOOLEAN),
        Op::ListContents(_) => Some(TypeMask::STRING),
        Op::Host { op, .. } => op.result_type().map(|(_, mask)| mask),
        Op::CastBox(v) => env.get(v).copied(),
        _ => None,
    }
}

fn process_region(
    region: &mut Region,
    env: &mut HashMap<ValueId, TypeMask>,
    var_stores: &mut HashMap<VarId, TypeMask>,
    count: &mut usize,
) {
    for p in &region.params {
        env.entry(p.id).or_insert(p.mask);
    }
    for node in region.ops.iter_mut() {
        if let Some(inf) = inferred_mask(&node.op, env) {
            for res in node.results.iter_mut() {
                if res.mask == TypeMask::NONE {
                    res.mask = inf;
                    *count += 1;
                } else {
                    let narrowed = res.mask & inf;
                    if narrowed != res.mask && narrowed != TypeMask::NONE {
                        res.mask = narrowed;
                        *count += 1;
                    }
                }
            }
        }
        for res in &node.results {
            env.insert(res.id, res.mask);
        }
        match &node.op {
            Op::VarSet { var, value } | Op::VarSetF64 { var, value } => {
                let m = env.get(value).copied().unwrap_or(TypeMask::ANY);
                var_stores
                    .entry(*var)
                    .and_modify(|e| *e |= m)
                    .or_insert(m);
            }
            _ => {}
        }
        match &mut node.op {
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                let mut child = env.clone();
                process_region(then_region, &mut child, var_stores, count);
                if let Some(er) = else_region {
                    let mut child = env.clone();
                    process_region(er, &mut child, var_stores, count);
                }
            }
            Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
                let mut child = env.clone();
                process_region(body, &mut child, var_stores, count);
            }
            Op::CtrlForEach { body, .. } => {
                let mut child = env.clone();
                process_region(body, &mut child, var_stores, count);
            }
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                let mut child = env.clone();
                process_region(cond_region, &mut child, var_stores, count);
                let mut child = env.clone();
                process_region(body_region, &mut child, var_stores, count);
            }
            _ => {}
        }
    }
}

/// Forward `TypeMask` refinement across constants, numeric/bool ops and casts.
///
/// Narrows `OpResult.mask` in place and folds observed `VarSet`/`VarSetF64`
/// value masks into `VarDecl.facts.type_mask`. Returns the number of
/// narrowed masks.
pub fn run_type_flow(module: &mut Module) -> usize {
    let mut count = 0;
    for target in &mut module.targets {
        for proc in &mut target.procedures {
            let mut env: HashMap<ValueId, TypeMask> = HashMap::new();
            for p in &proc.params {
                env.insert(p.id, p.mask);
            }
            let mut var_stores: HashMap<VarId, TypeMask> = HashMap::new();
            process_region(&mut proc.body, &mut env, &mut var_stores, &mut count);
            for (var, union) in var_stores {
                if union == TypeMask::NONE {
                    continue;
                }
                if let Some(decl) = target.variables.iter_mut().find(|v| v.id == var) {
                    if decl.facts.type_mask == TypeMask::NONE {
                        decl.facts.type_mask = union;
                        count += 1;
                    } else {
                        let narrowed = decl.facts.type_mask & union;
                        if narrowed != decl.facts.type_mask && narrowed != TypeMask::NONE {
                            decl.facts.type_mask = narrowed;
                            count += 1;
                        }
                    }
                }
            }
        }
        for script in &mut target.scripts {
            let mut env: HashMap<ValueId, TypeMask> = HashMap::new();
            let mut var_stores: HashMap<VarId, TypeMask> = HashMap::new();
            process_region(&mut script.body, &mut env, &mut var_stores, &mut count);
            for (var, union) in var_stores {
                if union == TypeMask::NONE {
                    continue;
                }
                if let Some(decl) = target.variables.iter_mut().find(|v| v.id == var) {
                    if decl.facts.type_mask == TypeMask::NONE {
                        decl.facts.type_mask = union;
                        count += 1;
                    } else {
                        let narrowed = decl.facts.type_mask & union;
                        if narrowed != decl.facts.type_mask && narrowed != TypeMask::NONE {
                            decl.facts.type_mask = narrowed;
                            count += 1;
                        }
                    }
                }
            }
        }
    }
    count
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::ir::{
        HatKind, OpNode, Script, Target, TargetKind, VarDecl, VariableScope,
    };
    use crate::ir::{ValType, VarFacts};
    use crate::ir::verify_module;

    fn test_module(body: Region, var_mask: TypeMask) -> Module {
        let mut m = Module::empty("type_flow_test");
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
                    type_mask: var_mask,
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

    #[test]
    fn narrows_const_and_f64_masks() {
        let body = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ConstF64(5.0), 0, ValType::F64, TypeMask::ANY),
                OpNode::single(Op::F64Neg(0), 1, ValType::F64, TypeMask::ANY),
                OpNode::single(Op::ConstBool(true), 2, ValType::Bool, TypeMask::ANY),
                OpNode::single(Op::BoolNot(2), 3, ValType::Bool, TypeMask::ANY),
                OpNode::single(Op::ConstI64(7), 4, ValType::I64, TypeMask::ANY),
                OpNode::single(Op::I64ToF64(4), 5, ValType::F64, TypeMask::ANY),
                OpNode::single(Op::CastToNum(0), 6, ValType::F64, TypeMask::ANY),
                OpNode::single(Op::CastBox(2), 7, ValType::Any, TypeMask::ANY),
            ],
        };
        let mut m = test_module(body, TypeMask::ANY);
        let n = run_type_flow(&mut m);
        assert!(n >= 8, "expected refinements, got {n}");
        let ops = &m.targets[0].scripts[0].body.ops;
        assert_eq!(ops[0].results[0].mask, TypeMask::NUMBER_POS_INT);
        assert_eq!(ops[1].results[0].mask, TypeMask::NUMBER_OR_NAN);
        assert_eq!(ops[2].results[0].mask, TypeMask::BOOLEAN);
        assert_eq!(ops[3].results[0].mask, TypeMask::BOOLEAN);
        assert_eq!(ops[4].results[0].mask, TypeMask::NUMBER_POS_INT);
        assert_eq!(ops[6].results[0].mask, TypeMask::NUMBER);
        assert_eq!(ops[7].results[0].mask, TypeMask::BOOLEAN);
        verify_module(&m).expect("verifies");
    }

    #[test]
    fn updates_var_decl_from_varset() {
        let body = Region {
            params: Vec::new(),
            ops: vec![
                OpNode::single(Op::ConstF64(2.0), 0, ValType::F64, TypeMask::ANY),
                OpNode::void(Op::VarSetF64 { var: 0, value: 0 }),
            ],
        };
        let mut m = test_module(body, TypeMask::ANY);
        let n = run_type_flow(&mut m);
        assert!(n >= 2, "expected const + var refinements, got {n}");
        assert_eq!(
            m.targets[0].variables[0].facts.type_mask,
            TypeMask::NUMBER_POS_INT
        );
        verify_module(&m).expect("verifies");
    }
}
