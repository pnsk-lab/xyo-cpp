# saikyo-fp CLI 設計

この文書は `packages/saikyo-fp` の CLI の設計です。`v1` の範囲は
`tools/saikyo-fp/` に実装済みで、`tests/cli_smoke.cmake` で検証しています。

## 1. 目的

- `saikyo-fp` の解析・証明機能を、ビルド済み C++ を書かずにコマンドラインから使えるようにする。
- xyo-cpp の開発・デバッグ・CI から、証明結果・反例・ガード・ループ証明を機械可読に取得できるようにする。
- 既存の Project SAIKYO 付属 CLI（`saikyo`, `saikyo-fp`, `saikyo-hybrid`,
  `saikyo-recurrence`, `saikyo-closed` など）を、1 本の `saikyo-fp` に統合する。
- LLVM・実行エンジン・外部 JSON ライブラリに依存しない。

## 2. 非ゴール（v1）

- ホスト IR（Scratch / xyo IR / MLIR）の読み書き。
- 証明書のファイル直列化と、保存済み証明書の独立検証。
- 対話 REPL、stdin からのストリーム入力。
- 実行時コードの JIT 生成（`expr emit` の C++ 文字列出力まで）。
- `packages/saikyo-fp` から除外した `collatz` / `modular` / `word` / `lut` /
  `program_search` 系の専用 CLI。
- `hybrid` の低レベル専用 CLI（`expr prove --int` の内部フォールバックとして使う）。

## 3. 起動形式と共通規約

```text
saikyo-fp <group> <command> [options]
saikyo-fp help [group command]
saikyo-fp version
```

コマンドはグループ形式にする。

| グループ | コマンド | 対応する主な API |
| --- | --- | --- |
| `expr` | `prove` | `engine::prove` / `analysis::prove` / `fp::prove` |
| `expr` | `optimize` | `engine::optimize` / `analysis::optimize` |
| `expr` | `guard` | `saturation::infer_guard` |
| `expr` | `classify` | `engine::classify` |
| `expr` | `emit` | `codegen::emit` |
| `program` | `prove` | `flow::prove` |
| `program` | `classify` | `flow::classify` |
| `loop` | `analyze` | `closed` / `recurrence` / `invariants` / `piecewise` |
| `loop` | `partition` | `piecewise::partition` |

### 3.1 式・プログラムの指定

```text
--lhs EXPR --rhs EXPR                 式を直接指定
--lhs-file FILE --rhs-file FILE       flow::Program（.sai）を指定
--expr EXPR                           optimize 用の単一式
--program-file FILE                   loop 用のプログラムファイル
```

- 式は `engine.hpp` の式文法（変数 `x`,`y`,`z`,`w`、整数定数、`+ - * ^`）で解釈する。
- 式は先頭が `-` や `--` になり得るため、位置引数ではなく `--lhs`/`--rhs`/`--expr` を使う。
- ファイルは UTF-8 として読み、`flow::parse` に渡す。読み込み・構文エラーは終了コード 2。
- 空文字列、未知の変数、重複したドメイン指定はエラー。

### 3.2 入力ドメイン

ドメインは変数ごとに指定する。**少なくとも 1 つのドメインオプションが必要**で、
指定しなかった変数は `0` の一点（`grid = 0:0:0`、`int = box(0,0)`）として扱う。

```text
--grid VAR=LO:HI:Q
    dyadic grid。値は LO..HI の整数 k に対する k * 2^Q。
    engine/flow/recurrence/closed 用。

--int VAR=LO:HI[:RESIDUE:MODULUS]
    analysis の整数ドメイン（範囲 + 合同式）。
    RESIDUE/MODULUS を省略した場合は合同条件なし（residue=0, modulus=1）。
    analysis/invariants/piecewise/guard 用。
```

例:

```sh
--grid x=-3:3:0 --grid y=-3:3:0
--int x=0:1000:1:4 --int w=0:300000
```

- `--grid` は `Grid{lo,hi,q}` にそのまま対応する。`validate()` と同じ範囲検査を行う。
- `--int` は `analysis::box(lo, hi, residue, modulus)` に対応する。
- 同一変数の重複指定はエラー。
- `--grid` と `--int` は同じドメイン指定として混在させない。例外は
  `loop analyze --method auto`（後述）のみ。
- `--grid`/`--int` の指定が 1 つもない証明系コマンドは、暗黙の全変数一点証明を防ぐためエラーにする。

