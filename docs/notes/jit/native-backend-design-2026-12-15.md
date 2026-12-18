# 自前 x86-64 JIT バックエンド設計（LLVM 非依存化）

2026-12-15。目的: JIT compile 経路から LLVM を取り除く。正しさ優先、速度は後段。

## 動機と方針

LLVM 依存は ORC JIT・O2 パイプライン・コルーチン lowering・AOT オブジェクト出力にまたがる。
一方で `src/mlir/` の xyo dialect は **LLVM API を一切含まない自前 SSA IR** で、
`lower_llvm.cpp` だけが LLVM への出口になっている。つまり lowering を差し替えれば
compile 経路の LLVM は理論上除去できる。

方針:

- **xyo dialect → x86-64 機械語の直接 lowering**（`lower_llvm.cpp` の構造を踏襲した自前版）
- 既存の `JitBackend` 契約（`src/jit/backend.hpp`、LLVM 型を含まない）に実装を追加するだけ。
  既存 LLVM バックエンドは残し、**`XYO_JIT_BACKEND=native|llvm`（既定 llvm）で切替**。
  native が compile に失敗したら契約通り nullptr → interp フォールバックなので、
  部分対応のまま育てられる。
- LLVM 固有の後処理（mega fusion / stackless coroutine / OSR / AOT オブジェクト出力）は
  初期は対象外。`prepareAsync`/`compileNumeric`/`compileMegaDispatch`/`compileMegaYieldBatch`/
  `addObjectFile`/`lookupSymbol` は既定（nullptr/false）のまま。
- mayYield=true のスクリプトは既存の Fiber 実行モデル（LLVM 非依存）に乗る。

## 構成

```
src/jit/native/
  x86_emit.hpp/.cpp    x86-64 命令エンコーダ（REX/ModRM/SIB/disp 選別、rel32 fixup）
  exec_mem.hpp/.cpp    実行可能メモリ（mmap RWX → finalize で RX、または W^X）
  regalloc.hpp/.cpp    線形スキャンではなくまずは簡易な vreg→スタックスロット+即値reload
                       （正しさ優先。後で線形スキャンへ）
  lower_native.hpp/.cpp  xyo dialect Module → 機械語
  backend_native.cpp   JitBackend 実装（compile: buildScriptFromBlocks →
                       runStandardPipeline → lowerNative → CompiledScript）
```

## コンパイルパイプライン

1. `mlir::buildScriptFromBlocks(source)` — ir::ScratchCompilationUnit から xyo dialect Module を構築
2. `mlir::runStandardPipeline` — canonicalize/CSE/DCE/数値昇格（LLVM 非依存）
3. `lowerNative(module)` — 以下の lowering:
   - 型: `!xyo.value` は NaN-boxed i64（レジスタ/スタック）、`!xyo.f64` は xmm または
     GPR ビット保持、`!xyo.bool` は i1 相当（byte）、`!xyo.ctx` はポインタ
   - 構造化制御フロー（xyo.if/while/repeat/forever）は region を再帰的に辿って
     ラベル+分岐へ展開。block argument は「合流点での move」で実現（phi 解体と同型）
   - boxed 算術は f64 fast path + NaN 正規化（lower_llvm.cpp:3723-3888 の意味論を踏襲）
   - helper 呼出しは `mov rax, imm64; call rax`（同一プロセス内、シンボル解決機構は不要。
     アドレスはコンパイル時に kRtSymbols 相当の表から取得）
   - JitCtx フィールドは offsetof(JitCtx, ...) で直接 load/store（ABI 契約、jit.hpp）
4. emit したバイト列を ExecMem へ書き込み、finalize。entry アドレスを CompiledScript::entry に。

## ABI

- entry: `void (JitCtx*)` — rdi = ctx。prologue で callee-saved（rbx, rbp, r12-r15）を
  使用分だけ保存。fiber 上で動く場合も fiber スイッチは xyo_yield 内部で完結するので、
  生成コード自体は普通の SysV 関数でよい。
- 手続き ABI: `(JitCtx*, a0..aN)` レジスタ直渡し（codegen 内閉鎖のため自由に決めてよい）。
  初期は手続きの機械語呼出しは未対応でもよい（compat 経由に落とす）。
- `mayYield` の判定は生成 op に yield 点が含まれるかで行う。
  **漏れると fiber==nullptr で yield → SEGV**（既知の罠）。初期は保守的に
  yield の可能性がある op（loop_yield/forever/wait 系/compat.call）が 1 つでもあれば
  mayYield=true にする。

## 数値意味論の必須事項

- NaN 正規化: 生 NaN を生む全演算後は numCanonical（kNan に揃える）。怠ると isNumber が壊れる。
- `to_num` は全経路で NaN→0（Scratch Cast.toNumber）。
- 変数スロット: entry 先頭で xyo_varslot_init、以後 Variable::value 直接 load/store。

## 段階計画

- Phase 1: emit 基盤（x86_emit + exec_mem）+ hex 検証テスト ← 進行中
- Phase 2: 最小 lowering（const/算術.f/getvar/setvar/repeat/if/直列）で
  「warp 中の算術ループ」が native JIT で動く。未対応 op は compile 失敗 → interp へ。
  検証は小さな自作 sb3 + ユニットテストで interp との結果一致を見る。
- Phase 3: カバレッジ拡大（比較・文字列・リスト・手続き呼出し）を execute フィクスチャで
  順に確認。`XYO_JIT_BACKEND=native ./build/xyo test refs/scratch-vm/test/fixtures/execute`。
- Phase 4: レジスタ割付改善（線形スキャン）、手続き ABI、yield 精度。
- Phase 5（長期）: LLVM リンクなしビルド（XYO_JIT=ON かつ LLVM 無し）を CI に追加し、
  LLVM を完全に外したリリースを可能にする。AOT/オブジェクト出力は ELF ライタが必要で別タスク。

## 進捗（2026-12-15 時点）

- Phase 1 完了: x86_emit + exec_mem、73 checks（hex 一致 + mmap 実機実行）。
- Phase 2 完了: lower_native.cpp（xyo dialect → x86-64）+ backend_native.cpp。
  - 正しさ優先の設計: 全 SSA 値は rbp 相対スタックスロット、rbx=ctx、r15=yield カウンタ、
    16B アライン frame、phi は temp 経由の並行コピー。プローブパスでスロット配置を決定。
  - 切替: `XYO_JIT_BACKEND=native`（既定は従来通り LLVM）。backend_llvm.cpp の
    kRtSymbols を `xyo::xyoRtSymbolLookup` として公開して native 側から参照。
  - 対応 op: const 系、boxed/.f/.i 算術、mod/round/mathop、比較、truthy 系、select、
    getvar/setvar、yield 系、stop/procret、if/while/repeat/forever、direct（≤5引数）、
    wait、join/letterof/strlen/strcontains。
  - 検証: execute fixtures 115/116・326 assertions（interp と完全 parity。
    control-stop-all-leaks.sb2 は interp でも落ちる既知のもの）。
    チェックサム一致: collatz_until_20 / fib_27 等。
  - 学んだ罠: スロットが [rbp-8] 始まりで push した callee-saved を潰す（[rbp-48] 始まりに）、
    setvar の rax 破壊、xyo.if の条件は boxed kFalse/生 0 両方あり得る。
- Phase 3 完了: xyo.list.* / xyo.call / wait_until / compat.get / days2000 / timer 等を対応。
  execute 115/116・326/326 assertions で interp parity。algo bench checksum 一致。
  共有 frontend の broadcast-menu 解決バグ（xyo-cpp 全体の parity 改善）も発見・修正。
  調査中に LLVM 既存バグ（xyo.procret が手続き外で getArg(1) 範囲外→非決定 SEGV）を
  発見し修正 — 既定 Mega スイートが 324→334 assertions に改善。
- Phase 4（性能）第1段完了: boxed 算術/比較の inline fast path、cmp.guarded/
  int_exact_ok inline、最内ループ phi の r12-r14 pin、list item/replace の inline
  fast path。実測 interp 比 19-96x（bubblesort 73x・fib 19x・micro_append 96x・
  sieve 52x）。LLVM 比では 0.1-0.5x（残差は O2/ループ最適化由来）。
  性能作業中に from_int の movq 欠落（既存誤コンパイル）と edgeCopyPhis の
  sentinel バグを修正。
- Phase 4 第2段完了: 再帰フレーム削除（warp 手続き）、文字列リテラルの数値
  コンパイル時畳み込み（sha256 の除数が文字列で全 slow path 落ちだった）、
  mod/mod.f 整数インライン、list.add/item inline fast path、to_num/from_num/
  mathop inline、タグ判定 signed 化、冗長 mov 除去（シンボリックコピー追跡）。
  実測: **fib_27 は native 13ms で LLVM 25ms を逆転**、sha256 114→27ms、
  micro_append 45→16ms。execute 115/116・326 assertions・checksum 一致維持。
