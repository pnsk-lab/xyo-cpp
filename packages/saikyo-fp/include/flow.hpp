#pragma once
#include "analysis.hpp"
#include <cctype>
#include <memory>
namespace saikyo::flow {
// A small, side-effect-free imperative language. Input variables are binary64;
// locals are SSA values, and for indices are exact, read-only integers.
struct Expr {
    enum Kind { variable, constant, add, sub, mul, power } kind;
    std::string name; int64_t value=0;
    std::shared_ptr<Expr> a,b;
};
using E=std::shared_ptr<Expr>;
struct Cond { E a,b; std::string op; };
struct Stmt {
    enum Kind { assign, branch, loop } kind;
    std::string name; E expr; Cond cond;
    int64_t lo=0; E upper;
    std::vector<Stmt> body,other;
};
struct Program { std::vector<Stmt> body; E result; };
class Parser {
    std::vector<std::string> t; size_t i=0; unsigned depth=0;
    struct Nest { unsigned& d; explicit Nest(unsigned& v):d(v){if(++d>128)throw std::invalid_argument("syntax nesting limit");} ~Nest(){--d;} };
    std::string peek()const{return i<t.size()?t[i]:"";}
    bool eat(std::string_view x){if(peek()!=x)return false;++i;return true;}
    void need(std::string_view x){if(!eat(x))throw std::invalid_argument("expected "+std::string(x)+", got "+peek());}
    static bool ident(const std::string& x){return !x.empty()&&(std::isalpha((unsigned char)x[0])||x[0]=='_');}
    std::string name(){auto s=peek();if(!ident(s)||s=="if"||s=="else"||s=="for"||s=="in"||s=="return"||s=="let")throw std::invalid_argument("expected identifier");++i;return s;}
    int64_t integer(){bool neg=eat("-");auto s=peek();int64_t n=0;auto [p,ec]=std::from_chars(s.data(),s.data()+s.size(),n);if(ec!=std::errc{}||p!=s.data()+s.size()||n<0||n>(int64_t{1}<<53))throw std::invalid_argument("invalid integer");++i;return neg?-n:n;}
    static E node(Expr::Kind k,E a={},E b={},int64_t v=0,std::string n={}){return std::make_shared<Expr>(Expr{k,std::move(n),v,std::move(a),std::move(b)});}
    E atom(){Nest guard(depth);if(eat("(")){auto a=expr();need(")");return a;}if(ident(peek()))return node(Expr::variable,{},{},0,name());return node(Expr::constant,{},{},integer());}
    E power(){auto a=atom();if(eat("^")){auto n=integer();if(n<0||n>32)throw std::invalid_argument("power 0..32");return node(Expr::power,a,{},n);}return a;}
    E term(){auto a=power();unsigned count=0;while(eat("*")){if(++count>128)throw std::invalid_argument("expression too long");a=node(Expr::mul,a,power());}return a;}
    E expr(){auto a=term();unsigned count=0;while(peek()=="+"||peek()=="-"){if(++count>128)throw std::invalid_argument("expression too long");bool plus=eat("+");if(!plus)need("-");a=node(plus?Expr::add:Expr::sub,a,term());}return a;}
    std::vector<Stmt> block(){Nest guard(depth);need("{");std::vector<Stmt> b;while(!eat("}")){if(peek().empty())throw std::invalid_argument("missing }");b.push_back(stmt());}return b;}
    Stmt stmt(){Stmt s{};if(eat("if")){s.kind=Stmt::branch;need("(");s.cond.a=expr();s.cond.op=peek();if(s.cond.op!="<"&&s.cond.op!="<="&&s.cond.op!=">"&&s.cond.op!=">="&&s.cond.op!="=="&&s.cond.op!="!=")throw std::invalid_argument("expected comparison");++i;s.cond.b=expr();need(")");s.body=block();if(eat("else"))s.other=block();}
        else if(eat("for")){s.kind=Stmt::loop;s.name=name();need("in");s.lo=integer();need("..");s.upper=expr();s.body=block();}
        else{s.kind=Stmt::assign;eat("let");s.name=name();need("=");s.expr=expr();need(";");}return s;}
public:
    explicit Parser(std::string_view src){if(src.size()>65536)throw std::invalid_argument("program size limit");for(size_t j=0;j<src.size();){unsigned char c=src[j];if(std::isspace(c)){++j;continue;}size_t k=j++;if(std::isalpha(c)||c=='_'){while(j<src.size()&&(std::isalnum((unsigned char)src[j])||src[j]=='_'))++j;}else if(std::isdigit(c)){while(j<src.size()&&std::isdigit((unsigned char)src[j]))++j;}else if(j<src.size()&&((c=='.'&&src[j]=='.')||((c=='<'||c=='>'||c=='!'||c=='=')&&src[j]=='=')))++j;t.emplace_back(src.substr(k,j-k));}}
    Program parse(){Program p;while(!eat("return")){if(peek().empty())throw std::invalid_argument("missing return");p.body.push_back(stmt());}p.result=expr();need(";");if(i!=t.size())throw std::invalid_argument("trailing program input");return p;}
};
inline Program parse(std::string_view s){return Parser(s).parse();}
inline void validate_exact(const Domain& d){validate(d);for(auto g:d)if(!representable({g.lo,g.hi,g.q,true}))throw std::invalid_argument("program inputs must form an exact finite dyadic grid");}
inline Input point(const Domain& d){Input p{};for(unsigned i=0;i<vars;++i)p[i]=ieee::from_int(d[i].lo,d[i].q);return p;}
inline bool singleton(const Domain& d){for(auto g:d)if(g.lo!=g.hi)return false;return true;}
// Numerical comparison: signed zeros are equal, NaN is unordered.
inline int cmp(U a,U b){if(ieee::is_nan(a)||ieee::is_nan(b))return 2;if((a&ieee::abs)==0&&(b&ieee::abs)==0)return 0;if(a==b)return 0;auto order=[](U x){return x&ieee::sign?~x:x^ieee::sign;};return order(a)<order(b)?-1:1;}
inline bool test(int c,const std::string& op){if(c==2)return op=="!=";if(op=="<")return c<0;if(op=="<=")return c<=0;if(op==">")return c>0;if(op==">=")return c>=0;if(op=="==")return c==0;return c!=0;}
inline unsigned deps(const Arena& a,Id id){std::vector<unsigned> m(id+1);for(Id j=0;j<=id;++j){auto n=a.nodes[j];m[j]=n.op==Op::var?1u<<n.a:n.op==Op::constant?0:m[n.a]|m[n.b];}return m[id];}
struct Split { unsigned var; int64_t mid; };
inline std::optional<Split> widest(const Domain& d,unsigned mask=15){I width=0;std::optional<Split> s;for(unsigned j=0;j<vars;++j){I w=I(d[j].hi)-d[j].lo;if((mask&(1u<<j))&&w>width){width=w;s=Split{j,int64_t(I(d[j].lo)+w/2)};}}return s;}
// Split immediately at a variable/constant comparison boundary, not at arbitrary midpoints.
inline std::optional<Split> threshold(const Arena& a,Id l,Id r,const Domain& d){auto x=a.nodes[l],y=a.nodes[r];if(y.op==Op::var&&x.op==Op::constant)std::swap(x,y);if(x.op!=Op::var||y.op!=Op::constant)return {};auto g=d[x.a];U c=ieee::from_int(y.c);for(bool strict:{false,true}){I lo=g.lo,hi=I(g.hi)+1;while(lo<hi){I m=lo+(hi-lo)/2;int k=cmp(ieee::from_int(int64_t(m),g.q),c);if(strict?k>0:k>=0)hi=m;else lo=m+1;}if(lo>g.lo&&lo<=g.hi)return Split{x.a,int64_t(lo-1)};}return {};}
struct Limits { unsigned regions=1024, steps=8192, nodes=8192, unroll=256; };
struct Stats { U regions=0, symbolic=0, points=0, splits=0, branches=0, summaries=0, elided=0, unrolled=0, reduced=0; };
struct Stop { std::optional<Split> split; }; // resource exhaustion or unresolved condition
// Bridge legacy dyadic grids to the new exact-integer reduced product.
inline std::optional<analysis::Request> reduced_request(const Domain& d,Id p,Id q){analysis::Request r;r.left=p;r.right=q;for(unsigned i=0;i<vars;++i){if(d[i].q!=0)return {};r.inputs[i]=analysis::box(d[i].lo,d[i].hi);}return r;}
class Lower {
    Arena& a; const Domain& d; const Limits& limits; Stats& stats;
    std::map<std::string,Id> env; std::set<std::string> active;
    unsigned steps=0;
    void tick(){if(++steps>limits.steps||a.nodes.size()>limits.nodes)throw Stop{};}
    Id get(const std::string& n){auto it=env.find(n);if(it==env.end())throw std::invalid_argument("uninitialized local: "+n);return it->second;}
    Id lower(const E& e){tick();switch(e->kind){case Expr::variable:return get(e->name);case Expr::constant:return a.c(e->value);case Expr::power:{auto x=lower(e->a);if(!e->value)return a.c(1);auto r=x;for(int64_t j=1;j<e->value;++j){tick();r=a.mul(r,x);}return r;}default:{auto x=lower(e->a),y=lower(e->b);return a.make(e->kind==Expr::add?Op::add:e->kind==Expr::sub?Op::sub:Op::mul,x,y);}}}
    bool cond(const Cond& c){auto l=lower(c.a),r=lower(c.b);++stats.branches;
        unsigned mask=deps(a,l)|deps(a,r);if(!widest(d,mask)){auto p=point(d);return test(cmp(a.eval(l,p),a.eval(r,p)),c.op);}
        auto f=analyze(a,d);auto& x=f[l];auto& y=f[r];if(x.exact&&y.exact){auto z=calc(Op::sub,x.real,y.real);if(x.poly&&y.poly)if(auto p=combine(Op::sub,*x.poly,*y.poly)){auto b=poly_bound(*p,d);if(b.valid)z=b;}
            if(z.valid){bool neg=z.lo<0,pos=z.hi>0,zero=z.lo<=0&&z.hi>=0;std::optional<bool> ans;for(auto [possible,k]:{std::pair{neg,-1},std::pair{zero,0},std::pair{pos,1}})if(possible){bool v=test(k,c.op);if(ans&&*ans!=v)goto mixed;ans=v;}if(ans)return *ans;}}
        mixed: if(auto request=reduced_request(d,l,r)){auto state=analysis::analyze(a,*request);using C=analysis::Compare;auto op=c.op=="<"?C::lt:c.op=="<="?C::le:c.op==">"?C::gt:c.op==">="?C::ge:c.op=="=="?C::eq:C::ne;if(auto v=analysis::compare(state,l,r,op)){++stats.reduced;return *v;}}
        auto s=threshold(a,l,r,d);if(!s)s=widest(d,mask);throw Stop{s};
    }
    static bool mentions(const E& e,const std::string& n){return e&&( (e->kind==Expr::variable&&e->name==n)||mentions(e->a,n)||mentions(e->b,n));}
    // Inductive summary for a single loop-carried additive recurrence. All states
    // a0 + k*delta must be exactly representable, and zero signs must agree.
    bool summarize(const Stmt& s,Id count,U max_count){if(s.body.size()!=1)return false;const auto& b=s.body[0];if(b.kind!=Stmt::assign||active.count(b.name)||b.name==s.name)return false;auto e=b.expr;if(e->kind!=Expr::add&&e->kind!=Expr::sub)return false;
        auto is_acc=[&](const E& x){return x->kind==Expr::variable&&x->name==b.name;};E delta;if(is_acc(e->a))delta=e->b;else if(e->kind==Expr::add&&is_acc(e->b))delta=e->a;else return false;
        if(mentions(delta,b.name)||mentions(delta,s.name))return false;
        Id initial=get(b.name),step=lower(delta);auto f=analyze(a,d);const auto& x=f[initial];const auto& y=f[step];const auto& n=f[count];if(!x.exact||!y.exact||!n.exact||!x.positive_zero||!y.positive_zero||!n.positive_zero)return false;
        Op op=e->kind==Expr::add?Op::add:Op::sub;
        auto offsets=calc(Op::mul,{0,I(max_count),0,true},y.real);
        auto all=calc(op,x.real,offsets);if(!representable(all))return false;
        // The closed form evaluates its product separately; certify it too.
        auto product=calc(Op::mul,n.real,y.real);if(!representable(product))return false;
        // Multiplying positive n by delta preserves positive zero.
        Id root=a.make(op,initial,a.mul(count,step));env[b.name]=root;++stats.summaries;stats.elided+=max_count;return true;
    }
    void block(const std::vector<Stmt>& body){for(const auto& s:body){tick();if(s.kind==Stmt::assign){if(active.count(s.name))throw std::invalid_argument("loop index is read-only");env[s.name]=lower(s.expr);}else if(s.kind==Stmt::branch){block(cond(s.cond)?s.body:s.other);}else{if(active.count(s.name))throw std::invalid_argument("nested loop index shadowing");Id upper=lower(s.upper);Id count=a.sub(upper,a.c(s.lo));auto facts=analyze(a,d);const auto& f=facts[count];auto l=normalize(f.real);std::optional<I> min_count,max_count;
            if(f.exact&&l.valid&&l.q>=0){min_count=shift(l.lo,l.q);max_count=shift(l.hi,l.q);}
            if(!min_count||!max_count||*min_count<0||*max_count>1000000000||I(s.lo)+*max_count>(I{1}<<53)){throw Stop{widest(d,deps(a,upper))};}
            if(!*max_count)continue;
            if(summarize(s,count,U(*max_count)))continue;
            if(*min_count!=*max_count)throw Stop{widest(d,deps(a,upper))};
            U n=U(*max_count);if(n>limits.unroll)throw Stop{};auto it=env.find(s.name);std::optional<Id> old;if(it!=env.end())old=it->second;active.insert(s.name);for(int64_t j=s.lo;j<s.lo+int64_t(n);++j){tick();++stats.unrolled;env[s.name]=a.c(j);block(s.body);}active.erase(s.name);if(old)env[s.name]=*old;else env.erase(s.name);}}}
public:
    Lower(Arena& a_,const Domain& d_,const Limits& l,Stats& s):a(a_),d(d_),limits(l),stats(s){for(unsigned i=0;i<vars;++i)env[std::string(1,"xyzw"[i])]=a.v(i);}
    Id run(const Program& p){block(p.body);auto r=lower(p.result);tick();return r;}
};
struct Result { Proof::Status status=Proof::unknown; Stats stats; Input witness{}; U p=0,q=0; };
inline Result prove(const Program& p,const Program& q,const Domain& domain,const Limits& limits={}){validate_exact(domain);Result result;auto& st=result.stats;
    auto rec=[&](auto&& self,const Domain& d)->Proof::Status{if(st.regions>=limits.regions)return Proof::unknown;++st.regions;std::optional<Split> split;
        try{Arena a;Id x=Lower(a,d,limits,st).run(p),y=Lower(a,d,limits,st).run(q);if(auto request=reduced_request(d,x,y)){auto v=analysis::prove(a,*request);if(v.status==Proof::proved){++st.symbolic;++st.reduced;return Proof::proved;}}if(symbolic(a,x,y,d)){++st.symbolic;return Proof::proved;}if(singleton(d)){++st.points;auto in=point(d);U l=a.eval(x,in),r=a.eval(y,in);if(ieee::is_nan(l)||ieee::is_nan(r))return Proof::unknown;if(l==r)return Proof::proved;result.witness=in;result.p=l;result.q=r;return Proof::disproved;}split=widest(d);}
        catch(const Stop& e){split=e.split;if(!split)return Proof::unknown;}
        if(!split)return Proof::unknown;
        ++st.splits;auto l=d,r=d;l[split->var].hi=split->mid;r[split->var].lo=split->mid+1;auto x=self(self,l);if(x==Proof::disproved)return x;auto y=self(self,r);if(y==Proof::disproved)return y;return x==Proof::proved&&y==Proof::proved?Proof::proved:Proof::unknown;};
    result.status=rec(rec,domain);return result;
}
struct Classification { spectrum::Zdd zdd; unsigned bad_root=0,unknown_root=0;U size=0,bad=0,unknown=0; };
inline Classification classify(const Program& p,const Program& q,const Domain& d,U budget=65536){validate_exact(d);Classification c;c.size=1;for(auto g:d){U n=U(I(g.hi)-g.lo+1);if(n>budget/c.size)throw std::length_error("program grid budget");c.size*=n;}unsigned bits=std::bit_width(c.size-1);std::vector<unsigned char> bad(U{1}<<bits),unknown(bad.size());for(U i=0;i<c.size;++i){auto box=d;U j=i;for(auto& g:box){U n=U(I(g.hi)-g.lo+1);g.lo+=int64_t(j%n);g.hi=g.lo;j/=n;}auto r=prove(p,q,box);bad[i]=r.status==Proof::disproved;unknown[i]=r.status==Proof::unknown;c.bad+=bad[i];c.unknown+=unknown[i];}c.bad_root=c.zdd.build(bad,bits);c.unknown_root=c.zdd.build(unknown,bits);if(c.zdd.count(c.bad_root)!=c.bad||c.zdd.count(c.unknown_root)!=c.unknown)throw std::logic_error("ZDD count");for(U i=0;i<c.size;++i)if(c.zdd.contains(c.bad_root,i)!=bool(bad[i])||c.zdd.contains(c.unknown_root,i)!=bool(unknown[i]))throw std::logic_error("ZDD membership");return c;}
}
