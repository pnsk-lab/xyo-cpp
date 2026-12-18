# Native JIT ラウンド5: xyo.call の lowering 改善とインライン化（2026-12-16）

対象: `src/jit/native/lower_native.cpp`。テーマは手続き呼出し ABI の削減と
lowering 時の小手続きインライン化。sha256_16384（native 27-29ms vs LLVM 8ms）が
主目標だったが、**sha256 はほぼ動かなかった**。検証ゲートは全て維持。

## 実施した変更

### 1. ABI 改善（採用）

- **reporter 手続きの戻り値を out スロット経由から rax 直返しへ**。
  呼出し側は `&outslot` を rsi に渡して procret が `*outptr = v` して
  caller が再読していた（往復 3 メモリ操作）のを、callee の epilogue を
  rax 生存で通過させ caller が直接受ける形に。out スロット確保・初期化・
  null 検査が全て消えた。ABI は直接 call のみなので codegen 内閉鎖。
  epilogue の warp 復元は rcx へ移し、procret 未実行経路のデフォルトは
  prologue で `rax = kUndefinedBits` に初期化。
- **noStop 解析による stopped 検査の除去**: モジュール全体で「callee と
  推移的 callee に stop 系 op（xyo.stop/compat/direct/wait 系）が無い」
  関数を fixpoint 計算し、それらへの call 後の `c->stopped` 検査
  （load+test+branch）を省略。sha256/fib の全小 proc が該当。
- **引数の一時スロット受け渡しを除去**: SSA オペランドは副作用のない
  読みなので、call ごとの「引数評価→一時スロット spill→引数レジスタへ
  reload」（2 メモリ操作/引数）をやめ、`loadAsBits` の結果 rax から
  直接引数レジスタ/スタックへ積む。loadAsBits は helper を呼ばず
  rax/xmm0 だけを使うので衝突しない。

### 2. lowering 時インライン化（採用だが効果は中立）

- 適格性: 単一平坦ブロック・構造化制御フロー/yield/wait/stop/compat/
  direct/parfor なし・命令数 ≤ `XYO_NATIVE_INLINE_MAX`（既定 40）・
  非再帰（call を含むものは全宛先が適格のときのみ fixpoint で適格化、
  循環は非適格のまま）。procret は末尾 1 回まで。warp 手続きでもよい
  （適格本体は isWarp を観測する機構を含まないため）。
- 展開: `xyo.call` emit 時に callee 本体 op を直接 emit。`xyo.arg` は
  呼出し側の operand SSA 値への読み替え（spill/copy を両方消す）、
  `xyo.procret` は retSlot 代入 + done ラベルへの jmp に置き換える。
  ネストは `kMaxInlineDepth=8` まで（p3→p9/p10 のような入れ子を許す）。
- scan 系（xmm/gpr 割付の使用数カウント・loopHasHotCall・
  collectTopLevelDefs）をインライン展開対応にした: 展開される call は
  本体 op がその位置にあるものとして数え、**xyo.call が消えたループでは
  xmm 割付が発火する**（タスクの予想どおりの相互作用 — 実際 sha256 の
  p1 で hotcall skip していたループが cap200 で割付されるようになった）。
- `XYO_NATIVE_NOINLINE=1` で無効化可能。

### 3. 副産物の修正

- **xmm 割付の hot-call 判定から xyo.loop_yield/xyo.warp_yield を外した**:
  これらは hot パスではカウンタ検査のみで call は cold パス（1/64 回または
  実際に譲るとき）に出る。これで warp ループ全般で xmm 割付が発火可能に
  なった（sha256 では neutral だが意味のある修正）。
- **getvar ストア転送キャッシュ**（`varFw`）: 同一直線区間で
  `setvar x=...; getvar x` の再読を書いた SSA 値へ転送。region 合流・
  call/compat/yield 境界で全クリア、リスト op は自変数スロットのみ無効化。
  `XYO_NATIVE_NOVFW=1` で無効化、`XYO_NATIVE_VFWDEBUG=1` で統計。
  ※デバッグ出力で std::string_view を fprintf %s に渡す UB があり
  一時 SIGSEGV した — 修正済みだが同種の落とし穴に注意。

