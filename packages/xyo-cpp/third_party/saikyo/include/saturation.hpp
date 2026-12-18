#pragma once
#include "analysis.hpp"

namespace saikyo::saturation {
namespace A = analysis;
// All equivalences are scoped to a single immutable input domain and path predicate.
// This is an analysis library: no native-code generation or host IR mutation.
struct Limits {
    unsigned rounds=6, nodes=640, pairs=600, alternatives=4;
    U sat_budget=0; // per unresolved pair; disabled by default
};
struct Statistics {
    unsigned rounds=0, proposed=0, merges=0, congruence_merges=0;
    unsigned analysis_batches=0, cache_hits=0, sat_attempts=0;
    unsigned polynomial_candidates=0, constant_candidates=0;
    unsigned polynomial_reductions=0, backward_updates=0, crt_updates=0;
    bool saturated=false;
};
// Slice the graph, retaining all preconditions. Replay is independent of the
// e-graph and is not affected by unrelated expressions in the host arena.
struct Slice { Arena arena; A::Request request; };
inline Slice slice(const Arena& a,A::Request r){
    Slice s;std::map<Id,Id> ids;
    auto cp=[&](auto&& self,Id i)->Id {
        if(auto it=ids.find(i);it!=ids.end())return it->second;
        auto n=a.nodes.at(i);Id j;
        if(n.op==Op::var)j=s.arena.v(n.a);
        else if(n.op==Op::constant)j=s.arena.c(n.c);
        else {auto l=self(self,n.a),h=self(self,n.b);j=s.arena.make(n.op,l,h);}
        ids.emplace(i,j);return j;
    };
    r.left=cp(cp,r.left);r.right=cp(cp,r.right);
    for(auto& c:r.assumptions)c.node=cp(cp,c.node);
    s.request=std::move(r);return s;
}
inline bool replay(const Arena& a,const A::Request& r){
    auto s=slice(a,r);return A::prove(s.arena,s.request).status==Proof::proved;
}
// An actual congruence-closure e-graph over materialized e-nodes. A new
// algebraic edge is admitted ONLY after proof in the fixed context.
class EGraph {
    std::vector<Id> parent;std::vector<unsigned> rank;
public:
    void grow(size_t n){while(parent.size()<n){parent.push_back(Id(parent.size()));rank.push_back(0);}}
    Id find(Id i){while(parent[i]!=i){parent[i]=parent[parent[i]];i=parent[i];}return i;}
    bool merge(Id a,Id b){a=find(a);b=find(b);if(a==b)return false;if(rank[a]<rank[b])std::swap(a,b);parent[b]=a;if(rank[a]==rank[b])++rank[a];return true;}
    unsigned rebuild(const Arena& a){grow(a.nodes.size());unsigned total=0;bool change;
        do {change=false;std::map<std::tuple<Op,Id,Id,int64_t>,Id> seen;
            for(Id i=0;i<a.nodes.size();++i){auto n=a.nodes[i];if(!a.leaf(i)){n.a=find(n.a);n.b=find(n.b);if((n.op==Op::add||n.op==Op::mul)&&n.a>n.b)std::swap(n.a,n.b);}
                auto [it,fresh]=seen.emplace(std::tuple{n.op,n.a,n.b,n.c},i);
                if(!fresh&&merge(i,it->second)){++total;change=true;}}
        }while(change);return total;
    }
};
// Real polynomial synthesis is only a candidate generator. The IEEE checker
// decides whether the newly grouped operations are legal in this context.
inline Id power(Arena& a,Id x,unsigned n){if(n==0)return a.c(1);if(n==1)return x;Id h=power(a,x,n/2);h=a.mul(h,h);return n%2?a.mul(h,x):h;}
inline std::optional<Id> synthesize(Arena& a,const Poly& p,unsigned depth=0){
    if(depth>32||p.size()>64)return {};
    if(p.empty())return a.c(0);
    unsigned chosen=vars,best=0;
    for(unsigned j=0;j<vars;++j){unsigned score=0;for(auto& [m,k]:p)if(m[j])++score;if(score>best){chosen=j;best=score;}}
    if(chosen==vars){I c=p.begin()->second;if(mag(c)>A::input_limit)return {};return a.c(int64_t(c));}
    std::map<unsigned,Poly,std::greater<unsigned>> coefficients;
    for(const auto& [key,k]:p){auto m=key;auto e=m[chosen];m[chosen]=0;coefficients[e][m]=k;}
    Id x=a.v(chosen),result=0;unsigned prev=0;bool first=true;
    for(auto& [e,c]:coefficients){auto v=synthesize(a,c,depth+1);if(!v)return {};if(first){result=*v;first=false;}else{if(prev>e)result=a.mul(result,power(a,x,prev-e));result=a.add(result,*v);}prev=e;}
    if(!prev)return result;
    Id factor=power(a,x,prev);auto n=a.nodes[result];return n.op==Op::constant&&n.c==1?factor:a.mul(result,factor);
}
// Detect a univariate perfect square from coefficients, not syntax.
inline std::optional<Id> square_candidate(Arena& a,const Poly& p){
    if(p.size()>3)return {};
    unsigned v=vars;std::array<I,3> c{};
    for(auto [m,k]:p){unsigned d=0;for(unsigned j=0;j<vars;++j)if(m[j]){if(v!=vars&&v!=j)return {};v=j;d+=m[j];}if(d>2)return {};c[d]=k;}
    if(v==vars||c[2]<=0)return {};
    // Exact integer square root, avoiding a floating-point proof dependency.
    I lo=1,hi=I{1}<<30;while(lo<hi){I mid=(lo+hi+1)/2;if(mid*mid<=c[2])lo=mid;else hi=mid-1;}
    if(lo*lo!=c[2]||c[1]%(2*lo))return {};
    I b=c[1]/(2*lo);if(b*b!=c[0]||mag(b)>A::input_limit)return {};
    Id t=a.v(v);if(lo!=1)t=a.mul(a.c(int64_t(lo)),t);if(b)t=a.add(t,a.c(int64_t(b)));return a.mul(t,t);
}
inline unsigned algebraic_target(const Poly& p){unsigned degree=0,mask=0;for(auto [m,k]:p){unsigned d=0;for(unsigned i=0;i<vars;++i){d+=m[i];if(m[i])mask|=1u<<i;}degree=std::max(degree,d);}return std::max(degree?unsigned(std::bit_width(degree-1)):0u,mask?unsigned(std::popcount(mask)-1):0u);}
inline void extend_polynomials(const Arena& a,std::vector<std::optional<Poly>>& ps){
    ps.reserve(a.nodes.size());
    for(size_t i=ps.size();i<a.nodes.size();++i) {auto n=a.nodes[i];if(n.op==Op::var){Monomial m{};m[n.a]=1;ps.emplace_back(Poly{{m,1}});}else if(n.op==Op::constant){Poly p;if(n.c)p[{}]=n.c;ps.emplace_back(std::move(p));}else if(ps[n.a]&&ps[n.b])ps.push_back(combine(n.op,*ps[n.a],*ps[n.b]));else ps.emplace_back();}
}
struct Result {Id original=0,replacement=0;unsigned before=0,after=0;A::Certificate certificate;Statistics stats;std::vector<Id> speculative;};
class Session {
    Arena graph_; A::Request context_;Limits lim_;EGraph eq_;Statistics stats_;
    std::map<std::pair<Id,Id>,bool> cache_;
    std::optional<Result> last_;
    std::optional<A::State> state_;
    std::vector<std::optional<Poly>> polynomials_;
    const A::State& state(){
        if(!state_||state_->facts.size()!=graph_.nodes.size()){
            state_=A::analyze(graph_,context_);++stats_.analysis_batches;
            stats_.polynomial_reductions+=state_->stats.polynomial_reductions;
            stats_.backward_updates+=state_->stats.backward;stats_.crt_updates+=state_->stats.crt;
        }
        return *state_;
    }
    std::vector<std::optional<unsigned>> costs_;
    unsigned cost(Id i){if(costs_.size()<graph_.nodes.size())costs_.resize(graph_.nodes.size());auto& c=costs_[i];if(!c)c=graph_.cost(i);return *c;}
    A::Request request(Id p,Id q)const{auto r=context_;r.left=p;r.right=q;r.sat_budget=lim_.sat_budget;return r;}
    bool prove(Id p,Id q,const A::State& state){
        if(p>q)std::swap(p,q);
        auto key=std::pair{p,q};if(auto it=cache_.find(key);it!=cache_.end()){++stats_.cache_hits;return it->second;}
        bool good=A::math_equal(state,p,q);
        if(!good&&lim_.sat_budget){++stats_.sat_attempts;good=replay(graph_,request(p,q));}
        cache_[key]=good;return good;
    }
public:
    Session(Arena graph,A::Request context,Limits limits={}):graph_(std::move(graph)),context_(std::move(context)),lim_(limits){
        A::validate_request(graph_,context_);if(lim_.nodes>8000||lim_.nodes<graph_.nodes.size()||!lim_.alternatives||lim_.alternatives>16||lim_.rounds>64)throw std::invalid_argument("saturation limits");eq_.grow(graph_.nodes.size());
    }
    const Arena& arena()const{return graph_;}
    // Expose the batch proof cache for host clients that query multiple SSA pairs.
    std::vector<bool> prove_many(const std::vector<std::pair<Id,Id>>& pairs){
        bool need=false;for(auto [p,q]:pairs){if(p>=graph_.nodes.size()||q>=graph_.nodes.size())throw std::invalid_argument("pair");if(p>q)std::swap(p,q);need|=!cache_.contains({p,q});}
        const A::State* facts=need?&state():nullptr;
        std::vector<bool> out;for(auto [p,q]:pairs){if(p>q)std::swap(p,q);if(auto it=cache_.find({p,q});it!=cache_.end()){++stats_.cache_hits;out.push_back(it->second);}else out.push_back(prove(p,q,*facts));}return out;
    }
    const Statistics& statistics()const{return stats_;}
    Result run(){
        if(last_){auto r=*last_;++r.stats.cache_hits;return r;}
        Id root=context_.left;Result out;out.original=out.replacement=root;out.before=out.after=cost(root);out.certificate={request(root,root)};
        std::set<std::pair<Id,Id>> attempted;
        std::set<Id> active;auto activate=[&](auto&& self,Id i)->void{if(!active.insert(i).second||graph_.leaf(i))return;auto n=graph_.nodes[i];self(self,n.a);self(self,n.b);};activate(activate,root);
        for(unsigned round=0;round<lim_.rounds;++round){
            ++stats_.rounds;eq_.grow(graph_.nodes.size());std::map<Id,std::vector<Id>> classes;for(Id i:active)classes[eq_.find(i)].push_back(i);
            for(auto& [c,ms]:classes){std::sort(ms.begin(),ms.end(),[&](Id a,Id b){return std::pair{cost(a),a}<std::pair{cost(b),b};});if(ms.size()>lim_.alternatives)ms.resize(lim_.alternatives);}
            const auto& before=state();extend_polynomials(graph_,polynomials_);const auto& ps=polynomials_;
            std::vector<std::pair<Id,Id>> proposals;std::vector<Id> current(active.begin(),active.end());
            // Fair order: cheap subexpressions first; root always examined first.
            std::sort(current.begin(),current.end(),[&](Id a,Id b){return std::tuple{a!=root,cost(a),a}<std::tuple{b!=root,cost(b),b};});
            auto add=[&](Id a,Id b){if(a==b||proposals.size()+stats_.proposed>=lim_.pairs||graph_.nodes.size()>lim_.nodes)return;if(a>b)std::swap(a,b);if(attempted.insert({a,b}).second)proposals.emplace_back(a,b);};
            for(Id i:current){if(graph_.nodes.size()>=lim_.nodes||proposals.size()+stats_.proposed>=lim_.pairs)break;
                if(graph_.leaf(i))continue;
                auto n=graph_.nodes[i];
                if(before.facts[i].value&&before.facts[i].value->singleton()){I v=before.facts[i].value->range.lo;if(mag(v)<=A::input_limit){add(i,graph_.c(int64_t(v)));++stats_.constant_candidates;}}
                if(ps[i]){if(auto j=synthesize(graph_,*ps[i])){add(i,*j);++stats_.polynomial_candidates;}if(auto j=square_candidate(graph_,*ps[i])){add(i,*j);++stats_.polynomial_candidates;}}
                // Match against alternative representatives of child e-classes.
                auto& l=classes[eq_.find(n.a)];auto& r=classes[eq_.find(n.b)];
                for(Id x:l){for(Id y:r){if(graph_.nodes.size()>=lim_.nodes)break;Id v=graph_.make(n.op,x,y);add(i,v);for(Id w:rewrites(graph_,v))add(v,w);
                    if(n.op==Op::add&&x==y)add(v,graph_.mul(graph_.c(2),x));
                    // A small constant may disappear by rounding. This is only
                    // a proposal, never an unconditional real-algebraic rule.
                    if(n.op==Op::add&&graph_.nodes[x].op==Op::constant)add(v,y);
                    if((n.op==Op::add||n.op==Op::sub)&&graph_.nodes[y].op==Op::constant)add(v,x);
                    if(n.op==Op::sub){auto m=graph_.nodes[x];if(m.op==Op::add){if(m.a==y)add(v,m.b);if(m.b==y)add(v,m.a);}}
                }if(graph_.nodes.size()>=lim_.nodes)break;}
            }
            if(graph_.nodes.size()>8192)throw std::length_error("arena limit");
            // A single reduced-product run handles all new pairs in this round.
            eq_.grow(graph_.nodes.size());const auto& updated=state();
            bool changed=false;
            for(auto [p,q]:proposals){++stats_.proposed;if(eq_.find(p)==eq_.find(q))continue;if(prove(p,q,updated)){changed|=eq_.merge(p,q);++stats_.merges;activate(activate,p);activate(activate,q);}else if(p==root||q==root){Id other=p==root?q:p;if(cost(other)<out.before)out.speculative.push_back(other);}}
            unsigned cg=eq_.rebuild(graph_);stats_.congruence_merges+=cg;changed|=cg!=0;
            // Revisit materialized members of active classes so context-equivalent
            // parent nodes are available in later rounds.
            std::set<Id> roots;for(Id i:active)roots.insert(eq_.find(i));for(Id i=0;i<graph_.nodes.size();++i)if(roots.contains(eq_.find(i)))activate(activate,i);
            // The algebraic degree / input count is a useful stopping target,
            // NOT a minimality proof under path assumptions or rounding.
            unsigned target=0;if(context_.assumptions.empty()&&ps[root]){
                target=algebraic_target(*ps[root]);
                // A translated square naturally takes an add plus a multiply.
                if(ps[root]->size()==3&&target==1)target=2;
            }
            bool reached=false;for(Id i=0;i<graph_.nodes.size();++i)if(eq_.find(i)==eq_.find(root)&&cost(i)<out.before&&cost(i)<=target){if(replay(graph_,request(root,i))){reached=true;break;}}
            if(reached)break;
            if(!changed&&proposals.empty()){stats_.saturated=true;break;}
            if(graph_.nodes.size()>=lim_.nodes||stats_.proposed>=lim_.pairs)break;
        }
        // DAG-aware extraction over materialized representatives (not a globally
        // optimal extractor for all possible DAG sharing). Recheck end to end.
        std::vector<Id> winners;for(Id i=0;i<graph_.nodes.size();++i)if(eq_.find(i)==eq_.find(root)&&cost(i)<out.before)winners.push_back(i);
        std::sort(winners.begin(),winners.end(),[&](Id a,Id b){return std::pair{cost(a),a}<std::pair{cost(b),b};});
        for(Id i:winners){auto r=request(root,i);if(replay(graph_,r)){out.replacement=i;out.after=cost(i);out.certificate={r};break;}}
        std::sort(out.speculative.begin(),out.speculative.end());out.speculative.erase(std::unique(out.speculative.begin(),out.speculative.end()),out.speculative.end());out.stats=stats_;last_=out;return out;
    }
};
// Construct a sufficient condition as a disjunction of disjoint subdomains.
// Unknown and rejected regions never enter the guard. The original path
// predicate is part of EVERY certificate and must be kept by the host.
struct GuardLimits {unsigned regions=96,depth=8,residue_bits=2;U sat_budget=0;};
struct Guard {Id original=0,replacement=0;std::vector<A::Certificate> safe;std::vector<A::Request> unknown;unsigned checks=0;bool complete=false;};
inline bool verify_guard(const Arena& a,const Guard& g){for(auto& c:g.safe)if(c.request.left!=g.original||c.request.right!=g.replacement||!replay(a,c.request))return false;return true;}
inline bool accepts(const Arena& a,const Guard& g,const Input& in){for(auto& c:g.safe)if(A::matches(a,c.request,in))return true;return false;}
inline Guard infer_guard(const Arena& a,A::Request r,GuardLimits lim={}){
    A::validate_request(a,r);if(lim.residue_bits>8||lim.depth>32||!lim.regions)throw std::invalid_argument("guard limits");r.sat_budget=lim.sat_budget;
    Guard out;out.original=r.left;out.replacement=r.right;auto sl=slice(a,r);auto initial=A::analyze(sl.arena,sl.request);unsigned deps=initial.facts[sl.request.left].dependencies|initial.facts[sl.request.right].dependencies;
    for(auto c:sl.request.assumptions)deps|=initial.facts[c.node].dependencies;
    auto walk=[&](auto&& self,A::Request p,unsigned depth,bool residue)->void{
        for(auto d:p.inputs)if(d.empty)return;
        if(out.checks>=lim.regions){out.unknown.push_back(std::move(p));return;}
        ++out.checks;auto local=sl.request;local.inputs=p.inputs;if(A::prove(sl.arena,local).status==Proof::proved){out.safe.push_back({p});return;}
        if(depth>=lim.depth){out.unknown.push_back(std::move(p));return;}
        unsigned v=vars;I width=0;for(unsigned j=0;j<vars;++j)if(deps&(1u<<j)){auto d=p.inputs[j];I w=d.range.hi-d.range.lo;if(w>width){width=w;v=j;}}
        if(v==vars){out.unknown.push_back(std::move(p));return;}
        auto d=p.inputs[v];
        // First try low-bit classes, then intervals. CRT preserves old constraints.
        if(residue&&lim.residue_bits&&d.congruence.modulus<=A::limit/(1u<<lim.residue_bits)){unsigned m=1u<<lim.residue_bits;std::vector<A::Request> children;for(unsigned k=0;k<m;++k){auto q=p;q.inputs[v]=A::meet(d,A::box(d.range.lo,d.range.hi,k,m));if(!q.inputs[v].empty)children.push_back(q);}if(children.size()>1){for(auto& q:children)self(self,q,depth+1,false);return;}}
        I mid=d.range.lo+width/2;auto l=p,h=p;l.inputs[v]=A::meet(d,A::box(d.range.lo,mid));h.inputs[v]=A::meet(d,A::box(mid+1,d.range.hi));self(self,l,depth+1,false);self(self,h,depth+1,false);
    };walk(walk,r,0,true);out.complete=out.unknown.empty();return out;
}
struct GuardedResult {Result search;std::optional<Guard> guard;};
inline GuardedResult optimize_guarded(Session& s,GuardLimits limits={},unsigned candidates=4){
    GuardedResult out;out.search=s.run();auto ids=out.search.speculative;
    const auto& a=s.arena();std::sort(ids.begin(),ids.end(),[&](Id p,Id q){return std::pair{a.cost(p),p}<std::pair{a.cost(q),q};});
    unsigned tried=0;for(Id i:ids){if(a.cost(i)>=out.search.after)continue;if(tried++>=candidates)break;
        auto r=out.search.certificate.request;r.right=i;auto g=infer_guard(a,r,limits);
        if(!g.safe.empty()&&verify_guard(a,g)){out.guard=std::move(g);break;}}
    return out;
}
} // namespace saikyo::saturation
