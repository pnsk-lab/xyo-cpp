#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <stdexcept>
#include <vector>
namespace saikyo::sat {
// Literals are signed, one-based variable IDs. No external solver.
struct Solver {
    enum Result { SAT, UNSAT, UNKNOWN };
    std::vector<std::vector<int>> clauses;
    std::vector<int> value{0}, level{0}, reason{-1}, trail, limits;
    std::vector<double> activity{0};
    std::uint64_t work=0, budget=20000000, conflicts=0, decisions=0, learned=0;
    size_t original_count=0;
    std::vector<std::vector<int>> watches;
    std::vector<std::array<unsigned,2>> watched;
    size_t qhead=0; bool active=false;
    uint64_t restarts=0; bool use_watches=true;
    static size_t slot(int l){return 2*size_t(std::abs(l))+(l<0);}
    void attach(int i){auto& c=clauses[i]; watched.push_back({0,0});if(c.size()<2)return;
        unsigned a=0,b=1;
        auto rank=[&](unsigned j){int l=c[j];return lit(l)>=0?int(value.size())+1:level[std::abs(l)];};
        for(unsigned j=1;j<c.size();++j)if(rank(j)>rank(a))a=j;
        b=a==0?1:0;for(unsigned j=0;j<c.size();++j)if(j!=a&&rank(j)>rank(b))b=j;
        watched[i]={a,b};watches[slot(c[a])].push_back(i);watches[slot(c[b])].push_back(i);
    }
    int init_watches(){watches.assign(2*value.size()+2,{});watched.clear();qhead=0;active=true;
        for(int i=0;i<int(clauses.size());++i){attach(i);if(clauses[i].empty())return i;if(clauses[i].size()==1&&!assign(clauses[i][0],i))return i;}return -1;}
    int propagate_watched(){while(qhead<trail.size()){
        int f=-trail[qhead++];auto& ws=watches[slot(f)];size_t j=0;
        while(j<ws.size()){if(++work>budget)return -2;int i=ws[j];auto& c=clauses[i];auto& w=watched[i];unsigned k=c[w[0]]==f?0:1;unsigned other=w[1-k];int ol=c[other];
            if(lit(ol)>0){++j;continue;}unsigned r=0;for(;r<c.size();++r){if(++work>budget)return -2;if(r!=other&&r!=w[k]&&lit(c[r])>=0)break;}
            if(r<c.size()){w[k]=r;ws[j]=ws.back();ws.pop_back();watches[slot(c[r])].push_back(i);continue;}
            ++j;if(lit(ol)<0)return i;if(!assign(ol,i))return i;
        }}return -1;}

