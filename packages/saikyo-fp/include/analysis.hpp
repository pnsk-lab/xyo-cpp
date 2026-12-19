#pragma once
#include "hybrid.hpp"
#include "fp_proof.hpp"
#include <numeric>

namespace saikyo::analysis {
// A pure, integer-valued subset of RN-even binary64. Input zeros are +0.
// Bounds and moduli are capped, but all intermediate arithmetic uses int128.
// No approximation ever narrows a set unless the narrowing is justified.
constexpr I limit = I{1} << 60;
constexpr I input_limit = I{1} << 53;
inline I mod(I a, I m) { I r=a%m; return r<0?r+m:r; }
inline I gcd(I a,I b) { a=mag(a); b=mag(b); while(b){I t=a%b;a=b;b=t;}return a; }
inline I floor_div(I a,I b) { I q=a/b;return q-(a%b<0); }
inline I ceil_div(I a,I b) { return -floor_div(-a,b); }
inline I inverse(I a,I m) { I x=1,y=0,b=m; while(b){I q=a/b,t=a%b;a=b;b=t;t=x-q*y;x=y;y=t;}return mod(x,m); }
struct Range { I lo=-limit,hi=limit; auto operator<=>(const Range&) const=default; };
// modulus=0 means a singleton, modulus=1 means no congruence constraint.
struct Congruence { I residue=0,modulus=1; auto operator<=>(const Congruence&) const=default; };
struct DomainFact {
    Range range{}; Congruence congruence{}; bool empty=false;
    auto operator<=>(const DomainFact&) const=default;
    bool singleton() const {return !empty&&range.lo==range.hi;}
    bool contains(I x) const {return !empty&&range.lo<=x&&x<=range.hi&&(congruence.modulus?mod(x-congruence.residue,congruence.modulus)==0:x==congruence.residue);}
};
inline DomainFact bottom(){DomainFact f;f.empty=true;return f;}
inline DomainFact reduce(DomainFact f) {
    if(f.empty||f.range.lo>f.range.hi)return bottom();
    auto& [r,m]=f.congruence;auto& [l,h]=f.range;
    if(!m){if(r<l||r>h)return bottom();l=h=r;}
    else {r=mod(r,m);l+=mod(r-l,m);h-=mod(h-r,m);if(l>h)return bottom();}
    if(l==h){r=l;m=0;}
    return f;
}
inline DomainFact box(I lo,I hi,I residue=0,I modulus=1) {
    if(lo< -limit||hi>limit||lo>hi||modulus<0||modulus>limit||(residue< -limit||residue>limit))throw std::invalid_argument("analysis domain outside integer budget");
    return reduce({{lo,hi},{residue,modulus}});
}
inline DomainFact meet(DomainFact a,DomainFact b) {
    if(a.empty||b.empty)return bottom();
    a.range={std::max(a.range.lo,b.range.lo),std::min(a.range.hi,b.range.hi)};
    auto [r,m]=a.congruence;auto [s,n]=b.congruence;
    if(!m){if(n?mod(r-s,n)!=0:r!=s)return bottom();}
    else if(!n){if(mod(s-r,m)!=0)return bottom();a.congruence=b.congruence;}
    else {I g=gcd(m,n),d=s-r;if(d%g)return bottom();I k=n/g;
        // If the lcm exceeds the representation cap, retain the old congruence.
        // The compatibility test above still detects contradictions.
        if(m*k<=limit){I t=k==1?0:mod((d/g)*inverse(m/g,k),k);a.congruence={mod(r+m*t,m*k),m*k};}
    }
    return reduce(a);
}
inline Congruence plus(Congruence a,Congruence b,bool subtract=false){I m=gcd(a.modulus,b.modulus);I r=a.residue+(subtract?-b.residue:b.residue);return {m?mod(r,m):r,m};}
inline Congruence times(Congruence a,Congruence b){I m=gcd(gcd(a.modulus*b.modulus,a.modulus*b.residue),b.modulus*a.residue);I r=a.residue*b.residue;if(m>limit)m=1;return {m?mod(r,m):r,m};}
inline std::optional<DomainFact> raw(Op op,DomainFact a,DomainFact b,bool same=false){
    if(a.empty||b.empty)return bottom();
    I l=0,h=0;
    if(op==Op::add){l=a.range.lo+b.range.lo;h=a.range.hi+b.range.hi;}
    else if(op==Op::sub){l=a.range.lo-b.range.hi;h=a.range.hi-b.range.lo;if(same)l=h=0;}
    else {I v[]={a.range.lo*b.range.lo,a.range.lo*b.range.hi,a.range.hi*b.range.lo,a.range.hi*b.range.hi};l=*std::min_element(v,v+4);h=*std::max_element(v,v+4);if(same)l=a.range.lo<=0&&a.range.hi>=0?0:std::min(v[0],v[3]);}
    if(l< -limit||h>limit)return {};
    Congruence c=op==Op::mul?times(a.congruence,b.congruence):plus(a.congruence,b.congruence,op==Op::sub);
    if(same&&op==Op::sub)c={0,0};
    if(same&&op==Op::add)c=times(a.congruence,{2,0});
    return reduce({{l,h},c});
}
inline unsigned spacing(I x){return unsigned(std::max(0,spectrum::top(W(mag(x)))-52));}
inline I round_integer(I x){unsigned s=spacing(x);I y=I(spectrum::round_shift(W(mag(x)),int(s))<<s);return x<0?-y:y;}
struct Rounded {DomainFact out;std::optional<I> error;};
inline Rounded round(DomainFact r){
    if(r.empty)return {r,0};
    auto [lo,hi]=r.range;auto [a,m]=r.congruence;unsigned s=std::max(spacing(lo),spacing(hi));I unit=I{1}<<s;
    if(!s||(a%unit==0&&m%unit==0))return {r,0};
    if(r.singleton()){I v=round_integer(lo);return {box(v,v),v-lo};}
    // Fixed binade, with a known residue including the ties-to-even parity bit.
    if((lo>0||hi<0)&&spacing(lo)==spacing(hi)&&m%(unit*2)==0){I t=mod(a,unit*2);I q=t/unit,rem=t%unit;I e=rem<unit/2||(rem==unit/2&&q%2==0)?-rem:unit-rem;
        return {reduce({{lo+e,hi+e},{mod(a+e,m),m}}),e};}
    return {box(round_integer(lo),round_integer(hi)),{}};
}
// Constraints refer to the mathematical integer value of an existing SSA node,
// not its bit pattern. They are preconditions, not facts established by this API.
struct Constraint {Id node;DomainFact allowed;};
using Inputs=std::array<DomainFact,vars>;
struct Request {Id left=0,right=0;Inputs inputs=[] { Inputs d;for(auto& x:d)x=box(-input_limit,input_limit);return d; }();std::vector<Constraint> assumptions;unsigned passes=64;U sat_budget=0;};
struct Fact {std::optional<DomainFact> value;std::optional<I> error;std::optional<Poly> polynomial;bool may_negative_zero=true;unsigned dependencies=0;};
struct Stats {unsigned passes=0,updates=0,backward=0,crt=0,rounded=0,polynomial_reductions=0;bool fixed_point=false;};
struct State {std::vector<Fact> facts;Inputs inputs;bool infeasible=false;Stats stats;};
inline void validate_request(const Arena& a,const Request& r){
    if(a.nodes.empty()||r.left>=a.nodes.size()||r.right>=a.nodes.size()||a.nodes.size()>8192||(!r.passes||r.passes>256))throw std::invalid_argument("analysis request limit");
    auto valid=[](DomainFact d){return d.range.lo>=-limit&&d.range.hi<=limit&&d.congruence.modulus>=0&&d.congruence.modulus<=limit&&d.congruence.residue>=-limit&&d.congruence.residue<=limit;};
    for(auto d:r.inputs)if(!d.empty&&(!valid(d)||d.range.lo< -input_limit||d.range.hi>input_limit))throw std::invalid_argument("expected exact integer inputs in [-2^53,2^53]");
    for(auto c:r.assumptions)if(c.node>=a.nodes.size()||(!c.allowed.empty&&!valid(c.allowed)))throw std::invalid_argument("invalid constraint");
    for(Id i=0;i<a.nodes.size();++i){auto n=a.nodes[i];if(n.op==Op::var){if(n.a>=vars)throw std::invalid_argument("variable");}else if(n.op==Op::constant){if(mag(n.c)>input_limit)throw std::invalid_argument("constant");}else if(n.a>=i||n.b>=i)throw std::invalid_argument("DAG order");}
}
inline DomainFact bounded(Range r,Congruence c={}) {r.lo=std::max(r.lo,-limit);r.hi=std::min(r.hi,limit);if(r.lo>r.hi)return bottom();if(c.modulus>limit)c={0,1};return reduce({r,c});}
// Pull back an exact (or constant-error) operation through a multiplication by a constant.
inline DomainFact preimage_mul(DomainFact out,I c){
    if(!c)return out.contains(0)?DomainFact{}:bottom();
    if(c<0){out.range={-out.range.hi,-out.range.lo};out.congruence.residue=-out.congruence.residue;c=-c;}
    Range r{ceil_div(out.range.lo,c),floor_div(out.range.hi,c)};auto [a,m]=out.congruence;
    if(!m){if(a%c)return bottom();return bounded(r,{a/c,0});}
    I g=gcd(c,m);if(a%g)return bottom();I n=m/g;return bounded(r,{n==1?0:mod((a/g)*inverse(c/g,n),n),n});
}
inline bool nonzero(const DomainFact& d){return !d.contains(0);}
// Evaluate a dependent polynomial with integer input bounds, retaining exact scaling.
inline std::optional<DomainFact> polynomial_interval(const Poly& p,const Inputs& inputs){
    Domain d;for(unsigned i=0;i<vars;++i)d[i]={int64_t(inputs[i].range.lo),int64_t(inputs[i].range.hi),0};
    auto b=poly_bound(p,d);if(!b.valid||b.q<0||b.q>60)return {};
    if(b.lo< -(limit>>b.q)||b.hi>(limit>>b.q))return {};
    return box(b.lo*(I{1}<<b.q),b.hi*(I{1}<<b.q));
}
inline Poly leaf_polynomial(Id v,DomainFact f,bool constant=false){
    if(f.singleton()||constant){Poly p;if(f.range.lo)p[{}]=f.range.lo;return p;}
    Monomial m{};m[v]=1;return Poly{{m,1}};
}
inline State analyze(const Arena& a,const Request& r){
    validate_request(a,r);State s;s.inputs=r.inputs;for(auto& d:s.inputs){d=reduce(d);s.infeasible|=d.empty;}s.facts.resize(a.nodes.size());
    auto narrow=[&](std::optional<DomainFact>& old,DomainFact d,bool backwards){auto n=old?meet(*old,d):d;if(n.empty)s.infeasible=true;if(!old||*old!=n){if(old&&old->congruence!=n.congruence)++s.stats.crt;old=n;++s.stats.updates;if(backwards)++s.stats.backward;return true;}return false;};
    for(unsigned pass=0;pass<r.passes&&!s.infeasible;++pass){unsigned before=s.stats.updates;++s.stats.passes;
        // Forward transfer. Only nodes known to have finite integer values get facts.
        for(Id i=0;i<a.nodes.size()&&!s.infeasible;++i){auto n=a.nodes[i];auto& f=s.facts[i];
            if(n.op==Op::var){narrow(f.value,s.inputs[n.a],false);f.error=0;f.may_negative_zero=false;f.dependencies=1u<<n.a;if(!f.value->empty)f.polynomial=leaf_polynomial(n.a,*f.value);continue;}
            if(n.op==Op::constant){narrow(f.value,box(n.c,n.c),false);f.error=0;f.may_negative_zero=false;if(!f.value->empty)f.polynomial=leaf_polynomial(0,*f.value,true);continue;}
            auto& x=s.facts[n.a];auto& y=s.facts[n.b];f.dependencies=x.dependencies|y.dependencies;
            if(!x.value||!y.value)continue;
            auto v=raw(n.op,*x.value,*y.value,n.a==n.b);
            std::optional<Poly> p;
            if(x.polynomial&&y.polynomial)p=combine(n.op,*x.polynomial,*y.polynomial);
            if(p)if(auto b=polynomial_interval(*p,s.inputs)){
                auto reduced=v?meet(*v,*b):*b;
                if(!v||reduced!=*v)++s.stats.polynomial_reductions;
                v=reduced;
            }
            if(!v)continue;
            auto z=round(*v);narrow(f.value,z.out,false);
            if(s.infeasible)break;
            if(f.value->singleton())f.polynomial=leaf_polynomial(0,*f.value,true);
            else if(p&&z.error&&accumulate(*p,{},*z.error))f.polynomial=std::move(p);
            if(z.error){if(!f.error&&*z.error)++s.stats.rounded;f.error=z.error;}
            // Integer addition/subtraction cannot underflow a nonzero real result.
            if(n.op==Op::add)f.may_negative_zero=x.may_negative_zero&&y.may_negative_zero;
            else if(n.op==Op::sub)f.may_negative_zero=x.may_negative_zero;
            else f.may_negative_zero=(x.value->contains(0)&&(x.may_negative_zero||y.value->range.lo<0||y.may_negative_zero))||(y.value->contains(0)&&(y.may_negative_zero||x.value->range.lo<0||x.may_negative_zero));
            if(f.value&&nonzero(*f.value))f.may_negative_zero=false;
        }
        // Assumptions are only imported once the node is known to be finite integer.
        for(auto c:r.assumptions)if(s.facts[c.node].value)narrow(s.facts[c.node].value,reduce(c.allowed),false);
        // Backward transfer through exact or constant-error operations.
        for(Id i=Id(a.nodes.size());i-->0&&!s.infeasible;){auto n=a.nodes[i];auto& f=s.facts[i];if(!f.value)continue;
            if(n.op==Op::var){auto v=meet(s.inputs[n.a],*f.value);if(v.empty)s.infeasible=true;if(v!=s.inputs[n.a]){s.inputs[n.a]=v;++s.stats.updates;++s.stats.backward;}continue;}
            if(n.op==Op::constant||!f.error)continue;
            auto& x=s.facts[n.a];auto& y=s.facts[n.b];if(!x.value||!y.value)continue;
            auto out=*f.value;I e=*f.error;out=bounded({out.range.lo-e,out.range.hi-e},{out.congruence.residue-e,out.congruence.modulus});if(out.empty){s.infeasible=true;break;}
            auto a0=*x.value,b0=*y.value;auto [l,h]=out.range;auto [al,ah]=a0.range;auto [bl,bh]=b0.range;
            if(n.op==Op::add){narrow(x.value,bounded({l-bh,h-bl},plus(out.congruence,b0.congruence,true)),true);narrow(y.value,bounded({l-ah,h-al},plus(out.congruence,a0.congruence,true)),true);if(n.a==n.b)narrow(x.value,preimage_mul(out,2),true);}
            else if(n.op==Op::sub){narrow(x.value,bounded({l+bl,h+bh},plus(out.congruence,b0.congruence)),true);narrow(y.value,bounded({al-h,ah-l},plus(a0.congruence,out.congruence,true)),true);}
            else {if(b0.singleton())narrow(x.value,preimage_mul(out,bl),true);if(a0.singleton())narrow(y.value,preimage_mul(out,al),true);}
        }
        if(s.stats.updates==before){s.stats.fixed_point=true;break;}
    }
    if(s.infeasible)return s;
    // Build actual-value polynomials from proven constant-error transfers.
    for(Id i=0;i<a.nodes.size();++i){auto n=a.nodes[i];auto& f=s.facts[i];if(!f.value)continue;if(f.value->singleton()){f.polynomial=Poly{};if(f.value->range.lo)(*f.polynomial)[{}]=f.value->range.lo;continue;}
        if(n.op==Op::var){Monomial m{};m[n.a]=1;f.polynomial=Poly{{m,1}};continue;}
        if(n.op==Op::constant||!f.error)continue;
            auto& x=s.facts[n.a];auto& y=s.facts[n.b];if(x.polynomial&&y.polynomial){f.polynomial=combine(n.op,*x.polynomial,*y.polynomial);if(f.polynomial&&!accumulate(*f.polynomial,{},*f.error))f.polynomial.reset();}
    }
    return s;
}
// Exact integer decoding, preserving the distinction between +0 and -0 for inputs.
inline std::optional<I> integer(U bits,bool input=false){
    U abs=bits&ieee::abs;if(abs>=ieee::inf)return {};if(!abs){if(input&&(bits&ieee::sign))return {};return I{0};}
    auto d=spectrum::decode(abs);W m=d.m;if(d.e>=0){if(d.e>60||m>(W(limit)>>d.e))return {};m<<=d.e;}
    else{int n=-d.e;if(n>=128||(m&((W{1}<<n)-1)))return {};m>>=n;}
    if(m>W(limit))return {};
    return bits&ieee::sign?-I(m):I(m);
}
inline bool matches(const Arena& a,const Request& r,const Input& in){
    for(unsigned i=0;i<vars;++i){auto v=integer(in[i],true);if(!v||!r.inputs[i].contains(*v))return false;}
    for(auto c:r.assumptions){auto v=integer(a.eval(c.node,in));if(!v||!c.allowed.contains(*v))return false;}return true;
}
inline bool equal_zero_sign(const Fact& a,const Fact& b){return (a.value&&nonzero(*a.value))||(b.value&&nonzero(*b.value))||(!a.may_negative_zero&&!b.may_negative_zero);}
inline bool math_equal(const State& s,Id p,Id q){
    if(p==q||s.infeasible)return true;
    auto& x=s.facts[p];auto& y=s.facts[q];if(!x.value||!y.value||!equal_zero_sign(x,y))return false;
    if(x.value->singleton()&&y.value->singleton()&&x.value->range.lo==y.value->range.lo)return true;
    if(!x.polynomial||!y.polynomial)return false;
    auto d=combine(Op::sub,*x.polynomial,*y.polynomial);if(!d)return false;if(d->empty())return true;
    Domain grids;for(unsigned i=0;i<vars;++i)grids[i]={int64_t(s.inputs[i].range.lo),int64_t(s.inputs[i].range.hi),0};auto b=poly_bound(*d,grids);return b.valid&&b.lo==0&&b.hi==0;
}
struct Result {Proof::Status status=Proof::unknown;std::string method="unresolved";State state;Input witness{};unsigned dependencies=0;U sat_calls=0;};
inline Result prove(const Arena& a,const Request& r){Result z;z.state=analyze(a,r);auto& s=z.state;z.dependencies=s.facts[r.left].dependencies|s.facts[r.right].dependencies;for(auto c:r.assumptions)z.dependencies|=s.facts[c.node].dependencies;
    if(math_equal(s,r.left,r.right)){z.status=Proof::proved;z.method=s.infeasible?"infeasible precondition":"reduced product";return z;}
    // Concrete counterexamples are always replayed against all original assumptions.
    auto check=[&](const Input& in){if(!matches(a,r,in))return false;auto l=a.eval(r.left,in),h=a.eval(r.right,in);if(ieee::is_nan(l)||ieee::is_nan(h)||l==h)return false;z.status=Proof::disproved;z.witness=in;z.method="concrete witness";return true;};
    for(unsigned mask=0;mask<(1u<<vars);++mask){Input in{};for(unsigned i=0;i<vars;++i){auto g=s.inputs[i];in[i]=ieee::from_int(int64_t(mask&(1u<<i)?g.range.hi:g.range.lo));}if(check(in))return z;}
    if(!r.sat_budget)return z;
    // Reuse the existing nonnegative integer CEGAR solver on a superset of the
    // narrowed domain (path assumptions are dropped, never added implicitly).
    hybrid::Box b;bool supported=true;for(unsigned i=0;i<vars;++i){auto d=s.inputs[i];auto m=d.congruence.modulus;if(d.range.lo<0){supported=false;break;}U step=m&&std::has_single_bit(U(m))&&m<=input_limit?U(m):1;b[i]={U(d.range.lo),U(d.range.hi),step};}
    if(supported){auto h=hybrid::prove(a,r.left,r.right,b,r.sat_budget,1);z.sat_calls=h.stats.sat_calls;if(h.status==Proof::proved){z.status=Proof::proved;z.method="integer CEGAR / math fallback";return z;}if(h.status==Proof::disproved&&check(h.witness))return z;}
    // Full-f64 fallback uses canonical NaNs, so accept proofs here only when
    // both actual roots are known finite. A witness is valid only after replay.
    if(s.facts[r.left].value&&s.facts[r.right].value){auto h=fp::prove(a,r.left,r.right,true,r.sat_budget);++z.sat_calls;if(h.status==fp::Result::Proved){z.status=Proof::proved;z.method="full-f64 "+h.method;return z;}if(h.status==fp::Result::Disproved)check(h.witness);}
    return z;
}
// Known low bits: a compact two's-complement mask valid for every integer in d.
struct KnownBits {U mask=0,value=0;};
inline KnownBits known_low_bits(DomainFact d){if(d.empty)return {};if(!d.congruence.modulus)return {~U{0},U(d.congruence.residue)};unsigned n=std::countr_zero(U(d.congruence.modulus));U m=(U{1}<<n)-1;return {m,U(d.congruence.residue)&m};}
// Compare against another SSA value. Numeric comparisons treat both zero signs alike.
enum class Compare {eq,ne,lt,le,gt,ge};
inline std::optional<bool> compare(const State& s,Id p,Id q,Compare op){
    if(s.infeasible)return {};
    const auto& a=s.facts.at(p);const auto& b=s.facts.at(q);if(!a.value||!b.value)return {};
    I lo=a.value->range.lo-b.value->range.hi,hi=a.value->range.hi-b.value->range.lo;
    if(p==q)lo=hi=0;
    else if(a.polynomial&&b.polynomial){if(auto d=combine(Op::sub,*a.polynomial,*b.polynomial)){Domain grids;for(unsigned i=0;i<vars;++i)grids[i]={int64_t(s.inputs[i].range.lo),int64_t(s.inputs[i].range.hi),0};auto r=poly_bound(*d,grids);if(r.valid&&r.q==0){lo=std::max(lo,r.lo);hi=std::min(hi,r.hi);}}}
    bool eq=lo<=0&&hi>=0&&!meet(*a.value,*b.value).empty;bool lt=lo<0,gt=hi>0;
    std::optional<bool> result;for(auto [possible,k]:{std::pair{lt,-1},std::pair{eq,0},std::pair{gt,1}})if(possible){bool v=op==Compare::eq?k==0:op==Compare::ne?k!=0:op==Compare::lt?k<0:op==Compare::le?k<=0:op==Compare::gt?k>0:k>=0;if(result&&*result!=v)return {};result=v;}return result;
}
struct ResidueResult {spectrum::Zdd zdd;unsigned safe_root=0,bad_root=0,unknown_root=0,empty_root=0;U safe=0,bad=0,unknown=0,empty=0;};
inline ResidueResult classify(const Arena& a,Request r,unsigned var,unsigned bits){
    if(var>=vars||bits>12)throw std::invalid_argument("residue limit");
    validate_request(a,r);ResidueResult out;U n=U{1}<<bits;std::vector<unsigned char> good(n),bad(n),unknown(n),empty(n);auto orig=r.inputs[var];
    for(U k=0;k<n;++k){r.inputs[var]=meet(orig,box(-input_limit,input_limit,k,n));if(r.inputs[var].empty){empty[k]=1;++out.empty;continue;}auto v=prove(a,r);if(v.state.infeasible){empty[k]=1;++out.empty;continue;}if(v.status==Proof::proved){good[k]=1;++out.safe;}else if(compare(v.state,r.left,r.right,Compare::ne)==true){bad[k]=1;++out.bad;}else{unknown[k]=1;++out.unknown;}}
    out.safe_root=out.zdd.build(good,bits);out.bad_root=out.zdd.build(bad,bits);out.unknown_root=out.zdd.build(unknown,bits);out.empty_root=out.zdd.build(empty,bits);return out;
}
// A certificate is a replayable request, not an independently checked proof.
struct Certificate {Request request;};
inline bool verify(const Arena& a,const Certificate& c){return prove(a,c.request).status==Proof::proved;}
inline Inputs integer_inputs(I lo=-input_limit,I hi=input_limit){Inputs a;for(auto& d:a)d=box(lo,hi);return a;}
struct Candidate {Id replacement;unsigned before_cost,after_cost;Certificate certificate;};
// Existing bounded real-algebraic search, but prove each candidate using the
// reduced product before returning it to the host compiler. No IR mutation here.
inline std::optional<Candidate> optimize(Arena& a,Request r,unsigned budget=128){
    validate_request(a,r);Id original=r.left,best=original;auto cost=a.cost(original);std::vector<Id> queue{original};std::set<Id> seen{original};std::optional<Candidate> out;
    for(size_t i=0;i<queue.size()&&i<budget;++i){Id x=queue[i];auto c=a.cost(x);if(c<cost){r.right=x;if(prove(a,r).status==Proof::proved){best=x;cost=c;out=Candidate{best,a.cost(original),cost,{r}};}}
        for(Id y:anywhere(a,x)){if(queue.size()>=budget||a.nodes.size()>8000)break;if(seen.insert(y).second)queue.push_back(y);}if(a.nodes.size()>8000)break;}
    return out;
}
} // namespace saikyo::analysis
