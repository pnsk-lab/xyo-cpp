#pragma once
#include "word.hpp"
#include <set>
namespace saikyo::word {
// Each symbolic bit is c XOR sum_i a_i*x_i, represented as a 257-bit vector.
// AND is accepted only where the result follows from the affine forms exactly.
struct AffineLogic {
    using Form=std::array<U,5>;
    std::vector<Form> forms{{},{1,0,0,0,0}};
    std::map<Form,int> ids{{forms[0],0},{forms[1],1}};
    int zero()const{return 0;}int one()const{return 1;}
    int intern(const Form& a){if(auto i=ids.find(a);i!=ids.end())return i->second;if(forms.size()>=200000)throw Limit();int id=forms.size();forms.push_back(a);ids.emplace(a,id);return id;}
    int input(unsigned i){if(i>=256)throw Limit();Form a{};++i;a[i/64]=U{1}<<(i%64);return intern(a);}
    int Xor(int a,int b){Form f{};for(unsigned i=0;i<5;++i)f[i]=forms[a][i]^forms[b][i];return intern(f);}
    int Not(int a){return Xor(a,1);}
    int And(int a,int b){if(a==0||b==0)return 0;if(a==1||a==b)return b;if(b==1)return a;if(Xor(a,b)==1)return 0;throw Limit();}
    int Or(int a,int b){return Not(And(Not(a),Not(b)));}
};
struct AffineMap { unsigned width=0;U constant=0;std::vector<std::vector<U>> columns;size_t forms=0; };
inline std::optional<AffineMap> affine_map(const Graph& g,Id root){try{AffineLogic l;Blast b(l,g);auto bits=b.get(root);AffineMap result;result.width=bits.size();for(Id a:g.inputs)result.columns.emplace_back(g.width(a),0);for(unsigned j=0;j<bits.size();++j){auto f=l.forms[bits[j]];if(f[0]&1)result.constant|=U{1}<<j;for(unsigned i=0;i<b.order.size();++i)if(f[(i+1)/64]>>((i+1)%64)&1){auto [a,k]=b.order[i];result.columns[a][k]|=U{1}<<j;}}result.forms=l.forms.size();return result;}catch(const Limit&){return {};}}
// Build a word-level implementation by grouping matrix entries with equal j-k.
// The independent affine pass below checks all coefficients of the generated DAG.
inline Id lower_affine(Graph& g,const AffineMap& f){Id r=g.constant(f.width,f.constant);for(unsigned a=0;a<f.columns.size();++a){std::map<int,U> masks;for(unsigned k=0;k<f.columns[a].size();++k){U v=f.columns[a][k];while(v){unsigned j=std::countr_zero(v);v&=v-1;masks[int(j)-int(k)]|=U{1}<<k;}}
        Id x=g.inputs[a];if(g.width(x)<64)x=g.concat(g.constant(64-g.width(x),0),x);for(auto [delta,m]:masks){Id term=g.binary(Op::And,x,g.constant(64,m));if(delta>0)term=g.unary(Op::Shl,term,unsigned(delta));if(delta<0)term=g.unary(Op::Shr,term,unsigned(-delta));if(f.width<64)term=g.slice(term,0,f.width);r=g.binary(Op::Xor,r,term);}}
    return r;
}
struct AffineRecovery {Id candidate;AffineMap map;size_t operations;};
inline std::optional<AffineRecovery> recover_affine(Graph& g,Id root){auto f=affine_map(g,root);if(!f)return {};Id before=g.nodes.size();Id candidate=lower_affine(g,*f);auto verified=affine_map(g,candidate);if(!verified||verified->constant!=f->constant||verified->columns!=f->columns||verified->width!=f->width)throw std::logic_error("affine verification failed");return AffineRecovery{candidate,std::move(*f),g.nodes.size()-before};}
// General LLVM IR writer for an already proved LUT-free graph. Only emits reachable nodes.
inline std::string llvm_graph(const Graph& g,Id root){std::ostringstream s;auto type=[](unsigned n){return "i"+std::to_string(n);};std::vector<std::string> refs(g.nodes.size());unsigned serial=0;std::set<std::string> declarations;
    s<<"define "<<type(g.width(root))<<" @lifted_word(";for(unsigned i=0;i<g.inputs.size();++i){if(i)s<<", ";s<<type(g.width(g.inputs[i]))<<" %a"<<i;refs[g.inputs[i]]="%a"+std::to_string(i);}s<<") {\nentry:\n";
    auto emit=[&](const std::string& op){std::string r="%v"+std::to_string(serial++);s<<"  "<<r<<" = "<<op<<'\n';return r;};
    auto visit=[&](auto&& self,Id id)->std::string{if(!refs[id].empty())return refs[id];auto n=g.nodes[id];auto t=type(n.w);std::string a,b,at,bt;if(!n.args.empty()){a=self(self,n.args[0]);at=type(g.width(n.args[0]));}if(n.args.size()>1){b=self(self,n.args[1]);bt=type(g.width(n.args[1]));}std::string r;
        switch(n.op){case Op::Input:throw std::logic_error("unbound input");case Op::Lookup:throw std::invalid_argument("LLVM candidate contains table");case Op::Constant:r=std::to_string(n.imm);break;
        case Op::Slice:if(n.imm)a=emit("lshr "+at+" "+a+", "+std::to_string(n.imm));r=at==t?a:emit("trunc "+at+" "+a+" to "+t);break;
        case Op::Concat:a=emit("zext "+at+" "+a+" to "+t);b=emit("zext "+bt+" "+b+" to "+t);a=emit("shl "+t+" "+a+", "+std::to_string(g.width(n.args[1])));r=emit("or "+t+" "+a+", "+b);break;
        case Op::And:case Op::Or:case Op::Xor:case Op::Add:case Op::Sub:case Op::Mul:r=emit(std::string(name(n.op))+" "+t+" "+a+", "+b);break;
        case Op::Not:r=emit("xor "+t+" "+a+", -1");break;case Op::Shl:case Op::Shr:r=emit(std::string(n.op==Op::Shl?"shl":"lshr")+" "+t+" "+a+", "+std::to_string(n.imm));break;
        case Op::Rotl:case Op::Reverse:case Op::Popcount:case Op::SwapBytes:{std::string intrinsic=n.op==Op::Rotl?"fshl":name(n.op);if(n.op==Op::SwapBytes&&n.w%16)throw std::invalid_argument("LLVM bswap requires even byte count");std::string fn="@llvm."+intrinsic+"."+t,decl=t+" "+fn+"("+t,args=t+" "+a;if(n.op==Op::Rotl){decl+=", "+t+", "+t;args+=", "+t+" "+a+", "+t+" "+std::to_string(n.imm);}declarations.insert("declare "+decl+")\n");r=emit("call "+t+" "+fn+"("+args+")");break;}}
        return refs[id]=r;};
    auto r=visit(visit,root);s<<"  ret "<<type(g.width(root))<<' '<<r<<"\n}\n";std::string pre;for(auto& d:declarations)pre+=d;return pre+s.str();
}
}