    int var(){value.push_back(0);level.push_back(0);reason.push_back(-1);activity.push_back(0);return int(value.size()-1);}
    int lit(int l)const{return l>0?value[l]:-value[-l];}
    int add(std::vector<int> c){std::sort(c.begin(),c.end());c.erase(std::unique(c.begin(),c.end()),c.end());for(int l:c)if(std::binary_search(c.begin(),c.end(),-l))return -1;for(int l:c)activity[std::abs(l)]+=0.01;clauses.push_back(std::move(c));if(active)attach(int(clauses.size()-1));return int(clauses.size()-1);}
    bool assign(int l,int r){int v=std::abs(l);if(value[v])return lit(l)>0;value[v]=l>0?1:-1;level[v]=int(limits.size());reason[v]=r;trail.push_back(l);return true;}
    void backtrack(int lev){while(int(limits.size())>lev){auto t=limits.back();limits.pop_back();while(int(trail.size())>t){int v=std::abs(trail.back());trail.pop_back();value[v]=0;reason[v]=-1;level[v]=0;}}qhead=std::min(qhead,trail.size());}
    // Simple scanning propagation, deliberately small auditable implementation.
    int propagate_scan(){bool change=true;while(change){change=false;for(int i=0;i<int(clauses.size());++i){if(++work>budget)return -2;int un=0,last=0;bool ok=false;for(int l:clauses[i]){if(lit(l)>0){ok=true;break;}if(!lit(l)){++un;last=l;}}if(ok)continue;if(!un)return i;if(un==1){if(!assign(last,i))return i;change=true;}}}return -1;}
    Result solve(){original_count=clauses.size();int initial=use_watches?init_watches():-1;if(initial>=0)return UNSAT;for(;;){int conflict=use_watches?propagate_watched():propagate_scan();if(conflict==-2)return UNKNOWN;if(conflict>=0){++conflicts;if(limits.empty())return UNSAT;std::vector<char> seen(value.size());std::vector<int> c{0};int pending=0,pivot=0,idx=int(trail.size())-1;int ci=conflict;
            // First UIP conflict analysis; all reasons are clauses of this instance.
            do{if(ci<0)throw std::logic_error("invalid implication graph");for(int l:clauses[ci]){int v=std::abs(l);if(v==std::abs(pivot)||seen[v]||!level[v])continue;seen[v]=1;activity[v]+=1;if(level[v]==int(limits.size()))++pending;else c.push_back(l);}while(idx>=0&&!seen[std::abs(trail[idx])])--idx;if(idx<0)throw std::logic_error("missing UIP");pivot=trail[idx--];seen[std::abs(pivot)]=0;--pending;ci=reason[std::abs(pivot)];}while(pending>0);
            c[0]=-pivot;int lev=0;for(size_t i=1;i<c.size();++i)lev=std::max(lev,level[std::abs(c[i])]);int r=add(c);if(r<0)throw std::logic_error("tautological learned clause");++learned;backtrack(lev);if(!assign(c[0],r))throw std::logic_error("invalid asserting clause");
        }else{if(use_watches&&conflicts>=128*(restarts+1)*(restarts+1)&&!limits.empty()){backtrack(0);++restarts;continue;}int best=0;for(int v=1;v<int(value.size());++v)if(!value[v]&&(!best||activity[v]>activity[best]))best=v;if(!best)return SAT;limits.push_back(int(trail.size()));++decisions;assign(-best,-1);}}}
    // Independently replay learned clauses by reverse unit propagation (RUP).
    // The final empty clause must also follow by unit propagation. Budget exhaustion
    // is not a successful verification. This checks CNF reasoning, not its encoding.
    // Independent incremental RUP replay. Watch lists survive each test, but
    // assignments do not. No use of CDCL's trail, activities or reasons.
    bool verify_unsat_fast(uint64_t limit=500000000) const {
        std::vector<std::vector<int>> ws(2*value.size()+2);
        std::vector<std::array<unsigned,2>> wp(clauses.size());
        std::vector<int> units, val(value.size()), queue;
        bool empty=false;uint64_t steps=0;
        auto install=[&](size_t i){auto& c=clauses[i];if(c.empty())empty=true;else if(c.size()==1)units.push_back(c[0]);else{wp[i]={0,1};ws[slot(c[0])].push_back(int(i));ws[slot(c[1])].push_back(int(i));}};
        auto get=[&](int l){return l>0?val[l]:-val[-l];};
        auto put=[&](int l){if(get(l))return get(l)>0;val[std::abs(l)]=l>0?1:-1;queue.push_back(l);return true;};
        auto rup=[&](const std::vector<int>& target){
            for(int l:queue)val[std::abs(l)]=0;
            queue.clear();if(empty)return true;
            for(int l:units)if(!put(l))return true;
            for(int l:target)if(!put(-l))return true;
            for(size_t q=0;q<queue.size();++q){int f=-queue[q];auto& w=ws[slot(f)];size_t j=0;
                while(j<w.size()){if(++steps>limit)return false;int i=w[j];auto& c=clauses[i];auto& p=wp[i];unsigned k=c[p[0]]==f?0:1,other=p[1-k];int ol=c[other];
                    if(get(ol)>0){++j;continue;}unsigned r=0;for(;r<c.size();++r){if(++steps>limit)return false;if(r!=other&&r!=p[k]&&get(c[r])>=0)break;}
                    if(r<c.size()){p[k]=r;w[j]=w.back();w.pop_back();ws[slot(c[r])].push_back(i);continue;}
                    ++j;if(!put(ol))return true;
                }}return false;
        };
        for(size_t i=0;i<original_count;++i)install(i);
        for(size_t i=original_count;i<clauses.size();++i){if(!rup(clauses[i]))return false;install(i);}
        return rup({});
    }
    bool verify_unsat(std::uint64_t limit=50000000) const {
        std::uint64_t steps=0;
        auto rup=[&](size_t end,const std::vector<int>& target){
            std::vector<int> assignment(value.size());
            auto put=[&](int l){int& v=assignment[std::abs(l)];int desired=l>0?1:-1;if(v&&v!=desired)return false;v=desired;return true;};
            for(int l:target)if(!put(-l))return true;
            bool changed=true;
            while(changed){changed=false;for(size_t i=0;i<end;++i){if(++steps>limit)return false;int free=0,last=0;bool satisfied=false;
                for(int l:clauses[i]){int v=l>0?assignment[l]:-assignment[-l];if(v>0){satisfied=true;break;}if(!v){++free;last=l;}}
                if(satisfied)continue;
                if(!free)return true;
                if(free==1){if(!put(last))return true;changed=true;}
            }}return false;
        };
        for(size_t i=original_count;i<clauses.size();++i)if(!rup(i,clauses[i]))return false;
        return rup(clauses.size(),{});
    }

};
struct Circuit {
    using Bits=std::vector<int>;
    Solver s;int T;unsigned width;
    explicit Circuit(unsigned w):T(s.var()),width(w){s.add({T});}
    int And(int a,int b){if(a==-T||b==-T||a==-b)return -T;if(a==T||a==b)return b;if(b==T)return a;int o=s.var();s.add({-o,a});s.add({-o,b});s.add({o,-a,-b});return o;}
    int Or(int a,int b){return -And(-a,-b);}
    int Xor(int a,int b){if(a==b)return -T;if(a==-b)return T;if(a==T)return -b;if(b==T)return -a;if(a==-T)return b;if(b==-T)return a;int o=s.var();s.add({-a,-b,-o});s.add({a,b,-o});s.add({a,-b,o});s.add({-a,b,o});return o;}
    Bits constant(uint64_t v)const{Bits r(width,-T);for(unsigned i=0;i<width;++i)if(v>>i&1)r[i]=T;return r;}
    Bits input(unsigned n){Bits r(width,-T);for(unsigned i=0;i<n;++i)r[i]=s.var();return r;}
    Bits add(const Bits& a,const Bits& b,int carry){Bits r(width);for(unsigned i=0;i<width;++i){int x=Xor(a[i],b[i]);r[i]=Xor(x,carry);carry=Or(And(a[i],b[i]),And(x,carry));}return r;}
    Bits add(const Bits& a,const Bits& b){return add(a,b,-T);}
    Bits sub(const Bits& a,Bits b){for(auto& l:b)l=-l;return add(a,b,T);}
    Bits mul(const Bits& a,const Bits& b){Bits r=constant(0);for(unsigned i=0;i<width;++i){if(b[i]==-T)continue;Bits p(width,-T);for(unsigned j=i;j<width;++j)p[j]=And(a[j-i],b[i]);r=add(r,p);}return r;}
    int le(const Bits& a,const Bits& b){int r=T;for(unsigned i=0;i<width;++i)r=Or(And(-a[i],b[i]),And(-Xor(a[i],b[i]),r));return r;}
    int diff(const Bits& a,const Bits& b){int r=-T;for(unsigned i=0;i<width;++i)r=Or(r,Xor(a[i],b[i]));return r;}
    Bits round(Bits a,unsigned k){if(!k)return a;int sticky=-T;for(unsigned i=0;i+1<k;++i)sticky=Or(sticky,a[i]);int up=And(a[k-1],Or(sticky,a[k]));for(unsigned i=0;i<k;++i)a[i]=-T;auto b=constant(0);b[k]=up;return add(a,b);}
    uint64_t read(const Bits& a)const{uint64_t r=0;for(unsigned i=0;i<width;++i)if(s.lit(a[i])>0)r|=uint64_t{1}<<i;return r;}
};
}
