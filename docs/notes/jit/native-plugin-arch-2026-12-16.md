# native JIT lowering のカテゴリ分割とプラグインフック（2026-12-16）

対象: `src/jit/native/`（LLVM 非依存の x86-64 直接 lowering）。
目的: 複数のエージェントが**異なる最適化を並行して実験できる**よう、
`lower_native.cpp`（約 5000 行の単一ファイル）を機能カテゴリごとの
翻訳単位へ分割し、新しい最適化を本体に触れずに足せる最小の仕組みを
定める。これは純粋な構造リファクタであり、生成コードの意味論は一切
変えない（probe/emit 2 パスの一致も変えない）。

## 構造

```
src/jit/native/
  lower_native.hpp           公開 API（lowerNative）— 変更なし
  lower_native_internal.hpp  翻訳単位間で共有する全宣言:
                             Emitter 前方宣言ではなく x86_emit.hpp、
                             constexpr bits、Shared/Lowerer 構造体、
                             ヘルパ宣言（internCStr/keyOf/callWillInline）、
                             ランタイムヘルパの extern "C" 宣言、
                             カテゴリハンドラとメタ解析の宣言
  lower_native.cpp           中核（約 600 行）。probe/emit の 2 パス駆動、prologue/
                             epilogue・スロット配置・ABI（emitOneFunction）、
                             emitOp ディスパッチ、文字列プール、
                             inline/noStop/parfor 採番解析、lowerNative 本体
  lower_native_yield.cpp     yield 制御: loop_yield / warp_yield（spill/
                             reload ハンドオフ）/ stop / wait / wait_until /
                             bcastwait / empty_repeat
  lower_native_control.cpp   構造化制御フロー: if / while / repeat / forever
  lower_native_regalloc.cpp  ループ単位メタ最適化の解析: phi pin 優先度、
                             write-through xmm/gpr 割付、LSA（linear scan）
                             regalloc、hot-call 検出。ヒューリスティックの
                             実験はここだけを触ればよい
  lower_native_call.cpp      手続き ABI: xyo.call（lowering 時インライン
                             展開を含む）/ xyo.arg / xyo.procret / compat /
                             direct・direct.get
  lower_native_list.cpp      リスト op 全般（fast path 含む）
  lower_native_parfor.cpp    parfor: parfor.try の callsite ゲート、
                             本体関数 emit、pfctr/pfwrite
  lower_native_arith.cpp     算術: boxed 算術 fast path、.f/.i 算術、
                             mod（定数/実行時整数インライン）、round、mathop
  lower_native_cmp.cpp       比較: lt/gt/eq fast path、cmp.f、cmp.guarded、
                             cmp.i、int_exact_ok
  lower_native_conv.cpp      変換と論理: to_num/from_num/box.f/from_int/
                             to_int/truthy/boolval/and/or/not/select、const
  lower_native_vars.cpp      変数: getvar/setvar（ストア転送キャッシュ
                             varFw との相互作用を含む）
  lower_native_string.cpp    文字列: join（suffix 融合）/letterof/strlen/
                             strcontains、時計系（days2000/timer）
```

`Lowerer` のメンバである emit 系補助（ldI/stI/ldD/stD、pin 管理、
heal、edgeCopy 系、callSym、loadAsBits 等）はヘッダにインラインの
まま残す — これらは意味論の骨格であり、最適化実験で差し替える対象
ではない。

## 差し替えポイント（最適化の追加方法）

### 1. op 単位の emit 改善（fast path 追加・変更）

- 既存カテゴリの改善なら、該当カテゴリファイルだけを編集する。
  別カテゴリを触っている他エージェントと衝突しない。
