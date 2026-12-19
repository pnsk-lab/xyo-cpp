#include "codegen.hpp"
#include <iostream>
#include <random>
#include <cfenv>
#include <cmath>
using namespace saikyo;
void check(bool b,const char* why){if(!b)throw std::runtime_error(why);}
int main(){std::fesetround(FE_TONEAREST);std::mt19937_64 rng(42);U compared=0;auto cmp=[&](U x,U y){check(x==y||(ieee::is_nan(x)&&ieee::is_nan(y)),"IEEE mismatch");++compared;};
for(unsigned i=0;i<250000;++i){U a=rng(),b=rng();volatile double x=std::bit_cast<double>(a),y=std::bit_cast<double>(b);cmp(ieee::add(a,b),std::bit_cast<U>(double(x+y)));cmp(ieee::sub(a,b),std::bit_cast<U>(double(x-y)));cmp(ieee::mul(a,b),std::bit_cast<U>(double(x*y)));}
for(U a:{U{0},ieee::sign,U{1},ieee::sign|1,spectrum::frac,spectrum::frac+1,spectrum::one,ieee::inf,ieee::inf|ieee::sign,ieee::nan})for(U b:{U{0},ieee::sign,U{1},ieee::sign|1,spectrum::frac,spectrum::frac+1,spectrum::one,ieee::inf,ieee::inf|ieee::sign,ieee::nan}){volatile double x=std::bit_cast<double>(a),y=std::bit_cast<double>(b);cmp(ieee::add(a,b),std::bit_cast<U>(double(x+y)));cmp(ieee::sub(a,b),std::bit_cast<U>(double(x-y)));cmp(ieee::mul(a,b),std::bit_cast<U>(double(x*y)));}
std::cout<<"IEEE comparisons: "<<compared<<'\n';
Arena a;auto p=parse(a,"x^6"),q=parse(a,"((x*x)*(x*x))*(x*x)");Domain d;d[0]={0,1552,0};auto r=prove(a,p,q,d);check(r.status==Proof::proved&&r.checked==0,"power proof");auto o=optimize(a,p,d);check(a.cost(o.best)==3,"addition chain optimization");std::cout<<"power proof + optimization: "<<a.cost(p)<<" -> "<<a.cost(o.best)<<'\n';
Domain b;b[0]={1351079888211148LL,1351079888211148LL+10000,-50};auto c=classify(a,p,q,b);check(c.bad>0&&c.bad<c.size,"mixed classification");std::cout<<"ZDD mixed grid: "<<c.size<<", bad="<<c.bad<<'\n';
Arena f;auto m=parse(f,"x*y+x*z"),n=parse(f,"x*(y+z)");Domain box;box[0]={1,100000,0};box[1]={1,100000,0};box[2]={1,100000,0};auto s=prove(f,m,n,box);check(s.status==Proof::proved&&s.checked==0,"distribution");auto opt=optimize(f,m,box);check(f.cost(opt.best)==2,"factoring");std::cout<<"distribution: 10^15 points, no enumeration\n";
Arena g;auto h=parse(g,"(x+y)-(x+y)"),zero=parse(g,"0");Domain z;z[0]={-100000000,100000000,0};z[1]=z[0];check(symbolic(g,h,zero,z),"correlation cancellation");
Arena k;auto v=parse(k,"(x+1)+1"),w=parse(k,"x+2");Domain fail;fail[0]={4503599627370496LL,4503599627370496LL,1};check(prove(k,v,w,fail).status==Proof::disproved,"counterexample");check(prove(k,v,w,fail,0,0).status==Proof::unknown,"fail closed");
Arena zz;auto neg=parse(zz,"x*(-1)"),zzero=parse(zz,"0");Domain zd;zd[0]={0,0,0};check(prove(zz,neg,zzero,zd).status==Proof::disproved,"negative zero");
// Fuzz symbolic claims on small dyadic boxes against independent concrete execution.
unsigned claims=0;for(unsigned j=0;j<600;++j){Arena e;std::vector<Id> ids{e.v(0),e.v(1),e.c(-1),e.c(0),e.c(1),e.c(2)};for(unsigned i=0;i<12;++i){Id u=ids[rng()%ids.size()],v2=ids[rng()%ids.size()];ids.push_back(e.make(static_cast<Op>(2+rng()%3),u,v2));}auto t=ids.back();Domain dom;dom[0]={-3,3,int(rng()%5)-2};dom[1]={-3,3,int(rng()%5)-2};for(auto alt:anywhere(e,t)){if(!symbolic(e,t,alt,dom))continue;++claims;for(int x=-3;x<=3;++x)for(int y=-3;y<=3;++y){Input in{ieee::from_int(x,dom[0].q),ieee::from_int(y,dom[1].q),0,0};check(ieee::equal(e.eval(t,in),e.eval(alt,in)),"unsound symbolic claim");}}}
for(int k=-100;k<=100;++k){for(int q2=-1074;q2<=970;q2+=73){Grid grid{-100,100,q2};check(in_grid(ieee::from_int(k,q2),grid),"guard accepts grid");}}check(!in_grid(ieee::sign,Grid{-1,1,0}),"guard negative zero");check(!in_grid(std::bit_cast<U>(1.5),Grid{0,2,0}),"guard fraction");
std::cout<<"symbolic claims fuzzed: "<<claims<<'\n';std::cout<<"ALL PASS\n";}