## 計測（self-timed median、build/xyo + XYO_JIT_BACKEND=native）

| bench | ラウンド5前 | ラウンド5後 | 備考 |
|---|---|---|---|
| sha256_16384 | 28-29ms | 27-29ms | **中立**。checksum OK |
| fib_27 | 13-14ms | 12-13ms | 微改善（ノイズ級） |
| micro_append_5000000 | 4-5ms | 3-4ms | 維持 |
| quicksort_4000 wall | 37-42ms | 39ms | 維持 |
| proccall_20000000 wall | 2405-2452ms | 2376ms | 微改善 |

sha256 でのインライン化の効果:
- cap40（既定）: 中立（圧縮ループの p3-p8 は 96 op で cap 超過、p9/p2 のみ
  適格だが主に cold 経路）。
- cap200（全手続き適格、xmm 割付も発火）: **悪化 29→36-46ms**。
  完全展開で圧縮ループが ~600 op 化し、スロット往復の mem traffic が
  call ABI 削減分を上回る。MIR レベル inline（XYO_NATIVE_INLINE=1）も
  33-36ms で同様に悪化（sha256 の proc は reporter ですらないので
  MIR inline はほぼ対象外だが）。

## 検証ゲート（最終状態、全てパス）

- `cmake --build build-native -j 4` / `cmake --build build -j 4` 両方成功。
- native fixtures: 115/116・326 assertions（control-stop-all-leaks は
  ラウンド前からの既知 fail）。
- llvm build fixtures: 115/116・334 assertions。
- xyo-tests ユニット: test_lower_native 12/12、x86_emit 73/73。
- checksum parity: sha256/micro_append/fib/quicksort/bubblesort/sieve/
  mergesort/collatz/proccall 全て interp/native 一致。

## 残課題と設計メモ

### sha256 が 8ms の LLVM に勝てない本当の理由（再確認）

ABI コストは律速ではなかった。27ms の内訳は依然として
「スロット住み SSA 値の load/store traffic + boxed f64 演算の
タグ検査/box-unbox」。xmm/gpr 割付は「ループ内完結・トップレベル定義・
f64 型」という条件が sha256 の値（大半が !xyo.value boxed）に合わず、
write-through でも store が消えない。完全インライン化が悪化したのは
この traffic が単調に増えるため。**次に効くのはレジスタ割付（線形
スキャンで slot を発行しない値の保有）だがこれは大改修**。

### u32 演算の整数化（タスク3・設計のみ）

sha256 の and32/xor32/rotr32 は f64 での分解
（`floor(x/2^i) mod 2 * 2^i` の総和 + `mod 2^32`）で表現されている。
設計案:
1. MIR 解析で「0 ≤ v < 2^32 の整数」区間を伝播（list.item.num of pow2 表、
   mod 2^k、floor(x/2^k) band、u32 加算は mod 2^32 で閉じる）。
2. `floor(x/2^k) mod 2^m` パターンをビット抽出 `(x >> k) & ((1<<m)-1)` へ、
   `mod 2^32` は u32 wrap へ、加算連鎖は i64/i32 add + 最終 mod へ畳む。
3. テーブル参照（pow2 リスト）は定数畳み込みまたは削除。
4. 出力は f64 で正確（u32 値域は全て binary64 厳密）なので意味論一致が
   証明できる — matpow と同じく「証明できた箇所だけ」適用し、
   不明なら f64 経路を残す。
実装規模は MIR パス + lowering の両方で大きく、1 ラウンドでは収まらない。
LLVM 側で既に .i 昇格系があるなら、そのパターン認識の移植が近道。

### その他

- inlining の cap 40 は sha256 には効かないが小さい proc には中立〜微益。
  より良いヒューリスティックは「call 1 回のコスト vs 展開後 op 数の
  重み付け」だが、slot 住み lowering では op コストが均質でない
  （helper call を含む op は高い）ため単純な op 数は良い指標でない。
- reporter 手続き（procret で値を返すもの）を多用するプロジェクトでは
  rax 直返し + inline の効果が大きいはず（sha256 は res 共有変数方式で
  reporter ですらなかった）。
