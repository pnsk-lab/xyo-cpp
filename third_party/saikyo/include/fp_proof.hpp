#pragma once
#include "fp_symbolic.hpp"
#include "engine.hpp"
#include "fp_algebra.hpp"
#include <chrono>
#include <random>
namespace saikyo::fp {
struct Result {enum Status {Proved,Disproved,Unknown} status=Unknown;std::string method;Input witness{};U left=0,right=0,work=0,conflicts=0,clauses=0;double math_ms=0,build_ms=0,solve_ms=0,rup_ms=0;};
inline U canon(U x){return ieee::is_nan(x)?ieee::nan:x;}
inline Result prove(const Arena& g,Id p,Id q,bool finite=false,U budget=50000000,bool sample=true,bool math=true){
    Result r;auto check=[&](const Input& in){U a=canon(g.eval(p,in)),b=canon(g.eval(q,in));if(a==b)return false;r.status=Result::Disproved;r.witness=in;r.left=a;r.right=b;return true;};
    if(math){auto t=std::chrono::steady_clock::now();bool ok=algebra::prove(g,p,q,finite);r.math_ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();if(ok){r.status=Result::Proved;r.method="single-round polynomial + IEEE class partition";return r;}}
    if(sample){std::vector<U> edge{0,ieee::sign,1,ieee::sign|1,0xfffffffffffffULL,0x10000000000000ULL,0x3ff0000000000000ULL,0x3ff199999999999aULL,0xbff199999999999aULL,0x7fefffffffffffffULL,ieee::inf,ieee::sign|ieee::inf,ieee::nan};std::mt19937_64 rng(41);for(unsigned i=0;i<edge.size()+512;++i){Input in{};for(unsigned j=0;j<vars;++j){in[j]=i<edge.size()?edge[(i+j)%edge.size()]:rng();if(finite&&(in[j]&ieee::abs)>=ieee::inf)in[j]=0;}if(check(in)){r.method="concrete witness";return r;}}}
    try {auto now=[](){return std::chrono::steady_clock::now();};auto elapsed=[](auto a,auto b){return std::chrono::duration<double,std::milli>(b-a).count();};auto start=now();word::Cnf cn;Float f(cn);std::array<Bits,vars> in;std::vector<Bits> memo(g.nodes.size());
        auto visit=[&](auto&& self,Id i)->Bits {if(!memo.at(i).empty())return memo[i];auto n=g.nodes[i];Bits b;if(n.op==Op::var){auto& v=in[n.a];if(v.empty()){for(unsigned k=0;k<64;++k)v.push_back(cn.c.s.var());if(finite)cn.c.s.add({-f.eq(f.slice(v,52,11),f.c(11,2047))});}b=v;}else if(n.op==Op::constant)b=f.c(64,ieee::from_int(n.c));else{auto a=self(self,n.a),c=self(self,n.b);b=n.op==Op::add?f.plus(a,c):n.op==Op::sub?f.minus(a,c):f.mul(a,c);}return memo[i]=b;};
        auto a=f.canonical(visit(visit,p)),b=f.canonical(visit(visit,q));cn.c.s.add({-f.eq(a,b)});r.build_ms=elapsed(start,now());cn.c.s.budget=budget;start=now();auto s=cn.c.s.solve();r.solve_ms=elapsed(start,now());r.work=cn.c.s.work;r.conflicts=cn.c.s.conflicts;r.clauses=cn.c.s.clauses.size();
        if(s==sat::Solver::UNSAT){start=now();bool ok=cn.c.s.verify_unsat_fast();r.rup_ms=elapsed(start,now());r.method=ok?"CNF + RUP":"RUP budget or verification failure";if(ok)r.status=Result::Proved;}
        else if(s==sat::Solver::SAT){Input model{};for(unsigned j=0;j<vars;++j)for(unsigned k=0;k<in[j].size();++k)if(cn.c.s.lit(in[j][k])>0)model[j]|=U{1}<<k;r.method="SAT witness replay";if(!check(model))r.method="SAT witness failed replay";}
        else r.method="SAT budget";
    }catch(const word::Limit&){r.method="circuit gate budget";}return r;
}
}
