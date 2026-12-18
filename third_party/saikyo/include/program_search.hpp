#pragma once
#include "saturation.hpp"
#include "piecewise.hpp"
#include "scratch_numeric.hpp"
#include "affine.hpp"
#include <variant>

namespace saikyo::program_search {
// Integer-grid program planning. A region is either proved, split into two
// exhaustive children, or UNKNOWN (host retains original code).
struct Limits {
    unsigned regions=32;
    flow::Limits lowering{1024,8192,8192,64};
    saturation::Limits search;
    piecewise::Limits phases;
    U polynomial_budget=4096;
};
struct Expression {
    Arena arena;
    Id original=0, replacement=0;
    unsigned before=0, after=0;
    flow::Stats lowering;
    saturation::Statistics search;
};
using Payload=std::variant<std::monostate,Expression,invariants::Certificate,piecewise::Certificate>;
struct Region {Domain domain; Payload payload; std::optional<flow::Split> split; size_t left=0,right=0;};
struct Plan {std::vector<Region> regions; unsigned safe=0,unknown=0,attempts=0; bool complete()const{return !regions.empty()&&!unknown;}};
inline analysis::Inputs facts(const Domain& d){analysis::Inputs out;for(unsigned j=0;j<vars;++j){if(d[j].q!=0)throw std::invalid_argument("integer grid required");out[j]=analysis::box(d[j].lo,d[j].hi);}return out;}
inline bool same_domain(const Domain& a,const Domain& b){for(unsigned j=0;j<vars;++j)if(a[j].lo!=b[j].lo||a[j].hi!=b[j].hi||a[j].q!=b[j].q)return false;return true;}
inline std::pair<Domain,Domain> divide(const Domain& d,flow::Split s){if(s.var>=vars||s.mid<d[s.var].lo||s.mid>=d[s.var].hi)throw std::invalid_argument("invalid partition");auto l=d,r=d;l[s.var].hi=s.mid;r[s.var].lo=s.mid+1;return {l,r};}
inline Plan optimize(const flow::Program& p,const Domain& d,const Limits& lim={}){
    flow::validate_exact(d);facts(d);if(!lim.regions||lim.regions>4096)throw std::invalid_argument("region budget");Plan out;
    auto visit=[&](auto&& self,const Domain& box)->size_t{
        const size_t i=out.regions.size();out.regions.push_back({box,{}, {},0,0});
        if(out.attempts>=lim.regions){++out.unknown;return i;}++out.attempts;
        std::optional<flow::Split> split;
        try{Arena a;flow::Stats stats;Id root=flow::Lower(a,box,lim.lowering,stats).run(p);
            auto req=*flow::reduced_request(box,root,root);Expression e; e.original=e.replacement=root;e.before=e.after=a.cost(root);e.lowering=stats;
            if(a.nodes.size()<=lim.search.nodes){saturation::Session s(a,req,lim.search);try{auto r=s.run();e.replacement=r.replacement;e.after=r.after;e.search=r.stats;a=s.arena();}catch(const std::length_error&){} }
            e.arena=std::move(a);out.regions[i].payload=std::move(e);++out.safe;return i;
        }catch(const flow::Stop& e){split=e.split;}
        auto in=facts(box);auto c=invariants::certify(p,in,{},lim.polynomial_budget);
        if(c.proved){out.regions[i].payload=std::move(c);++out.safe;return i;}
        auto pc=piecewise::certify(p,in,lim.phases);
        if(pc.proved){out.regions[i].payload=std::move(pc);++out.safe;return i;}
        if(!split&&pc.split_hint)split=flow::widest(box,pc.split_hint);
        if(!split||out.attempts>=lim.regions){++out.unknown;return i;}
        auto [l,r]=divide(box,*split);size_t a=self(self,l),b=self(self,r);out.regions[i].split=split;out.regions[i].left=a;out.regions[i].right=b;return i;
    };visit(visit,d);return out;
}
// Rebuild the source lowering and independently replay the final expression
// equality; do not trust a cached e-class or a user-supplied original ID.
inline bool verify(const flow::Program& p,const Domain& d,const Plan& plan,const Limits& lim={}){
    try{flow::validate_exact(d);facts(d);if(plan.regions.empty()||plan.regions.size()>2ULL*lim.regions+1)return false;
        unsigned safe=0,unknown=0;std::set<size_t> seen;
        auto visit=[&](auto&& self,size_t i,const Domain& box)->bool{
            if(i>=plan.regions.size()||!seen.insert(i).second)return false;
            const auto& r=plan.regions[i];if(!same_domain(r.domain,box))return false;
            if(r.split){if(r.payload.index()!=0)return false;auto [l,h]=divide(box,*r.split);return self(self,r.left,l)&&self(self,r.right,h);}
            if(auto e=std::get_if<Expression>(&r.payload)){
                Arena a;flow::Stats st;auto original=flow::Lower(a,box,lim.lowering,st).run(p);
                // Recreate only the replacement, rejecting malformed DAGs.
                std::map<Id,Id> memo;auto import=[&](auto&& rec,Id j)->Id{if(auto k=memo.find(j);k!=memo.end())return k->second;auto n=e->arena.nodes.at(j);Id k;if(n.op==Op::var)k=a.v(n.a);else if(n.op==Op::constant)k=a.c(n.c);else{if(n.a>=j||n.b>=j||(n.op!=Op::add&&n.op!=Op::sub&&n.op!=Op::mul))throw std::invalid_argument("invalid replacement");k=a.make(n.op,rec(rec,n.a),rec(rec,n.b));}memo[j]=k;return k;};
                if(e->arena.nodes.size()>8192)return false;
                auto replacement=import(import,e->replacement);auto req=*flow::reduced_request(box,original,replacement);req.sat_budget=lim.search.sat_budget;
                if(!saturation::replay(a,req))return false;
            }else if(auto c=std::get_if<invariants::Certificate>(&r.payload)){if(!invariants::verify(p,facts(box),{},*c,lim.polynomial_budget))return false;}
            else if(auto c=std::get_if<piecewise::Certificate>(&r.payload)){if(!piecewise::verify(p,facts(box),*c,lim.phases))return false;}
            else{++unknown;return true;}++safe;return true;
        };return visit(visit,0,d)&&seen.size()==plan.regions.size()&&safe==plan.safe&&unknown==plan.unknown;
    }catch(const std::exception&){return false;}catch(const flow::Stop&){return false;}
}
// Reference consumer only. The host should lower the payload to its own IR.
inline std::optional<U> evaluate(const Plan& p,const Input& in){
    if(p.regions.empty()||std::fegetround()!=FE_TONEAREST)return {};
    std::array<I,vars> ints{};std::array<double,vars> native{};
    for(unsigned j=0;j<vars;++j){auto x=analysis::integer(in[j],true);if(!x)return {};ints[j]=*x;native[j]=std::bit_cast<double>(in[j]);}
    size_t i=0;for(size_t steps=0;steps<p.regions.size();++steps){auto& r=p.regions.at(i);for(unsigned j=0;j<vars;++j)if(ints[j]<r.domain[j].lo||ints[j]>r.domain[j].hi)return {};
        if(r.split){i=ints[r.split->var]<=r.split->mid?r.left:r.right;continue;}
        if(auto e=std::get_if<Expression>(&r.payload))return e->arena.eval(e->replacement,in);
        std::optional<double> v;if(auto c=std::get_if<invariants::Certificate>(&r.payload))v=invariants::evaluate(*c,native);else if(auto c=std::get_if<piecewise::Certificate>(&r.payload))v=piecewise::evaluate(*c,native);if(v)return std::bit_cast<U>(*v);return {};
    }return {};
}

// Structured exact-numeric word frontend: immutable LUTs, boolean conditions
// (0/1), fixed bounded loops. Both branch paths must be numerically safe.
// Values remain nonnegative binary64 integers, including +0 only.
class NumericProgram {
    word::NumericGraph graph_;
    unsigned iterations_=0;
public:
    using Value=word::Numeric;
    using State=std::vector<Value>;
    Value input(unsigned w){return graph_.input(w);}
    Value constant(U x){return graph_.constant(x);}
    Value add(Value a,Value b){return graph_.arithmetic(word::Op::Add,a,b);}
    Value sub(Value a,Value b){return graph_.arithmetic(word::Op::Sub,a,b);}
    Value mul(Value a,Value b){return graph_.arithmetic(word::Op::Mul,a,b);}
    Value mod(Value a,U d){return graph_.division(a,d,true);}
    Value floor_div(Value a,U d){return graph_.division(a,d,false);}
    unsigned table(unsigned w,std::vector<U> data){if(std::any_of(data.begin(),data.end(),[](U x){return x>word::NumericGraph::max;}))throw std::invalid_argument("numeric table precision");return graph_.g.table(lut::Layout({w}),std::move(data));}
    Value item(unsigned t,Value index){return graph_.item(t,index);}
    Value select(Value c,Value a,Value b){if(c.hi>1)throw std::invalid_argument("non-boolean condition");if(c.lo==c.hi)return c.lo?a:b;if(a.id==b.id)return a;
        using O=word::Op;auto& g=graph_.g;unsigned w=word::NumericGraph::bits(std::max(a.hi,b.hi));auto cc=graph_.resize(c.id,w);auto mask=g.binary(O::Sub,g.constant(w,0),cc);auto x=g.binary(O::And,graph_.resize(a.id,w),mask);auto y=g.binary(O::And,graph_.resize(b.id,w),g.unary(O::Not,mask));return {g.binary(O::Or,x,y),std::min(a.lo,b.lo),std::max(a.hi,b.hi)};
    }
    template<class True,class False> State branch(Value c,const State& s,True yes,False no){auto a=yes(s),b=no(s);if(a.size()!=s.size()||b.size()!=s.size())throw std::invalid_argument("branch state arity");State r;for(size_t i=0;i<s.size();++i)r.push_back(select(c,a[i],b[i]));return r;}
    template<class Body> State loop(unsigned n,State s,Body body){if(n>256-iterations_)throw std::length_error("fixed-loop budget");iterations_+=n;auto size=s.size();for(unsigned i=0;i<n;++i){s=body(i,s);if(s.size()!=size)throw std::invalid_argument("loop state arity");}return s;}
    const word::Graph& graph()const{return graph_.g;}
    unsigned iterations()const{return iterations_;}
};
struct WordResult {word::Graph graph;word::Id original=0,replacement=0;size_t before=0,after=0;std::string method="unchanged";};
inline size_t word_cost(const word::Graph& g,word::Id root){std::set<word::Id> seen;auto visit=[&](auto&& self,word::Id i)->size_t{if(!seen.insert(i).second)return 0;auto& n=g.nodes.at(i);size_t c=n.op==word::Op::Input||n.op==word::Op::Constant?0:n.op==word::Op::Lookup?8:1;for(auto j:n.args)c+=self(self,j);return c;};return visit(visit,root);}
inline bool affine_equal(const word::Graph& g,word::Id p,word::Id q){auto a=word::affine_map(g,p),b=word::affine_map(g,q);return a&&b&&a->width==b->width&&a->constant==b->constant&&a->columns==b->columns;}
// Replay against the source graph, not the result's claimed original. Import
// only LUT-free operations from the proposed replacement into a trusted graph.
inline bool verify_word(const NumericProgram& source,NumericProgram::Value root,const WordResult& r,size_t bdd=200000,U sat=0){
    try{using O=word::Op;auto g=source.graph();if(r.original!=root.id||r.graph.nodes.size()>100000||r.graph.inputs.size()!=g.inputs.size())return false;
        std::map<word::Id,word::Id> memo;
        auto import=[&](auto&& self,word::Id id)->word::Id{
            if(auto it=memo.find(id);it!=memo.end())return it->second;
            auto n=r.graph.nodes.at(id);word::Id k;
            auto arg=[&](size_t i){auto j=n.args.at(i);if(j>=id)throw std::invalid_argument("word DAG order");return self(self,j);};
            switch(n.op){
                case O::Input:if(!n.args.empty())throw std::invalid_argument("input arity");k=g.inputs.at(n.imm);break;
                case O::Constant:if(!n.args.empty())throw std::invalid_argument("constant arity");k=g.constant(n.w,n.imm);break;
                case O::Slice:if(n.args.size()!=1||n.imm>=64)throw std::invalid_argument("slice");k=g.slice(arg(0),unsigned(n.imm),n.w);break;
                case O::Concat:if(n.args.size()!=2)throw std::invalid_argument("concat");k=g.concat(arg(0),arg(1));break;
                case O::And:case O::Or:case O::Xor:case O::Add:case O::Sub:case O::Mul:if(n.args.size()!=2)throw std::invalid_argument("binary arity");k=g.binary(n.op,arg(0),arg(1));break;
                case O::Not:case O::Shl:case O::Shr:case O::Rotl:case O::Reverse:case O::SwapBytes:case O::Popcount:if(n.args.size()!=1||n.imm>=64)throw std::invalid_argument("unary arity");k=g.unary(n.op,arg(0),unsigned(n.imm));break;
                case O::Lookup:throw std::invalid_argument("replacement must be LUT-free");
                default:throw std::invalid_argument("unknown word op");
            }
            if(g.width(k)!=n.w)throw std::invalid_argument("word width");
            memo[id]=k;return k;
        };
        auto q=import(import,r.replacement);return affine_equal(g,root.id,q)||word::prove(g,root.id,q,bdd,sat).status==word::Status::Proved;
    }catch(const std::exception&){return false;}
}
inline bool numeric_guard(const NumericProgram& p,const std::vector<double>& values){
    const auto& g=p.graph();if(values.size()!=g.inputs.size())return false;
    for(size_t i=0;i<values.size();++i){auto x=values[i];if(!std::isfinite(x)||std::signbit(x)||std::trunc(x)!=x||x>double(word::mask(g.width(g.inputs[i]))))return false;}return true;
}
inline WordResult optimize_word(const NumericProgram& p,NumericProgram::Value v,size_t bdd=200000,U sat=0){WordResult r;r.graph=p.graph();r.original=r.replacement=v.id;r.before=r.after=word_cost(r.graph,v.id);
    auto pick=[&](word::Id id,std::string m){auto c=word_cost(r.graph,id);if(c<r.after){r.after=c;r.replacement=id;r.method=std::move(m);}};
    auto recovered=word::recover(r.graph,v.id,bdd,sat);if(recovered.candidate)pick(*recovered.candidate,recovered.proof.method);
    if(r.after>1){try{if(auto a=word::recover_affine(r.graph,v.id))pick(a->candidate,"GF(2) affine");}catch(const std::length_error&){} }
    return r;
}
} // namespace saikyo::program_search
