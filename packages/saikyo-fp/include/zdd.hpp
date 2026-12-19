#pragma once
#include <vector>
#include <unordered_map>
#include <stdexcept>
#include <cstdint>
#include <cstddef>
namespace spectrum {
using U=std::uint64_t;
struct Node { unsigned bit, lo, hi; bool operator==(const Node&) const = default; };
struct Hash { size_t operator()(const Node& n) const {
    U h = U(n.lo)*0x9e3779b185ebca87ULL ^ U(n.hi)*0xc2b2ae3d27d4eb4fULL ^ n.bit;
    return size_t(h ^ (h >> 32));
}};
class Zdd {
    std::unordered_map<Node,unsigned,Hash> unique;
    unsigned make(unsigned bit,unsigned lo,unsigned hi) {
        if (!hi) return lo;
        const Node n{bit,lo,hi};
        auto [it, fresh] = unique.try_emplace(n, unsigned(nodes.size()));
        if (fresh) nodes.push_back(n);
        return it->second;
    }
public:
    std::vector<Node> nodes{{0,0,0},{0,0,0}};
    unsigned root = 0;
    unsigned build(const std::vector<unsigned char>& truth, unsigned k) {
        if (truth.size() != (size_t{1} << k)) throw std::logic_error("invalid truth table");
        std::vector<unsigned> layer(truth.begin(),truth.end());
        for (unsigned bit=0; bit<k; ++bit) {
            for (size_t j=0; j<layer.size()/2; ++j)
                layer[j] = make(bit,layer[2*j],layer[2*j+1]);
            layer.resize(layer.size()/2);
        }
        return root=layer[0];
    }
    bool contains(unsigned r,U mask) const {
        unsigned i=r;
        while(i>=2) {
            const auto [bit,lo,hi]=nodes[i];
            if (mask >> (bit+1)) return false;
            const U flag=U{1} << bit;
            i=(mask&flag)?hi:lo;
            mask &= ~flag;
        }
        return i==1 && mask==0;
    }
    U count(unsigned r) const {
        std::vector<U> c(nodes.size()); c[1]=1;
        for(size_t i=2;i<nodes.size();++i) c[i]=c[nodes[i].lo]+c[nodes[i].hi];
        return c[r];
    }
    size_t reachable(const std::vector<unsigned>& roots) const {
        std::vector<bool> seen(nodes.size()); std::vector<unsigned> todo=roots; size_t n=0;
        while(!todo.empty()) { const auto i=todo.back(); todo.pop_back();
            if(i<2||seen[i])continue;
            seen[i]=true; ++n;
            todo.push_back(nodes[i].lo); todo.push_back(nodes[i].hi); }
        return n;
    }
};
}
