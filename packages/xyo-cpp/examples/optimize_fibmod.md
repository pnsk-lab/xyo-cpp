# xyo optimize サンプル（fib mod m）

[optimize_fibmod.sb3](optimize_fibmod.sb3) は warp 手続き `fib` 内で

```
repeat n {
  set t to (a + b) mod m
  set a to b
  set b to t
}
```

を実行し、`a=0, b=1, n=1e9, m=1e6` の結果 `fib(1e9+1) mod 1e6 = 937501`
をリスト `output` に出す。生成器は `tests/fixtures/gen_optimize_fibmod.py`。

```sh
python3 tests/fixtures/gen_optimize_fibmod.py examples/optimize_fibmod.sb3
./build/xyo optimize examples/optimize_fibmod.sb3 -o examples/optimize_fibmod.opt.sb3 --report
./build/xyo run examples/optimize_fibmod.opt.sb3 --print-list output
# → 937501
```

`--report`:

```
recurrence: 4 vars, d=5, n<=4503599627370496, n>=2 mod=vm
... recurrences: 1 ...
```

最適化後は法 `m` 付きの `(k+1)×(k+1)` 行列累乗（O(log n)）になる。
剰余同士の積が double の厳密整数範囲に収まるよう、定数法は
`2 <= m <= 2^26`、変数法は実行時ガード `2 <= m <= 2^26`、各状態変数は
`0 <= v < m` の整数であることを要求する。外れた場合は元の逐次ループへ
フォールバックする。n は `n <= 2^52` をガードし、固定ループ上限を持たない。
