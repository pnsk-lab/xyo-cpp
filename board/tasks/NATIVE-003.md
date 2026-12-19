---
id: NATIVE-003
title: native backend WebAssembly lowering
status: in_progress
owner: agent-devin-wasm
priority: P1
updated: 2026-12-19
---

## Scope

- `xyo` dialect (src/mlir) から browser WASM HotCode ABI `f(slots)->status` への直接 lowering
- scalar variable / exact host conversion・comparison・string helper / arithmetic / if / warp repeat
- unsupported op は compile failure で interpreter fallback

## Acceptance criteria

- [ ] Validation posted

## Files / dependencies

- `packages/xyo-cpp/src/jit/native/lower_native_wasm.*`
- `packages/xyo-cpp/src/jit/native/backend_native.cpp`
- `packages/xyo-cpp/src/wasm/host_helpers.cpp`
- `packages/xyo-cpp/tests/unit/native_wasm_smoke.cpp`
- `packages/xyo-cpp/tests/wasm/native_lower_check.mjs`
- `packages/xyo-cpp/tests/differential/native_wasm_node.py`
- `packages/xyo-cpp/tests/CMakeLists.txt`
- `packages/xyo-cpp/CMakeLists.txt`