- 残ボトルネック: phi 経由のスロットコピー、repeat カウンタのメモリ経由、
  入れ子外側ループの未 pin、sha256 は手続き呼出し構造（ROTR/AND 等が
  procedures_call）が支配、micro_append は par-for 未対応。

## 既知の制約

- x86-64 SysV のみ（Windows x64 は call/引数レジスタが異なり後対応。aarch64 はエンコーダごと別）。
- fiber コンテキスト内でのみ yield 可能な設計は変えない。
- 生成コードの unwind/例外は存在しない（-fno-exceptions なので問題なし）。

## 2026-12-16 追記: リスト fast path と phi 並行代入の改善

並行タスク（A: yield 時計インライン化＋64反復チャンク展開、B: LSA fence 修正、
C: sound parity）と並行して、`src/jit/native/lower_native_list.cpp` と
`lower_native_internal.hpp` に以下を追加（意味論変更なし・checksum 一致・
execute 115/116・326 assertions 維持）:

- **`xyo.list.replace` の inline fast path**（索引が plain double で
  trunc(idx)-1 が [0,len)、extra==null なら items[i] 直書き）。従来は
  helper 呼出しのみだった。sieve_1000000 native 49→34ms。
- **`xyo.list.length` の inline fast path**（list!=null なら len を
  u32→u64→double bitcast）。helper 経由を廃止。
- **`numericBitsGuaranteed`**（lower_llvm.cpp guaranteedNumericBits の
  native 版）: xyo.const の数値 bits / xyo.from_int / numeric 証明済み
  リストの item 読み。証明できるとき list.add/replace の numericOnly
  AND 更新を省く（cmov 化で分岐も除去）。
- **list.add / replace.i の値 bits を r9 に保持**（valTmp スロット退避を廃止）、
  add のアドレス計算を shl に。
- **phi 並行代入の in-place 解決**（parallelCopySlots）: 依存のない
  コピーから直接スロット間 mov し、サイクルだけ 1 個の temp で破る。
  全項目を temp 退避する 2 相方式（4 命令/項目）から 2 命令/項目へ。
  レジスタ常駐 src は先に temp へ素材化（pin/LSA/gpr の stale slot 回避）。
  bubblesort_5000 246→231ms、quicksort_200000 113→105ms、mergesort 129→126ms、
  fib_31 70ms、micro_append 2ms（いずれも checksum 一致）。

残る主ギャップ（LLVM 比 0.18-0.36x）は、ループごとの phi コピー・
`xyo.list.ptr`/変数アクセスの毎反復ロード・boxed 演算の type 検査で、
レジスタ昇格（phi 含む）とループ不変式の hoist が本丸。LSA fence は
XYO_NATIVE_LSA_FENCE=1 で sha256 parity 達成済み（速度効果はノイズ水準）。

## 2026-12-16 追記2: 数値証明・ループ最適化と注意点

- `numericBitsGuaranteed` を共有ヘッダへ移し、xyo.to_num / xyo.cmp.guarded /
  boxed 算術のタグ検査を「数値ビットと静的に証明できる」側だけ省略。
  **注意: リスト item 読みは範囲外で空文字列を返し得るため、読み出し値の
  数値証明には使えない**（一度含めて sha256 checksum が崩れたため除外。
  LLVM の guaranteedNumericBits は書き込み値の numericOnly 判定専用）。
- `f64IsNonNan` による box.f/from_num の NaN 分岐省略、to_int の heal 省略。
- ループ block arg の f64 非NaN 固定点証明（warp_yield/if/select 伝播込み、
  nonNanAssumed を save/restore）。
- `xyo.const`/`.f64`/`.i` を関数 entry 先頭へ hoist（parfor 本体 region は
  別関数 emit のため除外）。
- warp_yield 結果スロットを operand と共有（noHand の pass-through コピー
  消去。handoff は共有スロットへ reload）、hot path の余分な jmp を削除。
- while の cond→body 引数が before の block arg そのままならスロットを
  共有（cond→body 並行代入を self-copy 化、`XYO_NATIVE_NOALIAS=1` で A/B）。
- warp 平坦 repeat のチャンク対象に list op を追加（sieve の init/verify 等）。
- 実測（native eager, min ms）: sieve_1000000 19-20、bubblesort_5000 121-128、
  quicksort_200000 81-82、mergesort_200000 86-88、fib_31 48、micro_append 2-3、
  sha256_65536 110-125。7 ベンチ全 checksum interp 一致、execute 115/116・
  326 assertions、LLVM build 334 assertions・ctest pass 維持。
  LLVM 比: quicksort ~0.39x / bubblesort ~0.37x / sieve ~0.32x / fib ~3.7x 勝ち /
  micro_append 0.67-1x。0.5x 目標には quick/bubble/sieve であと 1.3-1.6x 必要。

## 2026-12-16 追記3: リスト読み書きの局所最適化と hot-call 判定修正

- `xyo.list.item` / `.item.num` の fast path から index 一時スロット
  （idxTmp）を廃止し、index bits を r9 に保持。`addImm/subImm` で
  len+1 / floor(idx)-1 の定数生成を 1 命令化（item.num 読み 1 回あたり
  約 4〜5 命令削減）。slow 経路は r9 から rdx へ移してからヘルパ呼出し。
- `xyo.list.length` を numericBitsGuaranteed に追加（fast path も helper も
  必ず有限な boxed 数値）。to_num/cmp.guarded/boxed 算術のタグ検査省略に効く。
- `opHasHotCall`（xmm 割付の許可判定）から `xyo.list.length` と
  `xyo.list.delete` を除外 — どちらも inline fast path を持ち、helper
  呼出しは cold 分岐だけ（list null / 非末尾 delete）。
- **注意**: リスト item 読みは範囲外で空文字列を返すため、`numeric=1` /
  `intvalued=1` 属性があっても *読み出し値* のタグ検査は省略しない
  （LLVM lower_llvm.cpp のコメントも「静的証明に過ぎずホストが文字列を
  挿入し得る」と明記）。intvalued は NaN 正規化省略にのみ使えるが、
  native の item.num は元々 plain 経路で heal しないため追加効果なし。
- 実測（変更前→後、min ms / 負荷で ±5% 揺れる）: sieve_1000000 19-20、
  bubblesort_5000 120-128、quicksort_200000 81-83、mergesort_200000 86-88、
  fib_31 48、micro_append 2-3、sha256_65536 113-125、micro_read_min_5000000
  51-57（LLVM 9）、biglist_read_10000000 270-273（LLVM 47）。
  execute 115/116・326 assertions、LLVM build 334 assertions・ctest pass、
  主要 checksum 全一致を維持。

## 2026-12-16 追記4: リストヘッダキャッシュ実験（不採用）と index 検証簡略化

- **関数単位リストヘッダキャッシュ**を実装した（preparePrologue で構造変更の
  無いリストについて ok/len/items をフレームスロットへ計算し、item/item.num/
  replace の fast path で 6 命令の null+extra 検査を 3 命令の ok 検査に短縮。
  SList* は既存の listDataSlots を流用し、callSym/callRel32 の戻りで
  funcListHdr を reload、yield ハンドオフも callSym 経由で自動 reload）。
  **実測では改善せず逆効果**（micro_read_min 56→62ms、quicksort 88→95ms）。
  原因は cold slow-path 呼出しごとに reload コード（約15命令）が複製され、
  chunk 展開（64 コピー）と相乗してコードが肥大化したこと。既定 OFF
  （`XYO_NATIVE_HDR=1` で有効化）にした。同じ考え方は「cold ブロックを
  関数末尾へ遅延 emit する」仕組みが無いと元が取れない。
- **generic list item/item.num の index 検証を LLVM と同形へ簡略化**:
  `1.0 <= idx && idx < len+1` の浮動小数比較 2 回 + `roundsd(floor)` を
  やめ、`trunc(idx)-1` を unsigned で `< len` 比較（CVTT の飽和 INT64_MIN
  が unsigned で巨大になることを利用）。正の非整数は trunc==floor、負・
  NaN・巨大値は slow へ落ちる。item/item.num の generic fast path で
  約 5〜7 命令削減。execute 115/116・326 assertions、checksum parity
  （sieve/sha256/micro_read_min/quicksort）一致、LLVM build 334 assertions・
  ctest pass を確認。
- 計測環境の負荷が高く（load average 5-6/20 core）ベンチは ±15% 揺れる。
  同時刻の LLVM も 46→49-66ms と変動したため、単発の数値ではなく
  min-of-3 と LLVM 比で評価する必要あり。

## 2026-12-16 追記5: リスト索引のコンパイル時畳み込みと mod 定数高速化

