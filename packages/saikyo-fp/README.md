# SAIKYO-FP

Project SAIKYO の解析ライブラリから、IEEE-754 binary64 の等価性証明・
ループ不変式・最適化証明に必要なモジュールだけを切り出した、
外部依存なし・ヘッダオンリーの C++20 ライブラリです。

xyo-cpp の `third_party/saikyo` に vendored されていたヘッダのうち、
浮動小数点最適化の基盤部分を抽出したものです。現在は xyo-cpp モノレポの
`packages/saikyo-fp` として統合されています。

## 含まれるモジュール

- `spectrum.hpp`, `zdd.hpp`, `ieee.hpp`: IEEE-754 binary64 の厳密モデルと
  判定図（ZDD）
- `engine.hpp`: 浮動小数点式の Arena / 評価 / 領域分割証明
- `fp_algebra.hpp`, `fp_symbolic.hpp`, `fp_proof.hpp`: 単一丸め多項式代数、
  SAT/SMT 向けビットブロースト FP 式、完全 binary64 証明
- `cdcl.hpp`, `hybrid.hpp`: 非負整数部分集合の CDCL/CEGAR 証明
- `analysis.hpp`, `flow.hpp`, `recurrence.hpp`, `closed.hpp`,
  `invariants.hpp`, `piecewise.hpp`, `saturation.hpp`:
  縮約積解析、簡単な副作用なしプログラム言語、漸化式・閉形式・
  多項式不変式・区分多項式・等式飽和による最適化候補の証明
- `word.hpp`, `lut.hpp`: 上記の SAT 回路・ビットブローストが使う
  汎用の語回路・LUT 基盤
- `codegen.hpp`: 実行時ドメインガードと検証済み式の C++ 生成
- `saikyo_api.hpp`: ホスト向けの FP 専用 API

## 含めなかったもの

`collatz.hpp`、`modular.hpp`、`affine.hpp`、`crc_lifting.hpp`、
`scratch_numeric.hpp`、`word_io.hpp`、`program_search.hpp` は、
浮動小数点固有の最適化基盤ではないため、この抽出には含めていません。
`saikyo_api.hpp` からも対応する API を除いています。

## 使い方

```cpp
#include "saikyo_api.hpp"

using namespace saikyo;

auto program = flow::parse(
    "for i in 0..w {y=y+x*x; x=x+1;} return y;");
auto inputs = analysis::integer_inputs(0, 0);
inputs[3] = analysis::box(0, 300000);

auto cert = api::analyze_polynomial_loop(program, inputs);
if (cert.proved) {
    // cert.count / cert.output に反復回数と出力の多項式証明が入る。
    // 実行時は入力が cert.inputs の範囲・合同式を満たすか検査して使う。
}
```

CMake から使う場合:

```cmake
add_subdirectory(third_party/saikyo-fp)
target_link_libraries(your_target PRIVATE saikyo::fp)
```

ビルド・テスト:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 4
ctest --test-dir build --output-on-failure
```

## CLI

`saikyo-fp` CLI の仕様は [docs/cli.md](docs/cli.md) を参照してください。
既定でビルドされ、`SAIKYO_FP_BUILD_CLI=OFF` で無効化できます。

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 4
./build/saikyo-fp expr prove --lhs 'x+x' --rhs '2*x' --grid x=-100:100:0
./build/saikyo-fp loop analyze program.sai --method polynomial --int w=0:300000
```

## 注意事項

- 解析専用ライブラリです。ホスト IR の書き換えやネイティブコード生成は
  行いません（`codegen.hpp` は証明済みガードと式の C++ 出力のみ）。
- 例外を使用するため、ホストが `-fno-exceptions` でビルドする場合は
  別の翻訳単位に隔離して例外を境界で捕まえてください。
- `verify` は同じ解析器による再実行であり、独立した形式証明カーネルでは
  ありません。証明書は必ず元の入力条件・仮定とともに実行時ガードへ
  変換してください。
- 丸めは round-to-nearest ties-to-even、NaN は正準 quiet NaN を前提と
  します。
