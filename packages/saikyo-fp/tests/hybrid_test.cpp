#include "hybrid.hpp"
#include <iostream>
#include <random>
#include <chrono>
using namespace saikyo;
void check(bool b,const char* why){if(!b)throw std::runtime_error(why);}
int main(){std::mt19937 rng(42);unsigned sat_count=0,unsat_count=0;U conflicts=0;
for(int j=0;j<2500;++j){sat::Solver s;int n=1+rng()%9;for(int i=0;i<n;++i)s.var();int nc=rng()%45;for(int i=0;i<nc;++i){std::vector<int> cl;for(unsigned k=0,nn=rng()%5;k<nn;++k){int l=1+rng()%n;cl.push_back(rng()%2?l:-l);}s.add(cl);}bool satisfiable=false;for(int mask=0;mask<(1<<n);++mask){bool all=true;for(auto& cl:s.clauses){bool c=false;for(int l:cl)c|=((mask>>(std::abs(l)-1))&1)==(l>0);all&=c;}satisfiable|=all;}auto r=s.solve();check(r==(satisfiable?sat::Solver::SAT:sat::Solver::UNSAT),"CDCL mismatch");if(satisfiable){++sat_count;for(auto& cl:s.clauses){bool ok=false;for(int l:cl)ok|=s.lit(l)>0;check(ok,"invalid model");}}else {++unsat_count;check(s.verify_unsat()&&s.verify_unsat_fast(),"invalid RUP certificate");}conflicts+=s.conflicts;}
// Nontrivial random 3-CNF, without empty or unit clauses at input.
for(int j=0;j<1000;++j){sat::Solver s;int n=8;for(int i=0;i<n;++i)s.var();for(int i=0,nn=20+rng()%30;i<nn;++i){std::set<int> ids;while(ids.size()<3)ids.insert(1+rng()%n);std::vector<int> cl;for(int l:ids)cl.push_back(rng()%2?l:-l);s.add(cl);}bool yes=false;for(int mask=0;mask<(1<<n);++mask){bool all=true;for(auto& cl:s.clauses){bool c=false;for(int l:cl)c|=((mask>>(std::abs(l)-1))&1)==(l>0);all&=c;}yes|=all;}auto r=s.solve();check(r==(yes?sat::Solver::SAT:sat::Solver::UNSAT),"3-CNF mismatch");if(yes)++sat_count;else{++unsat_count;check(s.verify_unsat()&&s.verify_unsat_fast(),"3-CNF RUP");}conflicts+=s.conflicts;}
std::cout<<"CNF brute-force cross-check: "<<sat_count<<" SAT, "<<unsat_count<<" UNSAT; conflicts="<<conflicts<<'\n';
Arena a;auto p=parse(a,"(x*4+9007199254740992)+1"),q=parse(a,"x*4+9007199254740992");hybrid::Box b{};b[0]={0,1000000000000ULL,1};auto r=hybrid::prove(a,p,q,b);check(r.status==Proof::proved&&r.stats.sat_calls==0&&r.stats.checks==0,"congruence proof");
Arena c;auto u=parse(c,"(x+9007199254740992)+0"),v=parse(c,"x+9007199254740992");b[0]={0,15,1};auto t=hybrid::prove(c,u,v,b);check(t.status==Proof::proved&&t.stats.spurious&&t.stats.refined&&t.stats.learned&&t.stats.rup_verified,"CEGAR proof");std::cout<<"CEGAR: "<<t.stats.sat_calls<<" SAT calls, "<<t.stats.spurious<<" spurious, "<<t.stats.learned<<" learned\n";
Arena z;auto l=parse(z,"(x+9007199254740992)+1"),h=parse(z,"x+9007199254740992");b[0]={0,1000000000000ULL,1};auto rs=hybrid::residues(z,l,h,b,0,2);check(rs.safe==3&&rs.bad==1&&rs.unknown==0,"residue count");for(U k=0;k<4;++k){bool expected=k!=2;check(rs.zdd.contains(rs.safe_root,k)==expected,"residue zdd safe");check(rs.zdd.contains(rs.bad_root,k)!=expected,"residue zdd bad");}std::cout<<"Residue classification: "<<rs.safe<<" safe, "<<rs.bad<<" bad, "<<rs.unknown<<" unknown\n";
// Concrete native IEEE operations on random small boxes, including rounded high integers.
unsigned claims=0,checks=0;for(unsigned j=0;j<400;++j){Arena a2;std::vector<Id> nodes{a2.v(0),a2.v(1),a2.c(0),a2.c(1),a2.c(2),a2.c(9007199254740992LL)};for(int i=0;i<8;++i){Id x=nodes[rng()%nodes.size()],y=nodes[rng()%nodes.size()];nodes.push_back(a2.make(Op(2+rng()%3),x,y));}Id p2=nodes.back();hybrid::Box b2{};b2[0]={0,7,1};b2[1]={0,7,1};for(Id q2:anywhere(a2,p2)){auto f=hybrid::analyze(a2,p2,q2,b2);if(!hybrid::math_equal(f,p2,q2))continue;++claims;for(U x=0;x<8;++x)for(U y=0;y<8;++y){auto v2=hybrid::input(b2,{x,y,0,0});check(a2.eval(p2,v2)==a2.eval(q2,v2),"unsound mathematical proof");++checks;}}}
std::cout<<"Math fuzz: "<<claims<<" claims, "<<checks<<" concrete checks\n";
// Fail closed on resource exhaustion and unsupported signs.
check(hybrid::prove(c,u,v,b,0,0).status==Proof::unknown,"budget");
std::cout<<"ALL PASS\n";
}
