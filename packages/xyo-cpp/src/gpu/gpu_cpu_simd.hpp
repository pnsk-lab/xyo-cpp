// xyo-cpp: GPU 並列 VM の CPU SIMD executor。
// numeric straight-line subset を runtime-dispatched AVX2 で実行する。
#pragma once

#include "gpu_isa.hpp"

namespace xyo::gpu {

bool cpuSimdProgramSupported(const Program& program);
bool cpuSimdExecParallel(ExecRequest& req);

} // namespace xyo::gpu
