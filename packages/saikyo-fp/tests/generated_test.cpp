#include "generated_power.hpp"
#include <cassert>
#include <random>
int main(){for(int i=0;i<=1552;++i){assert(generated::can_optimize(i,1,1,1));assert(std::bit_cast<uint64_t>(generated::optimized_unchecked(i,1,1,1))==std::bit_cast<uint64_t>(generated::original(i,1,1,1)));}assert(!generated::can_optimize(-0.,1,1,1));assert(!generated::can_optimize(1.1,1,1,1));assert(!generated::can_optimize(1553,1,1,1));std::mt19937_64 rng(17);for(int i=0;i<100000;++i){double x=std::bit_cast<double>(rng());auto a=generated::evaluate(x,1,1,1), b=generated::original(x,1,1,1);assert((a!=a&&b!=b)||std::bit_cast<uint64_t>(a)==std::bit_cast<uint64_t>(b));}}