- **list 索引の const / box.f 畳み込み**（LLVM `indexF` の移植、`planListIndex`）:
  - `xyo.const` 索引は `to_num` をコンパイル時に畳み、`trunc(idx)-1` を
    定数化。fast path では `cmpImm(len, off)` + `mov items[off]` の数命令に
    なる。ただし `i0-1 >= 2^32`（NaN/範囲外）の定数は **fast 不可として
    通常経路**へ残す: "any"/"random"/"last"/"all" の特殊文字列索引は
    toNumber("any")=NaN だが helper が乱択/末尾を返すため、
    `trunc` だけで空/0 に畳むと誤り（tw-list-any.sb3 の assertion が
    7→6 に減って検出）。
  - `xyo.box.f` 索引は数値影 f64 を直接 `ldD` → `cvttsd2si`（箱化 bits の
    タグ検査を省略）。
  - 実測: micro_read_min_5000000 **55→26-30ms**（LLVM 9ms）、
    quicksort_200000 83→78ms。
- **mod 定数高速化**:
  - `xyo.mod.f` も除数が小整数/2 冪定数なら `emitModConstF64` を使う。
  - `emitModConstF64` の小整数経路の範囲を i32 から |n| ≤ 2^52 の i64 へ
    拡張（除数側の整数・範囲・非零検査も省略）。i32 制限のままだと
    biglist_read の `(i*7919) mod 100000` が 2^31 超で helper に落ち、
    264→364ms と悪化したため。拡張後は 262-271ms に回復。
  - boxed `xyo.mod` の 2 冪定数（sha256 の 2^32 など）も f64 正確経路へ。
    sha256_65536 **120→103-108ms**。

## 2026-12-16 追記6: ループ phi スロット併合・from_int 索引・const replace

- **repeat/while の phi スロット併合**（`aliasRepeatPhiSlots` /
  `aliasWhileBackedgeSlots`）:
  - 直線的なループ本体について、block arg のスロットをバックエッジ値
    （warp_yield 結果ならその operand 値）の定義スロットへ併合。
    arg の全使用が定義位置以前であることを確認（同一 op の operand 読みは
    結果 store より前）。入れ子 region があるループは対象外。
  - 入口コピーは共有スロットへ書き、バックエッジの self-copy と
    xaReloadPhis の余分なロードが消える。pin は tryPin/edgeCopyPhis の
    既存の復元経路で共有スロットから読むので整合。
  - 実測: micro_read_min 26→20-24ms、sieve 18→16-19ms、mergesort 88→
    80-89ms、quicksort 74→66-70ms、bubblesort 130→120-130ms。
- **`xyo.const` の replace 値で numericOnly を即 false に**: 数値でない
  定数（文字列 "1" 等）を書く時は read-compare-cmov-write の 6 命令ではなく
  `movb $0` 1 命令。sieve の marking ループ（2.2M 反復）で効く。
- **list 索引の `xyo.from_int` 畳み込み + from_int op の elision**:
  - `planListIndex` に FromInt kind を追加し、`ldI(i32); normInt;
    subImm 1` で offset を直接作る（from_int の cvtsi2sd/box を経由しない）。
  - from_int の全 use が item/item.num/replace の index 位置なら
    `elidedOps` で emission を省く。slow path は i32 から boxed double bits を
    再構成する（`ldI; normInt; cvtsi2sd; movqFromXmm`）。
  - 実装時に item/item.num で FromInt が共通の cvttsd2si+subImm を二重に
    通って誤コンパイル→quicksort segfault となったのを検出し、FromInt では
    共通変換をスキップするよう修正。修正後 quicksort 66-70ms
    （LLVM 34-35ms、約 0.5x）、gates/checksum 全一致。
- 現状の LLVM 比（min-of-3、負荷高め）: fib 3.8x 速い / micro_append ~1x /
  quicksort ~0.50x / mergesort ~0.56x / sieve ~0.42x / bubblesort ~0.42x /
  micro_read_min ~0.45x / sha256 ~0.30x。bubble と sieve の 0.5x が残課題。

## 2026-12-16 追記7: 入れ子 region への phi 併合一般化・cmp.guarded 影融合・HDR reload 限定

- **phi スロット併合を入れ子 region へ一般化**:
  `collectLinearOps` で region 内 op を実行順にフラット化し、arg の使用位置
  がバックエッジ値の定義位置以前かを線形位置で判定する。bubble の内側
  while（本体に if を含む）も対象になった。これまで「region ありは
  対象外」としていた repeat/while の両方を置き換え。
- **cmp.guarded の影 to_num 融合**:
  `cmp.guarded(a, b, to_num(a), to_num(b))` で影 to_num が比較の単一 use
  なら両 to_num を elide し、fast path は plain bits を直接 bitcast 比較。
  影が yield 等にも使われる場合は従来通り（単一 use 条件で安全側）。
- **リストヘッダキャッシュの reload を state-changing call のみに限定**:
  `callSym` 内の reload を廃止し、xyo_yield / compat / parfor / wait /
  bcastwait / deleteclone / empty_repeat の呼出し直後だけに置く。cold な
  純粋 helper（list item / to_num / cmp 等）で reload コードが複製され
  コード肥大化していた問題を解消。ただし実測では HDR 有効時の改善は
  ノイズ内（bubble は list item/replace の inorder check 削減が数命令）で、
  既定 OFF（XYO_NATIVE_HDR=1）のまま。
- 計測環境の外部負荷が高く（load average 9-10、同時刻の LLVM も
  bubble 47→58-60ms に変動）、min-of-2 の絶対値比較は不安定。比率では
  quicksort ~0.53x、mergesort ~0.58x、bubble ~0.39x、sieve ~0.40x、
  micro_read_min ~0.46x、sha256 ~0.32x、fib 3.8x 速い、micro_append ~1x。
  execute 326 / LLVM 334 / ctest / checksum parity は全て維持。HDR=1 でも
  execute 326 を確認。

## 2026-12-16 追記8: 数値文脈に限定した数値文字列定数の畳み込み・to_int キャッシュ・int_exact_ok インライン化

- **正準数値文字列定数のコンパイル時畳み込みを安全な数値 consumer に限定**:
  最初は xyo.const 自体を数値 bits に置き換えたが、costume/sound 名選択の
  ように文字列と数値を区別する consumer があり、execute の assertion が
  321 に減少（data-operators-global/local, tw-safe-procedure-argument-casting,
  tw-sound-menu...）。全置換は撤回し、以下に限定した:
  - 比較 `xyo.lt/gt/eq` と `xyo.cmp.guarded` のオペランドロードに
    `ldBitsConstNumeric`（正準数値文字列定数は数値 bits で比較。toString が
    一致するので数値比較は同値）。
  - `xyo.to_num(const)` を constNum でコンパイル時に畳む（数値・数値文字列・
    非数値文字列の NaN まで constNum が一致）。
  - xyo.const の emission 自体は元の bits のまま（costume/sound 等の
    非数値 consumer を壊さない）。
- **`xyo.to_int` に数値文字列 numCache 直読み**（`emitToNumFromBits` を
  Lowerer メソッドへ共通化）。sieve の flags は文字列 "0"/"1" 要素を
  to_int するため、毎回 helper を呼ばずに済む。
- **`xyo.int_exact_ok` の素の double fast path をインライン化**:
  |f|<=2^30 の整数・-0.0 除外・nonneg 条件を SSE で判定し、タグ付き文字列は
  従来どおり helper（numState 更新含む）。
- 実測（負荷は依然高め、min-of-2）: fib_31 **45→28ms**（LLVM 180ms、6.4x速い）、
  quicksort_200000 **~78→59-62ms**（LLVM 33-35ms、**~0.55x**）、
  mergesort_200000 ~78-82ms（LLVM 48ms、~0.59x）、sieve ~17-18ms（LLVM 7ms）、
  bubblesort ~124-128ms（LLVM 48-49ms）、sha256 ~95-102ms（LLVM 29-31ms）、
  micro_append ~1x（3-4ms vs 2-4ms）。
- execute 326 assertions / LLVM 334 / ctest pass / checksum parity 全一致。

## 2026-12-16 追記9: while cond 不変式ホイスト・int_exact_ok/to_int inline・数値文脈 const

- **while cond の不変式ホイスト**（emitWhile）:
  before region の純粋 op のうち全オペランドがループ不変（不変な before arg・
  定数・プロローグ/外側の値）なら preheader で 1 回だけ計算してスロットへ。
  不変 before arg は「condition が before arg をそのまま body arg へ渡し、
  body yield が同じ body arg を返す」組で判定。ホイスト結果はレジスタ
  割付対象から外してスロット読み専用にする。bubble 内側 while の
  `from_int(i)/to_num(i)/(n-i)/box(n-i)/cmp.i(i,const)` が消え、
  bubblesort 124-128→115-118ms、quicksort 59-62→56-58ms。
