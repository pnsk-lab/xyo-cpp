# xyo optimize: sb3 静的オプティマイザ（2026-12-18）

`xyo optimize <in.sb3> [-o out.sb3]` を追加した。`rewriteSb3` のパイプラインを
拡張し、project.json を直接書き換える（アセットは zip からそのまま引き継ぐ）。

## パス（最強モードの既定）

1. **warp 化**: yield op を含まないループ持ち手続きを `warp="true"` にする
   （空ループのみの手続きは対象外。`--warp-min` 既定 2）。
2. **手続きインライン化**: 非再帰・`control_stop` なし・`procedures_return`
   なしの手続き呼び出しを展開する。
   - 引数リテラル／安定な純粋式（本体が参照変数・リストを書き換えず、
     手続き呼び出し・broadcast がない）のみ差し替え可能。
   - warp 手続き（ループあり）を非 warp 文脈へ展開すると yield が変わるため
     行わない。
   - 再帰（相互含む）は検出して除外。
3. **定数畳み込み**: 全入力がリテラルの `operator_*` を `cast`/`rt`/`jsnum` の
   共有実装で評価する。数値は有限整数のみ、真偽値は条件・and/or/not の
   オペランド（truthy 文脈）のみ畳む。
4. **ループ展開**: `control_repeat` の TIMES が定数（`jsRound` 後 0〜64）の
   **最内ループ**だけを 1 パスで展開する。本体 64 ブロック超・非 warp 文脈
   （`--unroll-non-warp` で解除）は対象外。入れ子の再帰展開はしない。
5. **一時変数インライン化**（従来）と **minify**（ID 短縮・到達不能削除・
   zip 再圧縮、既定 ON）。

展開は 1 ターゲット最大 30000 ブロック（`--max-blocks`）で打ち切る。

## 検証

- ユニット `tests/unit/test_optimize.cpp`（23 checks）: 0 引数／引数付き
  インライン、定数畳み込み、ループ展開、再帰除外、実行結果一致。
- execute フィクスチャ 71 件を `optimize` 後に `xyo test` で比較し、
  全件でアサーション結果が一致（warp 化の既定閾値を 2 にしたため空ループ
  手続きの scheduling も不変）。
- `algo_matmul.sb3`（2307 blocks）: 最内 `repeat 16` を展開、6300 ブロック
  程度・82KB の出力に収まる（旧試行の 3 万ブロック超・1.7MB は展開制限で解消）。

## オプション

`--no-warp` `--no-inline-temps` `--no-inline-procs` `--no-unroll`
`--no-fold` `--no-recurrence` `--no-minify` `--aggressive` `--unroll-non-warp`
`--warp-min N` `--unroll-limit N` `--unroll-body-limit N`
`--inline-limit N` `--max-blocks N` `--report`

## 線形漸化式の最適化（追記）

`control_repeat`（warp 文脈、または `--unroll-non-warp`）の本体が
`set`/`change` だけの整数係数アフィン更新（`set t = a+b; set a = b; set b = t`
など）なら、ガード付きの行列累乗 fast path へ変換する。

- **1 変数加算 `x += c`**: O(1) の `x + c*n` へ。`n>=1`、`n<=2^52/|c|`、
  `round(x)==x`、`abs(x)+|c|*n <= 2^52` を実行時ガードし、外れたら元ループへ。
- **多変数（最大 4 変数）**: `(k+1)x(k+1)` 拡張行列の 2 乗累乗を Scratch
  ブロックで生成。`n<=Nlimit`（飽和行列演算で求めた厳密整数範囲）と
  初期値の整数・`|v|<=256` をガードし、外れたら元ループへフォールバック。
  `raw copy`（`set a = b`）の型保持は、連鎖と `n` の下限（例: fib は `n>=2`）
  を解析して出力割当を決める。循環する raw copy は対象外。
- 生成する一時変数は `__xyo_rec_*`。`--no-recurrence` で無効化できる。
- 例: `examples/optimize_fib.sb3`（fib n=60 → 2504730781961、`recurrences: 1`）。
  単体テスト `tests/unit/test_optimize.cpp` に fib と `x += 3`（n=2,000,000、
  非整数フォールバック、n=0）を追加（35 checks）。

## 漸化式の mod m 対応（追記）

本体に `operator_mod`（除数は正の整数リテラルまたは読み取り専用変数）を含む
線形漸化式も対象にする。状態変数の最終更新がすべて `[0,m)` の剰余に収まる
ことを残余性解析で確認し、`(k+1)x(k+1)` 行列累乗全体を `mod m` で行う。

- 例: `t = (a+b) mod m; a = b; b = t`（fib mod m、`d = k+1`。m が変数の
  場合は m も状態ベクトルに含め `d = 5`）
- 実行時ガード: `n <= 2^52`、整数性、`m` が定数なら `2 <= m <= 2^26`、変数なら
  `2 <= m <= 2^26`、全状態変数が `0 <= v < m`。外れたら逐次へフォールバック
- `m <= 2^26` の根拠: 剰余同士の積 `(m-1)^2 < 2^52` で double 厳密整数。
  各積を `mod m` してから加算するので桁溢れしない。これより大きい法は
  変換を見送り逐次実行になる（安全側）
- サンプル: `examples/optimize_fibmod.sb3`（n=1e9, m=1e6 → 937501）。
  単体テスト `tests/unit/test_optimize.cpp` に定数法・変数法・範囲外法の
  フォールバックを追加（46 checks）。
