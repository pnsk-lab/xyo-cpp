// Shared generated-module/host ABI for transactional Scratch list storage.
// Descriptors live in the invocation slot buffer and describe a contiguous
// speculative view only while the synchronous WASM segment is running.
#pragma once

#include <cstdint>

namespace xyo::wasm::list_direct {

inline constexpr uint32_t kWordsPerBinding = 4;
inline constexpr uint32_t kBytesPerBinding = kWordsPerBinding * 8;

// Each descriptor is four u64 words. Generated wasm32 modules read the low
// 32 bits of every word (linear-memory addresses and lengths fit wasm32).
inline constexpr uint32_t kFlagsWord = 0;
inline constexpr uint32_t kLengthWord = 1;
inline constexpr uint32_t kItemsWord = 2;
inline constexpr uint32_t kEpochWord = 3;

inline constexpr uint64_t kFlagContiguous = 1;
inline constexpr uint64_t kFlagSpeculative = 2;

} // namespace xyo::wasm::list_direct
