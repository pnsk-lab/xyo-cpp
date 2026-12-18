#pragma once
#include "engine.hpp"
#include "cdcl.hpp"
namespace saikyo::hybrid {
// Exact integer-valued subset of binary64. All operands and rounded results
// are nonnegative, raw intermediates <= 2^60. No NaN or negative zero.
constexpr I cap=I{1}<<60;
struct Range { I lo=0,hi=0; };
struct Grid { U lo=0,hi=0,step=1; }; // inclusive endpoints, exact arithmetic progression
using Box=std::array<Grid,vars>;
using Mono=std::vector<unsigned>; // sorted list of atom IDs (multiplicity = degree)
using Polynomial=std::map<Mono,I>;
inline Polynomial constant(I n){return n?Polynomial{{{},n}}:Polynomial{};}
inline bool put(Polynomial& p,Mono m,I n){I v=p[m]+n;if(mag(v)>cap)return false;if(v)p[std::move(m)]=v;else p.erase(m);return p.size()<=128;}
inline std::optional<Polynomial> algebra(Op op,const Polynomial& a,const Polynomial& b){Polynomial r;if(op==Op::mul){for(auto& [m,k]:a)for(auto& [n,l]:b){Mono t=m;t.insert(t.end(),n.begin(),n.end());if(t.size()>12||mag(k*l)>cap)return {};std::sort(t.begin(),t.end());if(!put(r,std::move(t),k*l))return {};}}else{r=a;for(auto& [m,k]:b)if(!put(r,m,op==Op::add?k:-k))return {};}return r;}
inline std::optional<Range> range(const Polynomial& p,const std::vector<Range>& atoms){I lo=0,hi=0;for(auto& [m,k]:p){I l=k,h=k;for(size_t i=0;i<m.size();){size_t j=i+1;while(j<m.size()&&m[j]==m[i])++j;auto a=atoms.at(m[i]);I al=1,ah=1;for(size_t n=i;n<j;++n){al*=a.lo;ah*=a.hi;if(mag(al)>cap||mag(ah)>cap)return {};}I mn=std::min(al,ah),mx=std::max(al,ah);if(a.lo<=0&&a.hi>=0&&(j-i)%2==0)mn=0;auto t=std::array<I,4>{l*mn,l*mx,h*mn,h*mx};l=*std::min_element(t.begin(),t.end());h=*std::max_element(t.begin(),t.end());if(mag(l)>cap||mag(h)>cap)return {};i=j;}lo+=l;hi+=h;if(mag(lo)>cap||mag(hi)>cap)return {};}return Range{lo,hi};}
inline unsigned shift_for(I v){return unsigned(std::max(0,spectrum::top(W(v))-52));}
inline I rounded(I x,unsigned s){return I(spectrum::round_shift(W(x),int(s))<<s);}
struct Fact {Range raw,out;unsigned shift=0;bool valid=false,fixed=false;std::optional<I> error;std::optional<Polynomial> poly;};
struct Analysis {std::vector<Fact> f;std::vector<Range> atoms;unsigned congruences=0,rounded_nodes=0;};
inline Analysis analyze(const Arena& a,Id p,Id q,const Box& box){Analysis r;r.f.resize(std::max(p,q)+1);for(auto g:box)r.atoms.push_back({0,I((g.hi-g.lo)/g.step)});
    std::vector<bool> used(r.f.size());auto mark=[&](auto&& self,Id id)->void{if(used[id])return;used[id]=true;if(!a.leaf(id)){self(self,a.nodes[id].a);self(self,a.nodes[id].b);}};mark(mark,p);mark(mark,q);
    for(Id i=0;i<r.f.size();++i){if(!used[i])continue;auto n=a.nodes[i];auto& z=r.f[i];if(n.op==Op::var){auto g=box[n.a];z.raw=z.out={I(g.lo),I(g.hi)};z.poly=constant(g.lo);if(g.lo!=g.hi)(*z.poly)[{n.a}]=g.step;z.valid=z.fixed=true;z.error=0;continue;}if(n.op==Op::constant){if(n.c<0)continue;z.raw=z.out={n.c,n.c};z.poly=constant(n.c);z.valid=z.fixed=true;z.error=0;continue;}
        auto& l=r.f[n.a];auto& h=r.f[n.b];if(!l.valid||!h.valid)continue;if(l.poly&&h.poly)z.poly=algebra(n.op,*l.poly,*h.poly);
        if(n.op==Op::add)z.raw={l.out.lo+h.out.lo,l.out.hi+h.out.hi};else if(n.op==Op::sub)z.raw={l.out.lo-h.out.hi,l.out.hi-h.out.lo};else z.raw={l.out.lo*h.out.lo,l.out.hi*h.out.hi};
        if(z.poly)if(auto v=range(*z.poly,r.atoms)){z.raw.lo=std::max(z.raw.lo,v->lo);z.raw.hi=std::min(z.raw.hi,v->hi);}
        if(z.raw.lo<0||z.raw.hi>cap||z.raw.lo>z.raw.hi)continue;
        unsigned low=shift_for(z.raw.lo),high=shift_for(z.raw.hi);z.shift=high;z.fixed=low==high;z.valid=true;z.out={rounded(z.raw.lo,low),rounded(z.raw.hi,high)};
        if(!high){z.error=0;continue;}++r.rounded_nodes;
        // RNE depends on residue modulo 2^(s+1), not merely 2^s (tie parity).
        if(z.fixed&&z.poly){I mod=I{1}<<(high+1),rem=0;bool known=true;for(auto& [m,k]:*z.poly){if(m.empty())rem=k;else if(k%mod)known=false;}if(known){rem=(rem%mod+mod)%mod;z.error=rounded(rem,high)-rem;++r.congruences;}}
        if(z.raw.lo==z.raw.hi)z.error=z.out.lo-z.raw.lo;
        if(z.error){if(z.poly&&!put(*z.poly,{},*z.error))z.poly.reset();}else{I half=I{1}<<(high-1);unsigned atom=unsigned(r.atoms.size());r.atoms.push_back({-half,half});if(z.poly&&!put(*z.poly,{atom},1))z.poly.reset();}
    }return r;
}
inline bool math_equal(const Analysis& a,Id p,Id q){auto& x=a.f[p];auto& y=a.f[q];if(!x.valid||!y.valid)return false;if(x.out.lo==x.out.hi&&x.out.lo==y.out.lo&&y.out.lo==y.out.hi)return true;if(!x.poly||!y.poly)return false;auto d=algebra(Op::sub,*x.poly,*y.poly);if(!d)return false;auto v=range(*d,a.atoms);return v&&v->lo==0&&v->hi==0;}
struct Stats {U boxes=0,math=0,congruences=0,sat_calls=0,conflicts=0,learned=0,spurious=0,refined=0,splits=0,checks=0,rup_verified=0;};
struct Result {Proof::Status status=Proof::unknown;Input witness{};Stats stats;};
inline Input input(const Box& b,const std::array<U,vars>& k){Input v{};for(unsigned i=0;i<vars;++i)v[i]=ieee::from_int(int64_t(b[i].lo+k[i]*b[i].step));return v;}
inline Proof::Status cegar(const Arena& a,Id p,Id q,const Box& b,const Analysis& f,Result& r,U budget,bool abstract){
    if(!f.f[p].valid||!f.f[q].valid)return Proof::unknown;
    std::set<Id> refined;for(;;){sat::Circuit c(61);std::array<sat::Circuit::Bits,vars> in,idx;std::vector<sat::Circuit::Bits> values(f.f.size());std::vector<Id> relaxed;
        for(unsigned i=0;i<vars;++i){auto g=b[i];U count=(g.hi-g.lo)/g.step;idx[i]=c.input(std::bit_width(count));c.s.add({c.le(idx[i],c.constant(count))});in[i]=c.add(c.constant(g.lo),c.mul(idx[i],c.constant(g.step)));}
        for(Id i=0;i<f.f.size();++i){auto& z=f.f[i];if(!z.valid)continue;auto n=a.nodes[i];if(n.op==Op::var){values[i]=in[n.a];continue;}if(n.op==Op::constant){values[i]=c.constant(n.c);continue;}
            auto& x=values[n.a];auto& y=values[n.b];auto v=n.op==Op::add?c.add(x,y):n.op==Op::sub?c.sub(x,y):c.mul(x,y);
            if(z.error)values[i]=c.add(v,c.constant(U(*z.error)&((U{1}<<61)-1)));
            else if(z.fixed&&(!abstract||refined.count(i)))values[i]=c.round(v,z.shift);
            else if(!z.fixed)return Proof::unknown;
            else{U half=U{1}<<(z.shift-1);auto e=c.input(z.shift+1);c.s.add({c.le(e,c.constant(2*half))});values[i]=c.sub(c.add(v,e),c.constant(half));relaxed.push_back(i);}
        }
        c.s.add({c.diff(values[p],values[q])});c.s.budget=budget;++r.stats.sat_calls;auto st=c.s.solve();r.stats.conflicts+=c.s.conflicts;r.stats.learned+=c.s.learned;
        if(st==sat::Solver::UNSAT){if(!c.s.verify_unsat())return Proof::unknown;++r.stats.rup_verified;return Proof::proved;}
        if(st==sat::Solver::UNKNOWN)return Proof::unknown;
        std::array<U,vars> k{};for(unsigned i=0;i<vars;++i)k[i]=c.read(idx[i]);auto v=input(b,k);++r.stats.checks;if(a.eval(p,v)!=a.eval(q,v)){r.witness=v;return Proof::disproved;}
        ++r.stats.spurious;bool changed=false;for(Id id:relaxed){U actual=a.eval(id,v);auto decoded=spectrum::decode(actual);U integer=!decoded.m?0:decoded.e>=0?U(decoded.m<<decoded.e):U(decoded.m>>-decoded.e);if(integer!=c.read(values[id])){refined.insert(id);++r.stats.refined;changed=true;break;}}if(!changed)return Proof::unknown;
    }
}
inline Result prove(const Arena& a,Id p,Id q,const Box& b,U budget=20000000,U max_boxes=64,bool abstract=true,bool use_math=true){for(auto g:b)if(!g.step||g.step>(U{1}<<53)||!std::has_single_bit(g.step)||g.lo>g.hi||g.hi>(U{1}<<53)||(g.hi-g.lo)%g.step)throw std::invalid_argument("nonnegative exact integer grid; power-of-two step required");Result r;
    auto rec=[&](auto&& self,const Box& box)->Proof::Status{if(r.stats.boxes>=max_boxes)return Proof::unknown;++r.stats.boxes;auto f=analyze(a,p,q,box);r.stats.congruences+=f.congruences;if(use_math&&math_equal(f,p,q)){++r.stats.math;return Proof::proved;}auto v=input(box,{});++r.stats.checks;if(a.eval(p,v)!=a.eval(q,v)){r.witness=v;return Proof::disproved;}
        auto s=cegar(a,p,q,box,f,r,budget,abstract);if(s!=Proof::unknown)return s;unsigned i=0;U count=0;for(unsigned j=0;j<vars;++j){U n=(box[j].hi-box[j].lo)/box[j].step;if(n>count){count=n;i=j;}}if(!count)return Proof::unknown;
        Box l=box,h=box;auto g=box[i]; // refine low-bit classes, or split ranges if rounding binade is unknown
        bool fixed=f.f[p].valid&&f.f[q].valid;for(auto& z:f.f)if(z.valid&&!z.fixed)fixed=false;
        if(fixed&&g.step<(U{1}<<53)){l[i].step=h[i].step=2*g.step;l[i].hi=g.lo+(count/2)*2*g.step;h[i].lo=g.lo+g.step;h[i].hi=h[i].lo+((count-1)/2)*2*g.step;}
        else{l[i].hi=g.lo+(count/2)*g.step;h[i].lo=l[i].hi+g.step;}
        ++r.stats.splits;auto x=self(self,l);if(x==Proof::disproved)return x;auto y=self(self,h);if(y==Proof::disproved)return y;return x==Proof::proved&&y==Proof::proved?Proof::proved:Proof::unknown;};r.status=rec(rec,b);return r;}
// Classify disjoint low-bit residue classes. A counterexample alone is not
// sufficient to mark an entire class bad; only a nonzero polynomial bound is.
struct Residues {spectrum::Zdd zdd;unsigned safe_root=0,bad_root=0,unknown_root=0;U safe=0,bad=0,unknown=0;};
inline Residues residues(const Arena& a,Id p,Id q,const Box& b,unsigned v,unsigned bits){
    if(v>=vars||bits>12)throw std::invalid_argument("residue limit");
    for(auto g:b)if(!g.step||g.step>(U{1}<<53)||!std::has_single_bit(g.step)||g.lo>g.hi||g.hi>(U{1}<<53)||(g.hi-g.lo)%g.step)throw std::invalid_argument("grid");
    U n=U{1}<<bits,count=(b[v].hi-b[v].lo)/b[v].step;
    if(b[v].step>((U{1}<<53)/n))throw std::invalid_argument("step limit");
    Residues r;std::vector<unsigned char> safe(n),bad(n),unknown(n);
    for(U k=0;k<n&&k<=count;++k){auto box=b;auto g=b[v];box[v]={g.lo+k*g.step,g.lo+(k+((count-k)/n)*n)*g.step,g.step*n};auto f=analyze(a,p,q,box);bool distinct=false;
        if(f.f[p].valid&&f.f[q].valid){auto x=f.f[p],y=f.f[q];distinct=x.out.hi<y.out.lo||y.out.hi<x.out.lo;if(x.poly&&y.poly)if(auto d=algebra(Op::sub,*x.poly,*y.poly))if(auto rr=range(*d,f.atoms))distinct|=rr->lo>0||rr->hi<0;}
        if(math_equal(f,p,q)){safe[k]=1;++r.safe;}else if(distinct){bad[k]=1;++r.bad;}else{unknown[k]=1;++r.unknown;}
    }
    r.safe_root=r.zdd.build(safe,bits);r.bad_root=r.zdd.build(bad,bits);r.unknown_root=r.zdd.build(unknown,bits);return r;
}

}
