#pragma once
#include "analysis.hpp"
#include "closed.hpp"
#include "invariants.hpp"
#include "piecewise.hpp"
#include "saturation.hpp"
#include <variant>

// Host-facing, analysis-only entry points for the FP optimization subset.
// No execution engine or LLVM required.
namespace saikyo::api {
using analysis::Request;
using analysis::Result;
using analysis::Candidate;
using saturation::Session;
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
inline invariants::Certificate analyze_polynomial_loop(const flow::Program& p,const invariants::Inputs& in,const std::vector<invariants::LinearGuard>& guards={},U budget=4096){return invariants::certify(p,in,guards,budget);}
inline invariants::InvariantResult discover_loop_invariants(const flow::Program& p,const invariants::Certificate& c,unsigned degree=3){return invariants::discover(p,c,degree);}
inline piecewise::Certificate analyze_piecewise_loop(const flow::Program& p,const invariants::Inputs& in,const piecewise::Limits& limits={}){return piecewise::certify(p,in,limits);}
inline piecewise::Partition partition_piecewise_loop(const flow::Program& p,const invariants::Inputs& in,const piecewise::PartitionLimits& limits={}){return piecewise::partition(p,in,limits);}
} // namespace saikyo::api
