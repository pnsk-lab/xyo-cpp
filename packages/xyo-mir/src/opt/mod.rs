pub mod const_fold;
pub mod const_loop;
pub mod cse;
pub mod dce;
pub mod if_hoist;
pub mod int_range;
pub mod list_vec;
pub mod loop_promote;
pub mod proc_summary;
pub mod specialize;
pub mod type_flow;

use crate::ir::Module;

#[derive(Debug, Default, Clone, PartialEq, Eq)]
pub struct OptStats {
    pub proc_summaries: usize,
    pub refined_masks: usize,
    pub int_ranges: usize,
    pub specialized_ops: usize,
    pub folded_constants: usize,
    pub folded_loops: usize,
    pub cse_eliminated: usize,
    pub removed_dce: usize,
    pub promoted_loop_vars: usize,
    pub hoisted_if_ops: usize,
    pub fused_list_ops: usize,
    pub lifted_list_ops: usize,
}

/// Run the full multi-layer IR -> IR optimization pipeline in place.
pub fn optimize_module(module: &mut Module) -> OptStats {
    let mut stats = OptStats::default();

    // 1. Inter-procedural effect & yield summary
    stats.proc_summaries += proc_summary::run_proc_summary(module);

    // 2. Type flow + integer interval analysis + numeric specialization
    stats.refined_masks += type_flow::run_type_flow(module);
    stats.int_ranges += int_range::run_int_range(module);
    stats.specialized_ops += specialize::run_specialize(module);
    stats.fused_list_ops += list_vec::run_fuse_list_numeric(module);

    // 3. Pre-computation (constant folding) + CSE + DCE fixed-point rounds
    for _ in 0..4 {
        let f = const_fold::run_const_fold(module);
        let c = cse::run_cse(module);
        let d = dce::run_dce(module);
        stats.folded_constants += f;
        stats.cse_eliminated += c;
        stats.removed_dce += d;
        if f + c + d == 0 {
            break;
        }
    }

    // 4. Loop promotion + constant warp loop closed-form folding + if hoisting + list vectorization
    stats.promoted_loop_vars += loop_promote::run_loop_promote(module);
    stats.folded_loops += const_loop::run_const_loop_fold(module);
    stats.hoisted_if_ops += if_hoist::run_if_hoist(module);
    stats.lifted_list_ops += list_vec::run_list_vec(module);

    // 5. Post-cleanup
    stats.folded_constants += const_fold::run_const_fold(module);
    stats.cse_eliminated += cse::run_cse(module);
    stats.removed_dce += dce::run_dce(module);

    stats
}