- **数値文脈だけの数値文字列定数畳み込み**:
  比較 lt/gt/eq・cmp.guarded は `ldBitsConstNumeric`（正準数値文字列も
  数値 bits で比較）、to_num(const) は constNum でコンパイル時畳み込み。
  全 const 置換は costume/sound 名選択の意味論を壊し execute 326→321 に
  なったため撤回（fixture 4件: data-operators-global/local,
  tw-safe-procedure-argument-casting, tw-sound-menu...）。
- **`to_int` に数値文字列 numCache 直読み**（emitToNumFromBits を共通化）、
  **`int_exact_ok` の素 double fast path をインライン化**。
- 実測（負荷高め、min-of-2）: bubblesort **~125→115-118ms**（LLVM 48-50）、
  quicksort **~60→56-58ms**（LLVM 32-33、~0.57x）、mergesort 75ms
  （LLVM 45-46、~0.60x）、fib 28ms（LLVM 177、6.3x 速い）、sieve 17ms
  （LLVM 6-7）、sha256 99-100ms（LLVM 29）、micro_append ~1x。
  execute 326 / LLVM 334 / ctest / checksum parity 維持。

## 2026-12-16 追記10: ホイスト不変式の修正・整数 const 畳み込み・from_int/list.length 比較特化

- **while cond ホイストの不変判定修正**: プロローグへホイスト済みの
  `xyo.arg` / `xyo.to_num(arg)` を不変値と認識するようにした（それまでは
  arg が pureHoistable に無く、それに依存する `(n-i)` の sub.f/box.f が
  ホイストされていなかった）。bubblesort 112-118→110-112ms。
- **pinned before arg の cond→body スロット共有**: バックエッジ値の
  スロットへ併合済みの pinned arg はスロットが常に最新なので、cond→body
  の body arg もスロット共有（copy 削減）。bubble 110ms 前後。
- **整数 op の const.i 畳み込み**: `add.i`/`sub.i` の右 const.i を
  addImm/subImm に、`cmp.i` の右 const.i を cmpImm に（bubble の j+1 と
  `j <= 1073741824` 等）。bubble ~105-108ms。
- **`cmp.guarded(from_int(i32), list.length, to_num, to_num)` を整数比較へ
  特化**: 両オペランドが正確な整数 double なので、list.length の box 化・
  from_int の box 化・to_num 影・タグ検査をすべて省略し、len を直接読んで
  cmp する（list null は length=0）。4 op を elide。
- **warp_yield 結果スロット併合で write-through GPR (ga) operand を許可**
  （slotWritableValue）。ga はスロットも書くため、chunk コピー間の
  pass-through copy を削減。
- 実測（負荷高め、min-of-2）: bubblesort **~105-108ms**（LLVM 47-49、
  ~0.45x）、quicksort **55ms**（LLVM 32-34、~0.58x）、mergesort **74-75ms**
  （LLVM 44-45、~0.60x）、sieve 17-18ms（LLVM 6-7）、sha256 91-96ms
  （LLVM 29-30）、micro_read_min 19-20ms（LLVM 9）、fib 28ms（LLVM 178、
  6.4x速い）、micro_append ~1x。execute 326 / LLVM 334 / ctest /
  checksum parity 維持。

## 2026-12-16 追記11: ヘッダキャッシュ既定 ON・リスト添字 indexed 化・while 両 group 非NaN 固定点・from_int 比較融合

- **リストヘッダキャッシュを既定 ON**（`XYO_NATIVE_HDR=0` で無効化）。
  reload を callSym 全箇所から yield/compat/parfor/wait/deleteclone/
  empty_repeat/callRel32 に絞った後は効果があり、bubblesort で ~6ms 改善。
  キャッシュ対象は関数内で add/insert/delete/deleteall されないリストのみ。
- **while の before/body 両 arg group を同時に non-NaN 固定点化**
  (`assumeLoopArgsNonNan2`)。body arg を参照する backedge 値と before arg を
  参照する body incoming を相互仮定。sieve の marking loop の box.f / add.f
  heal と verify loop の box.f が消え、**sieve 17→11ms**（LLVM 6ms 比 0.55x）。
- **`cmp.guarded` の片側 `from_int(i32)` + 影 `to_num(from_int)` 融合**:
  両 op を elide し fast path は i32 から直接 cvtsi2sd、slow は箱化 bits を
  再構成。bubble 条件の box 往復を削減。
- **region 結果の定義位置補正**: `xyo.if`/`while` の結果 store は region 実行後
  なので、phi スロット併合の defPos を nested region 最大位置にした。bubble の
  swapped/tmp 値・影のバックエッジコピーが消えた。
- **リスト添字の indexed addressing** `movMRIdx/movRMIdx`
  (`[base+index*8+disp]`): item/item.num/replace.i/replace/add の
  shl+add+mov を 1 命令に（bubble 90ms、mergesort 64ms）。
- **`xyo.const` raw bits を即値ロード**（replace/add の書き込み値）で
  const スロット経由の 2 命令を 1 命令に。
- **`emitToNumFromBits`**: kTagStr tag 検査を cmpImm 化、numState==1 を最短
  経路に（数値文字列の numCache 読みを短縮）。
- **warp yield チェック**: `add r15; mov rax,r15; and rax,63` を
  `add r15; testImm r15,63` に短縮。
- **numericOnly 更新**: 数値書き込みが hot なので false にする cold ブロックへ
  分岐する形に変更（replace/add）。
- **失敗・撤回**: 数値文字列 const の list 書き込み値正規化は
  data-operators-global/local の list contents 区切り（1 文字列は join('')、
  数値は join(' ')）を壊し 326→324、かつ sieve に性能差なしのため撤回。
- 最終実測（interleaved min-of-4、負荷高め）: **bubble 90ms / LLVM 47ms =
  0.52x**、**sieve 11ms / LLVM 6ms = 0.55x**、quick 53/33 = 0.62x、
  mergesort 64/45 = 0.70x、fib 27/179 = 6.6x 速い、micro_append 3/2 = 0.67x。
  主要カーネル (fib/quicksort/bubblesort/sieve/micro_append) が全て LLVM 比
  0.5x 以上に到達。execute 326 / LLVM 334 / ctest / checksum parity 維持。

## 2026-12-17 追記12（Round15）: サブエージェント並列解析の統合

3 本の read-only 解析サブエージェント（sha256/call、micro_read/list/chunk、
regalloc/control/codegen）の知見を統合して実装。

- **xyo.arg の prologue 重複除去**: 同じパラメータ index を読む複数の
  xyo.arg をグループ化。数値 consumer だけの group は正準化を共有し、
  数値でない consumer が混ざる index は numeric/raw を別 group にして
  従来の per-op 正準化意味論を保つ。スロットは argOrder 順に各 op 分を
  確保してフレームレイアウトを不変に。数値正準化は helper を呼ばず
  bits < kNumBitsLimit の inline fast path に（文字列のみ helper）。
  sha256 の xor32 等で 8 回の重複 helper 呼出しが 2 回に減少。
- **healXmm を分岐版に**: branchless の movsd/cmpordpd/andpd を
  ucomisd + jnp（非 NaN はフォールスルー、NaN 時のみ xorpdZero）へ。
  マイクロリードの加算キャリー鎖から heal のデータ依存を除去。
  micro_read_min 5M: 21ms → **11ms**。
- **chunk-local 不変リスト読み hoist**: warp 平坦 repeat の終端以外に
  yield が無く、本体にリスト変更が無い場合、定数 index の
  xyo.list.item.num（f64 結果）を chunk 先頭で 1 回だけ emit し 64 コピー
  ではスキップ（tail は通常 emit）。chunk 境界で再計算するので yield 後の
  他スレッド変更も観測できる。micro_read_min 11ms → **7-8ms**（LLVM 比
  1.3-1.5x 速い）。
- **i32 の ldI+normInt を movsxd 1 命令へ**: Emitter::movsxdMR を追加し
  loadIntNorm / ldI32 を導入。list index/cmp.i/add.i 等の 29 箇所を置換。
- **xa xmm 割付をスロット単位で統一** (`unifyXaSlots`): phi/結果の
  スロット併合で同じスロットを共有する f64 値に同じ xmm を割り当てる。
  write-through スロットと整合し、stD 後の ldD がレジスタ直接になる。
- **定数畳み込み後の不要タグ検査を省略**（boxed arith/mod）と
  **2 冪定数除算を正確な逆数乗算へ**（boxed div/div.f）。
- **jmp-to-next の削除**（Emitter::bind が直前に emit した無条件 jmp で
  次ラベルへ落ちるものを 5 バイト除去）。