### 3.3 証明方式の選択

`expr prove` はドメイン指定で方式を選ぶ。

| 指定 | 使用 API | 意味 |
| --- | --- | --- |
| `--grid` | `engine::prove` | 指定 dyadic grid 上での式等価性。反例入力は f64 bits。 |
| `--int` | `analysis::prove` | 整数範囲・合同式上の縮約積証明。必要なら CEGAR / full-f64 にフォールバック。 |
| `--full-fp` | `fp::prove` | 全 binary64 領域（`--finite` で有限のみ）の証明。 |

`--full-fp` は `--grid`/`--int` と併用できない。`--finite` と `--sat-only` は
`--full-fp` のときだけ有効。

### 3.4 終了コード

| コード | 意味 |
| --- | --- |
| 0 | 目標達成（`PROVED`、改善候補あり、全 SAFE、完全ガード、`emit` 成功など） |
| 1 | 反証・BAD（`DISPROVED`、BAD 入力が 1 つ以上） |
| 2 | 引数・入力・I/O・内部エラー |
| 3 | `UNKNOWN` / 不完全 / 改善なし（証明できなかったが反証でもない） |

`classify` 系は BAD が 1 つでもあれば 1、BAD がなく UNKNOWN があれば 3、全て SAFE なら 0。
エラー時は標準エラーへ `error: ...` を出し、部分的な成功出力は出さない。

### 3.5 出力と再現性

- 既定はテキスト（`key: value` 行）。結果は標準出力、診断は標準エラー。
- `--json` で 1 個の JSON オブジェクトを標準出力へ出す。`expr emit` は
  C++ ソースを出力するため `--json` を持たない（`--output FILE` でファイル出力可）。
- 実行時間は既定で出力しない。`--time` 指定時だけ `elapsed_ms` を追加する。
  既定出力は同じ入力とライブラリ設定に対して決定的にする。
- 数値は `std::to_chars` 等のロケール非依存な方法で出力する。
- 起動時に丸めモードを `FE_TONEAREST` に設定する（ライブラリの前提に合わせる）。
- ライブラリの予算はすべて決定的なカウンタ上限であり、wall-clock タイムアウトは
  v1 では提供しない。

### 3.6 共通オプション

| オプション | 対象 | 既定 | 意味 |
| --- | --- | --- | --- |
| `--json` | 証明・解析系 | off | JSON 出力 |
| `--time` | 全体 | off | `elapsed_ms` を出力 |
| `--quiet` | 全体 | off | テキストの統計を省略し、status のみ |
| `--help` | 全体 | - | 用法を表示して終了 0 |
| `--budget N` | 各コマンド | API 既定 | 証明・探索の決定的予算 |
| `--sat-budget N` | `--int` 系 | 0 | SAT/CEGAR の作業予算（0 は無効） |

`--budget` の対応先はコマンドごとに明記する。未対応のオプションを渡した場合はエラー（終了コード 2）。

## 4. コマンド詳細

### 4.1 `expr prove`

```text
saikyo-fp expr prove --lhs EXPR --rhs EXPR (--grid ... | --int ... | --full-fp)
                     [--budget N] [--max-regions N] [--passes N] [--sat-budget N]
                     [--finite] [--sat-only]
```

- `--grid`:
  - `engine::prove(a, p, q, domain, budget, max_regions)`。
  - 既定 `--budget 100000`、`--max-regions 1024`。
- `--int`:
  - `analysis::Request{left,right,inputs}` → `analysis::prove`。
  - 既定 `--passes 64`、`--sat-budget 0`。
- `--full-fp`:
  - `fp::prove(a, p, q, finite, budget, sample, math)`。
  - 既定 `--budget 50000000`。`--sat-only` は `sample=false, math=false`。
- `--budget`/`--max-regions` は `--grid` 用、`--passes`/`--sat-budget` は
  `--int` 用、`--budget`/`--finite`/`--sat-only` は `--full-fp` 用。方式に
  対応しないオプションを渡すとエラーにする。
- 出力: `status`, `method`, `reason`, 各エンジンの `stats`、`DISPROVED` なら `witness`。
- 終了コード: proved=0 / disproved=1 / unknown=3。

### 4.2 `expr optimize`

```text
saikyo-fp expr optimize --expr EXPR (--grid ... | --int ...)
                        [--budget N] [--passes N] [--sat-budget N]
```

