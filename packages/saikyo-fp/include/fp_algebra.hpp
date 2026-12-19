#pragma once
#include "engine.hpp"
namespace saikyo::fp::algebra {
// A proof rule for expressions containing at most one rounded operation on
// each side. Real polynomial equality then implies equal RNE results except
// for special values and the sign of exact zero. Partition input classes to
// prove those separately, without enumerating mantissas or exponents.
enum class Class {Positive, Negative, PositiveZero, NegativeZero, PositiveInf, NegativeInf, NaN};
inline bool negative(Class c){return c==Class::Negative||c==Class::NegativeZero||c==Class::NegativeInf;}
inline bool zero(Class c){return c==Class::PositiveZero||c==Class::NegativeZero;}
inline bool infinity(Class c){return c==Class::PositiveInf||c==Class::NegativeInf;}
inline Class flip(Class c){switch(c){case Class::Positive:return Class::Negative;case Class::Negative:return Class::Positive;case Class::PositiveZero:return Class::NegativeZero;case Class::NegativeZero:return Class::PositiveZero;case Class::PositiveInf:return Class::NegativeInf;case Class::NegativeInf:return Class::PositiveInf;default:return c;}}
inline Class inf(bool sign){return sign?Class::NegativeInf:Class::PositiveInf;}
struct Out {Class special=Class::Positive;bool finite=true,negative_zero=false;};
inline Out output(Op op,Class a,Class b=Class::Positive){
    if(op==Op::var||op==Op::constant){if(a==Class::NaN||infinity(a))return {a,false,false};return {Class::Positive,true,a==Class::NegativeZero};}
    if(a==Class::NaN||b==Class::NaN)return {Class::NaN,false,false};
    if(op==Op::sub)b=flip(b);
    if(op==Op::mul){if((infinity(a)&&zero(b))||(infinity(b)&&zero(a)))return {Class::NaN,false,false};if(infinity(a)||infinity(b))return {inf(negative(a)!=negative(b)),false,false};return {Class::Positive,true,(zero(a)||zero(b))&&(negative(a)!=negative(b))};}
    if(infinity(a)&&infinity(b)&&negative(a)!=negative(b))return {Class::NaN,false,false};
    if(infinity(a)||infinity(b))return {infinity(a)?a:b,false,false};
    return {Class::Positive,true,a==Class::NegativeZero&&b==Class::NegativeZero};
}
inline bool prove(const Arena& a,Id p,Id q,bool finite){
    auto simple=[&](Id i){const auto& n=a.nodes[i];return a.leaf(i)||(a.leaf(n.a)&&a.leaf(n.b));};
    if(!simple(p)||!simple(q))return false;
    std::array<bool,vars> used{};
    auto polynomial=[&](auto&& self,Id i)->std::optional<Poly>{auto n=a.nodes[i];if(n.op==Op::var){used[n.a]=true;Monomial m{};m[n.a]=1;return Poly{{m,1}};}if(n.op==Op::constant){Poly v;if(n.c)v[{}]=n.c;return v;}auto l=self(self,n.a),r=self(self,n.b);return l&&r?combine(n.op,*l,*r):std::nullopt;};
    auto l=polynomial(polynomial,p),r=polynomial(polynomial,q);if(!l||!r||*l!=*r)return false;
    std::array<Class,vars> classes{};
    auto leaf=[&](Id i){auto n=a.nodes[i];return n.op==Op::var?classes[n.a]:n.c<0?Class::Negative:n.c>0?Class::Positive:Class::PositiveZero;};
    auto root=[&](Id i){auto n=a.nodes[i];return a.leaf(i)?output(n.op,leaf(i)):output(n.op,leaf(n.a),leaf(n.b));};
    auto verify=[&](auto&& self,unsigned i)->bool{if(i==vars){auto x=root(p),y=root(q);return x.finite==y.finite&&(x.finite?x.negative_zero==y.negative_zero:x.special==y.special);}if(!used[i])return self(self,i+1);for(unsigned k=0;k<(finite?4u:7u);++k){classes[i]=Class(k);if(!self(self,i+1))return false;}return true;};
    return verify(verify,0);
}
}
