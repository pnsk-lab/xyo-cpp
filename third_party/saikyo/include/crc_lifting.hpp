#pragma once
#include "affine.hpp"
namespace saikyo::word {
struct Crc32c {unsigned state_input,data_input,data_width;};
// Reflected Castagnoli polynomial. No initial/final complement is implicit.
inline U crc32c_step(U state,U data,unsigned bits){for(unsigned i=0;i<bits;++i){U take=(state^data)&1;state=(state>>1)^(take?0x82f63b78ULL:0);data>>=1;}return state;}
inline std::optional<Crc32c> recognize_crc32c(const Graph& g,Id root){if(g.inputs.size()!=2||g.width(root)!=32)return {};auto f=affine_map(g,root);if(!f||f->constant)return {};
    for(unsigned s=0;s<2;++s){unsigned d=1-s,w=g.width(g.inputs[d]);if(g.width(g.inputs[s])!=32||(w!=8&&w!=16&&w!=32&&w!=64))continue;bool ok=true;
        for(unsigned i=0;i<32;++i)ok&=f->columns[s][i]==crc32c_step(U{1}<<i,0,w);
        for(unsigned i=0;i<w;++i)ok&=f->columns[d][i]==crc32c_step(0,U{1}<<i,w);
        if(ok)return Crc32c{s,d,w};}return {};}
inline std::string llvm_crc32c_x86(const Graph& g,const Crc32c& c){unsigned w=c.data_width;std::string data="i"+std::to_string(w),ret=w==64?"i64":"i32",suffix=w==64?"64.64":"32."+std::to_string(w),fn="@llvm.x86.sse42.crc32."+suffix;std::ostringstream s;
    s<<"target triple = \"x86_64-unknown-linux-gnu\"\n"<<"declare "<<ret<<' '<<fn<<'('<<ret<<", "<<data<<")\n";
    s<<"define i32 @lifted_word(";for(unsigned i=0;i<g.inputs.size();++i){if(i)s<<", ";s<<'i'<<g.width(g.inputs[i])<<" %a"<<i;}s<<") #0 {\nentry:\n";
    std::string state="%a"+std::to_string(c.state_input);if(w==64){s<<"  %state = zext i32 "<<state<<" to i64\n";state="%state";}s<<"  %crc = call "<<ret<<' '<<fn<<'('<<ret<<' '<<state<<", "<<data<<" %a"<<c.data_input<<")\n";
    if(w==64)s<<"  %r = trunc i64 %crc to i32\n  ret i32 %r\n";else s<<"  ret i32 %crc\n";s<<"}\nattributes #0 = { \"target-features\"=\"+sse4.2,+crc32\" }\n";return s.str();}
}
