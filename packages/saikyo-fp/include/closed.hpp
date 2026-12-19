#pragma once
#include "recurrence.hpp"
#include <cfenv>

namespace saikyo::closed {
using namespace recurrence;
// All arithmetic is checked; resource exhaustion is UNKNOWN, never PROVED.
inline I add(I a,I b){I c;if(__builtin_add_overflow(a,b,&c))throw Unknown("128-bit addition budget");return c;}
inline I mul(I a,I b){I c;if(__builtin_mul_overflow(a,b,&c))throw Unknown("128-bit multiplication budget");return c;}
inline I choose(U n,unsigned j){if(j>n)return 0;I c=1;for(unsigned k=1;k<=j;++k)c=mul(c,I(n-k+1))/k;return c;}
using Coeff=std::array<Row,max_dim>;
struct Annihilator { unsigned period=0,degree=0; Matrix step{}; };
// Search a restricted annihilating polynomial (X^p-1)^d, not a general minimal polynomial.
inline Annihilator discover(const Plan& p){auto id=identity(p.dim);auto a=id;
    for(unsigned period=1;period<=16;++period){try{a=product(a,p.transition,p.dim);}catch(const Unknown&){break;}
        Matrix b=a;for(unsigned i=0;i<p.dim;++i)b[i][i]=checked(b[i][i]-1);
        auto z=id;try{for(unsigned d=1;d<=p.dim;++d){z=product(z,b,p.dim);if(z==Matrix{})return {period,d-1,b};}}catch(const Unknown&){}
    }throw Unknown("no small quasi-polynomial annihilator");
}
inline Row original(const Row& r,const Plan& p){Row out{};for(unsigned j=0;j<5;++j)for(unsigned i=0;i<p.dim;++i)out[j]=add(out[j],mul(r[i],p.initial[i][j]));return out;}
inline Coeff coefficients(const Plan& p,const Annihilator& a,const Row& r,unsigned residue){Coeff c{};auto v=product(r,power(p.transition,residue,p.dim),p.dim);
    for(unsigned j=0;j<=a.degree;++j){c[j]=original(v,p);if(j<a.degree)v=product(v,a.step,p.dim);}return c;}
inline Row eval_coeff(const Coeff& c,unsigned d,U t){Row r{};for(unsigned j=0;j<=d;++j){I b=choose(t,j);for(unsigned i=0;i<5;++i)r[i]=add(r[i],mul(c[j][i],b));}return r;}
inline Interval checked_range(const Row& r,const Box& b){Interval q{};for(unsigned i=0;i<5;++i){I x=mul(r[i],b[i].lo),y=mul(r[i],b[i].hi);q.lo=add(q.lo,std::min(x,y));q.hi=add(q.hi,std::max(x,y));}return q;}
inline Coeff translate(const Coeff& c,unsigned d,U start){Coeff r{};for(unsigned j=0;j<=d;++j)for(unsigned k=j;k<=d;++k){I b=choose(start,k-j);for(unsigned i=0;i<5;++i)r[j][i]=add(r[j][i],mul(c[k][i],b));}return r;}
struct Stats { U intervals=0, splits=0, small_points=0, obligations=0; };
// Discrete Bernstein coefficients, scaled by d!. Hypergeometric basis weights
// are nonnegative and sum to 1 for integer 0<=t<=N. Preserve original input
// correlations by forming each affine coefficient before taking its range.
inline bool bernstein(const Coeff& c,unsigned d,U lo,U hi,const Box& in,Stats& stats,U budget=4096){
    if(stats.intervals>=budget)return false;
    ++stats.intervals;U n=hi-lo;
    if(n<d||n==0){for(U t=lo;;++t){++stats.small_points;if(!exact(checked_range(eval_coeff(c,d,t),in)))return false;if(t==hi)break;}return true;}
    auto shifted=translate(c,d,lo);I scale=1;for(unsigned j=2;j<=d;++j)scale=mul(scale,j);I limit=mul(exact_limit,scale);
    bool ok=true;for(unsigned k=0;k<=d;++k){Row row{};for(unsigned j=0;j<=k;++j){I weight=mul(mul(choose(n,j),choose(k,j)),scale/choose(d,j));for(unsigned i=0;i<5;++i)row[i]=add(row[i],mul(shifted[j][i],weight));}auto r=checked_range(row,in);if(r.lo< -limit||r.hi>limit){ok=false;break;}}
    if(ok)return true;
    if(n==1){for(U t=lo;t<=hi;++t){++stats.small_points;if(!exact(checked_range(eval_coeff(c,d,t),in)))return false;}return true;}
    ++stats.splits;U mid=lo+n/2;return bernstein(c,d,lo,mid,in,stats,budget)&&bernstein(c,d,mid+1,hi,in,stats,budget);
}
struct Certificate {bool proved=false; Annihilator annihilator; Stats stats; U max_iterations=0;std::string reason;};
inline Certificate certify(const Plan& p,const Domain& d,U budget=4096){Certificate c;try{auto in=input_box(d);for(auto r:p.pre_checks)if(!exact(checked_range(r,in)))throw Unknown("prelude not exact");for(auto r:p.initial)if(!exact(checked_range(r,in)))throw Unknown("initial state not exact");auto count=checked_range(p.count,in);if(count.lo<0||count.hi>exact_limit)throw Unknown("loop count outside range");c.max_iterations=U(count.hi);c.annihilator=discover(p);auto a=c.annihilator;
    auto check=[&](const Row& r,U last){for(unsigned residue=0;residue<a.period&&residue<=last;++residue){++c.stats.obligations;if(!bernstein(coefficients(p,a,r,residue),a.degree,0,(last-residue)/a.period,in,c.stats,budget))throw Unknown("Bernstein bound not certified");}};
    if(c.max_iterations)for(auto r:p.body_checks)check(r,c.max_iterations-1);
    // All carried state values, not merely the final return, must remain exact.
    for(unsigned i=0;i<p.dim;++i)check(basis(i),c.max_iterations);
    for(auto r:p.post_checks)check(r,c.max_iterations);
    c.proved=true;
    }catch(const Unknown& e){c.reason=e.what();}return c;}
class Compiled {
    Plan p;Domain d;Certificate cert;std::vector<Coeff> formulas;
public:
    Compiled(const flow::Program& program,Domain domain,U budget=4096):p(extract(program)),d(domain),cert(certify(p,d,budget)){if(cert.proved){auto a=cert.annihilator;for(unsigned i=0;i<a.period;++i)formulas.push_back(coefficients(p,a,p.result,i));}}
    const Certificate& certificate()const{return cert;}
    std::optional<double> run(const std::array<double,vars>& values)const{if(!cert.proved||std::fegetround()!=FE_TONEAREST)return {};Row in{};in[4]=1;
        for(unsigned i=0;i<vars;++i){double x=values[i];if(!std::isfinite(x)||x<double(d[i].lo)||x>double(d[i].hi)||std::trunc(x)!=x||(x==0&&std::signbit(x)))return {};in[i]=int64_t(x);}
        try{auto b=Box{};for(unsigned i=0;i<5;++i)b[i]={in[i],in[i]};I count=checked_range(p.count,b).lo;if(count<0||count>cert.max_iterations)return {};auto a=cert.annihilator;U n=U(count),t=n/a.period;auto r=checked_range(eval_coeff(formulas[n%a.period],a.degree,t),b);if(!exact(r))return {};return double(int64_t(r.lo));}catch(const Unknown&){return {};}}
};
}