- `--grid`: `engine::optimize(a, root, domain, limit)`。
  - `--budget` は探索候補数上限（既定 256）。
- `--int`: `analysis::Request{left=right=root, inputs}` → `analysis::optimize`。
  - `--budget` は探索予算（既定 128）。`--passes`/`--sat-budget` は内部証明に渡す。
- 出力: `status`（`improved` / `no_improvement`）、`original`, `optimized`, `cost_before`,
  `cost_after`。`--grid` 版は `explored`, `accepted` も出力する。
- 終了コード: improved=0 / no_improvement=3。
- v1 の `--int` は `analysis::optimize` を使う。e-graph の `saturation::Session` は
  将来 `expr saturate` として追加する。

### 4.3 `expr guard`

```text
saikyo-fp expr guard --lhs EXPR --rhs EXPR --int ...
                    [--max-regions N] [--depth N] [--residue-bits N] [--sat-budget N]
```

- `saturation::infer_guard(a, request, GuardLimits)`。
- 既定 `--max-regions 96`、`--depth 8`、`--residue-bits 2`、`--sat-budget 0`。
- 出力: `complete`, `safe` 領域数, `unknown` 領域数, `checks`, 各 `safe` 領域の
  `x/y/z/w` の範囲・合同式（`unknown` 領域は件数と要求の要約）。
- 終了コード: `complete && !safe.empty()` なら 0、それ以外は 3。

### 4.4 `expr classify`

```text
saikyo-fp expr classify --lhs EXPR --rhs EXPR --grid ...
```

- `engine::classify(a, p, q, domain)`。v1 は dyadic grid のみ。
- 出力: `grid_size`, `safe`, `bad`, `unknown`（engine classify は unknown なし）, `zdd_nodes`。
- 終了コード: bad>0 なら 1、bad=0 なら 0。
- 整数ドメインの低ビット分類（`analysis::classify` の残差クラス）は v1 では
  `expr guard` で代替し、専用 `expr residues` は拡張候補とする。

### 4.5 `expr emit`

```text
saikyo-fp expr emit --lhs EXPR --rhs EXPR --grid ... [--output FILE]
```

- `codegen::emit(a, p, q, domain)` を呼び、`can_optimize(...)` ガード付きの
  `original` / `optimized_unchecked` / `evaluate` を出力する。
- `--output FILE` がなければ標準出力。`-` は標準出力。
- 出力は C++ ソースそのもの。`--json` は受け付けない。
- 証明できない場合は終了コード 3、入出力・構文エラーは 2。

### 4.6 `program prove` / `program classify`

```text
saikyo-fp program prove --lhs-file A.sai --rhs-file B.sai --grid ... [options]
saikyo-fp program classify --lhs-file A.sai --rhs-file B.sai --grid ...
```

- `program prove` は `flow::prove(p, q, domain, Limits)`。
  - `--regions`（1024）、`--steps`（8192）、`--nodes`（8192）、`--unroll`（256）。
- `program classify` は `flow::classify(p, q, domain, budget)`。
  - `--budget`（65536）は列挙グリッド上限。
- 出力は engine 版と同様（status / stats / witness / grid_size / bad / unknown など）。
- `program prove` の終了コードは proved=0 / disproved=1 / unknown=3。
- `program classify` の終了コードは BAD>0 なら 1、BAD=0・UNKNOWN>0 なら 3、全て SAFE なら 0。

### 4.7 `loop analyze`

```text
saikyo-fp loop analyze FILE
    --method auto|closed|recurrence|polynomial|piecewise
    [--grid ...] [--int ...]
    [--budget N] [--intervals N] [--phases N]
    [--discover-degree N] [--eval x=...,y=...,z=...,w=...]
```

方式ごとの入力ドメインと API:

| `--method` | 必要なドメイン | API | 主なオプション |
| --- | --- | --- | --- |
| `closed` | `--grid` | `closed::Compiled` / `certify` | `--budget`（4096） |
| `recurrence` | `--grid` | `recurrence::certify` / `extract` | なし（固定上限） |
| `polynomial` | `--int` | `invariants::certify` | `--budget`（4096） |
| `piecewise` | `--int` | `piecewise::certify` | `--intervals`（20000）, `--phases`（64） |

