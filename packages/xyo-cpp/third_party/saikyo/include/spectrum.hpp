#pragma once
#include <bit>
#include <cstdint>
#include <optional>
#include <array>
#include <limits>

namespace spectrum {
using U = std::uint64_t;
using W = __uint128_t;
constexpr U frac = (U{1} << 52) - 1, inf = U{0x7ff} << 52;
constexpr U abs_mask = (U{1} << 63) - 1, one = U{1023} << 52;
static_assert(sizeof(double)==8 && std::numeric_limits<double>::is_iec559 && std::numeric_limits<double>::digits==53);
struct Dyadic { W m; int e; };
inline Dyadic decode(U a) {
    const int e=int(a>>52);
    return {(a&frac)|(e?U{1}<<52:0),(e?e:1)-1075};
}
inline int top(W n) {
    const U hi=U(n>>64);
    return hi?127-std::countl_zero(hi):63-std::countl_zero(U(n));
}
inline W round_shift(W n,int s) {
    if(s<=0) return n<<-s;
    if(s>=128) return 0;
    const W q=n>>s, half=W{1}<<(s-1), r=n&((W{1}<<s)-1);
    return q+(r>half||(r==half&&(q&1)));
}
inline U round(Dyadic a,int shift=0) {
    if(!a.m) return 0;
    const int e=a.e+shift, p=top(a.m);
    int out=p+e;
    if(out>1023) return inf;
    if(out< -1022) return U(round_shift(a.m,-1074-e));
    W q=round_shift(a.m,p-52);
    if(q==(W{1}<<53)) {q>>=1; ++out;}
    if(out>1023) return inf;
    return (U(out+1023)<<52)|(U(q)&frac);
}
// Internal contract: finite, nonnegative operands; no 0*infinity.
inline Dyadic product(U a,U b) {
    auto x=decode(a), y=decode(b);
    return {x.m*y.m,x.e+y.e};
}
inline U mul(U a,U b) {
    if(a==inf||b==inf) return inf;
    return round(product(a,b));
}
struct FinalProducts { Dyadic sequential, balanced; };
// Precondition: m is a normal significand encoded in [1,2).
inline FinalProducts normalized_products(U m) {
    const U x2=mul(m,m), x3=mul(x2,m), x4=mul(x3,m), x5=mul(x4,m);
    const U x4b=mul(x2,x2);
    return {product(x5,m),product(x4b,x2)};
}
inline bool equal_at(const FinalProducts& p,int e) {
    return round(p.sequential,6*e)==round(p.balanced,6*e);
}
// One representative for the entire normal-output central band, plus 11 fringe exponents.
constexpr std::array<int,12> representatives{0,-180,-179,-178,-177,-176,-175,-174,-173,-172,-171,170};
inline unsigned exponent_class(int e) {
    if(e>=-170&&e<=169) return 0;
    if(e==170) return 11;
    return unsigned(e+181); // -180..-171 -> 1..10
}
inline std::uint16_t bad_spectrum(U fraction) {
    const auto p=normalized_products(one|(fraction&frac));
    std::uint16_t mask=0;
    for(unsigned i=0;i<representatives.size();++i)
        if(!equal_at(p,representatives[i])) mask|=std::uint16_t(1u<<i);
    return mask;
}
// Complete point decision for all non-NaN binary64 inputs under RN-even/gradual underflow.
// nullopt deliberately rejects NaN payload/sign semantics.
inline std::optional<bool> equal(U bits) {
    const U a=bits&abs_mask;
    if(a>inf) return std::nullopt;
    if(a<(U{843}<<52)||a>=(U{1194}<<52)) return true;
    const int e=int(a>>52)-1023;
    const U m=one|(a&frac);
    // Only degrees <=5 must be exact. The final product may round, identically.
    const U significand=(U{1}<<52)|(a&frac);
    if((significand>>std::countr_zero(significand))<=1552) return true;
    return equal_at(normalized_products(m),representatives[exponent_class(e)]);
}
// Constant-time sufficient guard, intended for JIT range proof rather than exact slow path.
inline bool fast_guard(U bits) {
    const U a=bits&abs_mask;
    if(a>inf) return false;
    if(a<(U{843}<<52)||a>=(U{1194}<<52)) return true;
    const U m=(U{1}<<52)|(a&frac);
    return (m>>std::countr_zero(m))<=1552;
}
} // namespace spectrum
