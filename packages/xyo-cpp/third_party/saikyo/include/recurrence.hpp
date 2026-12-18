#pragma once
#include "flow.hpp"
#include <cmath>
#include <stdexcept>

namespace saikyo::recurrence {
// Conservative certificate for finite exact integer execution, RN-even.
// All real intermediate results must fit [-2^53,2^53], with +0 on zero.
constexpr I exact_limit=I{1}<<53, coeff_limit=I{1}<<56;
constexpr unsigned max_dim=9;
using Row=std::array<I,max_dim>;
using Matrix=std::array<Row,max_dim>;
struct Unknown:std::runtime_error {using std::runtime_error::runtime_error;};
struct Interval { I lo=0,hi=0; };
using Box=std::array<Interval,max_dim>;
using Hull=std::array<Box,max_dim>;
inline I checked(I v){if(v < -coeff_limit||v>coeff_limit)throw Unknown("coefficient bound");return v;}
inline Interval unite(Interval a,Interval b){return {std::min(a.lo,b.lo),std::max(a.hi,b.hi)};}
inline bool exact(Interval a){return a.lo>=-exact_limit&&a.hi<=exact_limit;}
inline Row basis(unsigned i){Row a{};a[i]=1;return a;}
inline Matrix identity(unsigned n){Matrix a{};for(unsigned i=0;i<n;++i)a[i][i]=1;return a;}
inline Row product(const Row& a,const Matrix& b,unsigned n){Row r{};for(unsigned j=0;j<n;++j){I s=0;for(unsigned k=0;k<n;++k)s+=a[k]*b[k][j];r[j]=checked(s);}return r;}
inline Matrix product(const Matrix& a,const Matrix& b,unsigned n){Matrix r{};for(unsigned i=0;i<n;++i)r[i]=product(a[i],b,n);return r;}
inline I evaluate(const Row& a,const Row& b,unsigned n){I s=0;for(unsigned i=0;i<n;++i)s+=a[i]*b[i];return s;}
inline Interval range(const Row& a,const Box& b,unsigned n){I lo=0,hi=0;for(unsigned i=0;i<n;++i){I x=a[i]*b[i].lo,y=a[i]*b[i].hi;lo+=std::min(x,y);hi+=std::max(x,y);}return {lo,hi};}
inline Hull singleton(const Matrix& a,unsigned n){Hull h{};for(unsigned i=0;i<n;++i)for(unsigned j=0;j<n;++j)h[i][j]={a[i][j],a[i][j]};return h;}
inline Hull right(const Hull& h,const Matrix& a,unsigned n){Hull r{};for(unsigned i=0;i<n;++i)for(unsigned j=0;j<n;++j){I lo=0,hi=0;for(unsigned k=0;k<n;++k){I x=h[i][k].lo*a[k][j],y=h[i][k].hi*a[k][j];lo+=std::min(x,y);hi+=std::max(x,y);}r[i][j]={checked(lo),checked(hi)};}return r;}
inline Hull unite(Hull a,const Hull& b,unsigned n){for(unsigned i=0;i<n;++i)for(unsigned j=0;j<n;++j)a[i][j]=unite(a[i][j],b[i][j]);return a;}
// Bound r*A^k*v for every coefficient matrix represented by h and every v in b.
inline Interval range(const Row& r,const Hull& h,const Box& b,unsigned n){I lo=0,hi=0;for(unsigned j=0;j<n;++j){I l=0,u=0;for(unsigned k=0;k<n;++k){I x=r[k]*h[k][j].lo,y=r[k]*h[k][j].hi;l+=std::min(x,y);u+=std::max(x,y);} // bound coefficients before multiplying by inputs
        l=checked(l);u=checked(u);std::array<I,4> v{l*b[j].lo,l*b[j].hi,u*b[j].lo,u*b[j].hi};lo+=*std::min_element(v.begin(),v.end());hi+=*std::max_element(v.begin(),v.end());}return {lo,hi};}
using Env=std::map<std::string,Row>;
struct Extract {
    unsigned dim,unit; std::vector<Row>& obligations; unsigned steps=0;
    Row expr(const flow::E& e,const Env& env){if(++steps>8192)throw Unknown("expression budget");using E=flow::Expr;Row r{};
        if(e->kind==E::variable){auto it=env.find(e->name);if(it==env.end())throw Unknown("loop index or uninitialized variable: "+e->name);return it->second;}
        if(e->kind==E::constant){r[unit]=e->value;return r;}
        if(e->kind==E::power){if(e->value==0){expr(e->a,env);return basis(unit);}if(e->value==1)return expr(e->a,env);throw Unknown("nonlinear power");}
        auto a=expr(e->a,env),b=expr(e->b,env);
        if(e->kind==E::mul){auto positive_constant=[&](const Row& v){for(unsigned i=0;i<dim;++i)if(i!=unit&&v[i])return false;return v[unit]>0;};if(positive_constant(a))std::swap(a,b);if(!positive_constant(b))throw Unknown("nonlinear or signed-zero-sensitive multiply");for(unsigned i=0;i<dim;++i)r[i]=checked(a[i]*b[unit]);}
        else for(unsigned i=0;i<dim;++i)r[i]=checked(a[i]+(e->kind==E::add?b[i]:-b[i]));
        obligations.push_back(r);return r;
    }
    void assign(const flow::Stmt& s,Env& env){if(s.kind!=flow::Stmt::assign)throw Unknown("only straight-line affine loop bodies supported");env[s.name]=expr(s.expr,env);}
};
struct Plan {
    unsigned dim=0; std::vector<std::string> names;
    Matrix transition{}; std::vector<Row> initial,pre_checks,body_checks,post_checks;
    Row count{},result{}; // initial rows and count are expressed in original xyzw,1 basis
};
inline Plan extract(const flow::Program& p){Plan t;Env pre;for(unsigned i=0;i<vars;++i)pre[std::string(1,"xyzw"[i])]=basis(i);Extract x{5,4,t.pre_checks};const flow::Stmt* loop=nullptr;std::vector<const flow::Stmt*> post;
    for(const auto& s:p.body){if(s.kind==flow::Stmt::loop){if(loop)throw Unknown("multiple top-level loops");loop=&s;}else if(!loop)x.assign(s,pre);else post.push_back(&s);}
    if(!loop)throw Unknown("no loop");
    if(pre.count(loop->name))throw Unknown("loop index shadows state");
    t.count=x.expr(loop->upper,pre);t.count[4]=checked(t.count[4]-loop->lo);t.pre_checks.push_back(t.count);
    if(pre.size()+1>max_dim)throw Unknown("state dimension limit");
    t.dim=unsigned(pre.size()+1);unsigned unit=t.dim-1;Env state;
    for(const auto& [name,row]:pre){state[name]=basis(unsigned(t.names.size()));t.names.push_back(name);t.initial.push_back(row);}t.initial.push_back(basis(4));
    Extract y{t.dim,unit,t.body_checks};for(const auto& s:loop->body){if(s.name==loop->name)throw Unknown("write to loop index");y.assign(s,state);}for(unsigned i=0;i<unit;++i)t.transition[i]=state.at(t.names[i]);t.transition[unit]=basis(unit);
    state.clear();for(unsigned i=0;i<unit;++i)state[t.names[i]]=basis(i);Extract z{t.dim,unit,t.post_checks};for(auto s:post)z.assign(*s,state);t.result=z.expr(p.result,state);t.post_checks.push_back(t.result);return t;
}
struct Segment{Matrix power,last;Hull prefix;};
inline bool monotone_powers(const Matrix& a,unsigned n){try{auto a2=product(a,a,n);for(unsigned i=0;i<n;++i)for(unsigned j=0;j<n;++j)if(a[i][j]<0||a2[i][j]<a[i][j])return false;return true;}catch(const Unknown&){return false;}}
inline U period(const Matrix& a,unsigned n){try{auto id=identity(n),p=id;for(U k=1;k<=16;++k){p=product(a,p,n);if(p==id)return k;}}catch(const Unknown&){}return 0;}
inline Segment square(const Segment& s,const Matrix& a,unsigned n,bool monotone){auto power=product(s.power,s.power,n),last=product(s.last,s.power,n);Hull h;
    // A>=0 and A^2>=A imply A^(k+1)>=A^k for every k>=1.
    if(monotone)h=unite(unite(singleton(identity(n),n),singleton(a,n),n),singleton(last,n),n);
    else h=unite(s.prefix,right(s.prefix,s.power,n),n);
    return {power,last,h};}

inline Box input_box(const Domain& d){validate(d);Box b{};for(unsigned i=0;i<vars;++i){if(d[i].q!=0)throw Unknown("integer input grids only");b[i]={d[i].lo,d[i].hi};}b[4]={1,1};return b;}
struct Certificate {bool proved=false;U max_iterations=0;unsigned blocks=0;std::string reason;U matrix_period=0;};
inline Certificate certify_prefix(const Plan& p,const Domain& d,U n){Certificate c;c.max_iterations=n;try{if(n>U(exact_limit))throw Unknown("iteration limit");auto in=input_box(d);for(auto r:p.pre_checks)if(!exact(range(r,in,5)))throw Unknown("prelude not exact");Box b{};for(unsigned i=0;i<p.dim;++i){b[i]=range(p.initial[i],in,5);if(!exact(b[i]))throw Unknown("initial state not exact");}
    // Powers for intervals [0,2^j). No input enumeration or loop unrolling.
    c.matrix_period=period(p.transition,p.dim);if(c.matrix_period)n=std::min(n,c.matrix_period);
    bool monotone=monotone_powers(p.transition,p.dim);auto id=identity(p.dim);
    std::vector<Segment> seg;if(n){seg.push_back({p.transition,id,singleton(id,p.dim)});for(U k=n;k>1;k>>=1)seg.push_back(square(seg.back(),p.transition,p.dim,monotone));}
    auto prefix=identity(p.dim);for(unsigned j=0;j<seg.size();++j)if((n>>j)&1){auto h=right(seg[j].prefix,prefix,p.dim);for(auto r:p.body_checks)if(!exact(range(r,h,b,p.dim)))throw Unknown("loop intermediate not certified"); // include postlude at every prefix state
        for(auto r:p.post_checks)if(!exact(range(r,h,b,p.dim)))throw Unknown("postlude not certified");
        prefix=product(seg[j].power,prefix,p.dim);++c.blocks;}
    for(auto r:p.post_checks)if(!exact(range(product(r,prefix,p.dim),b,p.dim)))throw Unknown("final result not certified");
    c.proved=true;
    }catch(const Unknown& e){c.reason=e.what();}return c;}
inline Certificate certify(const Plan& p,const Domain& d){try{auto n=range(p.count,input_box(d),5);if(n.lo<0||n.hi>exact_limit)throw Unknown("loop count outside certified range");return certify_prefix(p,d,U(n.hi));}catch(const Unknown& e){return {false,0,0,e.what()};}}
// A certified lower bound on the first unsafe iteration, not the exact maximal safe prefix.
inline U safe_prefix(const Plan& p,const Domain& d,U limit){if(!certify_prefix(p,d,0).proved)return 0;U lo=0,hi=std::min(limit,U(exact_limit));while(lo<hi){U m=lo+(hi-lo+1)/2;if(certify_prefix(p,d,m).proved)lo=m;else hi=m-1;}return lo;}
inline Matrix power(Matrix a,U n,unsigned dim){auto p=identity(dim);while(n){if(n&1)p=product(a,p,dim);n>>=1;if(n)a=product(a,a,dim);}return p;}
// Cached matrix powers; runtime guard checks actual input bits.
class Compiled {
    Plan p; Domain d; Certificate cert; std::vector<Matrix> powers;
    std::vector<Row> direct;
    Row direct_row(U n) const {
        auto r=product(p.result,power(p.transition,n,p.dim),p.dim);Row out{};
        for(unsigned j=0;j<5;++j){I v=0;for(unsigned i=0;i<p.dim;++i)v+=r[i]*p.initial[i][j];out[j]=checked(v);}
        return out;
    }
public:
    Compiled(const flow::Program& program,Domain domain):p(extract(program)),d(domain),cert(certify(p,d)){
        U max=cert.matrix_period?std::min(cert.max_iterations,cert.matrix_period-1):cert.max_iterations;
        if(!cert.proved)return;
        // Constant count and short periods can be evaluated as a single affine form.
        try {
            auto counts=range(p.count,input_box(d),5);
            if(counts.lo==counts.hi)direct.push_back(direct_row(cert.matrix_period?U(counts.lo)%cert.matrix_period:U(counts.lo)));
            else if(cert.matrix_period)for(U n=0;n<cert.matrix_period;++n)direct.push_back(direct_row(n));
        } catch(const Unknown&) {direct.clear();}
        if(direct.empty()&&max){powers.push_back(p.transition);for(U k=max;k>1;k>>=1)powers.push_back(product(powers.back(),powers.back(),p.dim));}
    }
    const Certificate& certificate() const{return cert;}
    std::optional<double> run(const std::array<double,vars>& values)const{
        if(!cert.proved)return {};
        Row in{};in[4]=1;
        for(unsigned i=0;i<vars;++i){double x=values[i];if(!std::isfinite(x)||x < double(d[i].lo)||x>double(d[i].hi)||std::trunc(x)!=x||(x==0&&std::signbit(x)))return {};in[i]=int64_t(x);}
        I count=evaluate(p.count,in,5);if(count<0||count>cert.max_iterations)return {};
        if(!direct.empty()){
            size_t i=direct.size()==1?0:size_t(U(count)%cert.matrix_period);
            I r=evaluate(direct[i],in,5);
            if(r < -exact_limit||r>exact_limit)return {};
            return double(int64_t(r));
        }
        Row v{};for(unsigned i=0;i<p.dim;++i)v[i]=evaluate(p.initial[i],in,5);
        U n=U(count);if(cert.matrix_period)n%=cert.matrix_period;for(unsigned j=0;n;++j,n>>=1)if(n&1){Row next{};for(unsigned k=0;k<p.dim;++k)next[k]=evaluate(powers[j][k],v,p.dim);for(unsigned k=0;k<p.dim;++k)if(next[k]<-exact_limit||next[k]>exact_limit)return {};v=next;}
        I result=evaluate(p.result,v,p.dim);if(result < -exact_limit||result>exact_limit)return {};return double(int64_t(result));
    }
};
}