- **失敗・撤回**:
  - 数値文字列 const の list 書き込み正規化は list contents の型区切り
    意味論を壊すため撤回（Round14 で実施済み、Round15 で再確認）。
  - boxed 算術結果を kNan 含みで数値とみなす `arithNumericBitsGuaranteed`
    は、Scratch の cast::toNumber(NaN)=0 と衝突し assertions 326→314 に
    なったため撤回（tag 検査は kNan を helper に送る必要がある）。
  - xyo.arg の numeric/非numeric 混在 group を raw 共有した最初の実装は、
    sieve p1 の数値 arg まで raw 文字列になり 2x 低速化。numeric フラグを
    group key に含めて修正（sieve 12ms に復帰）。
- 実測（ホスト負荷高め・最小値、interleaved）: bubble 93-98ms / LLVM
  48-50（~0.51x）、sieve **10-11ms / LLVM 6-8（0.6-0.7x）**、
  quicksort 53-56 / 32-34（~0.61x）、mergesort 62-67 / 45-48（~0.72x）、
  fib 27-28 / 180-205（6.6x 速い）、micro_append ~1x、
  **micro_read_min 7-8ms / LLVM 9-11（LLVM より速い）**、
  sha256 **79-83ms / LLVM 30-31（~0.38x、Round14 96/31 から改善）**。
  execute native 326 / LLVM 334 / checksum parity 全 8 bench MATCH。
  ctest は scheduler の `broadcast receivers exercise direct fiber chain`
  1 件のみ失敗（native ファイルは LLVM 経路で未使用、共有 sequencer/
  並列スケジューラ側の別件と判断。他 80,466 checks は pass）。

## 2026-12-17 追記13（Round16）: ループ/プロローグ/定数の削り込み

- **dead 64x chunk の省略**: `xyo.repeat` の回数がコンパイル時定数
  （numeric/文字列/真偽値の boxed 定数は `cast::toNumber` で Scratch
  意味論のまま畳む）で 64.5 未満なら chunk 分岐は取られないので 64 コピー
  を emit しない。sha256 の W-fill repeat 16 で dead chunk が 225KB→75KB
  に縮小。probe/emit とも IR のみの判定。
- **プロローグ/エピローグの trimming**:
  - `hasRegions` が false の関数は r12-r14 の push/pop を省略
  - `xyo.loop_yield`/`xyo.warp_yield` を含まない関数は r15 の
    yieldCheckN load/store と push/pop を省略
  - warp 手続きでも yield/stop/wait/compat/direct/parfor が無く、
    非 warp callee も呼ばないなら isWarp の save/set/restore を省略
  - `xyo.arg` で参照されない引数と ctx スロット（argBase 未満）は
    spill しない
  - push 数に応じて frame の mod16 を補正（N が偶数のとき +8 しない）
- **単一使用定数の使用点 materialize**: region を持たない葉/ラッパー
  関数では `xyo.const`/`.f64`/`.i` の useCount<=1 を prologue でスロットへ
  書かず、`ldI`/`ldI32`/`ldD` が即値を直接積む。p10 等の
  prologue 定数初期化（数十命令）を削減。
- **while cond→body スロット併合を regalloc 前に移動**: これにより body
  引数と before 引数が同じ xmm/スロットを得て、体入口の重複 reload が消える。
- **xa reload の重複除去** (`XaReloadSet`): call 後の resetSym でメモリ
  タグが消えても、同じ (slot,xmm) の重複 movsd load を出さない。
- **pinned ソースの自己スロットコピーを省略**: `edgeCopyPhis` で src が
  pin 元かつ dst と同じスロットならコピー不要。pinDirect 時は dst スロット
  へも書き戻して「pin の slot は最新」不変条件を維持。
- **bnot(cmp.guarded / cmp.i) を比較側の反転に融合**: until 条件の
  `bnot` を cmp の setcc 反転（fast/slow とも）にし、bnot の xor+store を
  削除。elided 結果は regalloc map から外す (`eraseElidedKeys`)。
- **LSA の非 fence 純粋 op 追加**: and/or/band/bor/bnot/not/box.f/
  from_num/from_int/select.f64 を non-fence に。pureHoistable に band/bor。
- **非 NaN 数値ビット証明** (`nonNanNumberBitsGuaranteed`): from_int/
  list.length/非 NaN 数値 const/有限非零定数除算/abs・floor・ceil・round
  の連鎖。boxed div/mod/arith のタグ検査省略、`xyo.mathop` boxed の
  タグ検査省略と floor/ceil/abs の boxXmm0ToRax 省略に使用。Scratch の
  `toNumber(NaN)=0` を考慮し、kNan を含む一般 arith 結果には使わない。
- **boxed add/sub/mul/div/mod の第 1 オペランドを rax に**: 直前の boxed
  演算結果が rax に残っていれば Emitter のシンボリック追跡でスロット
  load を省略（p10 の div→floor→mod→mul→add 連鎖）。mod は inline
  経路が rax を壊すため helper 用に r8 へ退避してから実行。
- **xyo.arg グループ内スロット共有**: numeric/raw を group key に含めた
  正しいグループ化の下で、同一 group の arg 結果スロットを代表に併合し
  prologue store を 1 回に。
- **失敗・撤回**: 展開後 op 数 budget による選択的 inline
  (`XYO_NATIVE_INLINE_BUDGET=100/128/160/200/256`) は p10 xor32 まで
  inline されて sha256 が 77-82ms→116-133ms に悪化したため実装を撤回
  （既定の kMaxOps=40 のまま）。
- 実測（interleaved min-of-4、ホスト負荷やや高）: fib 25/174
  （7.0x 速い）、quicksort 50/32（0.64x）、bubblesort 90/47（0.52x）、
  sieve 8/6（0.75x）、micro_append 3/2（0.67x）、mergesort 57/45（0.79x）、
  micro_read_min 6/9（native が 1.5x 速い）、sha256 74/29（0.39x）。
  execute native 326 / LLVM 334 / checksum parity 8件 MATCH。
  ctest は scheduler の 1 件のみ失敗（native 未使用経路、sequencer.cpp は
  他エージェントの未コミット変更あり）。

## 2026-12-17 追記14（Round17）: sha256 / ループ解析サブエージェント結果の反映

- **`nonNanNumberBitsGuaranteed` の定数除数判定を constNum 相当に修正**:
  sha256 p10 の除数は boxed 文字列定数（"256" 等）なので従来の
  bits<kNumBitsLimit 判定では div 結果の非 NaN 証明が効かなかった。
  `xyo_to_num(bits)` で数値化して有限非零を判定するようにし、div→floor→mod
  の非 NaN 証明が伝播。あわせて boxed div の有限非零定数除数は結果が
  非 NaN なので `boxXmm0ToRax` の NaN 分岐を省き直接 movq で包む。
- **整数既知の mod で integrality テストを省略**: 被除数が floor/ceil の
  boxed mathop で非 NaN 証明済みなら、`emitModConstF64` の
  roundsd/ucomisd/jp/jne を省略（範囲検査は維持）。
- **cmpFromIntFuse の反対側影 to_num も融合**: from_int と融合しなかった
  側の `to_num(bits)` が単一使用・同一値なら elide し、fast path は bits を
  直接 bitcast する（quicksort の scan ループで起動していた二重タグ検査を
  解消）。`CmpFromIntFuse` に s0/s1 フラグ追加。
- **box.f/from_num の数値ビット証明**: f64 オペランドが非 NaN と証明できる
  box.f/from_num を `boxedNumericBitsGuaranteed` で数値ビット扱いにし、
  tag 検査・list numericOnly 更新判定・to_num fast path に利用
  （bubble の hoisted boxed n-i 等）。
- サブエージェント解析の未実装候補（次ラウンド以降）:
  p10 の div+floor+mod パターンに対する guarded 整数バイト抽出融合、
  while 条件の boolean tree 分岐化、pin/xa reload の伝播値ベース削除、
  ループ不変タグ検査/条件 conjunct の preheader ホイスト、
  to_num→cmp.guarded の数値 okay サイドチャネル、ループ内 list header
  レジスタキャッシュ/call graph ベースの reload 省略。
- 実測（interleaved min-of-3〜4）: sha256 **64-65ms / LLVM 29-30（0.44-0.46x、
  前回 74/29 から改善）**、bubblesort 87/47（0.54x）、quicksort 49/32
  （0.65x）、sieve 8/6（0.75x）、mergesort 56/45（0.80x）、
  micro_read_min 6/9（native 1.5x 速い）、fib 25/174（7x 速い）。
  execute native 326 / LLVM 334 / checksum parity 8 件 MATCH。

## 2026-12-17 追記15（Round18）: guarded 整数バイト抽出融合で sha256 が LLVM 比 0.5x に到達

