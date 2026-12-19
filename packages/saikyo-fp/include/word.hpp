#pragma once
#include "lut.hpp"
#include <array>
#include <bit>
#include <functional>
#include <random>
#include <unordered_map>
#include <memory>
#include <numeric>
#include <iomanip>
namespace saikyo::word {
using U=std::uint64_t;
using Id=unsigned;
inline U mask(unsigned w){if(!w||w>64)throw std::invalid_argument("word width");return w==64?~U{0}:(U{1}<<w)-1;}
enum class Op {Input,Constant,Slice,Concat,Lookup,And,Or,Xor,Not,Add,Sub,Mul,Shl,Shr,Rotl,Reverse,SwapBytes,Popcount};
inline const char* name(Op op){switch(op){case Op::Input:return "input";case Op::Constant:return "const";case Op::Slice:return "slice";case Op::Concat:return "concat";case Op::Lookup:return "lut";case Op::And:return "and";case Op::Or:return "or";case Op::Xor:return "xor";case Op::Not:return "not";case Op::Add:return "add";case Op::Sub:return "sub";case Op::Mul:return "mul";case Op::Shl:return "shl";case Op::Shr:return "shr";case Op::Rotl:return "rotl";case Op::Reverse:return "bitreverse";case Op::SwapBytes:return "bswap";case Op::Popcount:return "ctpop";}throw std::logic_error("unknown op");}
struct Table { std::vector<U> entries; lut::Program lifted; explicit Table(lut::Layout l,std::vector<U> t):entries(std::move(t)),lifted(lut::lift(std::move(l),entries)){} };
struct Node {Op op; unsigned w; std::vector<Id> args; U imm=0;};
struct Graph {
    std::vector<Node> nodes; std::vector<Id> inputs; std::vector<std::shared_ptr<const Table>> tables;
    Id put(Node n){mask(n.w);if(nodes.size()>=100000)throw std::length_error("DAG limit");nodes.push_back(std::move(n));return Id(nodes.size()-1);}
    unsigned width(Id a)const{return nodes.at(a).w;}
    Id input(unsigned w){if(inputs.size()>=4)throw std::length_error("input limit");Id id=put({Op::Input,w,{},inputs.size()});inputs.push_back(id);return id;}
    Id constant(unsigned w,U v){if(v&~mask(w))throw std::invalid_argument("constant width");return put({Op::Constant,w,{},v});}
    Id slice(Id a,unsigned lo,unsigned w){if(lo>=width(a)||w>width(a)-lo)throw std::invalid_argument("slice range");return put({Op::Slice,w,{a},lo});}
    Id concat(Id hi,Id lo){return put({Op::Concat,width(hi)+width(lo),{hi,lo}});}
    unsigned table(lut::Layout l,std::vector<U> entries){tables.push_back(std::make_shared<Table>(std::move(l),std::move(entries)));return unsigned(tables.size()-1);}
    Id lookup(unsigned t,std::vector<Id> args){auto& p=tables.at(t)->lifted;if(args.size()!=p.layout.widths.size())throw std::invalid_argument("table arity");for(unsigned i=0;i<args.size();++i)if(width(args[i])!=p.layout.widths[i])throw std::invalid_argument("table chunk width");return put({Op::Lookup,p.width,std::move(args),t});}
    Id binary(Op op,Id a,Id b){if(width(a)!=width(b)||(op!=Op::And&&op!=Op::Or&&op!=Op::Xor&&op!=Op::Add&&op!=Op::Sub&&op!=Op::Mul))throw std::invalid_argument("binary op/width");return put({op,width(a),{a,b}});}
    Id unary(Op op,Id a,unsigned k=0){unsigned w=width(a);if(op==Op::Shl||op==Op::Shr||op==Op::Rotl){if(k>=w)throw std::invalid_argument("shift range");}else if(op==Op::SwapBytes){if(w%8)throw std::invalid_argument("bswap width");}else if(op!=Op::Not&&op!=Op::Reverse&&op!=Op::Popcount)throw std::invalid_argument("unary op");return put({op,w,{a},k});}
    U eval(Id root,const std::vector<U>& in)const{
        if(in.size()!=inputs.size())throw std::invalid_argument("input arity");
        for(unsigned j=0;j<in.size();++j)if(in[j]&~mask(width(inputs[j])))throw std::invalid_argument("input width");
        std::vector<U> v(root+1);for(Id i=0;i<=root;++i){const auto& n=nodes.at(i);U a=n.args.empty()?0:v[n.args[0]],b=n.args.size()<2?0:v[n.args[1]],r=0;switch(n.op){
        case Op::Input:r=in.at(n.imm);break;case Op::Constant:r=n.imm;break;case Op::Slice:r=a>>n.imm;break;case Op::Concat:r=(a<<width(n.args[1]))|b;break;case Op::Lookup:{auto& t=*tables.at(n.imm);U j=0;for(Id q:n.args)j=(j<<width(q))|v[q];r=t.entries.at(j);break;}
        case Op::And:r=a&b;break;case Op::Or:r=a|b;break;case Op::Xor:r=a^b;break;case Op::Not:r=~a;break;case Op::Add:r=a+b;break;case Op::Sub:r=a-b;break;case Op::Mul:r=a*b;break;case Op::Shl:r=a<<n.imm;break;case Op::Shr:r=a>>n.imm;break;case Op::Rotl:r=n.imm?((a<<n.imm)|(a>>(n.w-n.imm))):a;break;
        case Op::Reverse:for(unsigned j=0;j<n.w;++j)r|=((a>>j)&1)<<(n.w-1-j);break;case Op::SwapBytes:for(unsigned j=0;j<n.w/8;++j)r|=((a>>(8*j))&255)<<(n.w-8-8*j);break;case Op::Popcount:r=std::popcount(a);break;}
        v[i]=r&mask(n.w);}return v.at(root);
    }
};
// Exact ROBDD, with input variable order interleaved by bit position.
struct Limit:std::runtime_error{Limit():std::runtime_error("decision diagram budget"){} };
struct Key {unsigned v,l,h;bool operator==(const Key&)const=default;};
struct KeyHash {size_t operator()(Key k)const{size_t h=k.v;h=(h*0x9e3779b185ebca87ULL)^k.l;return (h*0x9e3779b185ebca87ULL)^k.h;}};
struct Bdd {
    using Lit=int; std::vector<Key> nodes{{~0u,0,0},{~0u,1,1}};std::unordered_map<Key,unsigned,KeyHash> unique,cache;size_t limit,work=0;
    explicit Bdd(size_t n):limit(n){}
    int zero()const{return 0;}int one()const{return 1;}
    int mk(unsigned v,int lo,int hi){if(lo==hi)return lo;Key k{v,unsigned(lo),unsigned(hi)};if(auto i=unique.find(k);i!=unique.end())return int(i->second);if(nodes.size()>=limit)throw Limit();unsigned n=nodes.size();nodes.push_back(k);unique.emplace(k,n);return int(n);}
    int input(unsigned v){return mk(v,0,1);}
    int apply(unsigned op,int a,int b){if(++work>limit*64ULL)throw Limit();if(a>b)std::swap(a,b);if(op==0){if(!a||a==b)return a;if(a==1)return b;}if(op==1){if(!a)return b;if(a==1||a==b)return a;}if(op==2){if(!a)return b;if(a==b)return 0;}
        if(a<2&&b<2)return op==0?(a&b):op==1?(a|b):(a^b);
        Key k{op,unsigned(a),unsigned(b)};if(auto i=cache.find(k);i!=cache.end())return int(i->second);
        unsigned v=std::min(nodes[a].v,nodes[b].v);auto lo=[&](int r){return nodes[r].v==v?int(nodes[r].l):r;};auto hi=[&](int r){return nodes[r].v==v?int(nodes[r].h):r;};int l=apply(op,lo(a),lo(b)),h=apply(op,hi(a),hi(b));int r=mk(v,l,h);cache.emplace(k,unsigned(r));return r;
    }
    int And(int a,int b){return apply(0,a,b);}int Or(int a,int b){return apply(1,a,b);}int Xor(int a,int b){return apply(2,a,b);}int Not(int a){return Xor(a,1);}
    std::vector<bool> witness(int root,unsigned n)const{if(!root)throw std::logic_error("empty witness");std::vector<bool> r(n);while(root>1){auto k=nodes[root];if(k.l)root=k.l;else{r.at(k.v)=true;root=k.h;}}return r;}
};
// Hash-consed Tseitin circuit. Negation is a signed literal; RUP checked separately.
struct Cnf {
    sat::Circuit c{1};std::unordered_map<Key,int,KeyHash> unique;std::vector<int> vars;
    int zero()const{return -c.T;}int one()const{return c.T;}int input(unsigned v){while(vars.size()<=v)vars.push_back(c.s.var());return vars[v];}int Not(int a){return -a;}
    int gate(unsigned op,int a,int b){if(a>b)std::swap(a,b);Key k{op,unsigned(a),unsigned(b)};if(auto i=unique.find(k);i!=unique.end())return i->second;if(unique.size()>1000000)throw Limit();int r=op==0?c.And(a,b):c.Xor(a,b);unique.emplace(k,r);return r;}
    int And(int a,int b){return gate(0,a,b);}int Or(int a,int b){return -And(-a,-b);}int Xor(int a,int b){return gate(2,a,b);}
};
using Bits=std::vector<int>;
template<class Logic> struct Blast {
    Logic& l;const Graph& g;std::vector<Bits> memo;std::vector<std::pair<unsigned,unsigned>> order;
    Blast(Logic& logic,const Graph& graph):l(logic),g(graph),memo(g.nodes.size()){
        for(unsigned b=0;b<64;++b)for(unsigned a=0;a<g.inputs.size();++a)if(b<g.width(g.inputs[a]))order.emplace_back(a,b);
        for(unsigned k=0;k<order.size();++k){auto [a,b]=order[k];auto& bits=memo[g.inputs[a]];if(bits.empty())bits.resize(g.width(g.inputs[a]));bits[b]=l.input(k);}
    }
    Bits zeros(unsigned w){return Bits(w,l.zero());}
    Bits add(const Bits&a,const Bits&b,int carry){Bits r(a.size());for(unsigned i=0;i<a.size();++i){int x=l.Xor(a[i],b[i]);r[i]=l.Xor(x,carry);if(i+1<a.size())carry=l.Or(l.And(a[i],b[i]),l.And(x,carry));}return r;}
    Bits table(const Table& t,const Bits& input){const auto& p=t.lifted;Bits r;std::vector<int> cache(p.nodes.size(),-1);cache[0]=l.zero();cache[1]=l.one();
        // A separate seen vector is necessary: -1 can be a valid CNF literal.
        std::vector<bool> seen(p.nodes.size());seen[0]=seen[1]=true;
        auto visit=[&](auto&& self,unsigned i)->int{if(seen[i])return cache[i];auto n=p.nodes[i];int x=input[n.bit],lo=self(self,n.lo),hi=self(self,n.hi);int v=l.Or(l.And(l.Not(x),lo),l.And(x,hi));seen[i]=true;return cache[i]=v;};
        for(auto& o:p.outputs){int v=l.zero();if(o.use_anf){for(auto term:o.anf){int q=l.one();while(term){auto b=std::countr_zero(term);q=l.And(q,input[b]);term&=term-1;}v=l.Xor(v,q);}}else v=visit(visit,o.root);r.push_back(v);}return r;
    }
    const Bits& get(Id id){if(!memo.at(id).empty())return memo[id];const auto& n=g.nodes.at(id);Bits a,b,r=zeros(n.w);if(!n.args.empty())a=get(n.args[0]);if(n.args.size()>1)b=get(n.args[1]);
        switch(n.op){case Op::Input:throw std::logic_error("unbound input");case Op::Constant:for(unsigned i=0;i<n.w;++i)if(n.imm>>i&1)r[i]=l.one();break;
        case Op::Slice:r.assign(a.begin()+n.imm,a.begin()+n.imm+n.w);break;case Op::Concat:r=b;r.insert(r.end(),a.begin(),a.end());break;
        case Op::Lookup:{Bits index;for(auto i=n.args.rbegin();i!=n.args.rend();++i){const auto& q=get(*i);index.insert(index.end(),q.begin(),q.end());}r=table(*g.tables[n.imm],index);break;}
        case Op::And:case Op::Or:case Op::Xor:for(unsigned i=0;i<n.w;++i)r[i]=n.op==Op::And?l.And(a[i],b[i]):n.op==Op::Or?l.Or(a[i],b[i]):l.Xor(a[i],b[i]);break;
        case Op::Not:for(unsigned i=0;i<n.w;++i)r[i]=l.Not(a[i]);break;case Op::Add:r=add(a,b,l.zero());break;case Op::Sub:for(auto& x:b)x=l.Not(x);r=add(a,b,l.one());break;
        case Op::Mul:for(unsigned i=0;i<n.w;++i){Bits p=zeros(n.w);for(unsigned j=i;j<n.w;++j)p[j]=l.And(a[j-i],b[i]);r=add(r,p,l.zero());}break;
        case Op::Shl:for(unsigned i=n.imm;i<n.w;++i)r[i]=a[i-n.imm];break;case Op::Shr:for(unsigned i=0;i+n.imm<n.w;++i)r[i]=a[i+n.imm];break;case Op::Rotl:for(unsigned i=0;i<n.w;++i)r[(i+n.imm)%n.w]=a[i];break;
        case Op::Reverse:for(unsigned i=0;i<n.w;++i)r[i]=a[n.w-1-i];break;case Op::SwapBytes:for(unsigned i=0;i<n.w;++i)r[i]=a[(n.w/8-1-i/8)*8+i%8];break;
        case Op::Popcount:for(int x:a){Bits p=zeros(n.w);p[0]=x;r=add(r,p,l.zero());}break;}
        if(r.size()!=n.w)throw std::logic_error("bitblast width");
        return memo[id]=std::move(r);
    }
    std::vector<U> unpack(const std::vector<bool>& bits){std::vector<U> in(g.inputs.size());for(unsigned i=0;i<order.size();++i)if(bits.at(i)){auto [a,b]=order[i];in[a]|=U{1}<<b;}return in;}
};
enum class Status {Proved,Disproved,Unknown};
struct Proof {Status status=Status::Unknown;std::string method="budget";size_t bdd_nodes=0,clauses=0,conflicts=0;std::vector<U> witness;};
inline Proof prove(const Graph& g,Id p,Id q,size_t bdd_limit=200000,U sat_budget=20000000){
    if(g.width(p)!=g.width(q))throw std::invalid_argument("result width mismatch");
    Proof out;
    auto reject=[&](std::vector<U> in){if(g.eval(p,in)==g.eval(q,in))throw std::logic_error("spurious exact witness");out.status=Status::Disproved;out.witness=std::move(in);};
    try{Bdd l(bdd_limit);Blast b(l,g);auto a=b.get(p),c=b.get(q);out.method="ROBDD";for(unsigned i=0;i<a.size();++i)if(a[i]!=c[i]){int d=l.Xor(a[i],c[i]);reject(b.unpack(l.witness(d,b.order.size())));out.bdd_nodes=l.nodes.size()-2;return out;}out.status=Status::Proved;out.bdd_nodes=l.nodes.size()-2;return out;}catch(const Limit&){}
    if(!sat_budget)return out;
    try{Cnf l;Blast b(l,g);auto a=b.get(p),c=b.get(q);std::vector<int> miter;for(unsigned i=0;i<a.size();++i)miter.push_back(l.Xor(a[i],c[i]));l.c.s.add(miter);out.clauses=l.c.s.clauses.size();l.c.s.budget=sat_budget;auto r=l.c.s.solve();out.conflicts=l.c.s.conflicts;out.method="CDCL/RUP";if(r==sat::Solver::UNSAT&&l.c.s.verify_unsat())out.status=Status::Proved;else if(r==sat::Solver::SAT){std::vector<bool> bits;for(int v:l.vars)bits.push_back(l.c.s.lit(v)>0);reject(b.unpack(bits));}}catch(const Limit&){}return out;
}
struct Recovery {std::optional<Id> candidate;Proof proof;unsigned screened=0,verified=0;};
inline Recovery recover(Graph& g,Id root,size_t bdd_limit=200000,U sat_budget=20000000){
    Recovery r;unsigned w=g.width(root);std::vector<std::vector<U>> samples;std::vector<U> s(g.inputs.size());samples.push_back(s);
    for(unsigned i=0;i<s.size();++i){for(unsigned b=0;b<g.width(g.inputs[i]);++b){s[i]=U{1}<<b;samples.push_back(s);}s[i]=mask(g.width(g.inputs[i]));samples.push_back(s);s[i]=0;}
    std::mt19937_64 rng(0x5341494b594fULL);for(unsigned i=0;i<64;++i){for(unsigned j=0;j<s.size();++j)s[j]=rng()&mask(g.width(g.inputs[j]));samples.push_back(s);}std::vector<U> expected;for(auto& a:samples)expected.push_back(g.eval(root,a));
    const auto base_size=g.nodes.size();
    auto try_it=[&](Id id){
        ++r.screened;
        auto discard=[&](){g.nodes.resize(base_size);return false;};
        for(unsigned i=0;i<samples.size();++i)if(g.eval(id,samples[i])!=expected[i])return discard();
        ++r.verified;
        auto proof=prove(g,root,id,bdd_limit,sat_budget);
        if(proof.status!=Status::Proved)return discard();
        r.candidate=id;r.proof=std::move(proof);return true;
    };
    bool uniform=std::all_of(expected.begin(),expected.end(),[&](U x){return x==expected[0];});if(uniform&&try_it(g.constant(w,expected[0])))return r;
    for(Id a:g.inputs)if(g.width(a)==w){if(try_it(a))return r;for(Op op:{Op::Not,Op::Reverse,Op::Popcount})if(try_it(g.unary(op,a)))return r;if(w%16==0&&try_it(g.unary(Op::SwapBytes,a)))return r;for(unsigned k=1;k<w;++k)for(Op op:{Op::Shl,Op::Shr,Op::Rotl})if(try_it(g.unary(op,a,k)))return r;}
    for(Id a:g.inputs)for(Id b:g.inputs)if(a!=b&&g.width(a)==w&&g.width(b)==w)for(Op op:{Op::Xor,Op::And,Op::Or,Op::Add,Op::Sub,Op::Mul})if(try_it(g.binary(op,a,b)))return r;
    return r;
}
// Numerical bridge for Scratch: input words are composed of exact numeric limbs.
// Negative zero is excluded to avoid silently losing source representation.
inline std::optional<U> numeric_word(const std::vector<double>& limbs,const std::vector<unsigned>& widths){if(limbs.size()!=widths.size()||limbs.empty())return {};U result=0;unsigned total=0;for(unsigned i=0;i<limbs.size();++i){unsigned w=widths[i];double x=limbs[i];if(!w||w>53||w>64-total||!std::isfinite(x)||std::signbit(x)||std::trunc(x)!=x||x>double(mask(w)))return {};result=(result<<w)|U(x);total+=w;}return result;}
inline std::string llvm(const Graph& g,Id id){const auto& n=g.nodes.at(id);unsigned w=n.w;auto type=[](unsigned x){return "i"+std::to_string(x);};auto t=type(w);std::ostringstream s;std::string intrinsic;switch(n.op){case Op::Reverse:intrinsic="bitreverse";break;case Op::SwapBytes:intrinsic="bswap";break;case Op::Popcount:intrinsic="ctpop";break;case Op::Rotl:intrinsic="fshl";break;default:break;}
    if(!intrinsic.empty()){if(n.op==Op::SwapBytes&&w%16)throw std::invalid_argument("LLVM bswap requires even byte count");s<<"declare "<<t<<" @llvm."<<intrinsic<<'.'<<t<<'('<<t;if(n.op==Op::Rotl)s<<", "<<t<<", "<<t;s<<")\n";}
    s<<"define "<<t<<" @lifted_word(";for(unsigned i=0;i<g.inputs.size();++i){if(i)s<<", ";s<<type(g.width(g.inputs[i]))<<" %a"<<i;}s<<") {\nentry:\n";
    auto arg=[&](Id a){const auto& p=g.nodes.at(a);if(p.op!=Op::Input)throw std::invalid_argument("emit only recovered single op");return "%a"+std::to_string(p.imm);};
    if(n.op==Op::Input)s<<"  ret "<<t<<' '<<arg(id)<<"\n}\n";else if(n.op==Op::Constant)s<<"  ret "<<t<<' '<<n.imm<<"\n}\n";else {s<<"  %r = ";if(!intrinsic.empty()){s<<"call "<<t<<" @llvm."<<intrinsic<<'.'<<t<<'('<<t<<' '<<arg(n.args[0]);if(n.op==Op::Rotl)s<<", "<<t<<' '<<arg(n.args[0])<<", "<<t<<' '<<n.imm;s<<')';}else if(n.op==Op::Not)s<<"xor "<<t<<' '<<arg(n.args[0])<<", -1";else if(n.op==Op::Shl||n.op==Op::Shr)s<<(n.op==Op::Shr?"lshr":"shl")<<' '<<t<<' '<<arg(n.args[0])<<", "<<n.imm;else if(n.op==Op::And||n.op==Op::Or||n.op==Op::Xor||n.op==Op::Add||n.op==Op::Sub||n.op==Op::Mul)s<<name(n.op)<<' '<<t<<' '<<arg(n.args[0])<<", "<<arg(n.args[1]);else throw std::invalid_argument("unsupported LLVM op");s<<"\n  ret "<<t<<" %r\n}\n";}return s.str();}
}
