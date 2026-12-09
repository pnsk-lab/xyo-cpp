---
id: WEBPORT-001
title: 完全な Web Port（LLVM-in-WASM JIT + WebGPU）
status: review
owner: devin-webport-53d56e
priority: P0
updated: 2026-12-09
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
- [x] semantic yield / unbounded loop / procedure recursion を browser LLVM coroutine continuation で実行
- [x] open-ended clone/broadcast/backdrop/loop fixture が deterministic 100 steps で interpreter と完全一致
- [x] WebGPU counted warp repeat + pen state / variable writeback、非 WebGPU は exact CPU fallback
- [x] SDL renderer worker + OffscreenCanvas + keyboard/mouse/audio/ask bridge
- [x] 51 coroutine fixtures deterministic parity、`calculator_tests.sb3` exact、scratch-parity 163/163 compile + 100 deterministic steps exact
- [x] 14 differential probe + 19 differential regression fixtures deterministic parity
- [x] 最終 validation posted（web unit 44/44, typecheck, Vite build, Chrome basic/player/pen/sound/ask/WebGPU/fallback/composition/reload/keyboard E2E, native xyo-tests + mega-preset）
- [x] native experimental Mega/MLIR exactness regressions修正（xyo-mega-preset pass）
- [x] browser LLVM に MLIR frontend・intra-script Mega goto/partial fusion・LLVM optimization・AOT side-module cache を統合
- [x] WebGPU stage compositor（SDL authoritative pixels→WGSL full-stage pipeline）と full-frame readback validation
- [x] reload 時の SDL canvas/runtime lifecycle 修正と AOT cache-hit E2E
- [x] music extension の timed block begin+yield 展開で browser LLVM compile 可能化
- [x] macOS/LLVM23: matpow 隣接定数ストアの ORC 誤マージ回避（constant global 化）、両アーキテクチャ xyo-tests pass
- [x] 型正確性: matpow 条件付き型合成・文字列型保持、MLIR box 入口ガードの正準整数文字列限定、他スレッド非整数書き込みの box 昇格拒否（Devin Review 14 finding 全 triage）
- [x] CI 全 7 ジョブ pass（Linux ×3・macOS 両 arch・Windows・nested continuation）

## Files / dependencies

- `src/gpu/gpu_webgpu.*`, `src/gpu/shaders/gpu_vm.wgsl`, `src/gpu/gpu_rt.cpp`, `src/model/target.hpp`
- `src/jit/codegen.cpp`, `src/jit/jit.hpp`, `src/jit/aot_emit.hpp`, `src/jit/rt.cpp`, `src/jit/backend_llvm.cpp`, `src/jit/matpow_rt.cpp`, `src/blocks/core.cpp`, `src/engine/runtime.hpp`
- browser MLIR 有効化/exactness のため `src/mlir/*`, `src/core/cast.*`, `src/render/sdl_renderer.*`, `tests/unit/test_scheduler.cpp`, `tests/mega/run_mega_suite.py`
- `web/llvm-jit/native/*`, `web/llvm-jit/src/*`（`webgpu-stage.ts`, `side-module-cache.ts` 含む）, `web/llvm-jit/tests/*`
- `web/shell.html`, `docs/wasm.md`, `CMakeLists.txt`
- emsdk 6.0.12, LLVM 18 native tools, Bun 1.4.x, Chrome/SwiftShader WebGPU
