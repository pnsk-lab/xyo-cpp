// xyo-cpp: native AOT build-state helpers (dedup interning).
#include "aot_emit.hpp"

#include <cstring>

namespace xyo::native {

uint32_t AotBuild::internData(uint8_t type, const void* bytes, size_t n) {
    std::string key;
    key.reserve(n + 1);
    key.push_back(static_cast<char>(type));
    key.append(static_cast<const char*>(bytes), n);
    auto it = dataIndex.find(key);
    if (it != dataIndex.end()) return it->second;
    const uint32_t idx = static_cast<uint32_t>(dataBlobs.size());
    dataBlobs.push_back({std::vector<uint8_t>(
        static_cast<const uint8_t*>(bytes),
        static_cast<const uint8_t*>(bytes) + n)});
    dataIndex.emplace(std::move(key), idx);
    return idx;
}

uint32_t AotBuild::internSlot(uint8_t kind, const std::string& key) {
    std::string k;
    k.reserve(key.size() + 1);
    k.push_back(static_cast<char>(kind));
    k += key;
    auto it = slotIndex.find(k);
    if (it != slotIndex.end()) return it->second;
    const uint32_t idx = static_cast<uint32_t>(slots.size());
    slots.push_back({kind, key});
    slotIndex.emplace(std::move(k), idx);
    return idx;
}

uint32_t AotBuild::internSym(const std::string& name, AotSymKind kind,
                             uint64_t value) {
    auto it = symIndex.find(name);
    if (it != symIndex.end()) return it->second;
    const uint32_t idx = static_cast<uint32_t>(syms.size());
    syms.push_back({name, kind, value});
    symIndex.emplace(name, idx);
    return idx;
}

} // namespace xyo::native
