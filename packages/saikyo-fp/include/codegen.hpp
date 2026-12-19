#pragma once
#include "engine.hpp"
namespace saikyo {
// Runtime membership in the exact dyadic grid. The sign of zero is part of the contract.
inline bool in_grid(U bits,Grid g){
    U x=bits&ieee::abs;
    if(x>=ieee::inf||bits==ieee::sign)return false;
    if(!x)return g.lo<=0&&g.hi>=0;
    auto d=spectrum::decode(x);int delta=d.e-g.q;W m=d.m;
    if(delta>=0){if(delta>53||m>((W{1}<<53)>>delta))return false;m<<=delta;}
    else{int n=-delta;if(n>53||(m&((W{1}<<n)-1)))return false;m>>=n;}
    I k=bits&ieee::sign?-I(m):I(m);return k>=g.lo&&k<=g.hi;
}
inline std::string emit(Arena& a,Id p,Id q,const Domain& d){
    validate(d);if(p!=q&&!symbolic(a,p,q,d))throw std::invalid_argument("code generation requires symbolic proof");
    std::ostringstream out;
    out<<"#pragma once\n#include <bit>\n#include <cstdint>\nnamespace generated {\n";
    out<<R"(inline bool in_grid(double x, std::int64_t lo, std::int64_t hi, int q) {
    using U=std::uint64_t;
    U b=std::bit_cast<U>(x), a=b&0x7fffffffffffffffULL;
    if(a>=0x7ff0000000000000ULL || b==0x8000000000000000ULL) return false;
    if(!a) return lo<=0 && hi>=0;
    int e=int(a>>52), delta=(e?e:1)-1075-q;
    U m=(a&0xfffffffffffffULL)|(e?(U{1}<<52):0);
    if(delta>=0) { if(delta>53 || m>((U{1}<<53)>>delta)) return false; m<<=delta; }
    else { int n=-delta; if(n>53 || (m&((U{1}<<n)-1))) return false; m>>=n; }
    std::int64_t k=(b>>63)?-std::int64_t(m):std::int64_t(m);
    return lo<=k && k<=hi;
}
)";
    std::set<unsigned> used;std::function<void(Id)> mark=[&](Id x){auto n=a.nodes[x];if(n.op==Op::var)used.insert(n.a);else if(!a.leaf(x)){mark(n.a);mark(n.b);}};mark(p);mark(q);
    auto args=std::string("double x, double y, double z, double w");
    out<<"inline bool can_optimize("<<args<<") {\n    return true";
    for(unsigned v:used){auto g=d[v];out<<" && in_grid("<<"xyzw"[v]<<", "<<g.lo<<"LL, "<<g.hi<<"LL, "<<g.q<<")";}out<<";\n}\n";
    auto fn=[&](Id root,const char* name){out<<"inline double "<<name<<"("<<args<<") {\n";std::set<Id> visited;std::function<void(Id)> write=[&](Id x){if(!visited.insert(x).second)return;auto n=a.nodes[x];if(!a.leaf(x)){write(n.a);write(n.b);}out<<"    const double t"<<x<<" = ";if(n.op==Op::var)out<<"xyzw"[n.a];else if(n.op==Op::constant)out<<n.c<<".0";else out<<"t"<<n.a<<(n.op==Op::add?" + ":n.op==Op::sub?" - ":" * ")<<"t"<<n.b;out<<";\n";};write(root);out<<"    return t"<<root<<";\n}\n";};
    fn(p,"original");fn(q,"optimized_unchecked");out<<"inline double evaluate("<<args<<") {\n    return can_optimize(x,y,z,w) ? optimized_unchecked(x,y,z,w) : original(x,y,z,w);\n}\n}\n";return out.str();
}
}
