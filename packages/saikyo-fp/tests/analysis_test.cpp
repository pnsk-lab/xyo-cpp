#include "saikyo_api.hpp"
#include <iostream>
#include <random>
#include <chrono>
using namespace saikyo;
namespace A=saikyo::analysis;
static void require(bool v,const char* s){if(!v)throw std::runtime_error(s);}
static U native(const Arena& a,Id root,const Input& in){std::vector<double> values(root+1);for(Id i=0;i<=root;++i){auto n=a.nodes[i];if(n.op==Op::var)values[i]=std::bit_cast<double>(in[n.a]);else if(n.op==Op::constant)values[i]=double(n.c);else{double x=values[n.a],y=values[n.b];values[i]=n.op==Op::add?x+y:n.op==Op::sub?x-y:x*y;}}return std::bit_cast<U>(values[root]);}
static Input point(int64_t x,int64_t y=0,int64_t z=0,int64_t w=0){return {ieee::from_int(x),ieee::from_int(y),ieee::from_int(z),ieee::from_int(w)};}
int main(){
    // CRT and signed interval reduction.
    auto c=A::meet(A::box(0,1000,3,16),A::box(0,1000,1,3));require(c.range.lo==19&&c.range.hi==979&&c.congruence.modulus==48,"CRT");
    require(A::meet(A::box(-100,100,0,2),A::box(-100,100,1,2)).empty,"contradiction");
    auto neg=A::box(-10,10,3,4);require(neg.range.lo==-9&&neg.range.hi==7,"negative residues");
    auto kb=A::known_low_bits(A::box(0,1000,3,16));require(kb.mask==15&&kb.value==3,"known bits");
    Arena g;auto x=g.v(0),y=g.v(1),z=g.v(2);auto sum=g.add(x,y);auto p=g.mul(sum,z),q=g.mul(g.c(1000),z);A::Request r;r.left=p;r.right=q;r.inputs=A::integer_inputs(0,1000000);r.inputs[0]=A::box(0,1000000,3,16);r.inputs[1]=A::box(0,1000000,1,4);r.assumptions={{sum,A::box(1000,1000)}};
    auto out=A::prove(g,r);require(out.status==Proof::proved&&!out.state.infeasible,"path proof");require(out.state.inputs[0].range.hi==995&&out.state.inputs[1].range.hi==997&&out.state.inputs[1].congruence.modulus==16,"backward reduction");require(A::verify(g,{r}),"replay certificate");
    auto t=std::chrono::steady_clock::now();for(int i=0;i<2000;++i){auto v=A::prove(g,r);require(v.status==Proof::proved,"repeat");}auto us=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-t).count()/2000;std::cout<<"path mean_us="<<us<<" passes="<<out.state.stats.passes<<" backward="<<out.state.stats.backward<<" crt="<<out.state.stats.crt<<"\n";
    // Backward preimage of multiplication, including negative coefficients.
    Arena gm;auto a=gm.v(0);auto b=gm.mul(a,gm.c(-6));A::Request rm;rm.inputs=A::integer_inputs(-100,100);rm.left=a;rm.right=gm.c(7);rm.assumptions={{b,A::box(-42,-42)}};auto m=A::prove(gm,rm);require(m.status==Proof::proved&&!m.state.infeasible&&m.state.inputs[0].range.lo==7,"negative multiplication preimage");
    // The output guard is an actual predicate, not merely the reduced box.
    require(A::matches(g,r,point(3,997,2))&&!A::matches(g,r,point(3,981,2)),"assumption guard");
    // Four residue classes at the precision boundary; exact classification.
    Arena h;auto u=h.v(0),base=h.add(u,h.c(9007199254740992LL));A::Request rr;rr.left=h.add(base,h.c(1));rr.right=base;rr.inputs=A::integer_inputs(0,0);rr.inputs[0]=A::box(0,1000000000000LL);auto cl=A::classify(h,rr,0,2);require(cl.safe==3&&cl.bad==1&&cl.unknown==0,"residue classification");for(U k=0;k<4;++k){require(cl.zdd.contains(cl.safe_root,k)==(k!=2),"safe zdd");require(cl.zdd.contains(cl.bad_root,k)==(k==2),"bad zdd");}
    // Signed zero cannot be merged using numeric equality.
    Arena j;auto v=j.v(0);A::Request rz;rz.inputs=A::integer_inputs(0,0);rz.left=j.mul(v,j.c(-1));rz.right=j.c(0);require(A::prove(j,rz).status==Proof::disproved,"negative zero");
    // Optimization search with proof and no code generation.
    Arena opt;auto root=parse(opt,"x*y+x*z");A::Request ro;ro.left=ro.right=root;ro.inputs=A::integer_inputs(1,100000);auto candidate=A::optimize(opt,ro);require(candidate&&candidate->after_cost==2&&A::verify(opt,candidate->certificate),"optimization");
    // Polynomial dependencies narrow an SSA range before subsequent rounding.
    Arena pg;auto px=pg.v(0),py=pg.v(1);A::Request pr;pr.inputs=A::integer_inputs(0,1000000);pr.inputs[1]=A::box(0,100);pr.left=pg.sub(pg.add(px,py),px);pr.right=py;auto pp=A::prove(pg,pr);require(pp.status==Proof::proved&&pp.state.facts[pr.left].value->range.lo==0&&pp.state.facts[pr.left].value->range.hi==100&&pp.state.stats.polynomial_reductions>0,"polynomial feedback");
    // Existing CEGAR is reachable via the unified pipeline, not just a wrapper.
    Arena hc;A::Request rc;rc.left=parse(hc,"(x+9007199254740992)+0");rc.right=parse(hc,"x+9007199254740992");rc.inputs=A::integer_inputs(0,0);rc.inputs[0]=A::box(0,15);rc.sat_budget=20000000;auto cr=api::prove_expression(hc,rc);require(cr.status==Proof::proved&&cr.sat_calls>0,"CEGAR bridge");std::cout<<"CEGAR calls="<<cr.sat_calls<<" method="<<cr.method<<"\n";
    // A branch whose rounded result is constant, even though its raw sum is not.
    auto pa=flow::parse("if (x+9007199254740992 == 9007199254740992) {r=42;} else {r=19;} return r;");auto pb=flow::parse("return 42;");Domain fd{};fd[0]={0,1,0};auto fr=api::prove_program(pa,pb,fd);require(fr.status==Proof::proved&&fr.stats.splits==0&&fr.stats.reduced>0,"control-flow bridge");
    auto loop=flow::parse("for i in 0..w {x=x+y; y=y+1;} return x;");fd={};fd[0]={0,0,0};fd[1]={0,0,0};fd[3]={0,1000000,0};auto lr=api::analyze_loop(loop,fd);require(lr.transition&&std::holds_alternative<closed::Certificate>(lr.certificate),"loop API");
    std::cout<<"flow splits="<<fr.stats.splits<<" reduced="<<fr.stats.reduced<<"; loop API PASS\n";
    // Random small signed integer DAGs, including large constants near rounding boundaries.
    std::mt19937_64 rng(1234);unsigned proofs=0,checked=0,disproved=0;for(int trial=0;trial<1200;++trial){Arena a;auto x=a.v(0),y=a.v(1);std::vector<Id> nodes{x,y,a.c(0),a.c(-3),a.c(2),a.c(9007199254740992LL)};for(int k=0;k<8;++k){auto l=nodes[rng()%nodes.size()],r=nodes[rng()%nodes.size()];nodes.push_back(a.make(static_cast<Op>(2+rng()%3),l,r));}A::Request r;r.inputs=A::integer_inputs(0,0);r.inputs[0]=A::box(-5,5,int(rng()%3),3);r.inputs[1]=A::box(-5,5,int(rng()%2),2);r.left=nodes[rng()%nodes.size()];r.right=nodes[rng()%nodes.size()];if(trial%3==0){auto c=nodes[rng()%nodes.size()];auto v=A::integer(a.eval(c,point(1,1)));if(v&&*v>=-A::limit&&*v<=A::limit)r.assumptions={{c,A::box(*v,*v)}};}
        auto s=A::prove(a,r);proofs+=s.status==Proof::proved;disproved+=s.status==Proof::disproved;
        if(s.status==Proof::disproved)require(A::matches(a,r,s.witness)&&a.eval(r.left,s.witness)!=a.eval(r.right,s.witness),"witness");
        for(int i=-5;i<=5;++i)for(int k=-5;k<=5;++k){auto in=point(i,k);if(!A::matches(a,r,in))continue;++checked;require(!s.state.infeasible,"false infeasible");require(s.state.inputs[0].contains(i)&&s.state.inputs[1].contains(k),"input reduction unsound");for(Id j=0;j<a.nodes.size();++j){auto& f=s.state.facts[j];if(f.value){auto actual=a.eval(j,in);require(actual==native(a,j,in),"native bit mismatch");auto val=A::integer(actual);require(val&&f.value->contains(*val),"fact unsound");require(f.may_negative_zero||actual!=ieee::sign,"zero fact unsound");}}if(s.status==Proof::proved)require(native(a,r.left,in)==native(a,r.right,in),"false proof");}
    }std::cout<<"random_cases=1200 proofs="<<proofs<<" disproved="<<disproved<<" input_checks="<<checked<<"\n";
    unsigned round_checks=0;for(int e=53;e<=59;++e)for(int sign:{-1,1})for(int step:{1,2,4,8,16,32,64,128,256})for(int residue=0;residue<step;++residue){I center=I(sign)*(I{1}<<e);auto d=A::box(center-256,center+256,residue,step);if(d.empty)continue;auto q=A::round(d);for(I i=d.range.lo;i<=d.range.hi;i+=d.congruence.modulus?d.congruence.modulus:1){auto expected=A::integer(std::bit_cast<U>(double(int64_t(i))));require(expected&&q.out.contains(*expected),"rounded range");if(q.error)require(*expected==i+*q.error,"rounded constant error");++round_checks;}}
    std::cout<<"rounding_boundary_checks="<<round_checks<<"\n";
    // Exhaustive CRT intersections and multiplication preimages on small domains.
    unsigned intersections=0;for(int m=1;m<=10;++m)for(int n=1;n<=10;++n)for(int a=0;a<m;++a)for(int b=0;b<n;++b){auto x=A::box(-31,31,a,m),y=A::box(-31,31,b,n);auto z=A::meet(x,y);for(int k=-31;k<=31;++k)require(z.contains(k)==(x.contains(k)&&y.contains(k)),"CRT exhaustive");++intersections;}
    std::cout<<"crt_cases="<<intersections<<"\n";
}
