// xyo-cpp: WebGPU compute executor for browser wasm.
#pragma once

#include "gpu_isa.hpp"

namespace xyo {
struct Runtime;
namespace gpu {

bool webgpuExecSupported();
bool webgpuExecParallel(ExecRequest& req, Runtime* runtime);

} // namespace gpu
} // namespace xyo