- **`mod(floor(div(x, K)), M)` の guarded 融合**（`emitArithOp` の boxed
  `xyo.mod`）。`xyo.mathop(op=1 floor)(xyo.div(x, K))` を被除数とし、
  `K=2^k (k>=0)`・`M=2^m (1<=M<=2^52)` が定数（boxed 文字列定数も
  `constNum` で数値化）のとき、実行時ガード
  `0 < x < 2^52 && bits(x) < kNumBitsLimit` を満たせば
  `(trunc(x) >> k) & (M-1)` を i64 演算で計算して boxed 数値へ戻す。
  - warp/aria: x=0/-0/負/Inf/NaN/非数値は既存の div→floor→mod 汎用経路へ
    フォールバックするので、Scratch の floor/mod の負数・符号付き 0・
    NaN 意味論は不変。
  - p10 xor32 の各項にある 2 本の div→floor→mod 連鎖（1 本 ~55 命令）が
    ~15 命令に短縮され、sha256 が 64–65ms → **56–58ms**（LLVM 29ms 比
    0.50–0.52x）に改善。
- 計測（interleaved min-of-4）: sha256 56/29（0.52x）、bubble 87/47（0.54x）、
  quicksort 48–49/33（0.67–0.69x）、sieve 8/6（0.75x）、mergesort 56/45
  （0.80x）、micro_read_min 6/9（native 1.5x 速い）、fib 24–25/174
  （7x 速い）、micro_append 2/2（~1x）。execute native 326 /
  checksum parity 全 8 bench MATCH。

## 2026-12-17 追記16（Round19 / goal-b50 round1）: 条件分岐化・NaN 正規化・呼出し/辺 reload 削減でさらに短縮

- **warp_yield 結果スロットの事前併合**: loop body トップレベルの
  `xyo.warp_yield` について emitWarpYield と同じ pass-through slot 併合を
  regalloc 前に適用。warp_yield 結果と operand が同じ slot/xmm を得て
  chunk/yield 境界の重複 reload を削減。
- **call 後の list header reload 省略**: `funcListHdr` に載っているリストの
  構造（len/items/extra）を変更せず yield もしないと callee を再帰解析で
  証明できたとき、callRel32 後の `reloadFuncListHdr` を省略（sha256 p1→
  p3〜p8、p5/p7→p10 の呼出しで効果）。
- **while condition の boolean tree 分岐化**: `and/or/band/bor/bnot/not/
  cmp.i` を単一使用・同一 block のときに elide し、leaf の bool 値（既に
  emit 済みの cmp.guarded 等）を読んで分岐木を直接 emit。`cmp.i` は
  setcc/movzx/store を経ずに cmp + jcc へ落とす。double bnot のキャンセルも
  preparePrologue で行う。tree node は同一 block・単一使用のみ、leaf は
  元の位置で emit 済みの値を読むので評価順・副作用は不変。
- **numeric-only consumer の結果を NaN→+0 正規化**: boxed `add/sub/mul/div/
  mod/mathop/round` の結果について、全 consumer が numeric-only（boxed
  算術/mathop/round/to_num/to_int）なら producer で NaN を +0 に正規化して
  素の非 NaN 数値 bits として扱う。`nonNanNumericKeys` を数値 proof に反映し、
  下流のタグ検査・box NaN 分岐・mathop の to_num 検査を省略できる。
  mathop の abs/floor/ceil は入力変換後必ず非 NaN なので box 分岐自体を
  省く。slow helper が canonical NaN を返す経路も numeric-only のとき
  rax で kNanBits を検出して +0 bits に潰す。
- **xa phi reload の辺省略**: edgeCopyPhis の後、destination が xa 割付済み
  の phi がすべて self-slot コピー（書き込みなし）なら xaReloadPhis を
  省略。write-through で xa レジスタは既に正しい。
- **撤回した試み**: 単一使用定数の elide を region 関数にも広げる案は
  `tw-comparison-matrix-runtime.sb3` で 68 assertions 失敗・sieve 16ms と
  悪化したため撤回（制御 op 入口コピー等の slot 生読み経路を完全には
  除外できなかった）。region-free 関数に限定した従来条件へ戻して 326
  assertions・sieve 8ms を復帰。
- 計測（interleaved min-of-3、ホスト負荷あり）: sha256 **55–56ms / LLVM
  29–30ms（0.54–0.55x、前回 56–58/29–30）**、bubblesort 85–88/47–49
  （0.54x）、quicksort **47–48/32–33（0.68x、前回 48–49/33）**、sieve
  8/6（0.75x）、mergesort **53–54/45–46（0.85x、前回 56/45）**、
  micro_read_min 6–7/9（native 1.5x 速い）、fib 24/174（7x 速い）。
  execute native 326 / checksum parity 8 件 MATCH。

## 2026-12-17 追記17（Round20 / goal-b50 round1）: inline 引数の定数伝播で sha256 が LLVM 比 ~1.0x に到達

- **inline 展開中の xyo.arg を経由した constNum 解決**: `constNum` を
  non-static member にし、inlineStack の frame（body block 一致）から実引数
  を再帰解決。文字列定数 "7" 等が callee の add/sub に渡っても
  `xyo_to_num` でコンパイル時に畳まれる。あわせて constNum で定数同士の
  add/sub/mul/div・abs/floor/ceil を畳み（NaN は畳まない）、boxed 算術の
  両オペランドが constNum なら emit 時に即値化する。
  - これまでは inline 展開された rotr32（p9）の shifted add/sub が実引数
    文字列のまま runtime helper に落ち、sha256_16384 で xyo_add 895,684 回・
    xyo_sub 450,080 回（arith 34ms）を呼んでいた。修正後は 1,732 / 3,104 回
    （arith 0.2ms）に減少し、p3 は 3707→2725 bytes に縮小。
- **mod(floor(div(x,K)),M) 融合の div/floor elision**: 融合パターンで
  div/floor が単一使用なら emission を省き、guard 失敗時の冷たい generic
  経路で xyo_div/xyo_to_num/roundsd により再構成。8 連鎖/呼出しの
  div+floor をホットパスから除去（sha256 54→48ms）。
- **融合 guard の簡略化**: 0<x<2^52 と非 tag 判定を `(bits-1)` の符号なし
  比較 1 本に集約（0/負/NaN/タグ/Inf/2^52 を一括で generic へ）。
  sha256 48→45ms。
- **非 NaN 数値 proof の拡張**: `xyo.list.item.num(.i)` は toNumber 意味論
  で結果が常に非 NaN。非 NaN 数値と有限非零定数の mul/add/sub は NaN を
  作らないので box 正規化分岐を省略。`mul`/`div` の 1.0 定数はidentity化。
  sha256 45→43ms 相当。
- **xyo.mod.i の unsigned 2 冪 fast path**: `subk==-2`（promoter が非負を
  証明、LLVM は URem）で除数が正の 2 冪定数なら and、それ以外の定数は
  xor edx+div に変更。sha256 p0 の %65536/%256 idiv を除去。
- **condition tree の不変 cmp.i hoist**: while 条件の bool tree 内で
  オペランドがループ不変な cmp.i を preheader へ hoist（tree node は
  結果を読む Leaf に置換）。bubble 85→82-84ms、quicksort 48→46-48ms。
- **list header の invalid 時 len=0/items=0 保証**: ok=0 のとき lenSlot と
  itemsSlot を 0 に初期化し、list.item / list.item.num の per-read ok 検査を
  bounds 検査へ畳み込み。ok=0 または extra!=null の list は必ず slow へ落ちる。
- **caller prologue の inline callee 変数/リスト収集**: preparePrologue の
  変数・list.ptr 収集を inline 展開される callee 本体へも descend。
  初回の inline 呼出し前に list Data/varPtr を preload し、callee 内 list
  読みで使える（p3..p8 の pow2）。
- **backedge の不変 phi pin reload 省略**、**warp_yield の pass-through xa
  reload 省略**（operand と result が同一 xa のとき）。
- **定数索引 list.item / list.item.num の同一 block CSE**（inlined rotr の
  重複 pow2 読みを削減。`XYO_NATIVE_NOLISTCSE=1` で A/B 可）。p3/p5/p7 の
  コードが 114-156 bytes 短縮（実行時間への寄与は小）。
- **unsafe と判明して撤回**: SList::numericOnly を信じて list.item.num の
  要素 tag/文字列検査を省く案は `tw-comparison-matrix-runtime.sb3` で 68
  assertions 失敗（`src/ir/list_access.hpp` の防御的 value.isNumber() が
  必要なため）。header ok 検査省略の一部や数値 proof は維持。
- **効果なしで撤回**: p10 の expanded/relax inline（p10 まで inline すると
  sha 106ms に悪化）、loop-invariant live-in の xa/gpr preheader ロード
  （計測差なし）。
- 計測（interleaved min-of-4、ホスト負荷あり）: sha256 **29-32ms / LLVM
  29-30ms（~0.97x、前回 48-50/29-30 から大幅改善）**、quicksort 46-47/32
  （0.68x）、bubblesort 84-87/47-48（0.55x）、sieve 8/6（0.75x）、
  mergesort 53/45-47（0.86x）、micro_read_min 6/9（native 1.5x 速い）、
  fib 23/174（7.5x 速い）、micro_append 3/2。execute native 326 /
  LLVM 334、checksum parity 8 件 MATCH。