- `--method auto`:
  - `--grid` があれば `closed` → `recurrence` の順に試す。
  - `--int` があれば `polynomial` → `piecewise` の順に試す。
  - 両方指定された場合は `closed` → `recurrence` → `polynomial` → `piecewise` の順。
  - 最初に proved になった方式を採用し、`method` フィールドで返す。すべて UNKNOWN なら 3。
- `polynomial` では `--discover-degree N`（既定 3）で `invariants::discover` も実行し、
  conserved/equations の件数を出力する。式自体の文字列表示は v1 では統計のみとし、
  `--print-formula` は拡張候補とする。
- `--eval`: 変数をカンマ区切りで与え、証明書の参照評価を実行する。
  未指定変数は 0。値は既定で整数として解釈し、証明済みの結果と一致すれば
  `eval: <value>` を出力する。証明ドメイン外・負のゼロ・非整数は評価失敗（終了コード 3）。
  `--eval` は証明が成功した場合のみ有効。
- 出力: `status`, `method`, `reason`, `max_iterations`, 方式別の統計
  （closed: `period`,`degree`,`splits`、recurrence: `blocks`,`matrix_period`,
  polynomial: `max_order`,`intervals`,`splits`,`invariants`、piecewise: `phases` 数）、
  必要なら `eval`。
- 終了コード: proved=0 / unknown=3。closed/recurrence/polynomial/piecewise は
  反例を返さないため、このコマンドでは 1 を使わない。

### 4.8 `loop partition`

```text
saikyo-fp loop partition FILE --int ...
    [--boxes N] [--intervals N] [--phases N]
```

- `piecewise::partition(program, inputs, PartitionLimits)`。
- 既定 `--boxes 128`、`--intervals 20000`、`--phases 64`。
- 出力: `complete`, `visited`, `proved`, `unknown`, 各領域の入力範囲（必要なら `--json`）。
- 終了コード: `complete` なら 0、不完全なら 3。

## 5. 出力スキーマ

### 5.1 テキスト

例:

```text
status: PROVED
method: reduced product
regions: 12
checks: 3
```

- `status` は大文字（`PROVED` / `DISPROVED` / `UNKNOWN` / `IMPROVED` /
  `NO_IMPROVEMENT` / `SAFE` / `BAD` / `COMPLETE` / `INCOMPLETE`）。
- `witness` は `x=0x... y=0x...` の 64-bit ビット列。`lhs`/`rhs` の評価ビットも
  分かる場合は併記する。
- 出力行の順序は固定。`--time` を付けた場合だけ最後に `elapsed_ms: <double>` を追加する。

### 5.2 JSON

スキーマ名は `saikyo-fp.cli.v1`。

```json
{
  "schema": "saikyo-fp.cli.v1",
  "command": "expr.prove",
  "status": "proved",
  "method": "reduced product",
  "reason": "",
  "domain": {
    "kind": "int",
    "vars": {
      "x": {"lo": 0, "hi": 1000, "residue": 1, "modulus": 4}
    }
  },
  "stats": {
    "passes": 3,
    "updates": 12,
    "backward": 2,
    "crt": 4
  },
  "witness": null,
  "result": null
}
```

- トップレベルは `schema`, `command`, `status`, `method`, `reason`, `domain`, `stats`,
  `witness`, `result` を基本とし、`--time` 時のみ `time_ms` を追加する。
- `witness` の入力は `"0x..."` の 16 桁小文字 hex 文字列。
- 128-bit 係数など JSON の数値精度を超え得る値は 10 進文字列で出力する。
- `status` はコマンドの主結果（`proved` / `disproved` / `unknown` / `improved` /
  `no_improvement` / `safe` / `bad` / `complete` / `incomplete` / `error`）。
- `stats` と `result` はコマンド固有。キーの追加は schema v1 内で許容し、
  既存キーの改名・意味変更は schema バージョンを上げる。
- エラー時も `--json` なら 1 個の JSON を標準出力へ出し、`status: "error"` と
  `error: {"kind": "usage"|"input"|"io"|"internal", "message": "..."}` を含める。
  標準エラーへの診断は併用してよい。

## 6. 旧 CLI との対応

