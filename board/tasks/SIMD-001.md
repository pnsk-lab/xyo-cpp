---
id: SIMD-001
title: ASCII文字列比較・検索のAVX2 SIMD化
status: in_progress
owner: devin-avx
priority: P1
updated: 2026-12-19
---

## Scope

長い文字列に対する ASCII 判定、完全一致比較、ASCII case-insensitive 比較、
1 文字 contains 走査を runtime-dispatched AVX2 へ寄せる。baseline x86-64 では
従来のスカラ経路を維持し、Latin-1 compact leaf でも同一意味論にする。

## Acceptance criteria

- [ ] Validation posted

## Files / dependencies

- `packages/xyo-cpp/src/core/string_util.cpp`
- `packages/xyo-cpp/tests/unit/test_cast.cpp`
- `packages/xyo-cpp/RUNNING.md`
