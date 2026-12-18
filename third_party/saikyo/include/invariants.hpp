#pragma once
#include "closed.hpp"
#include <functional>

// Bounded exact integer analysis. Exhaustion is UNKNOWN, not a proof.
namespace saikyo::invariants {
using recurrence::Unknown; using recurrence::Interval;
using closed::add; using closed::mul;
constexpr unsigned width=10, max_degree=10, max_terms=2048;
using Mon=std::array<unsigned char,width>;
using Poly=std::map<Mon,I>;
using Sub=std::array<Poly,width>;
using Inputs=analysis::Inputs;
inline I neg(I a){return mul(a,-1);}
inline I abs_i(I a){return a<0?neg(a):a;}
inline I gcd(I a,I b){a=abs_i(a);b=abs_i(b);while(b){I t=a%b;a=b;b=t;}return a;}
inline unsigned degree(const Mon& m){unsigned d=0;for(auto x:m)d+=x;return d;}
inline void term(Poly& p,Mon m,I c){if(!c)return;if(degree(m)>max_degree)throw Unknown("monomial degree budget");auto& a=p[m];a=add(a,c);if(!a)p.erase(m);if(p.size()>max_terms)throw Unknown("polynomial term budget");}
inline Poly constant(I x){Poly p;term(p,{},x);return p;}
inline Poly variable(unsigned i){if(i>=width)throw Unknown("state dimension budget");Mon m{};m[i]=1;return {{m,1}};}
inline Poly sum(Poly a,const Poly& b,I scale=1){for(auto [m,c]:b)term(a,m,mul(c,scale));return a;}
inline Mon mon_product(Mon a,const Mon& b){for(unsigned i=0;i<width;++i)a[i]+=b[i];if(degree(a)>max_degree)throw Unknown("monomial degree budget");return a;}
inline Poly product(const Poly& a,const Poly& b){if(a.size()*b.size()>200000)throw Unknown("polynomial product budget");Poly p;for(auto [m,c]:a)for(auto [n,d]:b)term(p,mon_product(m,n),mul(c,d));return p;}
inline Poly scale(const Poly& a,I b){Poly p;for(auto [m,c]:a)term(p,m,mul(c,b));return p;}
inline Poly power(Poly a,unsigned n){Poly r=constant(1);while(n){if(n&1)r=product(r,a);n>>=1;if(n)a=product(a,a);}return r;}
inline Poly substitute(const Poly& p,const Sub& s){Poly r;for(auto [m,c]:p){auto t=constant(c);for(unsigned i=0;i<width;++i)if(m[i])t=product(t,power(s[i],m[i]));r=sum(std::move(r),t);}return r;}
inline Poly primitive(Poly p){I g=0;for(auto [m,c]:p)g=gcd(g,c);if(g){if(p.rbegin()->second<0)g=neg(g);for(auto& [m,c]:p)c/=g;}return p;}
inline I ipow(I x,unsigned n){I r=1;while(n--)r=mul(r,x);return r;}
inline Interval times(Interval a,Interval b){I v[]={mul(a.lo,b.lo),mul(a.lo,b.hi),mul(a.hi,b.lo),mul(a.hi,b.hi)};return {*std::min_element(v,v+4),*std::max_element(v,v+4)};}
inline Interval bound(const Poly& p,const Inputs& in){Interval r{};for(auto [m,c]:p){Interval t{c,c};for(unsigned i=0;i<width;++i)if(m[i]){if(i>=vars)throw Unknown("unsubstituted state");auto b=in[i].range;I l=ipow(b.lo,m[i]),h=ipow(b.hi,m[i]);Interval q{std::min(l,h),std::max(l,h)};if(!(m[i]&1)&&b.lo<=0&&b.hi>=0)q.lo=0;t=times(t,q);}r={add(r.lo,t.lo),add(r.hi,t.hi)};}return r;}
inline I eval(const Poly& p,const std::array<I,vars>& v){I r=0;for(auto [m,c]:p){for(unsigned i=0;i<width;++i)if(m[i]){if(i>=vars)throw Unknown("unsubstituted state");c=mul(c,ipow(v[i],m[i]));}r=add(r,c);}return r;}
// Conjunctive Presburger fragment: affine expressions constrained by interval
// and congruence. Reduced-product propagation is sound but incomplete.
struct LinearGuard {std::array<int64_t,vars> coeff{};int64_t offset=0;analysis::DomainFact allowed;};
inline Inputs reduce_inputs(Inputs in,const std::vector<LinearGuard>& guards){Arena a;analysis::Request r;r.inputs=in;auto zero=a.c(0);r.left=r.right=zero;for(const auto& g:guards){auto p=a.c(g.offset);for(unsigned i=0;i<vars;++i)if(g.coeff[i])p=a.add(p,a.mul(a.c(g.coeff[i]),a.v(i)));r.assumptions.push_back({p,g.allowed});} // These assumptions are on exact integer affine forms, not rounded expressions.
    // Only bridge when all constructed arithmetic is exact and sign-independent numerically.
    auto facts=saikyo::analyze(a,[&]{Domain d;for(unsigned i=0;i<vars;++i)d[i]={int64_t(in[i].range.lo),int64_t(in[i].range.hi),0};return d;}());
    for(const auto& f:facts)if(!f.exact)throw Unknown("affine guard not exact in binary64");
    auto s=analysis::analyze(a,r);if(s.infeasible)throw Unknown("empty guard domain");return s.inputs;
}
struct Check {Poly value;std::optional<std::pair<Poly,Poly>> factors;};
using Env=std::map<std::string,Poly>;
struct Lower {
    std::vector<Check>& checks;unsigned steps=0;
    Poly expr(const flow::E& e,const Env& env){if(!e||++steps>8192)throw Unknown("expression budget");using E=flow::Expr;
        if(e->kind==E::constant){if(e->value< -recurrence::exact_limit||e->value>recurrence::exact_limit)throw Unknown("inexact source constant");return constant(e->value);}
        if(e->kind==E::variable){auto i=env.find(e->name);if(i==env.end())throw Unknown("uninitialized variable "+e->name);return i->second;}
        auto a=expr(e->a,env);if(e->kind==E::power){if(e->value<0||e->value>32)throw Unknown("power budget");if(!e->value)return constant(1);auto r=a;for(int64_t i=1;i<e->value;++i){auto q=product(r,a);checks.push_back({q,std::pair{r,a}});r=std::move(q);}return r;}
        auto b=expr(e->b,env);if(e->kind==E::mul){auto q=product(a,b);checks.push_back({q,std::pair{a,b}});return q;}
        if(e->kind!=E::add&&e->kind!=E::sub)throw Unknown("unsupported expression");
        auto q=sum(a,b,e->kind==E::add?1:-1);checks.push_back({q,{}});return q;
    }
    void assign(const flow::Stmt& s,Env& env){if(s.kind!=flow::Stmt::assign)throw Unknown("only straight-line polynomial loop bodies");env[s.name]=expr(s.expr,env);}
};
struct Plan {Sub initial,transition;std::vector<std::string> names;std::vector<Check> pre,body,post;Poly count,result;};
inline Plan extract(const flow::Program& p){Plan r;Env env;for(unsigned i=0;i<vars;++i)env[std::string(1,"xyzw"[i])]=variable(i);Lower pre{r.pre};const flow::Stmt* loop=nullptr;std::vector<const flow::Stmt*> post;
    for(auto& s:p.body)if(s.kind==flow::Stmt::loop){if(loop)throw Unknown("multiple loops");loop=&s;}else if(!loop)pre.assign(s,env);else post.push_back(&s);
    if(!loop||env.count(loop->name))throw Unknown("missing loop or shadowed index");
    if(loop->lo< -recurrence::exact_limit||loop->lo>recurrence::exact_limit)throw Unknown("inexact loop index");
    r.count=sum(pre.expr(loop->upper,env),constant(loop->lo),-1);r.pre.push_back({r.count,{}});if(env.size()+1>width)throw Unknown("state dimension budget");Env state;
    for(auto& [n,v]:env){unsigned i=r.names.size();r.names.push_back(n);r.initial[i]=v;state[n]=variable(i);}unsigned idx=r.names.size();r.names.push_back(loop->name);r.initial[idx]=constant(loop->lo);state[loop->name]=variable(idx);
    Lower body{r.body};for(auto& s:loop->body){if(s.name==loop->name)throw Unknown("write to index");body.assign(s,state);}for(unsigned i=0;i<idx;++i)r.transition[i]=state.at(r.names[i]);r.transition[idx]=sum(variable(idx),constant(1));
    state.clear();for(unsigned i=0;i<idx;++i)state[r.names[i]]=variable(i);Lower tail{r.post};for(auto s:post)tail.assign(*s,state);r.result=tail.expr(p.result,state);r.post.push_back({r.result,{}});return r;
}
using Newton=std::vector<Poly>;
// Krylov sequence under the polynomial pullback T: p -> p(F(s)).
// A finite difference chain reaching zero is a certificate (T-I)^k p=0.
inline Newton lift(const Plan& p,Poly q,unsigned max_order=9){Newton c;for(unsigned k=0;k<=max_order;++k){if(q.empty())return c;c.push_back(substitute(q,p.initial));if(k==max_order)break;q=sum(substitute(q,p.transition),q,-1);}throw Unknown("non-polynomial orbit or finite difference budget");}
inline Poly at(const Newton& c,U n){Poly r;for(unsigned j=0;j<c.size();++j)r=sum(std::move(r),c[j],closed::choose(n,j));return r;}
struct Stats {U intervals=0,splits=0,obligations=0;unsigned max_order=0;};
inline bool within(Interval q,I lo,I hi){return q.lo>=lo&&q.hi<=hi;}
inline bool bernstein(const Newton& c,U l,U h,const Inputs& in,I low,I high,Stats& st,U budget){if(st.intervals++>=budget)return false;if(c.empty())return low<=0&&high>=0;unsigned d=c.size()-1;U n=h-l;
    if(n<d||n==0){for(U t=l;;++t){if(!within(bound(at(c,t),in),low,high))return false;if(t==h)break;}return true;}
    Newton shifted(c.size());for(unsigned j=0;j<=d;++j)for(unsigned k=j;k<=d;++k)shifted[j]=sum(std::move(shifted[j]),c[k],closed::choose(l,k-j));I fac=1;for(unsigned j=2;j<=d;++j)fac=mul(fac,j);
    bool ok=true;for(unsigned k=0;k<=d;++k){Poly b;for(unsigned j=0;j<=k;++j){I w=mul(mul(closed::choose(n,j),closed::choose(k,j)),fac/closed::choose(d,j));b=sum(std::move(b),shifted[j],w);}if(!within(bound(b,in),mul(low,fac),mul(high,fac))){ok=false;break;}}if(ok)return true;++st.splits;U m=l+n/2;return bernstein(c,l,m,in,low,high,st,budget)&&bernstein(c,m+1,h,in,low,high,st,budget);
}
inline bool positive_zero_safe(Interval a,Interval b){return (a.lo>=0&&b.lo>=0)||((a.lo>0||a.hi<0)&&(b.lo>0||b.hi<0));}
struct Certificate {bool proved=false;std::string reason;Inputs inputs;Poly count;Newton output;U max_iterations=0;Stats stats;};
inline Certificate certify(const flow::Program& program,Inputs inputs,const std::vector<LinearGuard>& guards={},U budget=4096){Certificate c;try{for(auto& d:inputs){if(d.congruence.modulus<0||d.congruence.modulus>analysis::limit||d.congruence.residue< -analysis::limit||d.congruence.residue>analysis::limit||d.range.lo< -recurrence::exact_limit||d.range.hi>recurrence::exact_limit)throw Unknown("invalid input facts");d=analysis::reduce(d);if(d.empty||d.range.lo< -recurrence::exact_limit||d.range.hi>recurrence::exact_limit)throw Unknown("expected nonempty exact integer inputs");}c.inputs=reduce_inputs(inputs,guards);auto p=extract(program);c.count=p.count;auto check_pre=[&](const Check& q){if(!recurrence::exact(bound(q.value,c.inputs)))throw Unknown("prelude rounding");if(q.factors&&q.factors->first!=q.factors->second&&!positive_zero_safe(bound(q.factors->first,c.inputs),bound(q.factors->second,c.inputs)))throw Unknown("prelude signed zero");};for(auto& q:p.pre)check_pre(q);auto n=bound(p.count,c.inputs);if(n.lo<0||n.hi>recurrence::exact_limit)throw Unknown("loop count range");c.max_iterations=U(n.hi);
    // Index is exact and loop counter is read only. Check every source operation,
    // not just the simplified output. +0-only input is part of the contract.
    auto prove_range=[&](const Poly& f,U last,I lo,I hi){auto a=lift(p,f);c.stats.max_order=std::max(c.stats.max_order,unsigned(a.size()));++c.stats.obligations;return bernstein(a,0,last,c.inputs,lo,hi,c.stats,budget);};
    auto check=[&](const Check& q,U last){I lim=recurrence::exact_limit;if(!prove_range(q.value,last,-lim,lim))throw Unknown("intermediate exactness unproved");if(q.factors&&q.factors->first!=q.factors->second){auto a=q.factors->first,b=q.factors->second;bool nn=prove_range(a,last,0,lim)&&prove_range(b,last,0,lim);if(!nn){auto nz=[&](const Poly& v){return prove_range(v,last,1,lim)||prove_range(v,last,-lim,-1);};if(!nz(a)||!nz(b))throw Unknown("signed zero unproved");}}};
    if(c.max_iterations)for(auto& q:p.body)check(q,c.max_iterations-1);
    for(auto& q:p.post)check(q,c.max_iterations);
    c.output=lift(p,p.result);c.proved=true;
    }catch(const Unknown& e){c.reason=e.what();}catch(const std::invalid_argument& e){c.reason=e.what();}return c;}
inline std::optional<double> evaluate(const Certificate& c,const std::array<double,vars>& values){if(!c.proved||std::fegetround()!=FE_TONEAREST)return {};try{std::array<I,vars> v{};for(unsigned i=0;i<vars;++i){auto x=values[i];if(!std::isfinite(x)||std::trunc(x)!=x||x< -double(recurrence::exact_limit)||x>double(recurrence::exact_limit)||(x==0&&std::signbit(x)))return {};v[i]=I(x);if(!c.inputs[i].contains(v[i]))return {}; }I n=eval(c.count,v);if(n<0||n>c.max_iterations)return {};I r=eval(at(c.output,U(n)),v);if(r< -recurrence::exact_limit||r>recurrence::exact_limit)return {};return double(r);}catch(const Unknown&){return {};}}
} // namespace saikyo::invariants