| 旧 CLI | 新 CLI |
| --- | --- |
| `saikyo prove P Q ...` | `saikyo-fp expr prove --lhs P --rhs Q --grid ...` |
| `saikyo optimize P ...` | `saikyo-fp expr optimize --expr P --grid ...` |
| `saikyo classify P Q ...` | `saikyo-fp expr classify --lhs P --rhs Q --grid ...` |
| `saikyo emit P Q ...` | `saikyo-fp expr emit --lhs P --rhs Q --grid ...` |
| `saikyo prove-program A.sai B.sai ...` | `saikyo-fp program prove --lhs-file A.sai --rhs-file B.sai --grid ...` |
| `saikyo classify-program A.sai B.sai ...` | `saikyo-fp program classify ...` |
| `saikyo-fp P Q [--finite] [--sat-only]` | `saikyo-fp expr prove --lhs P --rhs Q --full-fp [--finite] [--sat-only]` |
| `saikyo-recurrence file.sai ...` | `saikyo-fp loop analyze file.sai --method recurrence --grid ...` |
| `saikyo-closed file.sai ...` | `saikyo-fp loop analyze file.sai --method closed --grid ...` |
| `saikyo-hybrid P Q ...` | v1 では公開しない（`expr prove --int` の内部 CEGAR フォールバック） |

## 7. 実装構成

```text
packages/saikyo-fp/
  CMakeLists.txt
  tools/saikyo-fp/
    main.cpp             エントリ、丸めモード設定、例外境界
    cli.hpp / cli.cpp    引数解析、ドメイン解析、出力、ディスパッチ
    json.hpp             JSON 出力ヘルパ
    commands_expr.cpp    expr prove/optimize/guard/classify/emit
    commands_program.cpp program prove/classify
    commands_loop.cpp    loop analyze/partition
  tests/cli_smoke.cmake  CTest 用の入出力・終了コード検証
```

CMake:

```cmake
option(SAIKYO_FP_BUILD_CLI "Build the saikyo-fp CLI" ON)
if(SAIKYO_FP_BUILD_CLI)
  add_executable(saikyo-fp tools/saikyo-fp/main.cpp ...)
  target_link_libraries(saikyo-fp PRIVATE saikyo_fp)
  target_compile_features(saikyo-fp PRIVATE cxx_std_20)
  # saikyo_fp の interface flags（-fno-fast-math -ffp-contract=off）を継承
  install(TARGETS saikyo-fp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
```

- 既存のヘッダオンリーライブラリ (`saikyo_fp`) は変更せず、CLI を別ターゲットにする。
- xyo-cpp から `add_subdirectory` する場合は `SAIKYO_FP_BUILD_TESTS=OFF` と
  `SAIKYO_FP_BUILD_CLI=OFF` を既定にし、必要なときだけ CLI を有効化する。
- CLI 自身は `saikyo_api.hpp` だけでなく、必要な公開ヘッダ
  (`engine.hpp` / `flow.hpp` / `codegen.hpp` / `saturation.hpp` など) を直接使う。
- 出力は stdout を最後までバッファしてから書き、JSON の途中出力を防ぐ。

## 8. テスト方針

- `tests/cli_smoke.cmake` に CTest 用の検証スクリプトを置き、
  終了コード・stdout の正規表現・JSON の必須キーを検証する。
- 代表ケース:
  - `expr prove --grid` の PROVED / DISPROVED / UNKNOWN。
  - `expr prove --full-fp --finite` と `--sat-only`。
  - `expr prove --int` の reduced product と CEGAR フォールバック。
  - `expr optimize --grid` / `--int` の改善あり・改善なし。
  - `expr guard --int` の完全/不完全ガードと残差クラス。
  - `expr classify --grid` の SAFE/BAD。
  - `program prove` の分支プログラム例。
  - `loop analyze --method polynomial --eval`（`examples/` の `.sai` を利用）。
  - `loop partition` の complete / incomplete。
  - 不正引数・未知変数・重複ドメイン・I/O エラーで終了コード 2。
  - `--json` の必須キー、`--time` なしでは同一入力で出力が一致すること。
- `--time` の値以外はゴールデン比較できるようにする。

## 9. 将来の拡張

- `expr saturate`: `saturation::Session` の e-graph 飽和と候補列挙。
- `expr residues`: `analysis::classify` による低ビット残差クラス分類。
- `--assume 'EXPR=LO:HI[:R:M]'`: 経路仮定を `analysis::Request::assumptions` に渡す。
- 証明書の直列化と `verify` コマンド（保存済み証明書の再実行検証）。
- `--print-formula`: polynomial / piecewise の多項式・フェーズ式の人間向け表示。
- stdin 入力 (`-`) と複数ファイルの一括処理。
