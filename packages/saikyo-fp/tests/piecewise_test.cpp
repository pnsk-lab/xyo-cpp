#include "piecewise.hpp"
#include <iostream>
#include <chrono>
#include <random>
using namespace saikyo;
namespace pw=saikyo::piecewise;
void req(bool b,const char* msg){if(!b)throw std::runtime_error(msg);}
bool same(std::optional<double> a,double b){return a&&std::bit_cast<U>(*a)==std::bit_cast<U>(b);}
int main(){
 auto in=analysis::integer_inputs(0,0);in[3]=analysis::box(0,1000000000000LL);
 auto p=flow::parse("for i in 0..w {if (i<500000000000) {x=x+1;} else {x=x-1;}} return x;");
 auto start=std::chrono::steady_clock::now();auto c=pw::certify(p,in);auto us=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();
 std::cout<<"trillion: proved="<<c.proved<<" reason="<<c.reason<<" us="<<us<<" phases="<<c.phases.size()<<" queries="<<c.queries<<" intervals="<<c.stats.intervals<<std::endl;
 req(c.proved&&c.phases.size()==2&&c.phases[0].end==500000000000ULL,"trillion phase");req(pw::evaluate(c,{0,0,0,1000000000000.})==0.,"trillion end");req(pw::evaluate(c,{0,0,0,500000000000.})==500000000000.,"trillion boundary");req(pw::verify(p,in,c),"verify");auto bad=c;bad.phases[0].end--;req(!pw::verify(p,in,bad),"tamper phase");
 auto state=flow::parse("for i in 0..w {if (x<100000) {y=y+x*x;} else {y=y-x*x;} x=x+1;} return y;");
 auto box=analysis::integer_inputs(0,0);box[3]=analysis::box(0,200000);start=std::chrono::steady_clock::now();auto s=pw::certify(state,box);us=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();
 std::cout<<"state-dependent squares: proved="<<s.proved<<" reason="<<s.reason<<" us="<<us<<" phases="<<s.phases.size()<<" queries="<<s.queries<<" intervals="<<s.stats.intervals<<std::endl;
 req(s.proved&&s.phases.size()==2&&s.phases[0].end==100000,"nonlinear phase");
 auto nested=flow::parse("for i in -10..w {if (i<0) {x=x+2;} else {if (i==0) {x=x+9;} else {x=x-1;}}} return x+y;");
 auto ni=analysis::integer_inputs(0,0);ni[0]=analysis::box(-10,10);ni[1]=analysis::box(-20,20);ni[3]=analysis::box(0,1000);auto nc=pw::certify(nested,ni);req(nc.proved&&nc.phases.size()==3,"nested/equality phase");
 auto seq=flow::parse("for i in 0..w {x=x+1; if (x<=100) {y=y+3;} else {y=y-4;}} return y;");auto si=analysis::integer_inputs(0,0);si[3]=analysis::box(0,1000);auto sc=pw::certify(seq,si);req(sc.proved&&sc.phases[0].end==100,"sequential condition");
 auto zero=analysis::integer_inputs(0,0);auto z=pw::certify(state,zero);req(z.proved&&pw::evaluate(z,{0,0,0,0})==0.,"zero iterations");
 auto mixed=box;mixed[0]=analysis::box(99999,100001);req(!pw::certify(state,mixed).proved,"ambiguous phase rejected");
 auto rounding=flow::parse("for i in 0..w {if (i<2) {x=x+1;} else {x=x+2;}} return x;");auto ri=analysis::integer_inputs(0,0);ri[0]=analysis::box(9007199254740991LL,9007199254740991LL);ri[3]=analysis::box(0,4);req(!pw::certify(rounding,ri).proved,"rounding rejected");
 auto sign=flow::parse("for i in 0..w {if (i<10) {x=x*0;} else {x=x+1;}} return x;");auto sg=si;sg[0]=analysis::box(-1,-1);req(!pw::certify(sign,sg).proved,"negative zero rejected");req(!pw::evaluate(c,{-0.,0,0,10}),"negative zero input");req(!pw::certify(p,in,{20000,1}).proved,"phase budget");
 auto pc=pw::partition(state,mixed);req(pc.complete&&pc.proved.size()==3&&pw::verify(state,mixed,pc),"input-dependent schedule partition");
 auto partial=pw::partition(state,mixed,{{20000,64},1});req(!partial.complete&&!partial.unknown.empty(),"partition budget");
 auto constant_branch=flow::parse("for i in 0..w {if (x<0) {y=y+1;} else {y=y-1;}} return y;");
 auto wide=in;wide[0]=analysis::box(-1000000,999999);start=std::chrono::steady_clock::now();auto wc=pw::partition(constant_branch,wide);us=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();
 std::cout<<"input partition: complete="<<wc.complete<<" leaves="<<wc.proved.size()<<" visited="<<wc.visited<<" us="<<us<<std::endl;
 req(wc.complete&&wc.proved.size()==2&&pw::verify(constant_branch,wide,wc),"large partition");req(pw::evaluate(wc,{-1000000,0,0,1e12})==1e12&&pw::evaluate(wc,{999999,0,0,1e12})==-1e12,"partition endpoints");
 auto nonmonotone=flow::parse("for i in 0..w {if (i*i-300*i+20000<0) {y=y+2;} else {y=y-1;}} return y;");
 auto nm=pw::certify(nonmonotone,si);req(nm.proved&&nm.phases.size()==3&&nm.phases[0].end==101&&nm.phases[1].end==200,"nonmonotone guard");
 req(same(pw::evaluate(nm,{0,0,0,1000}),-703.),"nonmonotone result");
 std::cout<<"nonmonotone guard: phases="<<nm.phases.size()<<" boundaries=101,200\n";
 std::mt19937_64 rng(123);unsigned count=0;
 for(unsigned t=0;t<4000;++t){int n=rng()%1001;double a=int(rng()%21)-10,b=int(rng()%41)-20,init=a;for(int i=-10;i<n;++i){if(i<0)a+=2;else if(i==0)a+=9;else a-=1;}req(same(pw::evaluate(nc,{init,b,0,double(n)}),a+b),"nested native");++count;double y=0,x=0;for(int i=0;i<n;++i){x++;if(x<=100)y+=3;else y-=4;}req(same(pw::evaluate(sc,{0,0,0,double(n)}),y),"sequential native");++count;}
 for(unsigned t=0;t<400;++t){int n=rng()%200001;double x=0,y=0;for(int i=0;i<n;++i){if(x<100000)y+=x*x;else y-=x*x;x++;}req(same(pw::evaluate(s,{0,0,0,double(n)}),y),"nonlinear native");++count;}
 for(unsigned t=0;t<300;++t){int cut=rng()%201,cut2=cut+rng()%201,a=rng()%10+1,b=rng()%10+1,d=rng()%10+1;auto src="for i in 0..w {if (i<"+std::to_string(cut)+") {y=y+x*x; x=x+"+std::to_string(a)+";} else {if (i<"+std::to_string(cut2)+") {y=y-x*x; x=x+"+std::to_string(b)+";} else {y=y+x; x=x-"+std::to_string(d)+";}}} return y;";auto q=flow::parse(src);auto qc=pw::certify(q,si);req(qc.proved,"random schedule");for(int j=0;j<20;++j){int n=rng()%1001;double x=0,y=0;for(int i=0;i<n;++i){if(i<cut){y+=x*x;x+=a;}else if(i<cut2){y-=x*x;x+=b;}else{y+=x;x-=d;}}req(same(pw::evaluate(qc,{0,0,0,double(n)}),y),"random native");++count;}}
 std::cout<<"native comparisons="<<count<<" random schedules=300 PASS\n";
}
