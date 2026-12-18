# Native JIT round 6: linear scan レジスタ割付（LSA）

2026-12-16。round 5（native-call-lowering）に続く第 6 弾。テーマは
「SSA 値をスロット（メモリ）を発行せずレジスタだけに住まわせる」
linear scan 割付（LSA）。成果は**部分採用**に留まった。

## 実装（`src/jit/native/lower_native.cpp`）

- `LsaScan`/`lsaFlatten`: ループ本体を inline 展開込みでフラット化し、
  op 位置・使用位置・def 位置を採番。
- `opLsaFence`: helper call を emit し得る op（boxed 演算・to_num 等）は
  fence。非 fence は const/.f 演算/getvar/setvar/select 等に限定。
- `opLsaReadSafe`: fence でも operand 読みが全て call より前なら
  use-at-fence を許す（readSafe）。
- `computeLsaAlloc`: 使用数を `countUsesIn` と突き合わせ（inline 実引数の
  疑似使用は `sc.pseudo`/`sc.callUse` で差し引き）、interval が内部 fence
  を跨がないものだけを xmm4-15 / r12-14 へ linear scan 割付。pin /
  write-through xmm/gpr との共有レジスタは除外。
- `ldI`/`stI`/`ldD`/`stD` が LSA マップを最優先で参照（reg 常駐値は
  スロットへ一切書かない）。emitWhile/emitRepeat/emitForever は pin →
  LSA → write-through の順で割付し、ループ出入りで swap in/out。

## 見つけて直したバグ（確定分）

1. **phi バックエッジ経由の読み**: `edgeCopyPhis` が src のスロットを
   直接読むため、`xyo.yield`/`xyo.condition` の operand は reg 常駐不可。
   memUse 失格を追加して解決（repeat 単体テスト修正）。
2. **inline 展開の実引数読み位置**: 当初「展開末尾で読む」と近似していた
   が、emit 実態は callee 内 `xyo.arg` op の位置で読む。interval が過小
   評価され fence 跨ぎを見逃していた。`lsaFlatten` に actuals を渡して
   実位置で記録するよう修正。
3. **framed xyo.call（rec != 0）の結果**: proc_pop を挟む都合で一度
   スロットへ直書きしてから stI する経路があり、reg 常駐値では破壊的。
   defOk 失格を追加。

## 未解決の誤コンパイル（fence 接点）

- fence 位置での def / use を許すフルモード（`XYO_NATIVE_LSA_FENCE=1`）
  は sha256 で誤コンパイルする。切り分け結果:
  - 純粋チェーン（def も全 use も非 fence）だけなら全ベンチ正しい。
  - fence def を単一 op 種に限っても OK、fence use を単一 op 種に限っても
    OK だが、全部有効にすると壊れる。
  - `NOREUSE`（レジスタ再利用禁止）でも壊れる。`WT=1`（write-through
    併記）+`NOREUSE` だと正しい → **def 時にレジスタへ書かれない経路
    があるか、emit 内に ldI/ldD を通らない読みがある**。
  - ただし gpr/xmm どちらを切っても壊れる（共通パターンの混入）。
- 疑いの残る箇所: fast/slow 分岐を持つ fence op（list.item, mod）の
  cfg 配置と位置ベース interval の対応、probe/real 2 pass の位置一致、
  `xyo.call` 直接経路の `loadAsBits` 系列。

## 採用範囲（既定）

**純粋チェーンのみ**（def も全 use も非 fence）を既定で割り付ける。
`XYO_NATIVE_LSA_FENCE=1` で接点込みに拡張（検証未完・誤コンパイル既知）、
`XYO_NATIVE_NOLSA=1` で全体無効、`_XMM`/`_GPR` でクラス別無効。
`LSA_PUREONLY=0` でも接点込みに戻る。

## 検証

- `cmake --build build-native -j 4` / `build -j 4`: OK
- `XYO_JIT_MEGA=0 ./build-native/xyo test refs/scratch-vm/test/fixtures/execute --jit eager`: 115/116・assertions 326 pass（既知の control-stop-all-leaks 1 件のみ失敗）
- `./build/xyo test ...execute`: 115/116・assertions 334 pass
- ユニット test_lower_native: 12 checks / 0 failures
- チェックサム一致（LSA on/off で SAME）: sha256_16384, quicksort_4000,
  bubblesort_500, sieve_100000, mergesort_4000, collatz_2000, fib_27,
  micro_append_5000000

## ベンチ（reps 3、in-project days-since-2000 中央値）

| algo | n | NOLSA | LSA | 
|---|---|---|---|
| quicksort | 200000 | 123ms | 125ms |
| bubblesort | 5000 | 274ms | 264ms |
| sieve | 1000000 | 50ms | 48ms |
| sha256 | 65536 | 115ms | 117ms |

純粋チェーンは範囲が狭く（sha256 の主対象だった `box.f→mod→setvar`
チェーンは fence 接点なので対象外）、効果はノイズ水準。bubblesort/sieve
に微改善の兆し。fib はループを持たず LSA 無関係（13→15ms はマシン
ノイズ — NOLSA でも同じ）。

## 残課題

1. fence 接点の誤コンパイルの根本原因特定（上記の切り分け結果から
   着手可能）。sha256 のホットチェーンは全て fence 接点なので、これが
   直らないと本丸に効かない。
2. write-through xmm/gpr との役割重複の整理（LSA が効くなら write-through
   は要らない局面がある）。
3. 単一 iteration 内完結が多い現状では、loop-carried phi こそ最大の
   対象 — phi を LSA で扱う拡張。
