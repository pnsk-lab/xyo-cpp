#pragma once
#include "spectrum.hpp"
#include <stdexcept>
namespace saikyo::ieee {
using U=uint64_t; using W=__uint128_t; using I=__int128_t;
constexpr U sign=U{1}<<63, inf=spectrum::inf, nan=inf|(U{1}<<51), abs=sign-1;
inline bool is_nan(U x){return (x&abs)>inf;}
inline U add(U a,U b){
    if(is_nan(a)||is_nan(b))return nan;
    U x=a&abs,y=b&abs;
    if(x==inf||y==inf){if(x==inf&&y==inf&&((a^b)&sign))return nan;return x==inf?a:b;}
    if(!x&&!y)return (a&b)&sign;
    if(!x)return b;
    if(!y)return a;
    auto p=spectrum::decode(x),q=spectrum::decode(y);
    if(p.e<q.e){std::swap(p,q);std::swap(a,b);}
    const int d=p.e-q.e;
    // The smaller operand is < 1/128 of the larger operand's ULP, even at a binade boundary.
    if(d>60)return a;
    I m=I(p.m<<d),n=I(q.m);
    if(a&sign)m=-m;
    if(b&sign)n=-n;
    I s=m+n;
    return (s<0?sign:0)|spectrum::round({W(s<0?-s:s),q.e});
}
inline U sub(U a,U b){return add(a,b^sign);}
inline U mul(U a,U b){
    if(is_nan(a)||is_nan(b))return nan;
    const U s=(a^b)&sign,x=a&abs,y=b&abs;
    if(x==inf||y==inf)return (!x||!y)?nan:s|inf;
    return s|spectrum::round(spectrum::product(x,y));
}
inline U from_int(int64_t k,int q=0){return (k<0?sign:0)|spectrum::round({W(k<0?-I(k):I(k)),q});}
inline bool equal(U a,U b){return !is_nan(a)&&!is_nan(b)&&a==b;}
}
