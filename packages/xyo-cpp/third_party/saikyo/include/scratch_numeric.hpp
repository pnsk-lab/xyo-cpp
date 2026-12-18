#pragma once
#include "word_io.hpp"
namespace saikyo::word {
// A narrow, fail-closed frontend for Scratch numeric list idioms.
// Every intermediate is proved a nonnegative integer <= 2^53-1, so binary64
// +,-,* are exact; division/modulo by powers of two have the exact bit meaning.
struct Numeric {Id id;U lo,hi;};
struct NumericGraph {
    Graph g;
    static constexpr U max= (U{1}<<53)-1;
    using W=__uint128_t;
    static unsigned bits(U x){return std::max(1u,unsigned(std::bit_width(x)));}
    Id resize(Id x,unsigned w){unsigned old=g.width(x);return old==w?x:old>w?g.slice(x,0,w):g.concat(g.constant(w-old,0),x);}
    Numeric input(unsigned w){if(!w||w>53)throw std::invalid_argument("numeric input width must be 1..53");return {g.input(w),0,mask(w)};}
    Numeric constant(U n){if(n>max)throw std::invalid_argument("constant exceeds exact numeric domain");return {g.constant(bits(n),n),n,n};}
    Numeric arithmetic(Op op,Numeric a,Numeric b){W lo=0,hi=0;
        if(op==Op::Add){lo=W(a.lo)+b.lo;hi=W(a.hi)+b.hi;}
        else if(op==Op::Sub){if(a.lo<b.hi)throw std::invalid_argument("cannot prove nonnegative subtraction");lo=a.lo-b.hi;hi=a.hi-b.lo;}
        else if(op==Op::Mul){lo=W(a.lo)*b.lo;hi=W(a.hi)*b.hi;}
        else throw std::invalid_argument("unsupported numeric op");
        if(hi>max)throw std::invalid_argument("cannot prove exact binary64 arithmetic");
        unsigned w=bits(U(hi));
        if(!hi)return constant(0);
        if(op==Op::Mul){if(a.lo==a.hi&&std::has_single_bit(a.lo))std::swap(a,b);if(b.lo==b.hi&&std::has_single_bit(b.lo)){unsigned k=std::countr_zero(b.lo);Id x=resize(a.id,w);return {k?g.unary(Op::Shl,x,k):x,U(lo),U(hi)};}}
        unsigned calc=std::max({w,g.width(a.id),g.width(b.id)});Id id=g.binary(op,resize(a.id,calc),resize(b.id,calc));return {resize(id,w),U(lo),U(hi)};
    }
    Numeric division(Numeric x,U d,bool modulo){if(!std::has_single_bit(d)||d>(U{1}<<53))throw std::invalid_argument("divisor must be a positive power of 2 <= 2^53");unsigned k=std::countr_zero(d);if(modulo){if(!k)return constant(0);if(x.hi<d)return x;U hi=std::min(x.hi,d-1);return {resize(x.id,bits(hi)),0,hi};}U lo=x.lo/d,hi=x.hi/d;if(!hi)return constant(0);Id id=k?g.unary(Op::Shr,x.id,k):x.id;return {resize(id,bits(hi)),lo,hi};}
    Numeric item(unsigned t,Numeric index){const auto& table=*g.tables.at(t);U size=table.entries.size();if(index.lo<1||index.hi>size)throw std::invalid_argument("cannot prove one-based list index in range");auto zero=arithmetic(Op::Sub,index,constant(1));Id idx=resize(zero.id,table.lifted.layout.bits);std::vector<Id> args;unsigned pos=table.lifted.layout.bits;for(unsigned w:table.lifted.layout.widths){pos-=w;args.push_back(g.slice(idx,pos,w));}Id id=g.lookup(t,std::move(args));auto [lo,hi]=std::minmax_element(table.entries.begin(),table.entries.end());return {id,*lo,*hi};}
};
inline Parsed parse_numeric(std::istream& in,const std::filesystem::path& base={}){
    NumericGraph n;std::map<std::string,Numeric> v;std::map<std::string,unsigned> tables;std::string line;unsigned lineno=0;std::optional<Numeric> ret;
    auto number=[](const std::string& s)->U{if(s.empty()||s[0]=='-')throw std::invalid_argument("unsigned number");size_t end=0;U x=std::stoull(s,&end);if(end!=s.size())throw std::invalid_argument("invalid number");return x;};
    while(std::getline(in,line)){++lineno;try{line=line.substr(0,line.find('#'));std::istringstream stream(line);std::vector<std::string> t;for(std::string s;stream>>s;)t.push_back(s);if(t.empty())continue;if(ret)throw std::invalid_argument("content after return");auto arity=[&](unsigned k){if(t.size()!=k)throw std::invalid_argument("arity");};auto get=[&](unsigned i){return v.at(t.at(i));};auto put=[&](Numeric x){if(!v.emplace(t[1],x).second)throw std::invalid_argument("duplicate SSA name");};
        if(t[0]=="input"){arity(3);U w=number(t[2]);if(w>53)throw std::invalid_argument("numeric input width");put(n.input(unsigned(w)));}
        else if(t[0]=="const"){arity(3);put(n.constant(number(t[2])));}
        else if(t[0]=="add"||t[0]=="sub"||t[0]=="mul"){arity(4);put(n.arithmetic(t[0]=="add"?Op::Add:t[0]=="sub"?Op::Sub:Op::Mul,get(2),get(3)));}
        else if(t[0]=="floor_div"||t[0]=="mod"){arity(4);put(n.division(get(2),number(t[3]),t[0]=="mod"));}
        else if(t[0]=="table"){arity(4);U w=number(t[2]);if(!w||w>16)throw std::invalid_argument("table input bits 1..16");lut::Layout layout({unsigned(w)});std::ifstream f(base/t[3]);if(!f)throw std::invalid_argument("table file not found");std::vector<U> tdata;for(std::string s;f>>s;){if(tdata.size()>=layout.size())throw std::invalid_argument("table too large");tdata.push_back(number(s));}if(!tables.emplace(t[1],n.g.table(std::move(layout),std::move(tdata))).second)throw std::invalid_argument("duplicate table");}
        else if(t[0]=="item"){arity(4);put(n.item(tables.at(t[2]),get(3)));}
        else if(t[0]=="return"){arity(2);ret=get(1);}
        else throw std::invalid_argument("unknown numeric opcode");
    }catch(const std::exception& e){throw std::runtime_error("line "+std::to_string(lineno)+": "+e.what());}}
    if(!ret)throw std::invalid_argument("missing return");
    return {std::move(n.g),ret->id};
}
}
