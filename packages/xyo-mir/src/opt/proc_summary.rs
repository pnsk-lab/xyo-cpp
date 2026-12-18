//! Inter-procedural effect summary & `may_yield` fixed-point analysis.
//!
//! Inspired by `xyo-cpp/src/analysis/procedure_effects.cpp`:
//! build the call graph across a target's procedures, detect recursion
//! (direct and mutual), then iterate callee effects / `may_yield` into
//! callers until stable. `CtrlCall` nodes keep the conservative
//! `EffectMask::ALL` from lowering; this pass rewrites them to the precise
//! callee summary and refreshes enclosing control-op effects bottom-up.

use std::collections::HashMap;

use crate::ir::{EffectMask, Module, Op, Region};

/// Run procedure-effect summaries for every target in `module`.
///
/// Returns the number of refined `Procedure` / `CtrlCall` summaries
/// (procedures whose `effects` / `may_yield` / `is_recursive` changed plus
/// call nodes whose `node.effects` narrowed from `ALL`).
pub fn run_proc_summary(module: &mut Module) -> usize {
    let mut total = 0;
    for target in &mut module.targets {
        let n = target.procedures.len();
        if n == 0 {
            // No procedures: still need to refresh scripts? There are no
            // callee summaries to apply, so nothing to do.
            continue;
        }

        // Map ProcId -> index. Lowering uses id == index, but be defensive.
        let mut id_to_idx: HashMap<u32, usize> = HashMap::with_capacity(n);
        for (idx, proc) in target.procedures.iter().enumerate() {
            id_to_idx.entry(proc.id).or_insert(idx);
        }
        let resolve = |pid: u32, map: &HashMap<u32, usize>| -> Option<usize> {
            if let Some(&idx) = map.get(&pid) {
                return Some(idx);
            }
            // Fallback: treat proc_id as a direct index (spec wording:
            // `procedures[proc_id].effects`).
            let i = pid as usize;
            if i < n {
                return Some(i);
            }
            None
        };

        // 1. Direct (non-call) effects + call edges per procedure.
        let mut direct: Vec<EffectMask> = Vec::with_capacity(n);
        let mut edges: Vec<Vec<usize>> = vec![Vec::new(); n];
        for proc in &target.procedures {
            let mut acc = EffectMask::PURE;
            let mut calls: Vec<u32> = Vec::new();
            collect_direct(&proc.body, &mut acc, &mut calls);
            direct.push(acc);
            let mut callee_idx: Vec<usize> = Vec::new();
            for pid in calls {
                if let Some(j) = resolve(pid, &id_to_idx) {
                    if !callee_idx.contains(&j) {
                        callee_idx.push(j);
                    }
                }
            }
            edges[direct.len() - 1] = callee_idx;
        }

        // 2. Recursion detection: a procedure is recursive iff it can reach
        // itself through >= 1 call edge (covers direct + mutual cycles).
        let on_cycle = find_recursive(&edges);

        // 3. Fixed-point propagation of callee effects / may_yield.
        let mut eff = direct.clone();
        let mut changed_loop = true;
        // At most n+1 rounds needed for longest chain + one stabilization pass.
        let mut rounds = 0;
        while changed_loop && rounds <= n + 1 {
            changed_loop = false;
            rounds += 1;
            for i in 0..n {
                let mut next = direct[i];
                for &j in &edges[i] {
                    next |= eff[j];
                }
                if on_cycle[i] && !target.procedures[i].warp {
                    next |= EffectMask::MAY_YIELD;
                }
                if next != eff[i] {
                    eff[i] = next;
                    changed_loop = true;
                }
            }
        }

        // 4. Publish procedure summaries.
        for (i, proc) in target.procedures.iter_mut().enumerate() {
            let new_yield = eff[i].contains(EffectMask::MAY_YIELD);
            if proc.effects != eff[i]
                || proc.may_yield != new_yield
                || proc.is_recursive != on_cycle[i]
            {
                proc.effects = eff[i];
                proc.may_yield = new_yield;
                proc.is_recursive = on_cycle[i];
                total += 1;
            }
        }

        // Snapshot callee effects for rewriting (indexed by procedure index).
        let callee_effects = eff.clone();

        // 5. Rewrite CtrlCall nodes + refresh enclosing control effects.
        for proc in &mut target.procedures {
            refine_region(&mut proc.body, &id_to_idx, &callee_effects, n, &mut total);
        }
        for script in &mut target.scripts {
            let body_yield =
                refine_region(&mut script.body, &id_to_idx, &callee_effects, n, &mut total);
            let should_yield = body_yield.contains(EffectMask::MAY_YIELD);
            if should_yield && !script.may_yield {
                script.may_yield = true;
            }
        }
    }
    total
}

