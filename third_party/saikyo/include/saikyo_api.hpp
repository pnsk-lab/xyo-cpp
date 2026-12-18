#pragma once
#include "analysis.hpp"
#include "closed.hpp"
#include "modular.hpp"
#include "invariants.hpp"
#include "piecewise.hpp"
#include "collatz.hpp"
#include "saturation.hpp"
#include "program_search.hpp"
#include <variant>

// Host-facing, analysis-only entry points. No execution engine or LLVM required.
namespace saikyo::api {
using analysis::Request;
using analysis::Result;
using analysis::Candidate;
using saturation::Session;
inline program_search::Plan optimize_program(const flow::Program& p,const Domain& d,const program_search::Limits& lim={}){return program_search::optimize(p,d,lim);}
inline saturation::Guard infer_optimization_guard(const Arena& a, Request r, saturation::GuardLimits limits={}){return saturation::infer_guard(a,std::move(r),limits);}
inline Result prove_expression(const Arena& a,const Request& r){return analysis::prove(a,r);}
inline std::optional<Candidate> optimize_expression(Arena& a,Request r,unsigned budget=128){return analysis::optimize(a,std::move(r),budget);}
inline fp::Result prove_full_binary64(const Arena& a,Id p,Id q,bool finite=false,U budget=50000000){return fp::prove(a,p,q,finite,budget);}
inline flow::Result prove_program(const flow::Program& p,const flow::Program& q,const Domain& d,const flow::Limits& limits={}){return flow::prove(p,q,d,limits);}
struct LoopAnalysis {
    std::optional<recurrence::Plan> transition;
    std::variant<std::monostate,closed::Certificate,recurrence::Certificate> certificate;
    std::string reason;
};
// Prefer a proved closed form; otherwise a proved matrix/periodic plan.
// Return the original proof domain separately in the host's compilation context.
inline LoopAnalysis analyze_loop(const flow::Program& p,const Domain& d,U budget=4096){
    LoopAnalysis r;try{auto plan=recurrence::extract(p);auto c=closed::certify(plan,d,budget);if(c.proved){r.transition=plan;r.certificate=c;return r;}auto b=recurrence::certify(plan,d);if(b.proved){r.transition=plan;r.certificate=b;return r;}r.reason=c.reason+"; "+b.reason;}catch(const recurrence::Unknown& e){r.reason=e.what();}return r;
}
inline std::optional<modular::Certificate> analyze_modular_loop(const modular::Program& p){try{auto c=modular::extract(p);c.annihilator=modular::krylov(c.transition,modular::Ring(p.modulus));if(modular::verify(p,c))return c;}catch(const std::invalid_argument&){}return {};}
inline word::Recovery recover_word(word::Graph& g,word::Id root,size_t bdd_limit=200000,U sat_budget=20000000){return word::recover(g,root,bdd_limit,sat_budget);}
inline invariants::Certificate analyze_polynomial_loop(const flow::Program& p,const invariants::Inputs& in,const std::vector<invariants::LinearGuard>& guards={},U budget=4096){return invariants::certify(p,in,guards,budget);}
inline invariants::InvariantResult discover_loop_invariants(const flow::Program& p,const invariants::Certificate& c,unsigned degree=3){return invariants::discover(p,c,degree);}
inline piecewise::Certificate analyze_piecewise_loop(const flow::Program& p,const invariants::Inputs& in,const piecewise::Limits& limits={}){return piecewise::certify(p,in,limits);}
inline piecewise::Partition partition_piecewise_loop(const flow::Program& p,const invariants::Inputs& in,const piecewise::PartitionLimits& limits={}){return piecewise::partition(p,in,limits);}
inline collatz::Coverage analyze_collatz(unsigned depth){return collatz::cover(depth);}
inline collatz::FiniteProof prove_collatz_prefix(collatz::U limit,unsigned depth=20){return collatz::verify_prefix(limit,depth);}
} // namespace saikyo::api
