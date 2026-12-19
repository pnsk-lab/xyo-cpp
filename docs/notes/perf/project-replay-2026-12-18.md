# scratch-bench projects suite 再現性・性能改善（2026-12-18 / 12-19）

## 最終結果（`XYO_JIT_BACKEND=native`、6/6 完走）

検証コマンド（ローカル。Linux の list-limit 問題は下記参照）:

```sh
XYO_JIT_BACKEND=native XYO_SCRATCH_LISTS=0 XYO_BIN=build/xyo \
  bun src/cli.ts --runtime xyo-cpp --suite projects --offline
```

`xyo-cpp (JIT (hotspot)): 6/6 replayed in full, 77,394 ms in total, 0 errors`

| project | 結果（native backend） |
|---|---|
| 318213127 | 10,415 ms (4 long frames) |
| 324569477 | 11,879 ms (4 long frames) |
| 475073453 Navier-Stokes | 231,792/231,792 ticks, 9,443 ms |
| 1201938491 Linux RISC-V | 593/593 ticks, 21,487 ms (59 long frames) |
| 1274137785 Game Boy | 3,099 ms (1 long frame) |
| 1312523445 Glue3D Maze | 479/479 ticks, 19,542 ms (76 long frames) |

直接確認では Glue3D は `XYO_GC_THRESHOLD` 未指定の既定でも
`479/479 ticks`（~19.5s）、Linux は `--list-limit` を付けなければ
`593/593 ticks`（~23.4s）で完走する。

### list-limit について（重要・未修正）

Linux の baked `1201938491.sb3` は `RISCV.RAM` に 67,108,864 要素を持つ。
scratch-bench の既定 launcher は `xyo play ... --list-limit 200000` を付けるが、
既存のロード経路は初期リストのロードにも `SList::push` の list-limit を通すため、
RAM が 200,000 要素で切り詰められ、起動直後の ROM ロードが
`replace item` で失敗して ROM がゼロのままになる。ゲストは不正命令で
trap し続け、ticks が進まない。

これは scratch-bench 側の launcher とロード時 list-limit の整合の問題で、
指示により xyo の list-limit 仕様・ローダは変更していない
（scratch-bench 開発者へ共有予定）。本検証は `XYO_SCRATCH_LISTS=0` で
`--list-limit` を外して確認した。他の 5 プロジェクトは 200,000 制限でも問題ない。

## native backend の主な修正

- `src/core/gc.cpp`: `Gc::alloc` のホットパスにあった `XYO_GC_TRACE` の
  `std::getenv` 呼び出しを削除（全文字列確保で環境変数検索していた）。
- `src/core/gc.hpp`: 自動 GC の下限を 8 MiB → 64 MiB に変更
  （`XYO_GC_THRESHOLD` で上書き可）。Glue3D の大量 cons 文字列ループで
  GC 回数を抑え、30s 予算内に十分な余裕を作る。
- `src/core/sstr.hpp` / `src/core/string_util.cpp` / `src/core/cast.cpp`:
  cons 文字列が数値リテラルになり得ない接頭辞を持つことをキャッシュする
  `numPrefixDefinitelyDead()` を追加し、`sstrCons` で左子から伝播。
  `cast::parseNumberStringUncachedRaw` が非数値文字列のために毎回
  cons 全体を flatten していた問題（Glue3D で 10GB 級のヒープ成長）を解消。
- `src/jit/rt_blocks.cpp`: `xyo_join` に string/string 専用 fast path
  （空文字列・短い結合・既定 Rope の cons 直接確保）を追加。
- `src/jit/native/lower_native_string.cpp` / `lower_native_internal.hpp` /
  `x86_emit.*`:
  - ASCII flat 文字列の `xyo.letterof` inline fast path（共有キャッシュ返却）。
  - 1 文字 needle + flat ASCII haystack の `xyo.strcontains` inline fast path。
  - 16bit ロード命令 `movZX16MR` を追加。
- `src/jit/native/lower_native_arith.cpp`:
  - add/sub/mul/div の slow path を inline `toNumber`（SStr numCache 経由）+
    SSE 演算に変更し、boxed 数値文字列で helper を呼ばないように。
  - mod の boxed 経路も inline 変換 + 整数 mod fast path に変更。
  - `xyo.round` を inline `jsRound` 展開（丸めヘルパ呼出しを削減）。
- `src/jit/native/lower_native_cmp.cpp`:
  - `xyo.lt`/`xyo.gt`/`xyo.eq` と `xyo.cmp.guarded` に、plain number に加え
    numState 1/4 のキャッシュ済み数値文字列を直接比較する fast path を追加。
- `src/jit/native/lower_native_control.cpp` / `lower_native.cpp`:
  - `xyo.all_at_once` の lowering（isWarp 保存・復元）。
  - `xyo.monitor` / `xyo.pen.setsize` / `xyo.snd.*volume` の lowering。
- `src/mlir/scratch_build.cpp`:
  - 手続き内の `stop this script` は手続きだけ終了して呼出し元へ戻る
    （空文字列を返す `xyo.procret`）に修正。従来の「スクリプト全体を巻き戻す」
    実装では Glue3D の Start が即終了していた。
  - 手続き内の `delete this clone` も許可。
- `src/jit/jit.cpp`: `scanScriptForever` の同期コンパイル上限を
  strong 8192 / weak 512 に調整し、同期判定結果をキャッシュ。一時的な
  `XYO_JIT_SCAN_TRACE` ログは削除。
- `src/jit/backend_native.cpp`: 一時的な `[native-addr]` デバッグ出力を削除。

## LLVM/HotSpot 側の既存変更（2026-12-18）

- `scanScriptForever` が呼び出し先手続きも辿るようにし、Linux の
  `0.Run Loop` / `RISCV.powerOn` を同期コンパイル対象へ。
- `LLVMBackend::layerMutex` で LLJIT の層操作を直列化し、同期/async
  コンパイル並走時の MC オブジェクト破損を解消。

## テスト

- `XYO_JIT_BACKEND=native xyo test refs/scratch-vm/test/fixtures/execute --jit eager`:
  115/116 files passed、326 assertions（既知の `control-stop-all-leaks.sb2` のみ失敗）。
- 同 LLVM eager: 115/116 files passed、325 assertions（同じ既知失敗）。
- scratch-bench projects suite: native 6/6 full, 0 errors（上記）。