- **新しいカテゴリや、本体を触らずに試したい fast path**は
  `native::registerOpHook` で登録する（宣言は internal ヘッダ、
  レジストリ実体は lower_native.cpp）:

  ```cpp
  // 実験用ファイル src/jit/native/lower_native_myexp.cpp（新規追加のみ、
  // CMake は GLOB_RECURSE なので編集不要）。
  namespace xyo::native {
  namespace {
  bool myExpHook(Lowerer& l, mlir::Op& op) {
      if (op.name != "xyo.add") return false;
      // ... emit または false
      return true;
  }
  const bool reg = registerOpHook(&myExpHook);
  } // namespace
  } // namespace xyo::native
  ```

  `emitOp` は組込みディスパッチの**前**に登録順でフックを試す。
  false を返した場合は次のフック/組込みへフォールスルーする。

  フックの契約（probe/emit 2 パスの一致を保つため必須）:
  - ハンドルするかどうかの判断は **emit を始める前**に行い、
    途中で bail しない（部分的に emit して false を返すと 2 パスが
    壊れる）。bail し得る形なら最初から組込みの failOp 相当にする。
  - 判断は op の name/attr/operand 型など IR だけの決定論的関数に
    する（probe と real で同じ経路を通る必要がある）。
  - 環境変数で有効/無効を切り替える場合も同じ関数で静的に読む
    （既存の XYO_NATIVE_* と同じパターン）。
  - 既存組込み op を横取りするときは、意味論が組込みと**完全に**
    一致するか、差分ベンチで正当化してから恒常化する。実験中は
    環境変数ゲート付きにして既定 off を推奨。

### 2. 関数/ループ単位のメタ最適化（regalloc・pin・インライン）

- 割付ヒューリスティックの実験: `lower_native_regalloc.cpp`。
  `computeLsaAlloc` / `computeXmmAlloc` / `computeGprAlloc` /
  `collectTopLevelDefs[I]` / `pinPriority` / `regionHasLoop` がここに
  ある。`XYO_NATIVE_LSA_FENCE` 等の既存 opt-in 環境変数の挙動は維持
  すること。
- lowering 時インラインの適格性: `lower_native.cpp` の
  `computeInlineEligibility`/`computeNoStop`（本体側。両者は全関数を
  見る全odule 解析なのでカテゴリ分割の対象外）。
- 構造化制御フローの emit 自体の実験: `lower_native_control.cpp`。
- probe/emit 両パスで同じ Lowerer メソッドが走るので、割付状態
  （`Lowerer::lsaGpr` 等）の決定は IR のみの関数でなければならない。

### 3. エンコーダレベル（シンボリックコピー追跡等）

- `x86_emit.hpp/.cpp` は共有資産。触る場合は他エージェントの差分を
  消さないこと（untracked ツリー）。peephole 系の実験はここに閉じる。

## 検証ゲート（この構造リファクタと今後の実験で共通）

1. `cmake --build build-native -j 4` と `cmake --build build -j 4`
2. `XYO_JIT_MEGA=0 ./build-native/xyo test refs/scratch-vm/test/fixtures/execute --jit eager` → 115/116・326 assertions
3. `./build/xyo test refs/scratch-vm/test/fixtures/execute` → 115/116・334 assertions
4. checksum parity: sha256_16384 / micro_append_5000000 / fib_27 /
   quicksort_4000 / bubblesort_500 で interp/native 一致
5. ベンチ悪化なし（micro_append 2-4ms、fib_27 12-16ms）

## 意図的にやらないこと

- 意味論必須の emit（prologue/epilogue、slot 配置、phi 解体、NaN
  正規化、ABI）は差し替え可能にしない。間違った差し替えは全スクリプト
  を壊すので本体固定とする。
- op カテゴリのランタイム設定による登録/発見（動的プラグイン）。
  コンパイル時決定論で十分であり、probe/emit 一致の保証を複雑にする
  だけなので採用しない。

## 検証結果（2026-12-16 実施）

分割後に全ゲートを通過:

- `cmake --build build-native -j 4` / `cmake --build build -j 4` ともに
  エラーなし（CMakeLists.txt の編集は不要 — XYO_JIT 有効時は
  `file(GLOB_RECURSE src/jit/*.cpp)` で新規ファイルが自動で拾われる。
  フック結線テスト用の一時ファイルを追加→ビルド→削除して確認済み）。
- execute フィクスチャ: native eager 115/116・326 assertions、
  llvm 既定 115/116・334 assertions（`control-stop-all-leaks.sb2` の
  1 件失敗は分割前からの既知のもので変化なし）。
- checksum parity: sha256_16384 / micro_append_5000000 / fib_27 /
  quicksort_4000 / bubblesort_500 の 5 件すべて interp/native で一致。
- ベンチ（native、min of 2）: sha256_16384 26ms、micro_append 2ms、
  fib_27 12ms、quicksort_4000 2ms、bubblesort_500 2ms —
  分割前（28/3/14/2/2ms）と同等か若干改善（コンパイラのレイアウト
  差の範囲）。
