// xyo-cpp: executable memory management for the LLVM-free JIT backend.
// POSIX (mmap/munmap) implementation; pages are bump-allocated and can be
// hardened from RWX to RX with finalize() (W^X).
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace xyo::native {

class ExecMem {
public:
    ExecMem();
    ~ExecMem();
    ExecMem(ExecMem&& other) noexcept;
    ExecMem& operator=(ExecMem&& other) noexcept;
    ExecMem(const ExecMem&) = delete;
    ExecMem& operator=(const ExecMem&) = delete;

    // Allocate `size` bytes of executable memory. Returns nullptr on failure.
    // Memory starts out RW(X) so generated code can be written; call
    // finalize() once emission is complete to drop write permission.
    uint8_t* alloc(size_t size);

    // Harden all allocated memory to PROT_READ | PROT_EXEC (W^X).
    // Must not be called before all writes are done; after finalize(),
    // alloc() still works (new regions are writable until next finalize()).
    void finalize();

    // Base address of the first allocation region (nullptr if none).
    void* base() const;

    // Total bytes handed out via alloc() across all regions.
    size_t allocatedBytes() const { return allocatedBytes_; }
    size_t reservedBytes() const { return reservedBytes_; }

private:
    struct Region {
        uint8_t* base;
        size_t size;   // total mapped bytes
        size_t used;   // bump pointer offset
    };
    std::vector<Region> regions_;
    size_t allocatedBytes_ = 0;
    size_t reservedBytes_ = 0;

    bool mapRegion(size_t minSize);
    static constexpr size_t kRegionGranularity = 1 << 16; // 64 KiB
};

} // namespace xyo::native