namespace saikyo::invariants {
// Sparse fraction-free elimination of the columns of T-I. Each elimination
// tracks the original polynomial; a zero column certifies a conserved quantity.
inline void monomials(unsigned pos,unsigned n,unsigned left,Mon m,std::vector<Mon>& out){if(pos==n){out.push_back(m);if(out.size()>512)throw Unknown("invariant basis budget");return;}for(unsigned i=0;i<=left;++i){m[pos]=i;monomials(pos+1,n,left-i,m,out);}}
struct Relation {Poly delta,source;};
inline std::vector<Poly> conserved(const Plan& p,unsigned d=3){if(d>4)throw Unknown("invariant degree budget");std::vector<Mon> ms;monomials(0,p.names.size(),d,{},ms);std::map<Mon,Relation> pivots;std::vector<Poly> out;
    for(auto m:ms){if(!degree(m))continue;Poly q{{m,1}},v=sum(substitute(q,p.transition),q,-1);while(!v.empty()){auto lead=*v.rbegin();auto i=pivots.find(lead.first);if(i==pivots.end())break;I b=i->second.delta.rbegin()->second;v=sum(scale(v,b),i->second.delta,neg(lead.second));q=sum(scale(q,b),i->second.source,neg(lead.second));I g=0;for(auto [k,c]:q)g=gcd(g,c);for(auto [k,c]:v)g=gcd(g,c);if(g>1){for(auto& [k,c]:q)c/=g;for(auto& [k,c]:v)c/=g;}}
        if(v.empty()){q=primitive(std::move(q));if(!q.empty()&&substitute(q,p.transition)==q)out.push_back(q);}
        else {Mon lead=v.rbegin()->first;pivots.emplace(lead,Relation{std::move(v),std::move(q)});}}
    return out;
}
inline bool divides(const Mon& a,const Mon& b){for(unsigned i=0;i<width;++i)if(a[i]>b[i])return false;return true;}
inline Mon quotient(Mon a,const Mon& b){for(unsigned i=0;i<width;++i)a[i]-=b[i];return a;}
inline Poly shift(const Poly& p,const Mon& m,I c){Poly r;for(auto [k,v]:p)term(r,mon_product(k,m),mul(v,c));return r;}
// Fraction-free normal form over Q, with a fixed lexicographic monomial order.
// The returned polynomial is a nonzero scalar multiple of a rational remainder.
inline Poly remainder(Poly f,const std::vector<Poly>& basis,U& steps,U budget){Poly r;while(!f.empty()){if(++steps>budget)throw Unknown("Groebner reduction budget");auto [m,c]=*f.rbegin();bool changed=false;for(auto& g:basis){if(g.empty())continue;auto [n,b]=*g.rbegin();if(!divides(n,m))continue;f=sum(scale(f,b),shift(g,quotient(m,n),neg(c)));r=scale(r,b);changed=true;break;}if(!changed){term(r,m,c);f.erase(m);}I k=0;for(auto [m0,v]:f)k=gcd(k,v);for(auto [m0,v]:r)k=gcd(k,v);if(k>1){for(auto& [m0,v]:f)v/=k;for(auto& [m0,v]:r)v/=k;}}return primitive(std::move(r));}
inline std::vector<Poly> groebner(std::vector<Poly> generators,U budget=20000){std::vector<Poly> b;U steps=0;for(auto& g:generators){auto r=remainder(g,b,steps,budget);if(!r.empty())b.push_back(std::move(r));}for(size_t j=0;j<b.size();++j){if(b.size()>128)throw Unknown("Groebner basis budget");for(size_t i=0;i<j;++i){auto [m,a]=*b[i].rbegin();auto [n,c]=*b[j].rbegin();Mon l{};bool coprime=true;for(unsigned k=0;k<width;++k){l[k]=std::max(m[k],n[k]);if(m[k]&&n[k])coprime=false;}if(coprime)continue;auto s=sum(shift(b[i],quotient(l,m),c),shift(b[j],quotient(l,n),neg(a)));auto r=remainder(std::move(s),b,steps,budget);if(!r.empty())b.push_back(std::move(r));}}return b;}
struct InvariantResult {std::vector<Poly> conserved, equations, basis;bool complete=false;std::string reason;};
// Only use equations whose initial value is constant on the certified input box.
inline InvariantResult discover(const flow::Program& program,const Certificate& c,unsigned d=3){InvariantResult r;if(!c.proved){r.reason="IEEE exactness not certified";return r;}try{auto fresh=certify(program,c.inputs);if(!fresh.proved||fresh.output!=c.output||fresh.count!=c.count||fresh.max_iterations!=c.max_iterations)throw Unknown("certificate does not match program");auto p=extract(program);r.conserved=conserved(p,d);for(auto& f:r.conserved){auto q=bound(substitute(f,p.initial),c.inputs);if(q.lo==q.hi)r.equations.push_back(sum(f,constant(q.lo),-1));}r.basis=groebner(r.equations);r.complete=true;}catch(const Unknown& e){r.reason=e.what();}return r;}
inline bool implies_zero(const InvariantResult& r,const Poly& p){if(!r.complete)return false;try{U steps=0;return remainder(p,r.basis,steps,20000).empty();}catch(const Unknown&){return false;}}
// Recompute proof; no trust in host-supplied cached coefficients.
inline bool verify(const flow::Program& p,const Inputs& in,const std::vector<LinearGuard>& guards,const Certificate& c,U budget=4096){auto a=certify(p,in,guards,budget);return a.proved&&c.proved&&a.inputs==c.inputs&&a.count==c.count&&a.output==c.output&&a.max_iterations==c.max_iterations;}
} // namespace saikyo::invariants
