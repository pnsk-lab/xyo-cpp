# native LSA round 7: fence 接点誤コンパイルの修正（2026-12-16）

## 結果サマリ

`XYO_NATIVE_LSA_FENCE=1` が sha256（64/16384/65536）で正しく動くようになった。
変更は `src/jit/native/lower_native_regalloc.cpp` のみ。

### 適用した 3 つの処置

1. **varFw（ストア転送）の模倣**（`computeLsaAlloc`）:
   `emitVarOp` は直線区間内で `setvar x=v` 直後の `getvar x` を `v` へ
   転送するが、この読みは IR operand に現れないため flatten 解析が拾えず、
   転送元 SSA 値の interval が過小評価されてレジスタ再利用に踏み潰されて
   いた（gpr 側の根因。`XYO_NATIVE_NOVFW=1` で gpr+再利用が正しくなる
   ことで確認）。emit と同じ規則（invalidateVarFw の対象 op 一覧・
   inline 展開先頭での全クリア）で直線模倣し、転送読みを
   「count に数えない疑似使用」として interval だけ延長する。

2. **fence 接触候補は virgin レジスタ専有**（再利用も被再利用もしない）:
   fence 接点の値はレジスタ再利用（1 reg 多値）と組み合わさると誤
   コンパイルする。fast/slow ブランチを持つ fence op の機械語
   レイアウトと位置ベース interval の対応が再利用を許すと破綻する
   構造と推定されるが、正確な機序は未特定（下記「残課題」）。
   純粋チェーン同士の再利用は問題ないので維持。

3. **`xyo.list.item.num(.i)` の xmm 割付を除外**（保守的回避）:
   この op 種の f64 結果を xmm-LSA すると単独で誤コンパイルする
   （gpr を全て切り・再利用も切っても再現）。wt1（スロット write-
   through・レジスタ読み）では正しく、wt2（スロット読み）では壊れ、
   sym タグ省略（コピー/store elision 全停止）でも壊れることから、
   elision 起因でも単純な stale-read でもない。fast/tagged/slow の
   3 経路ブランチのどこかで def の実態と解析が食い違っていると
   推定されるが機序未特定のため、当該 op 種だけ xmm 割付から外す
   保守処置とした。`XYO_NATIVE_LSA_ITEMNUM_XMM=1` で A/B 可能。

## 検証結果（全てパス）

- execute fixtures（native eager）: 115/116, 326 assertions
  （既知の control-stop-all-leaks.sb2 のみ、ベースラインと同一）
- execute fixtures（LLVM build）: 115/116, 334 assertions
- execute fixtures（`XYO_NATIVE_LSA_FENCE=1` 強制）: 115/116, 336
- ユニット: x86_emit 73/73, test_lower_native 12/12, saikyo 22/22
- checksum parity（interp oracle 一致）:
  - sha256_16384 / sha256_65536 / micro_append_5000000 / fib_27 /
    quicksort_4000 / quicksort_200000 / bubblesort_500 / bubblesort_5000 /
    sieve_100000 / sieve_1000000 / mergesort_4000 / mergesort_200000 /
    collatz_2000 — nolsa/lsa-pure/lsa-fence 全組合せ一致
- パフォーマンスゲート: micro_append 3-5ms, fib_27 13ms（範囲内）

## ベンチ（hotspot、median-of-inner、min-of-5）

| bench | nolsa | pure | fence |
|---|---|---|---|
| sha256_16384 | 27.0 | 26.0 | 26.0 |
| sha256_65536 | 108.0 | 106.0 | 108.0 |
| quicksort_200000 | 123.0 | 124.0 | 124.0 |
| sieve_1000000 | 48.0 | 46.0 | 45.0 |

fence モードの速度向上はノイズレベル。sha256 のボトルネックは
boxed 演算の helper 往復そのものであり、f64 チェーンが各イテレーション
内で完結するためレジスタ昇格の恩恵が小さい。

## 既定化の判断: 非推奨（opt-in 維持）

正しさは全ゲートで確認できたが、virgin ルールと itemnum 除外は機序
未特定の回避であり、別のトリガ経路が残る可能性を否定できない。
性能向上も測定誤差程度で、既定化のリスクに見合わない。
`XYO_NATIVE_LSA_FENCE=1` で任意に有効化できる状態を維持する。

## 残課題（round 8 候補）

1. fence 再利用の正確な破綻機序の特定（fast/slow レイアウトと
   位置ベース interval の対応を機械語レベルで証明）。
2. `xyo.list.item.num(.i)` xmm def の誤コンパイル機序（wt2 で壊れ
   wt1 で直る非対称、elision 非依存）。
3. ループ phi（blockArg）の reg 昇格: LSA は phi を対象外で、
   quicksort/sha256 の主 phi 群は依然スロット経由。
4. `fence` 既定化は 1-2 の機序特定後に再検討。
