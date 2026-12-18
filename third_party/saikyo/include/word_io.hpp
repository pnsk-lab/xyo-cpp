#pragma once
#include "word.hpp"
#include <fstream>
#include <filesystem>
namespace saikyo::word {
struct Parsed {Graph g;Id root=0;};
inline Parsed parse_program(std::istream& in,const std::filesystem::path& base={}){
    Parsed p;std::map<std::string,Id> values;std::map<std::string,unsigned> tables;std::string line;unsigned line_no=0;bool returned=false;
    auto number=[](const std::string& s)->U{if(s.empty()||s[0]=='-')throw std::invalid_argument("unsigned number");size_t n=0;U v=std::stoull(s,&n,10);if(n!=s.size())throw std::invalid_argument("bad number");return v;};
    auto small=[&](const std::string& s)->unsigned{U n=number(s);if(n>64)throw std::invalid_argument("width or shift exceeds 64");return unsigned(n);};
    while(std::getline(in,line)){++line_no;try{line=line.substr(0,line.find('#'));std::istringstream stream(line);std::vector<std::string> t;for(std::string s;stream>>s;)t.push_back(s);if(t.empty())continue;if(returned)throw std::invalid_argument("content after return");
        auto arity=[&](size_t n){if(t.size()!=n)throw std::invalid_argument("arity");};auto val=[&](size_t i){return values.at(t.at(i));};auto bind=[&](Id x){if(!values.emplace(t[1],x).second)throw std::invalid_argument("duplicate SSA name");};
        if(t[0]=="return"){arity(2);p.root=val(1);returned=true;continue;}
        if(t[0]=="table"){arity(4);std::vector<unsigned> widths;std::istringstream ws(t[2]);for(std::string w;std::getline(ws,w,',');)widths.push_back(small(w));lut::Layout layout(widths);std::ifstream f(base/t[3]);if(!f)throw std::invalid_argument("table file not found");std::vector<U> rows;for(std::string v;f>>v;){if(rows.size()>=layout.size())throw std::invalid_argument("too many rows");rows.push_back(number(v));}if(!tables.emplace(t[1],p.g.table(std::move(layout),std::move(rows))).second)throw std::invalid_argument("duplicate table");continue;}
        if(t[0]=="input"){arity(3);bind(p.g.input(small(t[2])));continue;}if(t[0]=="const"){arity(4);bind(p.g.constant(small(t[2]),number(t[3])));continue;}
        if(t[0]=="slice"){arity(5);bind(p.g.slice(val(2),small(t[3]),small(t[4])));continue;}if(t[0]=="concat"){arity(4);bind(p.g.concat(val(2),val(3)));continue;}
        if(t[0]=="lut"){if(t.size()<4)throw std::invalid_argument("lookup arity");std::vector<Id> args;for(size_t i=3;i<t.size();++i)args.push_back(val(i));bind(p.g.lookup(tables.at(t[2]),std::move(args)));continue;}
        bool found=false;for(Op op:{Op::Xor,Op::And,Op::Or,Op::Add,Op::Sub,Op::Mul})if(t[0]==name(op)){arity(4);bind(p.g.binary(op,val(2),val(3)));found=true;break;}if(found)continue;
        for(Op op:{Op::Not,Op::Reverse,Op::SwapBytes,Op::Popcount,Op::Shl,Op::Shr,Op::Rotl})if(t[0]==name(op)){bool shift=op==Op::Shl||op==Op::Shr||op==Op::Rotl;arity(shift?4:3);bind(p.g.unary(op,val(2),shift?small(t[3]):0));found=true;break;}
        if(!found)throw std::invalid_argument("unknown opcode");
    }catch(const std::exception& e){throw std::runtime_error("line "+std::to_string(line_no)+": "+e.what());}}
    if(!returned)throw std::invalid_argument("missing return");
    return p;
}
}
