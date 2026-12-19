#include "fp_symbolic.hpp"
#include <iostream>
#include <random>
#include <chrono>
#include <bit>
using namespace saikyo;
using namespace saikyo::fp;
void require(bool ok,const char* msg){if(!ok)throw std::runtime_error(msg);}
U native(U a,U b,int op){volatile double x=std::bit_cast<double>(a),y=std::bit_cast<double>(b);double r=op==0?x+y:op==1?x-y:x*y;U t=std::bit_cast<U>(r);return ieee::is_nan(t)?ieee::nan:t;}
int main(){Concrete l;Float f(l);std::mt19937_64 rng(180);size_t count=0;
auto test=[&](U a,U b){auto p=f.c(64,a),q=f.c(64,b);for(int op=0;op<3;++op){U got=read(op==0?f.plus(p,q):op==1?f.minus(p,q):f.mul(p,q)),expected=native(a,b,op);if(got!=expected){std::cerr<<std::hex<<a<<" "<<b<<" op="<<op<<" got="<<got<<" expected="<<expected<<'\n';throw std::runtime_error("fp mismatch");}++count;}};
std::vector<U> edges{0,ieee::sign,1,2,3,0xfffffffffffffULL,0x10000000000000ULL,0x10000000000001ULL,0x3ff0000000000000ULL,0x3fefffffffffffffULL,0x3ff0000000000001ULL,0x7fefffffffffffffULL,ieee::inf,ieee::nan,ieee::inf|1};for(auto a:edges)for(auto b:edges)for(U s:{U(0),ieee::sign})test(a,b^s);
for(int i=0;i<12000;++i){U a=rng(),b=rng();test(a,b);if(i<4000){b=(b&0x800fffffffffffffULL)|(a&0x7ff0000000000000ULL);test(a,b);}}
std::cout<<"native circuit comparisons="<<count<<'\n';
// A nontrivial bit-blast query: multiplication by 1 across all 64-bit patterns.
word::Cnf cn;Float fc(cn);Bits x;for(unsigned i=0;i<64;++i)x.push_back(cn.input(i));auto p=fc.mul(x,fc.c(64,0x3ff0000000000000ULL));auto q=fc.canonical(x);cn.c.s.add({fc.n(fc.eq(p,q))});auto start=std::chrono::steady_clock::now();cn.c.s.budget=50000000;auto res=cn.c.s.solve();double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();std::cout<<"mul-one: result="<<res<<" clauses="<<cn.c.s.clauses.size()<<" conflicts="<<cn.c.s.conflicts<<" work="<<cn.c.s.work<<" ms="<<ms<<std::endl;require(res==sat::Solver::UNSAT,"mul-one proof incomplete");bool ok=cn.c.s.verify_unsat_fast();std::cout<<"RUP="<<ok<<std::endl;require(ok,"RUP failure");
}
