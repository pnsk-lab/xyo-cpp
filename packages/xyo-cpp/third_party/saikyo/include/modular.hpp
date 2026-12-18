#pragma once
#include <algorithm>
#include <bit>
#include <cfenv>
#include <cmath>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <vector>
#include <utility>

namespace saikyo::modular {
using U=std::uint64_t;
using W=__uint128_t;
using I=__int128_t;
using Vec=std::vector<U>;
using Mat=std::vector<Vec>;
constexpr U exact_limit=U{1}<<53;
struct Ring {
    U m;
    explicit Ring(U modulus):m(modulus){if(m<2||m>exact_limit)throw std::invalid_argument("modulus outside [2,2^53]");}
    U add(U a,U b)const{return U((W(a)+b)%m);}
    U sub(U a,U b)const{return a>=b?a-b:m-(b-a);}
    U mul(U a,U b)const{return U(W(a)*b%m);}
    std::optional<U> inv(U a)const{
        I r=m,s=a,t=0,u=1;
        while(s){I q=r/s;I z=r-q*s;r=s;s=z;z=t-q*u;t=u;u=z;}
        if(r!=1)return {};
        t%=I(m);if(t<0)t+=m;return U(t);
    }
};
inline Mat identity(unsigned d){Mat a(d,Vec(d));for(unsigned i=0;i<d;++i)a[i][i]=1;return a;}
inline Mat product(const Mat& a,const Mat& b,const Ring& r){unsigned d=a.size();Mat c(d,Vec(d));for(unsigned i=0;i<d;++i)for(unsigned k=0;k<d;++k)if(a[i][k])for(unsigned j=0;j<d;++j)c[i][j]=r.add(c[i][j],r.mul(a[i][k],b[k][j]));return c;}
inline Vec apply(const Mat& a,const Vec& x,const Ring& r){Vec y(a.size());for(unsigned i=0;i<a.size();++i)for(unsigned j=0;j<x.size();++j)y[i]=r.add(y[i],r.mul(a[i][j],x[j]));return y;}
inline Vec flatten(const Mat& a){Vec v;for(const auto& row:a)v.insert(v.end(),row.begin(),row.end());return v;}
// Each instruction means x[dst] = fmod(c + sum_j a[j]*x[j], m),
// with sequential assignments and left-to-right accumulation.
struct Assignment {unsigned dst; U c; Vec a;};
struct Program {unsigned states; U modulus; std::vector<Assignment> body;};
struct Certificate {Mat transition;Vec max_intermediates;Vec annihilator;};
inline Certificate extract(const Program& p){
    Ring r(p.modulus);if(!p.states||p.states>16||p.body.size()>4096)throw std::invalid_argument("program size limit");
    Certificate c;c.transition=identity(p.states+1);
    for(const auto& s:p.body){
        if(s.dst>=p.states||s.a.size()!=p.states)throw std::invalid_argument("invalid assignment");
        if(s.c>exact_limit)throw std::invalid_argument("constant not certified");
        W bound=s.c;for(U a:s.a){if(a>exact_limit)throw std::invalid_argument("coefficient not certified");bound+=W(a)*(r.m-1);if(bound>exact_limit)throw std::invalid_argument("floating-point intermediate not certified");}
        c.max_intermediates.push_back(U(bound));
        Vec row(p.states+1);row.back()=s.c%r.m;
        for(unsigned i=0;i<p.states;++i)for(unsigned j=0;j<=p.states;++j)row[j]=r.add(row[j],r.mul(s.a[i]%r.m,c.transition[i][j]));
        c.transition[s.dst]=std::move(row);
    }
    return c;
}
// Incremental elimination of I,A,...,A^d. Over a composite modulus only
// invert unit pivots. Failure is not a proof of nonexistence.
inline Vec krylov(const Mat& a,const Ring& r){
    const unsigned d=a.size();struct Basis{unsigned pivot;Vec v,p;};std::vector<Basis> basis;auto power=identity(d);
    for(unsigned k=0;k<=d;++k){auto v=flatten(power);Vec p(d+1);p[k]=1;
        for(const auto& b:basis){U f=v[b.pivot];if(!f)continue;for(unsigned j=0;j<v.size();++j)v[j]=r.sub(v[j],r.mul(f,b.v[j]));for(unsigned j=0;j<=d;++j)p[j]=r.sub(p[j],r.mul(f,b.p[j]));}
        if(std::all_of(v.begin(),v.end(),[](U x){return x==0;})){p.resize(k+1);return p;}
        unsigned pivot=v.size();std::optional<U> inv;for(unsigned j=0;j<v.size();++j)if(v[j]&&(inv=r.inv(v[j]))){pivot=j;break;}
        if(!inv)return {};
        for(U& x:v)x=r.mul(x,*inv);
        for(U& x:p)x=r.mul(x,*inv);
        basis.push_back({pivot,std::move(v),std::move(p)});power=product(power,a,r);
    }return {};
}
inline bool verify_poly(const Mat& a,const Vec& p,const Ring& r){if(p.size()<2||p.size()>a.size()+1||p.back()!=1)return false;for(U x:p)if(x>=r.m)return false;auto h=Mat(a.size(),Vec(a.size()));for(auto i=p.rbegin();i!=p.rend();++i){h=product(h,a,r);for(unsigned j=0;j<a.size();++j)h[j][j]=r.add(h[j][j],*i);}for(const auto& row:h)for(U x:row)if(x)return false;return true;}
inline bool verify(const Program& p,const Certificate& c){try{auto expected=extract(p);return c.transition==expected.transition&&c.max_intermediates==expected.max_intermediates&&(c.annihilator.empty()||verify_poly(c.transition,c.annihilator,Ring(p.modulus)));}catch(const std::invalid_argument&){return false;}}
inline Vec polynomial_product(const Vec& a,const Vec& b,const Vec& p,const Ring& r){unsigned d=p.size()-1;Vec c(2*d-1);for(unsigned i=0;i<d;++i)for(unsigned j=0;j<d;++j)c[i+j]=r.add(c[i+j],r.mul(a[i],b[j]));for(unsigned k=c.size();k-->d;)for(unsigned j=0;j<d;++j)c[k-d+j]=r.sub(c[k-d+j],r.mul(c[k],p[j]));c.resize(d);return c;}
inline Vec x_power(U n,const Vec& p,const Ring& r){unsigned d=p.size()-1;Vec a(d),b(d);a[0]=1;if(d==1)b[0]=r.sub(0,p[0]);else b[1]=1;while(n){if(n&1)a=polynomial_product(a,b,p,r);n>>=1;if(n)b=polynomial_product(b,b,p,r);}return a;}
class Compiled {
    Program p_;Ring r_;Certificate c_;std::vector<Mat> powers_;
public:
    explicit Compiled(Program p):p_(std::move(p)),r_(p_.modulus),c_(extract(p_)){
        c_.annihilator=krylov(c_.transition,r_);if(!c_.annihilator.empty()&&!verify_poly(c_.transition,c_.annihilator,r_))throw std::logic_error("invalid annihilator");
        if(!c_.annihilator.empty()){auto a=identity(p_.states+1);for(unsigned i=0;i<c_.annihilator.size()-1;++i){powers_.push_back(a);a=product(a,c_.transition,r_);}}
    }
    const Certificate& certificate()const{return c_;}
    Vec jump(Vec x,U n,bool matrix_only=false)const{
        if(x.size()!=p_.states||std::any_of(x.begin(),x.end(),[&](U a){return a>=r_.m;}))throw std::invalid_argument("input outside residue domain");
        x.push_back(1);
        if(!matrix_only&&!c_.annihilator.empty()){
            auto c=x_power(n,c_.annihilator,r_);Vec y(x.size());for(unsigned i=0;i<c.size();++i)if(c[i]){auto v=apply(powers_[i],x,r_);for(unsigned j=0;j<y.size();++j)y[j]=r_.add(y[j],r_.mul(c[i],v[j]));}x=std::move(y);
        }else{auto a=c_.transition;while(n){if(n&1)x=apply(a,x,r_);n>>=1;if(n)a=product(a,a,r_);}}
        x.pop_back();return x;
    }
    std::optional<Vec> run(const std::vector<double>& x,U n)const{
        if(std::fegetround()!=FE_TONEAREST||x.size()!=p_.states)return {};
        Vec v;for(double a:x){if(!std::isfinite(a)||std::signbit(a)||a>=double(r_.m)||std::trunc(a)!=a)return {};v.push_back(U(a));}return jump(std::move(v),n);
    }
};
}
