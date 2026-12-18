// xyo-cpp: executable memory management (POSIX mmap/munmap).
// No exceptions: allocation failure is reported as nullptr.

#include "jit/native/exec_mem.hpp"

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

#include <cstring>

namespace xyo::native {

ExecMem::ExecMem() = default;

ExecMem::~ExecMem() {
    for (Region& r : regions_) {
#if defined(_WIN32)
        if (r.base)
            VirtualFree(r.base, 0, MEM_RELEASE);
#else
        if (r.base)
            munmap(r.base, r.size);
#endif
    }
}

ExecMem::ExecMem(ExecMem&& other) noexcept
    : regions_(std::move(other.regions_)),
      allocatedBytes_(other.allocatedBytes_),
      reservedBytes_(other.reservedBytes_) {
    other.regions_.clear();
    other.allocatedBytes_ = 0;
    other.reservedBytes_ = 0;
}

ExecMem& ExecMem::operator=(ExecMem&& other) noexcept {
    if (this != &other) {
        this->~ExecMem();
        regions_ = std::move(other.regions_);
        allocatedBytes_ = other.allocatedBytes_;
        reservedBytes_ = other.reservedBytes_;
        other.regions_.clear();
        other.allocatedBytes_ = 0;
        other.reservedBytes_ = 0;
    }
    return *this;
}

bool ExecMem::mapRegion(size_t minSize) {
    size_t size = kRegionGranularity;
    while (size < minSize)
        size *= 2;
#if defined(_WIN32)
    void* p = VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE,
                           PAGE_EXECUTE_READWRITE);
    if (!p)
        return false;
#else
    void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED)
        return false;
#endif
    regions_.push_back(Region{static_cast<uint8_t*>(p), size, 0});
    reservedBytes_ += size;
    return true;
}

uint8_t* ExecMem::alloc(size_t size) {
    if (size == 0)
        size = 1;
    // 16-byte alignment keeps code entry points nicely aligned.
    size = (size + 15) & ~static_cast<size_t>(15);
    for (Region& r : regions_) {
        if (r.size - r.used >= size) {
            uint8_t* p = r.base + r.used;
            r.used += size;
            allocatedBytes_ += size;
            return p;
        }
    }
    if (!mapRegion(size))
        return nullptr;
    Region& r = regions_.back();
    uint8_t* p = r.base;
    r.used += size;
    allocatedBytes_ += size;
    return p;
}

void ExecMem::finalize() {
    for (Region& r : regions_) {
#if defined(_WIN32)
        DWORD oldProt = 0;
        VirtualProtect(r.base, r.size, PAGE_EXECUTE_READ, &oldProt);
#else
        mprotect(r.base, r.size, PROT_READ | PROT_EXEC);
#endif
    }
    // x86-64 is icache-coherent for this write-then-execute pattern;
    // non-x86 targets would need __builtin___clear_cache per region here.
}

void* ExecMem::base() const {
    if (regions_.empty())
        return nullptr;
    return regions_.front().base;
}

} // namespace xyo::native