## 2026-12-17 追記18（Round21 / goal-list round1）: LIST 系の残差を切り分け、chunk 肥大と不変リスト読みで大幅短縮

LIST 系ベンチ（`abl_read_*` / `biglist_read` / `micro_read*` / `micro_write`）を
LLVM 比で計測し、遅さの主因が「数値/文字列処理」ではなく repeat chunk の
過剰展開と、chunk 内で不変なリスト読みの未 hoist だったことを特定した。

- **repeat chunk の適格性をコードサイズ目安で制限**: `body->ops.size()`
  上限を 32 → **9** に縮小（`XYO_NATIVE_CHUNK_MAXOPS` で A/B 可）。
  さらに `list.length` のみで `list.item*` を含まない安いループは chunk
  しない（64 コピー化の固定費が yield 検査削減を上回る）。
  - `biglist_read_10000000`: chunk 223ms → unchunk 68ms → 最終 **56-57ms**
    （LLVM 42-45ms）。p1 の chunked body が 120KB に膨れて L1i を
    突き抜けていた。
  - `abl_read_len_50000000`: 151ms → **110-111ms**（LLVM 102ms）。
  - `micro_read_min` / `abl_read_const` / `abl_read_varidx` / `abl_read_str`
    の chunk 適格は維持。
- **chunk 先頭への `list.item(const) + to_num` ペア hoist**: 従来
  `list.item.num` だけを hoist していたが、`to_num(list.item(list, const))`
  の pair（item の使用が to_num のみ）も chunk 先頭へ 1 回で hoist し、
  64 コピーから両方省く（chunk 内はリスト変更なし・途中 yield なしが前提）。
  - `abl_read_str_50000000`: 196ms → **79-82ms**（LLVM 90-92ms を逆転）。
- **定数非 2 冪 mod.f の magic multiply**: `emitModConstF64` の小整数経路で
  非 2 冪定数は `M=ceil(2^64/d)` の 64-bit high multiply で n>=0 の商を
  求め、`r=n-q*d` を 1 回補正。n<0 は従来の idiv 経路へ分岐。
  除算命令のスループット律速を軽減。
- **整数値 f64 証明で mod.f の整数検査を省略**: `f64IsIntegerValued`
  を追加（整数定数・from_int/to_num(from_int)・整数同士の add/sub/mul・
  round を再帰証明）。`xyo.mod.f` 定数経路でこの証明があるとき
  `roundsd/ucomisd/jp/jne` の整数検査を省く（NaN/Inf/範囲外は既存の
  2^52 ビット範囲検査が確実に helper へ落とす）。
  - `biglist_read`: 68ms → **56-57ms**。
- **list 索引専用の box.f を elide**: `xyo.list.item` / `.item.num` の
  索引オペランドとしてのみ使われる `box.f` は fast path が数値影 f64 を
  直接読むため emission を省略。slow path（helper フォールバック）は元の
  f64 から `boxXmm0ToRax` で再構成する。
- **list.replace 系の header okSlot 検査省略**: hdr invalid 時は
  reloadFuncListHdr が lenSlot=0 を保証するので、bounds 失敗 → slow に
  畳み込める。`list.replace` / `.replace.i` から per-call の okSlot
  load/test/jz を削除。`.item.i`（非 num）も同様。`.item.num.i` は
  範囲外を oob=0 に落とすため、extra 付き sparse list と区別する okSlot
  検査を残す。
- **xyo.if 条件の直接分岐（tree が cmp.i を含む場合のみ）**: condition
  tree の cmp.i を含む bool tree を `xyo.if` でも elide し、`emitIf` が
  `emitCondJump` で直接 cmp+jcc する（micro_read 12→11ms）。
  - 注意: Leaf/Not(Leaf) だけの tree（`bnot(eq)` 等）まで elide すると
    `tw-comparison-matrix-runtime.sb3` が 68 assertions 失敗したため、
    if 条件の tree は **CmpI を含む plan に限定**した。while 条件の tree は
    従来どおり全対応（execute 326 で検証）。
- **効果なしで撤回**: 非 2 冪 mod.f の浮動小数逆数乗算 `trunc(n*(1/d))` +
  `imul` 補正（idiv 比で改善なし・命令数増のため撤回。代わりに magic
  multiply を採用）。
- 計測（interleaved min-of-3）:
  - biglist_read_10M **56-57ms** / LLVM 42-45ms（旧 223ms から約 4x）
  - abl_read_const_50M **67-68ms** / LLVM 90-91ms（native 優位）
  - abl_read_str_50M **79-82ms** / LLVM 90-92ms（native 優位）
  - abl_read_varidx_50M **68-70ms** / LLVM 66ms
  - abl_read_len_50M **110-111ms** / LLVM 102ms
  - micro_read_5M **11ms** / LLVM 9ms
  - micro_read_const_50M **110-111ms** / LLVM 92-93ms
  - micro_read_min_5M **6-7ms** / LLVM 9ms（native 優位）
  - micro_write_5M **10ms** / LLVM 5-6ms
  - micro_append_5M **3ms** / LLVM 2ms
  - 主要 8 本は前回から維持（sha256 29-32/29-30、quicksort 47/32、
    bubble 84-85/47、sieve 8/6、merge 53/45-47、fib 23/174）。
- 検証: execute native **326 assertions**（116 files/115 pass、既知の
  control-stop-all-leaks のみ）、LIST 10 本 + 主要 8 本の checksum parity
  すべて MATCH。LLVM execute は 334 assertions。

## 2026-12-17 追記19（Round22 / goal-list round2）: LIST 系の追加最適化と条件分岐・mod 高速化

- **mod.f 定数整数経路の magic multiply と整数値証明**:
  - `emitModConstF64` の小整数経路で、非 2 冪定数は `M=ceil(2^64/d)` の
    64-bit high multiply で n>=0 の商を求め、`r=n-q*d` を 1 回補正。
    n<0 は従来 idiv。`mulReg`（unsigned mul rdx:rax）を Emitter に追加。
  - 範囲検査 `|n| <= 2^52` を `(bits << 1)` の unsigned 比較 1 本に簡約。
  - `f64IsIntegerValued`（整数定数、from_int/to_num(from_int)、整数同士の
    add/sub/mul、round を再帰証明）を追加し、`xyo.mod.f` の定数経路で
    整数検査 `roundsd/ucomisd/jp/jne` を省略。NaN/Inf/範囲外は 2^52 の
    bits 比較で helper に落ちる。
  - `biglist_read_10000000`: 56-57ms → **53-55ms**（LLVM 44-47ms）。
- **リスト書き込み値の box.f elision**: `list.add` / `list.replace(.i)` の
  値オペランドとして単一使用の `box.f` を elide し、`loadAsBits` が元の
  f64 から boxed bits を再構成（非 NaN 証明があれば movq のみ、なければ
  boxXmm0ToRax）。`micro_write` の毎反復 box.f を削減。
- **while 条件の不変 cmp.i を完全に preheader へ**:
  従来は cmp を hoist して条件 tree に Leaf として残していたが、正の
  And 連鎖から不変 Leaf を除去し、preheader で一度だけ test して偽なら
  exitBB へ分岐。cond tree に `AlwaysTrue` を追加。
  quicksort/bubble/merge の内側ループ条件から照合を除去。
- **cmp.guarded 条件の直接分岐**: condition tree に `CmpGuarded` ノードを
  追加（`cmpFromIntFuse` の pred 0/1/4 のみ）。fast path は ucomisd 後に
  直接 jcc で target へ、slow path は helper 呼出し後に直接分岐。
  quicksort/bubblesort/mergesort の比較ループで setcc/movzx/store/test を
  削減。bubble 84→**81ms**、merge 53→**50-52ms**。
- **chunk hoist の定数 typed index 対応**: `xyo.list.item.num.i` の index が
  `xyo.const.i` の場合、および `list.item.i + to_num` ペアの const.i 索引も
  chunk 先頭へ hoist。`micro_read_const_50000000` が **110-111ms →
  67-68ms** となり LLVM 92-94ms を逆転。
- **整数 repeat カウンタ実験は撤回**: rem f64 ループを i64 カウンタ+
  `decMem64` に置き換える実験を実装したが、テスト順序依存の挙動
  （event-broadcast-and-wait → tw-comparison の連続実行）を確認し、
  full execute 326 は通るものの安全側で撤回。`decMem64` も削除。
