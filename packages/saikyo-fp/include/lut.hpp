#pragma once
#include "cdcl.hpp"
#include <bit>
#include <cstdint>
#include <limits>
#include <map>
#include <sstream>
#include <string>
#include <optional>
#include <cmath>
#include <tuple>
#include <utility>
#include <vector>
namespace saikyo::lut {
using U = std::uint64_t;
inline U mask(unsigned n) { return (U{1} << n) - 1; }
// Inputs are unsigned integer chunks, first chunk most significant.
// Scratch index = 1 + concatenation of those chunks. Table entries are numeric.
struct Layout {
    std::vector<unsigned> widths;
    unsigned bits = 0;
    explicit Layout(std::vector<unsigned> w) : widths(std::move(w)) {
        if (widths.empty()) throw std::invalid_argument("empty layout");
        for (auto n : widths) {
            if (!n || n > 16 || bits + n > 16) throw std::invalid_argument("input width must total 1..16");
            bits += n;
        }
    }
    U size() const { return U{1} << bits; }
    std::vector<U> unpack(U index) const {
        std::vector<U> a(widths.size());
        for (size_t i = widths.size(); i-- > 0;) { a[i] = index & mask(widths[i]); index >>= widths[i]; }
        return a;
    }
    std::optional<U> pack(const std::vector<double>& a) const {
        if (a.size() != widths.size()) return {};
        U index = 0;
        for (size_t i=0;i<a.size();++i) {
            if (!std::isfinite(a[i]) || a[i] < 0 || a[i] > double(mask(widths[i])) || std::trunc(a[i]) != a[i]) return {};
            index = (index << widths[i]) | U(a[i]);
        }
        return index;
    }
};
enum class Word { none, Xor, And, Or, Add, Mul, Xnor, Nand, Nor, SubMod };
inline const char* name(Word w) {
    switch(w) {case Word::Xor:return "xor";case Word::And:return "and";case Word::Or:return "or";case Word::Add:return "add";case Word::Mul:return "mul";case Word::Xnor:return "xnor";case Word::Nand:return "nand";case Word::Nor:return "nor";case Word::SubMod:return "sub_mod";default:return "circuit";}
}
inline U word_eval(Word w, U a, U b, unsigned width) {
    U m=mask(width);
    switch(w) {case Word::Xor:return a^b;case Word::And:return a&b;case Word::Or:return a|b;case Word::Add:return a+b;case Word::Mul:return a*b;case Word::Xnor:return ~(a^b)&m;case Word::Nand:return ~(a&b)&m;case Word::Nor:return ~(a|b)&m;case Word::SubMod:return (a-b)&m;default:throw std::logic_error("not a word op");}
}
struct Node { unsigned bit, lo, hi; };
struct Output { std::vector<unsigned> anf; unsigned root=0; bool use_anf=true; };
struct Program {
    Layout layout;
    Word word=Word::none;
    unsigned width=1;
    std::vector<Node> nodes{{0,0,0},{0,0,0}}; // terminal 0/1
    std::vector<Output> outputs;
    explicit Program(Layout l):layout(std::move(l)){}
    bool bdd(unsigned r,U x) const { while(r>1){const auto n=nodes[r];r=(x>>n.bit&1)?n.hi:n.lo;}return r==1; }
    bool anf(const Output& o,U x) const { bool r=false;for(auto t:o.anf)r^=(x&t)==t;return r; }
    U eval(U x) const {
        if (x>=layout.size()) throw std::out_of_range("index");
        if(word!=Word::none){auto a=layout.unpack(x);return word_eval(word,a[0],a[1],layout.widths[0]);}
        U r=0;for(unsigned i=0;i<outputs.size();++i){auto& o=outputs[i];r|=U(o.use_anf?anf(o,x):bdd(o.root,x))<<i;}return r;
    }
    // Compile chosen representation into existing SAT engine; input bits LSB first.
    std::vector<int> encode(sat::Circuit& c,const std::vector<int>& input) const {
        if(input.size()!=layout.bits)throw std::invalid_argument("SAT layout mismatch");
        // Keep the original, verified ANF/BDD even for word-lifted programs.
        std::vector<int> cache(nodes.size());cache[0]=-c.T;cache[1]=c.T;
        auto visit=[&](auto&& self,unsigned r)->int{if(cache[r])return cache[r];auto n=nodes[r];int x=input[n.bit];return cache[r]=c.Or(c.And(-x,self(self,n.lo)),c.And(x,self(self,n.hi)));};
        std::vector<int> result;
        for(auto& o:outputs){int f=-c.T;if(o.use_anf){for(auto t:o.anf){int term=c.T;while(t){unsigned b=std::countr_zero(t);term=c.And(term,input[b]);t&=t-1;}f=c.Xor(f,term);}}else f=visit(visit,o.root);result.push_back(f);}return result;
    }
    std::string cpp() const {
        std::ostringstream s;s<<"#pragma once\n#include <cstdint>\nnamespace lifted {\n// Precondition: 0 <= index < "<<layout.size()<<"; immutable numeric table.\ninline std::uint64_t lookup(std::uint64_t index) {\n";
        if(word!=Word::none){unsigned n=layout.widths[0];s<<"  const auto a = index >> "<<n<<";\n  const auto b = index & "<<mask(n)<<"ULL;\n  return ";switch(word){case Word::Xor:s<<"a ^ b";break;case Word::And:s<<"a & b";break;case Word::Or:s<<"a | b";break;case Word::Add:s<<"a + b";break;case Word::Mul:s<<"a * b";break;case Word::Xnor:s<<"~(a ^ b) & "<<mask(n)<<"ULL";break;case Word::Nand:s<<"~(a & b) & "<<mask(n)<<"ULL";break;case Word::Nor:s<<"~(a | b) & "<<mask(n)<<"ULL";break;case Word::SubMod:s<<"(a - b) & "<<mask(n)<<"ULL";break;default:break;}s<<";\n}\n}\n";return s.str();}
        std::vector<bool> used(nodes.size());auto mark=[&](auto&& self,unsigned r)->void{if(r<2||used[r])return;used[r]=true;self(self,nodes[r].lo);self(self,nodes[r].hi);};for(auto& o:outputs)if(!o.use_anf)mark(mark,o.root);
        auto ref=[](unsigned r){return r<2?std::to_string(r)+"ULL":"n"+std::to_string(r);};
        for(unsigned r=2;r<nodes.size();++r)if(used[r]){auto n=nodes[r];s<<"  const auto n"<<r<<" = ((index >> "<<n.bit<<") & 1ULL) ? "<<ref(n.hi)<<" : "<<ref(n.lo)<<";\n";}
        s<<"  std::uint64_t out = 0;\n";
        for(unsigned i=0;i<outputs.size();++i){auto& o=outputs[i];s<<"  out |= (";if(o.use_anf){s<<"0ULL";for(auto t:o.anf)s<<" ^ std::uint64_t((index & "<<t<<"ULL) == "<<t<<"ULL)";}else s<<ref(o.root);s<<") << "<<i<<";\n";}
        s<<"  return out;\n}\n}\n";return s.str();
    }
};
inline Program lift(Layout l,const std::vector<U>& table) {
    if(table.size()!=l.size())throw std::invalid_argument("table length must equal 2^input_bits");
    for(U x:table)if(x>mask(53))throw std::invalid_argument("entry must be unsigned exact integer <= 2^53-1");
    Program p(std::move(l));p.width=std::max(1u,unsigned(std::bit_width(*std::max_element(table.begin(),table.end()))));
    if(p.layout.widths.size()==2 && p.layout.widths[0]==p.layout.widths[1]){
        for(auto w:{Word::Xor,Word::And,Word::Or,Word::Add,Word::Mul,Word::Xnor,Word::Nand,Word::Nor,Word::SubMod}){bool ok=true;for(U i=0;i<table.size();++i){unsigned n=p.layout.widths[0];if(word_eval(w,i>>n,i&mask(n),n)!=table[i]){ok=false;break;}}if(ok){p.word=w;break;}}
    }
    // Word-parallel Möbius transform computes all output ANFs in one pass.
    auto coeff=table;for(unsigned b=0;b<p.layout.bits;++b)for(U i=0;i<table.size();++i)if(i>>b&1)coeff[i]^=coeff[i^(U{1}<<b)];
    std::map<std::tuple<unsigned,unsigned,unsigned>,unsigned> unique;
    for(unsigned b=0;b<p.width;++b){Output o;unsigned anf_cost=0;for(unsigned i=0;i<coeff.size();++i)if(coeff[i]>>b&1){o.anf.push_back(i);anf_cost+=1+std::popcount(i);}
        auto build=[&](auto&& self,unsigned begin,unsigned size)->unsigned{if(size==1)return unsigned(table[begin]>>b&1);unsigned half=size/2;auto lo=self(self,begin,half),hi=self(self,begin+half,half);if(lo==hi)return lo;unsigned bit=std::countr_zero(half);auto [it,fresh]=unique.try_emplace({bit,lo,hi},unsigned(p.nodes.size()));if(fresh)p.nodes.push_back({bit,lo,hi});return it->second;};
        o.root=build(build,0,unsigned(table.size()));std::vector<bool> visited(p.nodes.size());unsigned bdd_cost=0;auto count=[&](auto&& self,unsigned r)->void{if(r<2||visited[r])return;visited[r]=true;++bdd_cost;self(self,p.nodes[r].lo);self(self,p.nodes[r].hi);};count(count,o.root);o.use_anf=anf_cost<=3*bdd_cost+1;p.outputs.push_back(std::move(o));
    }
    // Exhaustive certificate for the given finite truth table. Verify both
    // algebraic and decision-diagram representations, and the selected word op.
    // Reconstruct all ANFs in O(n * 2^n) instead of evaluating dense polynomials per row.
    std::vector<U> inverse(table.size());for(unsigned b=0;b<p.width;++b)for(auto i:p.outputs[b].anf)inverse[i]|=U{1}<<b;
    for(unsigned b=0;b<p.layout.bits;++b)for(U i=0;i<table.size();++i)if(i>>b&1)inverse[i]^=inverse[i^(U{1}<<b)];
    for(U i=0;i<table.size();++i){U v=0;for(unsigned b=0;b<p.width;++b)v|=U(p.bdd(p.outputs[b].root,i))<<b;if(v!=table[i]||inverse[i]!=table[i]||(p.word!=Word::none&&p.eval(i)!=table[i]))throw std::logic_error("lookup proof failed");}
    return p;
}
}
