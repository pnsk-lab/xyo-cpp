#include "fp_algebra.hpp"
#include <iostream>
#include <random>
using namespace saikyo;
int main(){auto check=[](const char* p,const char* q,bool finite,bool expected){Arena a;auto x=parse(a,p),y=parse(a,q);if(fp::algebra::prove(a,x,y,finite)!=expected)throw std::runtime_error(p);};
check("x+x","2*x",false,true);check("x*1","x",false,true);check("x-x","0",true,true);check("x-x","0",false,false);check("x+0","x",false,false);check("0*x","0",true,false);check("x^6","x^4*x^2",true,false);std::cout<<"Single-round algebra checks passed\n";
}