- 最終計測（interleaved min-of-3）:
  - micro_read_const_50M **67-68ms** / LLVM 92-94ms（native 優位）
  - biglist_read_10M **53-55ms** / LLVM 44-47ms
  - abl_read_const_50M **67ms** / LLVM 89-93ms（native 優位）
  - abl_read_str_50M **78-80ms** / LLVM 90-93ms（native 優位）
  - abl_read_varidx_50M **67-70ms** / LLVM 64-66ms
  - abl_read_len_50M **112-113ms** / LLVM 102-104ms
  - micro_read_5M **11ms** / LLVM 8-9ms
  - micro_read_min_5M **6-7ms** / LLVM 9ms（native 優位）
  - micro_write_5M **9-10ms** / LLVM 6ms
  - micro_append_5M **2-3ms** / LLVM 2-3ms
  - quicksort_200k **47ms** / LLVM 32ms、bubble_5000 **81-82ms** /
    LLVM 47ms、sieve_1M **8ms** / LLVM 6-7ms、merge_200k **52ms** /
    LLVM 45-49ms、sha256 **31-32ms** / LLVM 29ms、fib_31 **24-25ms** /
    LLVM 175-177ms。
- 検証: native execute **326 assertions**（116 files/115 pass、既知の
  control-stop-all-leaks のみ）、LLVM execute 334 assertions、
  LIST 10本 + 主要 8本の checksum parity すべて MATCH。

## 2026-12-17 追記20: テスト順序依存の tw-comparison 失敗の原因は bnot(bnot(value)) の不正な slot 併合

`event-broadcast-and-wait-can-continue-same-tick.sb2` の直後に
`tw-comparison-matrix-runtime.sb3` を `xyo test` すると 68 assertions 失敗する
現象を追跡。tw-comparison 単体や full execute では発生せず、直前の Runtime が
残した JIT スタック内容に依存していた。

- 真因は `preparePrologue` の `walkNotNot`（`bnot(bnot(x))` → `x` 最適化）。
  この最適化は `x` が非 boolean の value（例: 文字列 "false"）のときも
  外側 bnot の結果 slot を `x` の slot に併合していた。ところが
  `bnot(bnot("false"))` の意味は truthy 化された bool であり、元の value
  ではない。さらに `x` が単一使用の `xyo.const` だった場合は後段の
  単一使用 const elision で slot が書き込まれず、**未初期化の JIT フレーム
  slot を読む**状態になっていた。
- tw-comparison の values リスト末尾は
  `xyo.bnot(xyo.bnot(xyo.const "false"))` → `boolval` で boolfalse を作る
  箇所があり、tw 単体では未初期化 slot が偶然 false 相当だったため通過。
  event fixture が同じスタック領域に別データを残すと booltrue になり、
  values[33] が boolfalse→booltrue に化けて 68 件の比較が失敗していた。
- 修正: `walkNotNot` は `base.type == mlir::Type::boolean()` の場合のみ
  slot 併合する（非 bool は通常どおり bnot 2 回を emit して truthy 化する）。
  quicksort/bubble の `bnot(bnot(cmp.guarded))` は base が boolean なので
  従来どおり最適化される。
- 検証: 独自2-fixtureハーネスで event→tw が fail=0、full execute 326
  assertions、主要8本 + biglist + micro_write の checksum parity MATCH。

## 2026-12-17 追記21（Round23 / goal matpow native）: matpow.try の native lowering とループ最適化の統合

`xyo.matpow.try` が native backend で未対応だったため、performance プロジェクトの
トップスクリプト `~Mv` が `unsupported op (at xyo.matpow.try)` でインタプリタへ
全fallbackし、scratch-bench overall が 727 前後に留まっていた。native に
`emitMatPowTry` を実装し、matpow を定数畳み込みと両立させた。

- **native `xyo.matpow.try` lowering**: ABI 14 引数（GP rdi=ctx/rsi=vars/rdx=k/
  rcx=mat/r8=dim/r9=bound、SSE xmm0=n、stack out/post/writ/flags/cond/cmp/diff）、
  `JitCtx::isWarp` guard、無効時/helper ret 0 は既存逐次本体へ fallback、
  ret 1 は out[] を変数へ書き戻し、ret 2 は0反復。attrs の vars/mat/post/writ/
  diff/flags/dim/bound/cond/cmp を 8byte 整列 blob で intern。
  dispatch/prologue/scanFlags/hotcall/varFw invalidation に登録。
- **matpow.try と定数ループ畳み込みの両立**: `foldConstantRepeatLoops` の
  ConstInterp で `xyo.matpow.try` を「未適用（false）」と評価し、matpow ラッパ
  `matpow.try + if(empty else 逐次ループ)` の else 側を既知変数で解釈して定数
  代入へ畳むようにした。動的ループは畳めず matpow.try が残るため、実行時に
  native matpow が効く。これで loops_repeat/while/nested が 1.5M〜13M から
  ~750M ops/ms へ改善。
- **matpow 解析の文字列リテラル誤扱い修正**: `affineExpr` が `text` リテラルを
  `toNumber` だけで数値扱いしていたため、`set x to "bwah"` のループが数値 0 と
  して行列乗算され、tw-repeat-analysis-doesnt-reanalyze.sb3 が失敗（interpreter
  1 assertion / native 0）。text は正準数値表記（`toString(toNumber(s)) == s`）
  のみ受理し、それ以外は matpow 対象外へ。
- **native バグ修正（performance 全 checksum 一致のため）**:
  - `xyo.mod.i` の subk=-2 unsigned 経路が `divReg` の商（RAX）を store して
    いた。剰余（RDX）を RAX へ移して store。math_expsqrt/list_read/
    list_replace/app_projection の checksum 不一致を修正。
  - `xaPhiNeedsReloadOnEdge` が slot 併合した phi の xa レジスタを reload 省略
    していた。slot を書いた body 結果が xa を持つ場合だけ省き、それ以外は
    reload。math_nbody の checksum 不一致を修正。
  - `walkCond` が `xyo.wait_until` の条件ブロックにも condTreePlan を適用し、
    bnot を elide して result slot 未書込にしていた。wait_until 条件は
    loadBool で直接読むため plan 対象外に。sched_threads の0スコア/単純
    wait_until ハングを修正（sched_threads 12.3k ops/ms）。
  - `xyo.mod` の boxed helper path で r8（被除数 bits）退避がタグ検査の後ろに
    あり、タグ付き入力（bool/文字列）で古い r8 を helper に渡していた。
    退避をタグ検査前に移動。type-feedback の mod_then_add/mod_self 修正。
- **検証**: native execute 326 assertions（既知 control-stop-all-leaks のみ）、
  LLVM execute 335 assertions、native unit tests `xyo-tests` 全 pass
  （type feedback 6443/0 含む）、performance 全47行の非sched checksum が
  interpreter と一致（sched は反復回数が実行速度依存のため期待どおり変動）。
  scratch-bench runs=1: **overall 255,070**（Loops 618M, Vars 127M,
  Math 699k, Strings 185k, Lists 90k, Algo 93k, Apps 5.5k, Scheduler 1.28k）、
  parity 2655/2656（既知 Sound: Stop And Restart Test 3 のみ）。

## 2026-12-17 追記22: parity 最後の1件（Sound: Stop And Restart Test 3）修正 — タグ付き定数の f64 読み

scratch-bench parity の唯一の残存失敗 **Sound: Stop And Restart Test 3**
（Sprite1 の stop all sounds が別スプライトの play-until-done を解放しない）を修正。

- 再現: 同じ2スプライト構成を mini 化しても通常モードでは通るが、parity
  プロジェクトの `_twconfig_ {"turbo":true}` 相当（`--turbo`）で **native
  だけ** `T3=0`、LLVM/interpreter は `T3=1`。native の `wait 0.05` が
  turbo 中ほぼ 0ms で完了していた（非 turbo では 1 フレーム待つため
  露見しにくかった）。
- 原因: `ldD` の `xyo.const` 経路がタグ付き bits をそのまま double として
  bitcast していた。Fractch 由来の数値リテラル `wait 0.05` は数値文字列の
  text shadow（`xyo.const` の string bits）なので、NaN として読まれ
  `loadF64Healed` の heal で 0 に化け、`xyo_wait_begin` の duration が 0
  になっていた。turbo では frame 間隔が 0.1ms 程度なので、observer の
  `wait 0.05` が `stopAllSounds` の audio.update() による waiter 解放より
  先に sample してしまい `sndpen_seen=0`。
- 修正: `ldD` の `xyo.const` は `constNum`（<= kNan は raw bit、タグ付きは
  コンパイル時 `xyo_to_num`）で数値化してから loadDConst。
- 検証: mini turbo native で `wait_dt`・repeat とも約 0.05s、Stop And Restart
  の T1/T2/T3=1/0/1。scratch-bench parity native **2656/2656 (100%)**、
  native execute **326 assertions**（既知 control-stop-all-leaks のみ）、
  native `xyo-tests` 全 pass（type feedback 6443/0 含む）。
