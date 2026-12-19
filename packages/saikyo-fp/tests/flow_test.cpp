#include "flow.hpp"
#include <iostream>
#include <random>
#include <cfenv>
using namespace saikyo;
using namespace saikyo::flow;
void check(bool v,const char* msg){if(!v)throw std::runtime_error(msg);}
int main(){std::fesetround(FE_TONEAREST);
    auto p=flow::parse("if (x < 0) { r = (0-x)*y+(0-x)*z; } else { r=x*y+x*z; } return r;");
    auto q=flow::parse("if (x < 0) { r = (0-x)*(y+z); } else { r=x*(y+z); } return r;");
    Domain d;d[0]={-100000,100000,0};d[1]=d[2]={1,100000,0};auto r=flow::prove(p,q,d);check(r.status==Proof::proved&&r.stats.symbolic==2&&r.stats.points==0&&r.stats.splits==1,"threshold proof");
    p=flow::parse("r=x; for i in 0..1000000000 { r=r+y; } return r;");q=flow::parse("return x+1000000000*y;");d={};d[0]={1,100000,0};d[1]={1,100,0};r=flow::prove(p,q,d);check(r.status==Proof::proved&&r.stats.elided==1000000000&&r.stats.unrolled==0,"billion loop");
    p=flow::parse("r=x; for i in 0..y { r=r+z; } return r;");q=flow::parse("return x+y*z;");d[1]={0,1000000000,0};d[2]={1,100,0};r=flow::prove(p,q,d);check(r.status==Proof::proved&&r.stats.elided==1000000000&&r.stats.points==0,"dynamic loop");
    auto neg=flow::parse("r=x; for i in 0..y { r=r-z; } return r;");auto neg_q=flow::parse("return x-y*z;");d[0]={-100,100,0};d[2]={-10,10,0};check(flow::prove(neg,neg_q,d).status==Proof::proved,"negative loop step");
    // Compare lowerer against independent native iterative code on 20,000 random inputs.
    std::mt19937_64 rng(42);for(unsigned j=0;j<10000;++j){int x=int(rng()%2001)-1000,n=int(rng()%101),z=int(rng()%201)-100;Domain b;b[0]={x,x,-2};b[1]={n,n,0};b[2]={z,z,-3};auto in=point(b);volatile double dx=std::bit_cast<double>(in[0]),dz=std::bit_cast<double>(in[2]);double plus=dx,minus=dx;for(int k=0;k<n;++k){plus=plus+dz;minus=minus-dz;}
        for(auto [prog,expected]:{std::pair{&p,plus},std::pair{&neg,minus}}){Arena a;Stats st;Limits lim;auto root=Lower(a,b,lim,st).run(*prog);check(a.eval(root,in)==std::bit_cast<U>(expected),"native iterative comparison");}}
    p=flow::parse("r=x; for i in 0..4 { for j in 0..3 { if (i < j) { r=r+y; } else { r=r-y; } } } return r;");q=flow::parse("return x-6*y;");d={};d[0]={-100,100,0};d[1]={-10,10,0};check(flow::prove(p,q,d).status==Proof::proved,"nested loops");
    p=flow::parse("if (x == 0) { r=1; } else { r=2; } return r;");q=flow::parse("if (x != 0) { r=2; } else { r=1; } return r;");d={};d[0]={-1000000000,1000000000,0};r=flow::prove(p,q,d);check(r.status==Proof::proved&&r.stats.splits==2,"equality partitions");
    p=flow::parse("r=x; for i in 0..2 { r=r+1; } return r;");q=flow::parse("return x+2;");d={};d[0]={4503599627370496LL,4503599627370595LL,1};auto c=flow::classify(p,q,d);check(c.bad==50&&c.unknown==0,"rounding classification");r=flow::prove(p,q,d);check(r.status==Proof::disproved&&r.p!=r.q,"rounding counterexample");
    p=flow::parse("r=x; for i in 0..1000000000 { r=r*x; } return r;");q=flow::parse("return x;");d={};d[0]={1,2,0};check(flow::prove(p,q,d).status==Proof::unknown,"unsupported large recurrence fails closed");
    p=flow::parse("r=x; for i in 0..y { r=r*i; } return r;");q=flow::parse("return x;");d[1]={0,2,0};r=flow::prove(p,q,d);check(r.status==Proof::disproved,"variable count fallback");
    p=flow::parse("return x*(-1);");q=flow::parse("return 0;");d={};d[0]={0,0,0};check(flow::prove(p,q,d).status==Proof::disproved,"signed zero");
    p=flow::parse("return (x*x)-(x*x);");q=flow::parse("return 0;");d[0]={1,1,970};check(flow::prove(p,q,d).status==Proof::unknown,"NaN not proved");
    p=flow::parse("if ((x*x)-(x*x) != 0) { r=1; } else { r=2; } return r;");q=flow::parse("return 1;");check(flow::prove(p,q,d).status==Proof::proved,"unordered branch");
    p=flow::parse("r=x; for i in 0..2 { r=r+y; } return r;");q=flow::parse("return x+2*y;");d={};d[0]={-1,1,0};d[1]={-1,1,0};Limits lim;lim.regions=0;check(flow::prove(p,q,d,lim).status==Proof::unknown,"budget");
    bool rejected=false;try{d[0]={2,2,1023};flow::prove(p,q,d);}catch(const std::invalid_argument&){rejected=true;}check(rejected,"invalid grid rejected");
    std::cout<<"control-flow tests PASS; native loop comparisons: 20000\n";
}
