#pragma once
#include <array>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>
#include <algorithm>

namespace saikyo::collatz {
using U = std::uint64_t;
using W = __uint128_t;
// n = r + 2^depth q; T^depth(n) = a q + c.
struct Class {
    U r=0, a=1, c=0;
    unsigned depth=0;
    U modulus() const { return U{1} << depth; }
};
inline W step(W n) { return (n&1) ? (3*n+1)/2 : n/2; }
inline Class child(Class x, unsigned bit) {
    if (x.depth>=32 || bit>1) throw std::invalid_argument("depth/bit");
    U v=x.a*bit+x.c, odd=v&1, m=odd?3:1;
    return {x.r+x.modulus()*bit, x.a*m, (v*m+odd)/2, x.depth+1};
}
inline bool uniform_descent(Class x) {
    const U mod=x.modulus();
    if (x.a>=mod) return false;
    const U q=x.r<2?1:0; // smallest member >=2 (depth>=1)
    return W(x.a)*q+x.c < W(mod)*q+x.r;
}
struct Coverage {
    unsigned depth=0;
    U visited=0, covered=0, remaining=0, leaves=0;
    std::array<U,33> new_classes{};
};
// Callback receives only unresolved leaves, each describing infinitely many n.
template<class Visit,class Solved> inline Coverage cover(unsigned depth, Visit visit, Solved solved) {
    if(depth<1 || depth>32) throw std::invalid_argument("depth must be 1..32");
    Coverage z; z.depth=depth;
    auto dfs=[&](auto&& self,Class x)->void {
        ++z.visited;
        if(uniform_descent(x)) {
            z.covered+=U{1}<<(depth-x.depth); ++z.new_classes[x.depth]; ++z.leaves; solved(x); return;
        }
        if(x.depth==depth) { ++z.remaining; visit(x); return; }
        self(self,child(x,0)); self(self,child(x,1));
    };
    dfs(dfs,Class{}); return z;
}
template<class Visit> inline Coverage cover(unsigned depth, Visit visit) { return cover(depth,visit,[](Class){}); }
inline Coverage cover(unsigned depth) { return cover(depth,[](Class){}); }
// Count slope-noncontracting parity words without enumerating them.
// A count of zero would suffice for all sufficiently large n, but cannot
// occur: the all-odd word always survives. Does NOT count finite exceptions.
inline U slope_survivors(unsigned depth) {
    if(depth>64) throw std::invalid_argument("depth must be <=64");
    std::array<W,65> p{}; p[0]=1;
    for(unsigned i=1;i<=depth;++i) p[i]=3*p[i-1];
    std::array<U,65> d{}; d[0]=1;
    for(unsigned i=1;i<=depth;++i) {
        std::array<U,65> next{};
        for(unsigned s=0;s<=i;++s) if(p[s]>=(W{1}<<i))
            next[s]=(s<i?d[s]:0)+(s?d[s-1]:0);
        d=next;
    }
    U total=0; for(U c:d)total+=c; return total;
}
struct FiniteProof { Coverage coverage; U limit=0, symbolic=0, checked=0, failed=0, max_tail=0, first_failure=0; W max_intermediate=0; U peak_input=0; bool proved() const {return failed==0 && W(symbolic)+checked==limit-1;} bool binary64_exact() const {return proved() && max_intermediate<=(W{1}<<53);} };
// Descending to a smaller positive integer proves convergence by strong induction.
// Exact arithmetic; reject on iteration/overflow budget, never claim an unknown.
inline FiniteProof verify_prefix(U limit, unsigned depth=20, U tail_budget=4096) {
    if(limit<2) throw std::invalid_argument("limit must be >=2");
    FiniteProof out; out.limit=limit;
    // Every fixed parity prefix is an increasing affine function of q, so
    // checking its largest input bounds every intermediate of that class.
    auto peak=[&](W v,U n){if(v>out.max_intermediate){out.max_intermediate=v;out.peak_input=n;}};
    auto bound_prefix=[&](Class x) {
        if(x.r>limit)return;
        U mod=x.modulus(), q=(limit-x.r)/mod, n=x.r+mod*q;
        if(n<2)return;
        W v=n; peak(v,n);
        for(unsigned i=0;i<x.depth;++i){
            if(v&1){v=3*v+1;peak(v,n);}
            v/=2;
        }
    };
    out.coverage=cover(depth,[&](Class x){
        bound_prefix(x);
        const U mod=x.modulus(), start=x.r<2?1:0;
        if(x.r>limit || start>(limit-x.r)/mod)return;
        const U end=(limit-x.r)/mod;
        for(U q=start;;++q) {
            U n=x.r+mod*q; W v=W(x.a)*q+x.c; U steps=0;
            while(v>=n && steps<tail_budget) {
                if(v>(~W{0}-1)/3)break;
                if(v&1){v=3*v+1;peak(v,n);}
                v/=2; ++steps;
            }
            ++out.checked; out.max_tail=std::max(out.max_tail,steps);
            if(v>=n || v==0){++out.failed;if(!out.first_failure || n<out.first_failure)out.first_failure=n;}
            if(q==end)break;
        }
    },bound_prefix);
    out.symbolic=limit-1-out.checked; return out;
}
// Fixed-depth parity LUT. max_input is a sufficient condition for the exactness
// of all original double operations, including 3*n+1 before division by two.
struct Jump { U a=1,c=0,max_q=0; bool valid=false; };
inline std::vector<Jump> jump_table(unsigned depth) {
    if(depth<1 || depth>20) throw std::invalid_argument("jump depth must be 1..20");
    U mod=U{1}<<depth; constexpr U lim=U{1}<<53;
    std::vector<Jump> table(mod);
    for(U r=0;r<mod;++r) {
        U a=mod,c=r,maxq=(lim-r)/mod; bool valid=true;
        for(unsigned i=0;i<depth;++i) {
            U odd=c&1,m=odd?3:1;
            a*=m; c=c*m+odd;
            if(c>lim){valid=false;break;}
            maxq=std::min(maxq,(lim-c)/a);
            a/=2; c/=2;
        }
        table[r]={a,c,maxq,valid};
    }
    return table;
}
} // namespace saikyo::collatz
