#include "recurrence.hpp"
#include <iostream>
#include <random>
#include <chrono>
using namespace saikyo;
using namespace saikyo::recurrence;
void require(bool x,const char* msg){if(!x)throw std::runtime_error(msg);}
int main(){
    auto fib=flow::parse("for i in 0..w {t=x+y; x=y; y=t;} return x;");Domain d{};d[0]={0,0,0};d[1]={1,1,0};d[3]={0,77,0};
    Compiled fc(fib,d);require(fc.certificate().proved,"fib certificate");require(fc.run({0,1,1,77})==5527939700884757.0,"fib result");require(safe_prefix(extract(fib),d,200)==77,"fib safe prefix");d[3].hi=78;require(!certify(extract(fib),d).proved,"fib unsafe prefix rejected");
    d[3]={77,77,0};Compiled fixed(fib,d);require(fixed.run({0,1,1,77})==5527939700884757.0,"fixed count direct row");
    auto rotate=flow::parse("for i in 0..w {t=x; x=0-y; y=t;} return x;");d[0]=d[1]={-1000000,1000000,0};d[3]={0,1000000000000LL,0};
    auto start=std::chrono::steady_clock::now();Compiled rc(rotate,d);auto us=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();require(rc.certificate().proved,"rotation certificate");std::cout<<"rotation 1e12 proof+compile us="<<us<<" blocks="<<rc.certificate().blocks<<'\n';
    require(rc.run({2,3,1,1000000000000.0})==2.0,"rotation huge");require(rc.run({2,3,1,999999999999.0})==3.0,"rotation huge odd");require(!rc.run({-0.0,3,1,4}),"reject negative zero");require(!rc.run({1.25,3,1,4}),"reject fraction");require(!rc.run({2,3,1,1000000000001.0}),"reject outside count");
    auto tri=flow::parse("for i in 0..w { x=x+y; y=y+1; } return x;");d[0]=d[1]={0,100,0};d[3]={0,100000000,0};start=std::chrono::steady_clock::now();Compiled tc(tri,d);us=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();require(tc.certificate().proved,"tri certificate");std::cout<<"triangular 1e8 proof+compile us="<<us<<" blocks="<<tc.certificate().blocks<<'\n';require(tc.run({10,20,1,100000000})==5000001950000010.0,"tri huge");
    auto seq=flow::parse("a=x; b=y; for i in 0..w { a=a+b; b=a-b; } return a+b;");d[0]=d[1]={-10,10,0};d[3]={0,40,0};Compiled sc(seq,d);require(sc.certificate().proved,"sequential recurrence");
    std::mt19937_64 rng(12345);for(unsigned j=0;j<20000;++j){double x=int(rng()%201)-100,y=int(rng()%201)-100,n=rng()%1001;double a=x,b=y;for(int i=0;i<n;++i){double t=a;a=0-b;b=t;}auto r=rc.run({x,y,1,n});require(r&&std::bit_cast<U>(*r)==std::bit_cast<U>(a),"rotation native");x=rng()%101;y=rng()%101;a=x;b=y;for(int i=0;i<n;++i){a=a+b;b=b+1;}r=tc.run({x,y,1,n});require(r&&std::bit_cast<U>(*r)==std::bit_cast<U>(a),"tri native");x=int(rng()%21)-10;y=int(rng()%21)-10;n=rng()%41;a=x;b=y;for(int i=0;i<n;++i){a=a+b;b=a-b;}r=sc.run({x,y,1,n});require(r&&std::bit_cast<U>(*r)==std::bit_cast<U>(a+b),"sequential native");}
    auto hidden=extract(flow::parse("for i in 0..w {t=x+1; x=t-1;} return x;"));d={};d[0]={9007199254740992LL,9007199254740992LL,0};d[3]={1,1,0};require(!certify(hidden,d).proved,"hidden rounding");
    auto zero=extract(flow::parse("for i in 0..w {x=x+1;} return x;"));d[3]={0,0,0};require(certify(zero,d).proved,"zero loop ignores body");
    for(auto bad:{"for i in 0..w {x=x*y;} return x;","for i in 0..w {x=x*(-1);} return x;","for i in 0..w {x=x+i;} return x;","for i in 0..w {if (x>0) {x=x-1;}} return x;"}){bool rejected=false;try{extract(flow::parse(bad));}catch(const Unknown&){rejected=true;}require(rejected,"unsupported recurrence rejected");}
    d[3]={-1,0,0};require(!certify(zero,d).proved,"negative count");
    auto start_bench=std::chrono::steady_clock::now();double sink=0;constexpr unsigned rounds=1000000;
    for(unsigned j=0;j<rounds;++j){auto v=rc.run({double(j%100),double(j%71),1,double(j)});if(!v)throw std::runtime_error("benchmark guard");sink+=*v;}
    auto ns=std::chrono::duration<double,std::nano>(std::chrono::steady_clock::now()-start_bench).count()/rounds;
    std::cout<<"periodic guarded runtime ns/call="<<ns<<" checksum="<<sink<<'\n';
    std::cout<<"recurrence native comparisons=60000; all PASS\n";
}
