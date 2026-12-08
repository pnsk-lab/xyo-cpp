---
id: WEBPORT-001
title: 完全な Web Port（LLVM-in-WASM JIT + WebGPU）
status: review
owner: devin-webport-53d56e
priority: P0
updated: 2026-12-08
---

## Scope

- 実 xyo Runtime / WASM HotSpot JIT / SDL renderer / audio / ask / input を browser worker に統合する。
- wasm32 LLVM/llc/lld を browser 内で実行し、実 C++ `jitEmitScript` の IR を wasm side module として `dlopen` する。
- LLVM side module を `xyo_compiled_script` bridge 経由で Scratch scheduler の通常 Thread として実行する。
- GPU admissible warp repeat を xyo 既存 GPU 解析から WebGPU/WGSL executor へ dispatch する。
- interpreter / WASM HotSpot / browser LLVM の fixture parity と Chrome E2E を検証する。

## Acceptance criteria

- [x] browser 内 C++ `jitEmitScript` → wasm32 object → side module → dlopen → scheduler bridge
- [x] 複数 script の独立した slot symbol / entry symbol を解決
- [x] yield/unbounded loop は interpreter・WASM HotSpot fallback に残す
- [x] WebGPU counted warp repeat + pen state / variable writeback
- [x] SDL renderer worker + OffscreenCanvas + keyboard/mouse/audio/ask bridge
- [x] 最終 validation posted（web unit 36/36, typecheck/build, Chrome E2E 6/6, focused native ctest 5/5）

## Files / dependencies

- `src/gpu/gpu_webgpu.*`, `src/gpu/shaders/gpu_vm.wgsl`, `src/gpu/gpu_rt.cpp`, `src/model/target.hpp`
- `src/jit/codegen.cpp`, `src/jit/jit.hpp`, `src/jit/aot_emit.hpp`, `src/blocks/core.cpp`, `src/engine/runtime.hpp`
- `web/llvm-jit/native/*`, `web/llvm-jit/src/*`, `web/llvm-jit/tests/*`
- `web/shell.html`, `docs/wasm.md`, `CMakeLists.txt`
- emsdk 6.0.12, LLVM 18 native tools, Bun 1.4.x, Chrome/SwiftShader WebGPU
