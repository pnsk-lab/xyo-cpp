#pragma once
#include "invariants.hpp"

// Piecewise polynomial orbit certificates for side-effect-free integer-valued
// binary64 loops. No assumed branch schedules: every selected guard and source
// operation is checked over its entire phase before the phase is committed.
namespace saikyo::piecewise {
namespace iv = invariants;
using iv::Poly; using iv::Newton; using iv::Inputs; using iv::Env;
using iv::Plan; using iv::Check; using iv::Unknown; using iv::Interval;
struct Limits { U intervals=20000; unsigned phases=64; };
struct Phase {
    U begin=0,end=0; // iteration indices [begin,end); output valid also at end
    Newton output;
    std::vector<bool> path;
    bool operator==(const Phase&) const = default;
};
struct Certificate {
    bool proved=false; std::string reason; Inputs inputs{}; Poly count;
    U max_iterations=0; std::vector<Phase> phases;
    iv::Stats stats; U queries=0; unsigned split_hint=0;
};
struct Guard { Poly diff; std::string op; bool selected; };
inline std::optional<bool> truth(Interval b,const std::string& op) {
    std::optional<bool> result;
    for(auto [possible,sign]:{std::pair{b.lo<0,-1},std::pair{b.lo<=0&&b.hi>=0,0},std::pair{b.hi>0,1}}) {
        if(!possible) continue;
        bool t=flow::test(sign,op);
        if(result&&*result!=t) return {};
        result=t;
    }
    return result;
}
inline bool check_range(const Newton& a,U last,const Inputs& in,I lo,I hi,Certificate& c,const Limits& limits) {
    ++c.stats.obligations;
    c.stats.max_order=std::max(c.stats.max_order,unsigned(a.size()));
    // Endpoint checks avoid futile subdivision when a phase boundary is crossed.
    if(!iv::within(iv::bound(iv::at(a,0),in),lo,hi)||
       !iv::within(iv::bound(iv::at(a,last),in),lo,hi)) return false;
    return iv::bernstein(a,0,last,in,lo,hi,c.stats,limits.intervals);
}
struct LiftedCheck { Newton value; std::optional<std::pair<Newton,Newton>> factors; };
inline LiftedCheck lift_check(const Plan& p,const Check& q) {
    LiftedCheck r{iv::lift(p,q.value),{}};
    if(q.factors&&q.factors->first!=q.factors->second)
        r.factors=std::pair{iv::lift(p,q.factors->first),iv::lift(p,q.factors->second)};
    return r;
}
inline bool safe(const LiftedCheck& q,U last,Certificate& c,const Limits& limits) {
    const I lim=recurrence::exact_limit;
    auto range=[&](const Newton& a,I lo,I hi){return check_range(a,last,c.inputs,lo,hi,c,limits);};
    if(!range(q.value,-lim,lim))return false;
    if(!q.factors)return true;
    auto& [a,b]=*q.factors;
    if(range(a,0,lim)&&range(b,0,lim))return true;
    auto nz=[&](const Newton& t){return range(t,1,lim)||range(t,-lim,-1);};
    return nz(a)&&nz(b);
}
inline bool guard_holds(const Guard& g,const Newton& p,U last,Certificate& c,const Limits& limits) {
    // The difference is mathematical, not an executed binary64 subtraction.
    const I lim=2*recurrence::exact_limit;
    auto range=[&](I lo,I hi){return check_range(p,last,c.inputs,lo,hi,c,limits);};
    const auto& o=g.op; bool t=g.selected;
    if(o=="<") return t?range(-lim,-1):range(0,lim);
    if(o=="<=")return t?range(-lim,0):range(1,lim);
    if(o==">") return t?range(1,lim):range(-lim,0);
    if(o==">=")return t?range(0,lim):range(-lim,-1);
    if(o=="=="||o=="!="){
        bool equal=o=="=="?t:!t;
        return equal?range(0,0):(range(-lim,-1)||range(1,lim));
    }
    return false;
}
// Lower only the branch path selected at the beginning of this phase. Each
// guard is recorded in the state *before* its branch, including earlier writes.
inline void select_path(const std::vector<flow::Stmt>& body,Env& env,iv::Lower& lower,
                        const Plan& p,const Inputs& in,const std::string& index,
                        std::vector<Guard>& guards,std::vector<bool>& path,unsigned& split_hint) {
    for(auto& s:body) {
        if(++lower.steps>8192)throw Unknown("statement budget");
        if(s.kind==flow::Stmt::assign){
            if(s.name==index||!env.count(s.name))throw Unknown("write to index or undeclared loop local");
            lower.assign(s,env);
        } else if(s.kind==flow::Stmt::branch) {
            auto a=lower.expr(s.cond.a,env),b=lower.expr(s.cond.b,env);
            auto diff=iv::sum(a,b,-1);
            auto initial_diff=iv::substitute(diff,p.initial);
            auto t=truth(iv::bound(initial_diff,in),s.cond.op);
            if(!t){for(auto& [m,coef]:initial_diff)if(coef)for(unsigned i=0;i<vars;++i)if(m[i])split_hint|=1u<<i;throw Unknown("branch varies across input box at phase start");}
            guards.push_back({std::move(diff),s.cond.op,*t});path.push_back(*t);
            select_path(*t?s.body:s.other,env,lower,p,in,index,guards,path,split_hint);
        } else throw Unknown("nested loop not supported in phase compiler");
    }
}
inline Certificate certify(const flow::Program& program,Inputs inputs,const Limits& limits={}) {
    Certificate c;
    try {
        const I lim=recurrence::exact_limit;
        for(auto& d:inputs){
            if(d.range.lo< -lim||d.range.hi>lim||d.congruence.modulus<0||d.congruence.modulus>analysis::limit||d.congruence.residue< -analysis::limit||d.congruence.residue>analysis::limit)throw Unknown("invalid input facts");
            d=analysis::reduce(d);if(d.empty)throw Unknown("empty input box");
        }
        c.inputs=inputs;
        Env env;for(unsigned i=0;i<vars;++i)env[std::string(1,"xyzw"[i])]=iv::variable(i);
        std::vector<Check> pre,post;
        iv::Lower prelower{pre};const flow::Stmt* loop=nullptr;std::vector<const flow::Stmt*> tail;
        for(auto& s:program.body){if(s.kind==flow::Stmt::loop){if(loop)throw Unknown("multiple loops");loop=&s;}else if(!loop)prelower.assign(s,env);else tail.push_back(&s);}
        if(!loop||env.count(loop->name)||env.size()+1>iv::width||loop->lo< -lim||loop->lo>lim)throw Unknown("unsupported loop or state");
        auto upper=prelower.expr(loop->upper,env);
        c.count=iv::sum(upper,iv::constant(loop->lo),-1);
        for(auto& q:pre){if(!recurrence::exact(iv::bound(q.value,inputs)))throw Unknown("prelude rounding");if(q.factors&&q.factors->first!=q.factors->second&&!iv::positive_zero_safe(iv::bound(q.factors->first,inputs),iv::bound(q.factors->second,inputs)))throw Unknown("prelude signed zero");}
        auto n=iv::bound(c.count,inputs);if(n.lo<0||n.hi>lim||!recurrence::exact(iv::bound(upper,inputs)))throw Unknown("loop count/index range");
        c.max_iterations=U(n.hi);
        // Frozen loop bound: count remains a polynomial of the original inputs.
        Plan state;Env symbolic;unsigned idx=0;
        for(auto& [name,value]:env){state.names.push_back(name);state.initial[idx]=value;symbolic[name]=iv::variable(idx++);}
        // Tail only sees variables that survive the loop, not its index.
        auto tailenv=symbolic;iv::Lower postlower{post};for(auto s:tail)postlower.assign(*s,tailenv);auto output=postlower.expr(program.result,tailenv);post.push_back({output,{}});
        state.names.push_back(loop->name);state.initial[idx]=iv::constant(loop->lo);symbolic[loop->name]=iv::variable(idx);
        U begin=0;
        do {
            if(c.phases.size()>=limits.phases)throw Unknown("phase budget");
            Plan p=state;std::vector<Guard> guards;Phase phase;phase.begin=begin;auto current=symbolic;
            if(begin<c.max_iterations){
                iv::Lower body{p.body};select_path(loop->body,current,body,p,inputs,loop->name,guards,phase.path,c.split_hint);
                for(unsigned i=0;i<idx;++i)p.transition[i]=current.at(p.names[i]);
                p.transition[idx]=iv::sum(iv::variable(idx),iv::constant(1));
            } else for(unsigned i=0;i<=idx;++i)p.transition[i]=iv::variable(i);
            std::vector<LiftedCheck> bodychecks,postchecks;
            for(auto& q:p.body)bodychecks.push_back(lift_check(p,q));
            for(auto& q:post)postchecks.push_back(lift_check(p,q));
            std::vector<Newton> guardpolys;for(auto& g:guards)guardpolys.push_back(iv::lift(p,g.diff));
            auto feasible=[&](U len){++c.queries;
                if(c.stats.intervals>=limits.intervals)return false;
                if(len){for(size_t j=0;j<guards.size();++j)if(!guard_holds(guards[j],guardpolys[j],len-1,c,limits))return false;for(auto& q:bodychecks)if(!safe(q,len-1,c,limits))return false;}
                for(auto& q:postchecks)if(!safe(q,len,c,limits))return false;
                return true;
            };
            U remain=c.max_iterations-begin,len=remain;
            if(!feasible(len)){
                if(!remain||!feasible(1))throw Unknown("no certified progress (branch, rounding, or budget)");
                U lo=1,hi=remain;while(lo<hi){U m=lo+(hi-lo+1)/2;if(feasible(m))lo=m;else hi=m-1;}len=lo;
            }
            phase.end=begin+len;phase.output=iv::lift(p,output);
            c.phases.push_back(std::move(phase));
            begin+=len;
            if(begin<c.max_iterations)for(unsigned i=0;i<=idx;++i)state.initial[i]=iv::at(iv::lift(p,iv::variable(i)),len);
        }while(begin<c.max_iterations);
        c.proved=true;
    }catch(const Unknown& e){c.reason=e.what();}catch(const std::invalid_argument& e){c.reason=e.what();}
    return c;
}
inline std::optional<double> evaluate(const Certificate& c,const std::array<double,vars>& values){
    if(!c.proved||std::fegetround()!=FE_TONEAREST)return {};
    try{std::array<I,vars> v{};for(unsigned i=0;i<vars;++i){auto x=values[i];if(!std::isfinite(x)||std::trunc(x)!=x||x< -double(recurrence::exact_limit)||x>double(recurrence::exact_limit)||(x==0&&std::signbit(x)))return {};v[i]=I(x);if(!c.inputs[i].contains(v[i]))return {};}
        I n=iv::eval(c.count,v);if(n<0||n>c.max_iterations)return {};
        auto it=std::lower_bound(c.phases.begin(),c.phases.end(),U(n),[](const Phase& p,U t){return p.end<t;});
        if(it==c.phases.end()||n<it->begin)return {};
        I r=iv::eval(iv::at(it->output,U(n)-it->begin),v);if(r< -recurrence::exact_limit||r>recurrence::exact_limit)return {};return double(r);
    }catch(const Unknown&){return {};}
}
inline bool verify(const flow::Program& p,const Inputs& in,const Certificate& c,const Limits& limits={}) {
    auto a=certify(p,in,limits);return a.proved&&c.proved&&a.inputs==c.inputs&&a.count==c.count&&a.max_iterations==c.max_iterations&&a.phases==c.phases;
}
// Input-dependent phase schedules: split only variables that participate in
// an unresolved guard. Disjoint integer boxes cover the original domain;
// failed leaves are retained as UNKNOWN, never treated as safe.
struct PartitionLimits { Limits phase; unsigned boxes=128; };
struct Partition {
    bool complete=false; std::vector<Certificate> proved,unknown;
    unsigned visited=0;
};
inline Partition partition(const flow::Program& p,const Inputs& input,const PartitionLimits& limits={}) {
    Partition result;
    std::vector<Inputs> todo{input};
    while(!todo.empty()){
        auto box=todo.back();todo.pop_back();
        if(result.visited>=limits.boxes){Certificate c;c.inputs=box;c.reason="input partition budget";result.unknown.push_back(std::move(c));continue;}
        ++result.visited;auto c=certify(p,box,limits.phase);
        if(c.proved){result.proved.push_back(std::move(c));continue;}
        std::optional<unsigned> k; I width=0;
        for(unsigned i=0;i<vars;++i)if(c.split_hint&(1u<<i)){
            I w=c.inputs[i].range.hi-c.inputs[i].range.lo;
            if(w>width){k=i;width=w;}
        }
        if(!k){result.unknown.push_back(std::move(c));continue;}
        auto a=c.inputs,b=c.inputs; I mid=a[*k].range.lo+width/2;
        a[*k].range.hi=mid;b[*k].range.lo=mid+1;
        a[*k]=analysis::reduce(a[*k]);b[*k]=analysis::reduce(b[*k]);
        if(!b[*k].empty)todo.push_back(b);
        if(!a[*k].empty)todo.push_back(a);
    }
    result.complete=result.unknown.empty()&&!result.proved.empty();return result;
}
inline std::optional<double> evaluate(const Partition& p,const std::array<double,vars>& values){
    for(auto& c:p.proved)if(auto v=evaluate(c,values))return v;
    return {};
}
inline bool verify(const flow::Program& p,const Inputs& in,const Partition& result,const PartitionLimits& limits={}){
    auto a=partition(p,in,limits);
    if(!a.complete||!result.complete||!result.unknown.empty()||a.proved.size()!=result.proved.size())return false;
    for(size_t i=0;i<a.proved.size();++i){auto& x=a.proved[i];auto& y=result.proved[i];if(!y.proved||x.inputs!=y.inputs||x.count!=y.count||x.max_iterations!=y.max_iterations||x.phases!=y.phases)return false;}
    return true;
}
} // namespace saikyo::piecewise
