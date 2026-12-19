#pragma once
#include <bit>
#include <cstdint>
namespace generated {
inline bool in_grid(double x, std::int64_t lo, std::int64_t hi, int q) {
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
inline bool can_optimize(double x, double y, double z, double w) {
    return true && in_grid(x, 0LL, 1552LL, 0);
}
inline double original(double x, double y, double z, double w) {
    const double t0 = x;
    const double t1 = t0 * t0;
    const double t2 = t0 * t1;
    const double t3 = t0 * t2;
    const double t4 = t0 * t3;
    const double t5 = t0 * t4;
    return t5;
}
inline double optimized_unchecked(double x, double y, double z, double w) {
    const double t0 = x;
    const double t1 = t0 * t0;
    const double t2 = t0 * t1;
    const double t12 = t2 * t2;
    return t12;
}
inline double evaluate(double x, double y, double z, double w) {
    return can_optimize(x,y,z,w) ? optimized_unchecked(x,y,z,w) : original(x,y,z,w);
}
}
