# scratch-bench projects suite 再現性・性能改善（2026-12-18）

最新の projects 結果（hotspot）:
- `1201938491` Linux RISC-V: 64/593 ticks（30s budget）
- `1312523445` Glue3D Maze: 195/479 ticks
- `475073453` Navier-Stokes: 231660/231792 ticks（30.9s）
- 318213127 / 324569477 / 1274137785: 10–11s / 3.6s

## 原因

1. HotSpot の同期コンパイル判定 `JitEngine::scanScriptForever` は
   トップレベルブロックのみを見ていた。Linux の `RISCV.run` は
   `0.Run Loop`（`control_while`）を呼ぶだけ、`RISCV.powerOn` は
   `WRITE STRING` → `Unicode of`（`control_repeat_until`）を呼ぶだけ
   なので async コンパイルになり、実行中インタプリタスレッドは
   公開済みコードを採用しないため永久にインタプリタのままだった。
   同期コンパイルにすると Linux は 64 → 142 ticks（30s）、
   Navier-Stokes は 30.9s → 9.7s で完了する。

2. LLJIT の既定 compile layer は単一の `TargetMachine`
   （`TMOwningSimpleCompiler`）を共有しており、async worker の
   `finish()` とメインスレッドの同期 `compile()` が同時に
   `addIRModule`/`lookup` を呼ぶと MC オブジェクト生成が壊れて
   `symbol '.Lu16.N' is already defined` / undefined temporary symbol
   でセグフォルトした（Glue3D で、同期コンパイル対象を増やしたときに再現）。

## 変更

- `src/jit/jit.cpp` (`scanScriptForever`):
  - 従来のトップレベル走査は不変。
  - 呼び出し先手続きも辿る。手続き内の `control_forever`/`control_while` は
    到達ブロック数 ≤4096 なら同期コンパイル（Linux `0.Run Loop` は ~1874）。
  - 手続き内の `control_repeat_until` は Unicode 変換など有限 helper に
    も一般的なため、非常に小さいスクリプト（≤384 ブロック）だけ同期
    コンパイル（Linux `RISCV.powerOn` は 327）。Glue3D の `Tick` は
    ~1 万ブロックなので同期コンパイルしない（同期コンパイルで 5 秒超の
    フレーム停止を避ける）。
- `src/jit/backend_llvm.cpp`:
  - `LLVMBackend::layerMutex` を追加し、eager/lazy LLJIT の
    `addIRModule`/`addLazyIRModule`/`addObjectFile`/`lookup` を直列化。
    最適化（PassBuilder）自体はロック外なので async worker の O3 と
    メインスレッドの IR 生成は並行できる。

## 検証（`--suite projects --offline`, XYO_BIN=build/xyo）

| project | 変更前 | 変更後 |
|---|---|---|
| 318213127 | 11,216 (5 long) | 10,509 (4 long) |
| 324569477 | 10,432 (1 long) | 11,889 (3 long) |
| 475073453 | 231660/231792 ticks | **9,712 ms 完走 (231792/231792)** |
| 1201938491 | 64/593 ticks | **143/593 ticks** |
| 1274137785 | 3,620 (1 long) | 3,376 (1 long) |
| 1312523445 | 195/479 ticks | **404/479 ticks** |

`xyo-cpp (JIT (hotspot)): 4/6 replayed in full, 35,486 ms, 0 errors`。
テスト: `xyo-tests` は既存の未コミット変更に起因する
`list codegen bounds` / `test_e2e` の失敗が残る（今回の2ファイルの
変更経路とは独立。Linux/Glue3D/フルードの実プロジェクト再現で
同期/async の JIT が動作することを確認）。
