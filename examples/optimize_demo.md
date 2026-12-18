# xyo optimize サンプル（4x4 行列積）

`examples/optimize_demo.sb3` は `xyo optimize` の各変換を確認するための
Scratch プロジェクトです。生成器は `tests/fixtures/gen_optimize_demo.py`。

- `setup`: 行列 A/B を 16 要素に初期化する非 warp 手続き
  （optimize が warp 化し、`repeat 16` を展開）
- `matmul`: 3 重 `repeat 4` の行列積（warp）
- `addValue %s`: `acc` に引数を足す手続き（optimize がインライン化）
- 定数式 `(2 * 2) - (2 * 2)` と `1 - 1`（optimize が定数畳み込み）

## 実行

```sh
# 元のプロジェクト
./build/xyo run examples/optimize_demo.sb3 --frames 200 --print-list C

# 最適化（warp 化・手続きインライン・定数畳み込み・ループ展開・minify）
./build/xyo optimize examples/optimize_demo.sb3 -o examples/optimize_demo.opt.sb3 --report

# 最適化後も同じ行列積が出る
./build/xyo run examples/optimize_demo.opt.sb3 --frames 200 --print-list C
```

出力（16 要素）:

```
30
35
25
25
24
42
25
38
28
34
35
36
42
36
30
44
```

`--report` の例:

```
warp: MatMul 'setup' (17 blocks)
inline proc: 'addValue %s' (2 blocks)
unroll: control_repeat x16
unroll: control_repeat x4
optimize: ... (procedures: 3 scanned, 1 warped, 1 inlined; loops unrolled: 2, constants folded: 4)
```
