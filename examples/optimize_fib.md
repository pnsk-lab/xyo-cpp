# xyo optimize サンプル（漸化式）

[optimize_fib.sb3](optimize_fib.sb3) は warp 手続き内で

```
repeat n { set t to a + b; set a to b; set b to t }
```

を実行し、`a=0, b=1, n=60` の結果 `b = fib(61) = 2504730781961` を
リスト `output` に出す。生成器は `tests/fixtures/gen_optimize_fib.py`。

```sh
./build/xyo run examples/optimize_fib.sb3 --print-list output
./build/xyo optimize examples/optimize_fib.sb3 -o examples/optimize_fib.opt.sb3 --report
./build/xyo run examples/optimize_fib.opt.sb3 --print-list output
```

`--report` の例:

```
recurrence: 3 vars, d=4, n<=61, n>=2
... recurrences: 1 ...
```

最適化後はガード付き行列累乗（O(log n)）になり、ガード条件
（`n` が 2..61、a/b/t が整数で |値|<=256）を外れた場合は元の逐次ループへ
フォールバックする。インタプリタ実行（`--jit=off`）でも同じ結果になる。