/// Accumulate non-call effects of `region` into `acc` and record every
/// directly called `ProcId` into `calls` (recursively through control ops).
fn collect_direct(region: &Region, acc: &mut EffectMask, calls: &mut Vec<u32>) {
    for node in &region.ops {
        match &node.op {
            Op::CtrlCall { proc_id, .. } => {
                calls.push(*proc_id);
            }
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                collect_direct(then_region, acc, calls);
                if let Some(e) = else_region {
                    collect_direct(e, acc, calls);
                }
            }
            Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
                collect_direct(body, acc, calls);
            }
            Op::CtrlForEach { body, .. } => {
                *acc |= EffectMask::WRITES_VAR;
                collect_direct(body, acc, calls);
            }
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                collect_direct(cond_region, acc, calls);
                collect_direct(body_region, acc, calls);
            }
            _ => {
                *acc |= node.effects;
            }
        }
    }
}

/// True for every procedure index that lies on a call cycle.
fn find_recursive(edges: &[Vec<usize>]) -> Vec<bool> {
    let n = edges.len();
    let mut out = vec![false; n];
    for start in 0..n {
        // DFS from direct callees looking for `start`.
        let mut stack: Vec<usize> = edges[start].clone();
        let mut visited = vec![false; n];
        while let Some(cur) = stack.pop() {
            if cur == start {
                out[start] = true;
                break;
            }
            if visited[cur] {
                continue;
            }
            visited[cur] = true;
            for &next in &edges[cur] {
                if !visited[next] {
                    stack.push(next);
                }
            }
        }
    }
    out
}

