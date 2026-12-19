#pragma once
#include "word.hpp"
#include "ieee.hpp"
#include <span>
namespace saikyo::fp {
using Bits=std::vector<int>;using U=uint64_t;
// All vectors are little endian. Exponents are signed 14-bit two's complement.
// Canonical quiet NaN, round-to-nearest ties-to-even; no exception flags.
template<class L> struct Float {
 L& l; explicit Float(L& logic):l(logic){}
 int z(){return l.zero();} int o(){return l.one();} int n(int a){return l.Not(a);}
 int a(int x,int y){return l.And(x,y);} int v(int x,int y){return l.Or(x,y);} int x(int p,int q){return l.Xor(p,q);}
 int mux(int c,int t,int f){if(t==f)return t;if(c==o())return t;if(c==z())return f;return v(a(c,t),a(n(c),f));}
 Bits c(unsigned w,U k){Bits r(w,z());for(unsigned i=0;i<w&&i<64;++i)if(k>>i&1)r[i]=o();return r;}
 Bits slice(const Bits& b,unsigned lo,unsigned w){return Bits(b.begin()+lo,b.begin()+lo+w);}
 Bits extend(Bits b,unsigned w){b.resize(w,z());return b;}
 Bits choose(int p,const Bits& t,const Bits& f){Bits r(t.size());for(unsigned i=0;i<r.size();++i)r[i]=mux(p,t[i],f[i]);return r;}
 int any(const Bits& b){int r=z();for(int p:b)r=v(r,p);return r;}
 int eq(const Bits& b,const Bits& d){int r=z();for(unsigned i=0;i<b.size();++i)r=v(r,x(b[i],d[i]));return n(r);}
 int lt(const Bits& b,const Bits& d){int r=z();for(unsigned i=0;i<b.size();++i)r=v(a(n(b[i]),d[i]),a(n(x(b[i],d[i])),r));return r;}
 int slt(Bits b,Bits d){b.back()=n(b.back());d.back()=n(d.back());return lt(b,d);}
 Bits add(const Bits& b,const Bits& d,int carry){Bits r(b.size());for(unsigned i=0;i<b.size();++i){int t=x(b[i],d[i]);r[i]=x(t,carry);if(i+1<b.size())carry=v(a(b[i],d[i]),a(t,carry));}return r;}
 Bits add(const Bits& b,const Bits& d){return add(b,d,z());}
 Bits sub(const Bits& b,Bits d){for(auto& p:d)p=n(p);return add(b,d,o());}
 Bits shl(const Bits& b,unsigned k){Bits r(b.size(),z());for(unsigned i=k;i<b.size();++i)r[i]=b[i-k];return r;}
 Bits jam(const Bits& b,unsigned k){if(!k)return b;Bits r(b.size(),z());for(unsigned i=k;i<b.size();++i)r[i-k]=b[i];for(unsigned i=0;i<std::min<unsigned>(k,b.size());++i)r[0]=v(r[0],b[i]);return r;}
 Bits jam_dynamic(Bits b,const Bits& k){for(unsigned i=0;i<k.size();++i)b=choose(k[i],jam(b,1u<<i),b);return b;}
 struct Dec{Bits m,e;int s,zero,inf,nan;};
 Dec decode(const Bits& b){auto f=slice(b,0,52),e=slice(b,52,11);int ez=n(any(e)),fz=n(any(f)),special=eq(e,c(11,2047));f.push_back(n(ez));return {f,extend(choose(ez,c(11,1),e),14),b[63],a(ez,fz),a(special,fz),a(special,n(fz))};}
 Bits special(U b,int s){auto r=c(64,b);r[63]=s;return r;}
 Bits canonical(const Bits& b){return choose(decode(b).nan,c(64,ieee::nan),b);}
 // M has a spare carry bit at the top. E is the biased exponent associated
 // with M's next-to-top bit. Normalize, then denormalize if necessary, round once.
 Bits pack(Bits m,Bits e,int s){unsigned w=m.size(),top=w-2,cut=top-52;
   int carry=m.back();m=choose(carry,jam(m,1),m);e=add(e,extend(Bits{carry},14));
   for(unsigned k=std::bit_floor(top);k;k>>=1){int leading=n(any(slice(m,top-k+1,k)));m=choose(leading,shl(m,k),m);e=sub(e,choose(leading,c(14,k),c(14,0)));}
   int under=slt(e,c(14,1));auto shift=choose(under,sub(c(14,1),e),c(14,0));m=jam_dynamic(m,shift);e=choose(under,c(14,1),e);
   int sticky=any(slice(m,0,cut-1));int up=a(m[cut-1],v(sticky,m[cut]));
   auto rounded=add(extend(slice(m,cut,53),54),extend(Bits{up},54));
   int rc=rounded[53];rounded=choose(rc,jam(rounded,1),rounded);e=add(e,extend(Bits{rc},14));
   // jam above is exact on the only possible carry (2^53).
   int overflow=n(slt(e,c(14,2047)));auto result=slice(rounded,0,52);auto ef=choose(rounded[52],slice(e,0,11),c(11,0));result.insert(result.end(),ef.begin(),ef.end());result.push_back(s);
   return choose(overflow,special(ieee::inf,s),result);
 }
 Bits mul(const Bits& aa,const Bits& bb){auto p=decode(aa),q=decode(bb);int s=x(p.s,q.s);Bits m=c(106,0);
   // Schoolbook exact product; zeros and constants simplify at gate construction.
   for(unsigned i=0;i<53;++i){Bits row=c(106,0);for(unsigned j=0;j<53;++j)row[i+j]=a(p.m[j],q.m[i]);m=add(m,row);}
   auto r=pack(m,sub(add(p.e,q.e),c(14,1023)),s);
   r=choose(v(p.zero,q.zero),special(0,s),r);r=choose(v(p.inf,q.inf),special(ieee::inf,s),r);
   int invalid=v(v(p.nan,q.nan),v(a(p.inf,q.zero),a(q.inf,p.zero)));return choose(invalid,c(64,ieee::nan),r);
 }
 Bits plus(const Bits& aa,const Bits& bb){auto p=decode(aa),q=decode(bb);int swap=v(lt(p.e,q.e),a(eq(p.e,q.e),lt(p.m,q.m)));
   auto hi=choose(swap,q.m,p.m),lo=choose(swap,p.m,q.m),e=choose(swap,q.e,p.e),le=choose(swap,p.e,q.e);int s=mux(swap,q.s,p.s),same=n(x(p.s,q.s));
   hi=shl(extend(hi,57),3);lo=jam_dynamic(shl(extend(lo,57),3),sub(e,le));
   auto m=choose(same,add(hi,lo),sub(hi,lo));int nonzero=any(m);auto r=pack(m,e,a(s,v(same,nonzero)));
   r=choose(p.zero,bb,r);r=choose(q.zero,aa,r);r=choose(a(p.zero,q.zero),special(0,a(p.s,q.s)),r);
   r=choose(q.inf,bb,r);r=choose(p.inf,aa,r);int invalid=v(v(p.nan,q.nan),a(a(p.inf,q.inf),n(same)));return choose(invalid,c(64,ieee::nan),r);
 }
 Bits minus(const Bits& aa,Bits bb){bb[63]=n(bb[63]);return plus(aa,bb);}
};
struct Concrete {int zero(){return 0;}int one(){return 1;}int Not(int a){return !a;}int And(int a,int b){return a&b;}int Or(int a,int b){return a|b;}int Xor(int a,int b){return a^b;}};
inline U read(const Bits& b){U r=0;for(unsigned i=0;i<b.size();++i)if(b[i])r|=U{1}<<i;return r;}
}
