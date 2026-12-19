#pragma once
#include "ieee.hpp"
#include "zdd.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <optional>
#include <vector>
#include <sstream>
#include <limits>
namespace saikyo {
using U=uint64_t; using I=__int128_t; using W=__uint128_t; using Id=unsigned;
constexpr unsigned vars=4;
using Input=std::array<U,vars>;
struct Grid { int64_t lo=1,hi=1; int q=0; };
using Domain=std::array<Grid,vars>;
inline I mag(I a){return a<0?-a:a;}
constexpr I bound=I{1}<<60;
inline void validate(const Domain& d){for(auto g:d){if(g.lo>g.hi||mag(g.lo)>(I{1}<<53)||mag(g.hi)>(I{1}<<53)||g.q< -1074||g.q>970)throw std::invalid_argument("invalid exact dyadic grid");}}
enum class Op { var,constant,add,sub,mul };
struct Node { Op op; Id a=0,b=0; int64_t c=0; };
class Arena {
    std::map<std::tuple<Op,Id,Id,int64_t>,Id> intern;
public:
    std::vector<Node> nodes;
    Id make(Op op,Id a=0,Id b=0,int64_t c=0){
        if((op==Op::add||op==Op::mul)&&a>b)std::swap(a,b);
        auto [it,fresh]=intern.try_emplace({op,a,b,c},Id(nodes.size()));
        if(fresh)nodes.push_back({op,a,b,c});
        return it->second;
    }
    Id v(unsigned i){if(i>=vars)throw std::invalid_argument("variable");return make(Op::var,i);}
    Id c(int64_t k){if(mag(k)>(I{1}<<53))throw std::invalid_argument("constant not exactly representable");return make(Op::constant,0,0,k);}
    Id add(Id a,Id b){return make(Op::add,a,b);} Id sub(Id a,Id b){return make(Op::sub,a,b);} Id mul(Id a,Id b){return make(Op::mul,a,b);}
    bool leaf(Id x)const{return nodes[x].op==Op::var||nodes[x].op==Op::constant;}
    std::string str(Id id)const{const auto n=nodes[id];if(n.op==Op::var)return std::string(1,"xyzw"[n.a]);if(n.op==Op::constant)return std::to_string(n.c);return "("+str(n.a)+(n.op==Op::add?"+":n.op==Op::sub?"-":"*")+str(n.b)+")";}
    unsigned cost(Id root)const{std::set<Id> seen;std::function<void(Id)> f=[&](Id x){if(leaf(x)||!seen.insert(x).second)return;f(nodes[x].a);f(nodes[x].b);};f(root);return unsigned(seen.size());}
    U eval(Id root,const Input& x)const{
        std::vector<U> cache(root+1);std::vector<bool> seen(root+1);
        auto visit=[&](auto&& self,Id i)->U{if(seen[i])return cache[i];seen[i]=true;auto n=nodes[i];U r=0;
            switch(n.op){case Op::var:r=x[n.a];break;case Op::constant:r=ieee::from_int(n.c);break;default:{U a=self(self,n.a),b=self(self,n.b);r=n.op==Op::add?ieee::add(a,b):n.op==Op::sub?ieee::sub(a,b):ieee::mul(a,b);}}
            return cache[i]=r;};return visit(visit,root);
    }
};
// Polynomial normal form in the original input variables. Coefficients are integers.
using Monomial=std::array<unsigned,vars>;
using Poly=std::map<Monomial,I>;
inline bool accumulate(Poly& p,const Monomial& m,I k){I s=p[m]+k;if(mag(s)>bound)return false;if(s)p[m]=s;else p.erase(m);return p.size()<=256;}
inline std::optional<Poly> combine(Op op,const Poly& a,const Poly& b){Poly p;
    if(op==Op::mul){for(auto [m,k]:a)for(auto [n,l]:b){Monomial t{};for(unsigned j=0;j<vars;++j){t[j]=m[j]+n[j];if(t[j]>32)return {}; }I z=k*l;if(mag(z)>bound||!accumulate(p,t,z))return {};}}
    else{p=a;for(auto [m,k]:b)if(!accumulate(p,m,op==Op::add?k:-k))return {};}
    return p;
}
// All represented values belong to [lo,hi]*2^q. An exact flag means the
// actual IEEE execution agrees with the real expression (ignoring zero sign).
struct Lattice { I lo=0,hi=0;int q=0;bool valid=false; };
inline std::optional<I> shift(I v,int n){if(!v)return I{0};if(n<0||n>60||mag(v)>(bound>>n))return {};return v*(I{1}<<n);}
inline Lattice normalize(Lattice a){if(a.valid&&a.lo==a.hi){if(!a.lo){a.q=0;return a;}while(a.lo%2==0){a.lo/=2;a.hi/=2;++a.q;}}return a;}
inline Lattice calc(Op op,Lattice a,Lattice b){if(!a.valid||!b.valid)return {};a=normalize(a);b=normalize(b);if(a.q < -16384 || a.q > 16384 || b.q < -16384 || b.q > 16384)return {};I lo,hi;int q;
    if(op==Op::mul){auto v=std::array<I,4>{a.lo*b.lo,a.lo*b.hi,a.hi*b.lo,a.hi*b.hi};lo=*std::min_element(v.begin(),v.end());hi=*std::max_element(v.begin(),v.end());q=a.q+b.q;}
    else{q=std::min(a.q,b.q);auto l=shift(a.lo,a.q-q),h=shift(a.hi,a.q-q),m=shift(b.lo,b.q-q),n=shift(b.hi,b.q-q);if(!l||!h||!m||!n)return {};lo=op==Op::add?*l+*m:*l-*n;hi=op==Op::add?*h+*n:*h-*m;}
    if(mag(lo)>bound||mag(hi)>bound)return {};
    return normalize({lo,hi,q,true});
}
inline bool representable(Lattice a){a=normalize(a);if(!a.valid)return false;I m=std::max(mag(a.lo),mag(a.hi));if(!m)return true;return m<=(I{1}<<53)&&a.q>=-1074&&a.q<=1023&&spectrum::top(W(m))+a.q<=1023;}
// Polynomial bound uses shared variables, eliminating exact cancellation before interval evaluation.
inline Lattice poly_bound(const Poly& p,const Domain& d){Lattice sum{0,0,0,true};bool first=true;for(auto [m,k]:p){Lattice term{k,k,0,true};for(unsigned i=0;i<vars;++i){if(!m[i])continue;Lattice base{d[i].lo,d[i].hi,d[i].q,true};Lattice power{1,1,0,true};unsigned degree=m[i];while(degree){if(degree&1)power=calc(Op::mul,power,base);degree>>=1;if(degree){if(base.valid){I l=base.lo,h=base.hi;I low=l<=0&&h>=0?0:std::min(l*l,h*h),high=std::max(l*l,h*h);base=high<=bound?normalize({low,high,2*base.q,true}):Lattice{};}}}term=calc(Op::mul,term,power);}if(first){sum=term;first=false;}else sum=calc(Op::add,sum,term);}return sum;}
struct Facts { std::optional<Poly> poly;Lattice real;bool exact=false,positive_zero=false,children_exact=false; };
inline std::vector<Facts> analyze(const Arena& a,const Domain& d){std::vector<Facts> f;f.reserve(a.nodes.size());for(auto n:a.nodes){Facts z;
    if(n.op==Op::var){auto g=d[n.a];Monomial m{};m[n.a]=1;z.poly=Poly{{m,1}};z.real={g.lo,g.hi,g.q,true};z.exact=representable(z.real);z.positive_zero=true;z.children_exact=true;}
    else if(n.op==Op::constant){z.poly=Poly{};if(n.c)(*z.poly)[{}]=n.c;z.real={n.c,n.c,0,true};z.exact=true;z.positive_zero=true;z.children_exact=true;}
    else{const auto& x=f[n.a];const auto& y=f[n.b];if(x.poly&&y.poly)z.poly=combine(n.op,*x.poly,*y.poly);z.real=calc(n.op,x.real,y.real);if(z.poly){auto p=poly_bound(*z.poly,d);if(p.valid&&(!z.real.valid||representable(p)))z.real=p;}
        z.children_exact=x.exact&&y.exact;z.exact=z.children_exact&&representable(z.real);
        // Sound signed-zero rule: nonnegative operands with +0 for add/mul.
        // Subtraction may yield -0 only for -0 - +0 under RN-even.
        if(n.op==Op::sub)z.positive_zero=x.positive_zero;
        else if(n.op==Op::add)z.positive_zero=x.positive_zero&&y.positive_zero;
        else z.positive_zero=x.real.valid&&y.real.valid&&x.real.lo>=0&&y.real.lo>=0&&x.positive_zero&&y.positive_zero;
    } f.push_back(std::move(z));}return f;}
inline bool symbolic(const Arena& a,Id p,Id q,const Domain& d){auto f=analyze(a,d);const auto& x=f[p];const auto& y=f[q];if(!x.poly||!y.poly||*x.poly!=*y.poly||!x.children_exact||!y.children_exact)return false;
    // Real roots agree; each is rounded only once. Exclude differing signs on exact zero.
    return (x.real.valid&&(x.real.lo>0||x.real.hi<0))||(y.real.valid&&(y.real.lo>0||y.real.hi<0))||(x.positive_zero&&y.positive_zero);
}
struct Proof { enum Status{proved,disproved,unknown} status=unknown; U checked=0,regions=0; Input witness{}; };
inline Proof prove(const Arena& a,Id p,Id q,const Domain& d,U budget=100000,unsigned max_regions=1024){validate(d);Proof r;
    auto rec=[&](auto&& self,const Domain& box)->Proof::Status{
        if(r.regions>=max_regions)return Proof::unknown;
        ++r.regions;
        if(symbolic(a,p,q,box))return Proof::proved;
        unsigned split=0;I width=0;for(unsigned i=0;i<vars;++i){I n=I(box[i].hi)-box[i].lo;if(n>width){width=n;split=i;}}
        // Try a concrete witness before branching, so broad false rules fail quickly.
        if(r.checked>=budget)return Proof::unknown;
        Input v{};for(unsigned i=0;i<vars;++i)v[i]=ieee::from_int(box[i].lo,box[i].q);
        ++r.checked;U pv=a.eval(p,v),qv=a.eval(q,v);if(ieee::is_nan(pv)||ieee::is_nan(qv))return Proof::unknown;if(pv!=qv){r.witness=v;return Proof::disproved;}
        if(!width)return Proof::proved;
        auto l=box,h=box;auto mid=int64_t(I(box[split].lo)+width/2);l[split].hi=mid;h[split].lo=mid+1;
        auto s=self(self,l);if(s==Proof::disproved)return s;auto t=self(self,h);if(t==Proof::disproved)return t;return s==Proof::proved&&t==Proof::proved?Proof::proved:Proof::unknown;
    };r.status=rec(rec,d);return r;}
// Sweep a common dyadic scaling exponent without enumerating the grid itself.
// The result is a run-length encoded spectrum of independently proved boxes.
struct Band { int lo,hi; Proof::Status status; };
inline std::vector<Band> exponent_spectrum(const Arena& a,Id p,Id q,Domain d,unsigned variable,int lo,int hi){
    if(variable>=vars||lo>hi||lo< -1074||hi>970)throw std::invalid_argument("invalid exponent spectrum");
    std::vector<Band> result;
    for(int e=lo;e<=hi;++e){
        d[variable].q=e;
        auto status=prove(a,p,q,d,1,1).status;
        if(!result.empty()&&result.back().status==status)result.back().hi=e;
        else result.push_back({e,e,status});
    }
    return result;
}
struct Classification { spectrum::Zdd zdd; U size=0,bad=0; unsigned bits=0; Domain domain{};
    bool safe(U index)const{return index<size&&!zdd.contains(zdd.root,index);}
    std::optional<U> index(const std::array<int64_t,vars>& k)const{U v=0,m=1;for(unsigned i=0;i<vars;++i){auto g=domain[i];if(k[i]<g.lo||k[i]>g.hi)return {};v+=U(I(k[i])-g.lo)*m;m*=U(I(g.hi)-g.lo+1);}return v;}
};
inline Classification classify(const Arena& a,Id p,Id q,const Domain& d,U max=1<<20){validate(d);Classification c;c.domain=d;c.size=1;for(auto g:d){U n=U(I(g.hi)-g.lo+1);if(n>max/c.size)throw std::length_error("grid budget");c.size*=n;}
    c.bits=std::bit_width(c.size-1);std::vector<unsigned char> table(U{1}<<c.bits);for(U i=0;i<c.size;++i){U j=i;Input v{};for(unsigned k=0;k<vars;++k){auto g=d[k];U n=U(I(g.hi)-g.lo+1);v[k]=ieee::from_int(g.lo+int64_t(j%n),g.q);j/=n;}table[i]=!ieee::equal(a.eval(p,v),a.eval(q,v));c.bad+=table[i];}
    c.zdd.build(table,c.bits);if(c.zdd.count(c.zdd.root)!=c.bad)throw std::logic_error("ZDD count");for(U i=0;i<c.size;++i)if(c.safe(i)==bool(table[i]))throw std::logic_error("ZDD membership");return c;
}
// Bounded equality search: candidate rewrites are real-algebraic, never merged
// as IEEE identities until the independent domain prover accepts them.
inline std::vector<Id> rewrites(Arena& a,Id x){auto n=a.nodes[x];std::vector<Id> out;if(a.leaf(x))return out;auto l=a.nodes[n.a],r=a.nodes[n.b];auto op=n.op;
    if(op==Op::add||op==Op::mul){if(l.op==op){out.push_back(a.make(op,l.a,a.make(op,l.b,n.b)));out.push_back(a.make(op,l.b,a.make(op,l.a,n.b)));}if(r.op==op){out.push_back(a.make(op,r.a,a.make(op,r.b,n.a)));out.push_back(a.make(op,r.b,a.make(op,r.a,n.a)));}}
    if(op==Op::add||op==Op::sub){if(l.op==Op::mul&&r.op==Op::mul)for(Id i:{l.a,l.b})for(Id j:{r.a,r.b})if(i==j)out.push_back(a.mul(i,a.make(op,i==l.a?l.b:l.a,j==r.a?r.b:r.a)));if(op==Op::sub&&n.a==n.b)out.push_back(a.c(0));}
    if(op==Op::mul){if(l.op==Op::add||l.op==Op::sub)out.push_back(a.make(l.op,a.mul(l.a,n.b),a.mul(l.b,n.b)));if(r.op==Op::add||r.op==Op::sub)out.push_back(a.make(r.op,a.mul(r.a,n.a),a.mul(r.b,n.a)));}
    if(l.op==Op::constant){if(l.c==0&&(op==Op::add))out.push_back(n.b);if(l.c==1&&op==Op::mul)out.push_back(n.b);if(l.c==0&&op==Op::mul)out.push_back(n.a);}
    if(r.op==Op::constant){if(r.c==0&&(op==Op::add||op==Op::sub))out.push_back(n.a);if(r.c==1&&op==Op::mul)out.push_back(n.a);if(r.c==0&&op==Op::mul)out.push_back(n.b);}
    return out;
}
inline std::vector<Id> anywhere(Arena& a,Id x,unsigned depth=0){if(depth>=16||a.leaf(x))return {};auto n=a.nodes[x];auto out=rewrites(a,x);for(Id y:anywhere(a,n.a,depth+1)){if(out.size()>=256)break;out.push_back(a.make(n.op,y,n.b));}for(Id y:anywhere(a,n.b,depth+1)){if(out.size()>=256)break;out.push_back(a.make(n.op,n.a,y));}return out;}
struct Opt { Id best; unsigned explored=0,accepted=0; };
inline Opt optimize(Arena& a,Id root,const Domain& d,unsigned limit=256){Opt o{root};std::vector<Id> queue{root};std::set<Id> seen{root};for(size_t i=0;i<queue.size()&&i<limit;++i){Id x=queue[i];++o.explored;if(a.cost(x)<a.cost(o.best)&&symbolic(a,root,x,d)){o.best=x;++o.accepted;}for(Id y:anywhere(a,x)){if(queue.size()>=limit)break;if(seen.insert(y).second)queue.push_back(y);}}return o;}
// Small expression parser. ^n expands to sequential multiplication, not libm pow.
class Parser { Arena& a;std::string_view s;size_t i=0;void ws(){while(i<s.size()&&(s[i]==' '||s[i]=='\t'))++i;}bool eat(char c){ws();if(i<s.size()&&s[i]==c){++i;return true;}return false;}
    int64_t integer(){ws();int64_t n;auto [p,e]=std::from_chars(s.data()+i,s.data()+s.size(),n);if(e!=std::errc{})throw std::invalid_argument("expected integer");i=size_t(p-s.data());return n;}
    Id atom(){ws();if(eat('(')){Id x=expr();if(!eat(')'))throw std::invalid_argument("missing )");return x;}if(i<s.size()){auto v=std::string_view("xyzw").find(s[i]);if(v!=std::string_view::npos){++i;return a.v(unsigned(v));}}return a.c(integer());}
    Id power(){Id x=atom();if(eat('^')){auto n=integer();if(n<0||n>32)throw std::invalid_argument("power 0..32");if(!n)return a.c(1);Id p=x;for(int64_t k=1;k<n;++k)p=a.mul(p,x);return p;}return x;}
    Id term(){Id x=power();while(eat('*'))x=a.mul(x,power());return x;}
    Id expr(){Id x=term();for(;;){if(eat('+'))x=a.add(x,term());else if(eat('-'))x=a.sub(x,term());else return x;}}
public:Parser(Arena& a_,std::string_view s_):a(a_),s(s_){} Id parse(){Id x=expr();ws();if(i!=s.size())throw std::invalid_argument("trailing input");return x;}};
inline Id parse(Arena& a,std::string_view s){return Parser(a,s).parse();}
}