/// Rewrite `CtrlCall` effects in `region` to precise callee summaries and
/// recompute enclosing `CtrlIf` / `CtrlRepeat` / `CtrlForEach` / `CtrlWhile` /
/// `CtrlForever` effects bottom-up. Returns the combined effect of `region`.
fn refine_region(
    region: &mut Region,
    id_to_idx: &HashMap<u32, usize>,
    callee_effects: &[EffectMask],
    proc_count: usize,
    count: &mut usize,
) -> EffectMask {
    let mut acc = EffectMask::PURE;
    for node in &mut region.ops {
        match &mut node.op {
            Op::CtrlCall { proc_id, .. } => {
                let idx = id_to_idx.get(proc_id).copied().or_else(|| {
                    let i = *proc_id as usize;
                    if i < proc_count {
                        Some(i)
                    } else {
                        None
                    }
                });
                if let Some(j) = idx {
                    if let Some(&precise) = callee_effects.get(j) {
                        if node.effects != precise {
                            node.effects = precise;
                            *count += 1;
                        }
                    }
                }
            }
            Op::CtrlIf {
                then_region,
                else_region,
                ..
            } => {
                refine_region(then_region, id_to_idx, callee_effects, proc_count, count);
                if let Some(e) = else_region {
                    refine_region(e, id_to_idx, callee_effects, proc_count, count);
                }
                let e = node.op.default_effects();
                node.effects = e;
            }
            Op::CtrlRepeat { body, .. } | Op::CtrlForever { body, .. } => {
                refine_region(body, id_to_idx, callee_effects, proc_count, count);
                let e = node.op.default_effects();
                node.effects = e;
            }
            Op::CtrlForEach { body, .. } => {
                refine_region(body, id_to_idx, callee_effects, proc_count, count);
                let e = node.op.default_effects();
                node.effects = e;
            }
            Op::CtrlWhile {
                cond_region,
                body_region,
                ..
            } => {
                refine_region(cond_region, id_to_idx, callee_effects, proc_count, count);
                refine_region(body_region, id_to_idx, callee_effects, proc_count, count);
                let e = node.op.default_effects();
                node.effects = e;
            }
            _ => {}
        }
        acc |= node.effects;
    }
    acc
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::ir::{
        verify_module, HatKind, OpNode, Procedure, Script, Target, TargetKind, ValType, YieldKind,
    };

    use crate::ir::types::TypeMask;

    fn script_with(body: Region, may_yield: bool) -> Script {
        Script {
            id: 0,
            hat: HatKind::GreenFlag,
            restart_existing: true,
            edge_activated: false,
            single_spawn: false,
            warp: false,
            may_yield,
            body,
            source: None,
        }
    }

    #[test]
    fn pure_helper_call_becomes_pure() {
        let mut m = Module::empty("pure_call");
        let code = m.intern_string("helper %s");
        let helper_body = Region {
            params: Vec::new(),
            ops: vec![OpNode::single(
                Op::ConstF64(1.0),
                0,
                ValType::F64,
                TypeMask::NUMBER_POS_INT,
            )],
        };
        m.targets.push(Target {
            id: 0,
            kind: TargetKind::Stage,
            name: "Stage".to_string(),
            variables: Vec::new(),
            lists: Vec::new(),
            procedures: vec![Procedure {
                id: 0,
                proccode: code,
                warp: false,
                may_yield: false,
                is_recursive: false,
                params: Vec::new(),
                return_type: None,
                effects: EffectMask::ALL,
                body: helper_body,
            }],
            scripts: vec![script_with(
                Region {
                    params: Vec::new(),
                    ops: vec![OpNode::void(Op::CtrlCall {
                        proc_id: 0,
                        args: Vec::new(),
                    })],
                },
                false,
            )],
        });
        verify_module(&m).expect("fixture verifies");

        let n = run_proc_summary(&mut m);
        assert!(n >= 2, "expected proc + call refinements, got {n}");

        let proc = &m.targets[0].procedures[0];
        assert_eq!(proc.effects, EffectMask::PURE);
        assert!(!proc.may_yield);
        assert!(!proc.is_recursive);

        let call = &m.targets[0].scripts[0].body.ops[0];
        assert_eq!(call.effects, EffectMask::PURE);
        assert!(!m.targets[0].scripts[0].may_yield);
        verify_module(&m).expect("refined module verifies");
    }

    #[test]
    fn yielding_callee_propagates_to_caller_and_script() {
        let mut m = Module::empty("yield_prop");
        let callee_code = m.intern_string("waiter");
        let caller_code = m.intern_string("caller");
        // Callee yields via explicit Yield op.
        let callee = Procedure {
            id: 0,
            proccode: callee_code,
            warp: false,
            may_yield: true,
            is_recursive: false,
            params: Vec::new(),
            return_type: None,
            effects: EffectMask::ALL,
            body: Region {
                params: Vec::new(),
                ops: vec![OpNode::void(Op::Yield(YieldKind::Tick))],
            },
        };
        // Caller wraps the call in CtrlIf to exercise bottom-up refresh.
        let cond_node = OpNode::single(Op::ConstBool(true), 0, ValType::Bool, TypeMask::BOOLEAN);
        let mut if_node = OpNode::new(
            Op::CtrlIf {
                cond: 0,
                then_region: Region {
                    params: Vec::new(),
                    ops: vec![OpNode::void(Op::CtrlCall {
                        proc_id: 0,
                        args: Vec::new(),
                    })],
                },
                else_region: None,
            },
            Vec::new(),
        );
        // Conservative pre-state like lowering would emit.
        if_node.effects = EffectMask::ALL;
        let caller = Procedure {
            id: 1,
            proccode: caller_code,
            warp: false,
            may_yield: false,
            is_recursive: false,
            params: Vec::new(),
            return_type: None,
            effects: EffectMask::ALL,
            body: Region {
                params: Vec::new(),
                ops: vec![
                    cond_node,
                    if_node,
                    OpNode::void(Op::CtrlCall {
                        proc_id: 0,
                        args: Vec::new(),
                    }),
                ],
            },
        };
        m.targets.push(Target {
            id: 0,
            kind: TargetKind::Stage,
            name: "Stage".to_string(),
            variables: Vec::new(),
            lists: Vec::new(),
            procedures: vec![callee, caller],
            scripts: vec![script_with(
                Region {
                    params: Vec::new(),
                    ops: vec![OpNode::void(Op::CtrlCall {
                        proc_id: 1,
                        args: Vec::new(),
                    })],
                },
                false,
            )],
        });
        verify_module(&m).expect("fixture verifies");

        run_proc_summary(&mut m);

        let callee = &m.targets[0].procedures[0];
        assert!(callee.effects.contains(EffectMask::MAY_YIELD));
        assert!(callee.may_yield);

        let caller = &m.targets[0].procedures[1];
        assert!(
            caller.effects.contains(EffectMask::MAY_YIELD),
            "caller must inherit MAY_YIELD, got {:?}",
            caller.effects
        );
        assert!(caller.may_yield);

        // Enclosing CtrlIf must have been recomputed to the precise value.
        let if_effects = match &caller.body.ops[1].op {
            Op::CtrlIf { .. } => caller.body.ops[1].effects,
            other => panic!("expected CtrlIf, got {other:?}"),
        };
        assert!(if_effects.contains(EffectMask::MAY_YIELD));

        // Direct + nested call nodes rewritten.
        for node in caller.body.ops.iter() {
            if matches!(node.op, Op::CtrlCall { .. }) {
                assert!(node.effects.contains(EffectMask::MAY_YIELD));
            }
        }
        fn walk(region: &Region) {
            for n in &region.ops {
                if let Op::CtrlIf { then_region, .. } = &n.op {
                    for inner in &then_region.ops {
                        assert!(matches!(inner.op, Op::CtrlCall { .. }));
                        assert!(inner.effects.contains(EffectMask::MAY_YIELD));
                    }
                }
            }
        }
        walk(&caller.body);

        assert!(m.targets[0].scripts[0].may_yield);
        let script_call = &m.targets[0].scripts[0].body.ops[0];
        assert!(script_call.effects.contains(EffectMask::MAY_YIELD));
        verify_module(&m).expect("refined module verifies");
    }

    #[test]
    fn mutual_recursion_marks_both_recursive() {
        let mut m = Module::empty("mutual_rec");
        let a_code = m.intern_string("a");
        let b_code = m.intern_string("b");
        let mk_call = |pid: u32| {
            OpNode::void(Op::CtrlCall {
                proc_id: pid,
                args: Vec::new(),
            })
        };
        m.targets.push(Target {
            id: 0,
            kind: TargetKind::Stage,
            name: "Stage".to_string(),
            variables: Vec::new(),
            lists: Vec::new(),
            procedures: vec![
                Procedure {
                    id: 0,
                    proccode: a_code,
                    warp: false,
                    may_yield: false,
                    is_recursive: false,
                    params: Vec::new(),
                    return_type: None,
                    effects: EffectMask::ALL,
                    body: Region {
                        params: Vec::new(),
                        ops: vec![mk_call(1)],
                    },
                },
                Procedure {
                    id: 1,
                    proccode: b_code,
                    warp: false,
                    may_yield: false,
                    is_recursive: false,
                    params: Vec::new(),
                    return_type: None,
                    effects: EffectMask::ALL,
                    body: Region {
                        params: Vec::new(),
                        ops: vec![mk_call(0)],
                    },
                },
            ],
            scripts: vec![script_with(
                Region {
                    params: Vec::new(),
                    ops: vec![mk_call(0)],
                },
                false,
            )],
        });
        verify_module(&m).expect("fixture verifies");

        run_proc_summary(&mut m);

        assert!(m.targets[0].procedures[0].is_recursive);
        assert!(m.targets[0].procedures[1].is_recursive);
        // Non-warp recursion acquires MAY_YIELD.
        for proc in &m.targets[0].procedures {
            assert!(proc.effects.contains(EffectMask::MAY_YIELD));
            assert!(proc.may_yield);
        }
        verify_module(&m).expect("refined module verifies");
    }

    #[test]
    fn direct_recursion_and_warp() {
        // Direct self-recursion, non-warp: must be recursive + yielding.
        let mut m = Module::empty("direct_rec");
        let code = m.intern_string("self");
        m.targets.push(Target {
            id: 0,
            kind: TargetKind::Stage,
            name: "Stage".to_string(),
            variables: Vec::new(),
            lists: Vec::new(),
            procedures: vec![Procedure {
                id: 0,
                proccode: code,
                warp: false,
                may_yield: false,
                is_recursive: false,
                params: Vec::new(),
                return_type: None,
                effects: EffectMask::ALL,
                body: Region {
                    params: Vec::new(),
                    ops: vec![OpNode::void(Op::CtrlCall {
                        proc_id: 0,
                        args: Vec::new(),
                    })],
                },
            }],
            scripts: Vec::new(),
        });
        verify_module(&m).expect("fixture verifies");
        run_proc_summary(&mut m);
        assert!(m.targets[0].procedures[0].is_recursive);
        assert!(m.targets[0].procedures[0].may_yield);
        verify_module(&m).expect("refined module verifies");

        // Warp recursion: recursive but must NOT acquire MAY_YIELD when pure.
        let mut w = Module::empty("warp_rec");
        let wcode = w.intern_string("warped");
        w.targets.push(Target {
            id: 0,
            kind: TargetKind::Stage,
            name: "Stage".to_string(),
            variables: Vec::new(),
            lists: Vec::new(),
            procedures: vec![Procedure {
                id: 0,
                proccode: wcode,
                warp: true,
                may_yield: false,
                is_recursive: false,
                params: Vec::new(),
                return_type: None,
                effects: EffectMask::ALL,
                body: Region {
                    params: Vec::new(),
                    ops: vec![OpNode::void(Op::CtrlCall {
                        proc_id: 0,
                        args: Vec::new(),
                    })],
                },
            }],
            scripts: Vec::new(),
        });
        verify_module(&w).expect("fixture verifies");
        run_proc_summary(&mut w);
        assert!(w.targets[0].procedures[0].is_recursive);
        assert_eq!(w.targets[0].procedures[0].effects, EffectMask::PURE);
        assert!(!w.targets[0].procedures[0].may_yield);
        verify_module(&w).expect("refined module verifies");
    }
}
