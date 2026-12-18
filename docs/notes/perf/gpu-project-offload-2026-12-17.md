# RayTracersandPathTracers の GPU オフロード対応 (GPU-004, 2026-12-17)

対象: `debug/RayTracersandPathTracers.sb3`（BVH ターゲットの key r / key p）。
これまでホットループがほぼ CPU に落ちていたため、以下を GPU VM に追加した。

## 容量と数値

- `Program` の slot / writeback 上限を 96 / 128 → **256 / 256** に拡張
  （shader の `slots[256]`、`wbMask[8]`、`defMask[8]`、GL/Vulkan/plan の検査も統一）。
- グローバル変数・リスト要素のスナップショットを `cast::toNumberOrNaN`
  ベースの `gpuNumber` で変換し、JSON 由来の数値文字列（例 `"1"`）を受理。
  数値テキストリテラルは strict 文脈（直接代入・条件・引数など）では
  従来どおり往復一致のみ、非 strict 文脈では有限数値なら受理する。

## 読み書き両方あるリスト

同一ループ内で read と write の両方があるリストは、先頭アクセスが
`delete all` かどうかで 2 方式に分類する。

1. **private list（reset モード）**: 各レーンが先頭で `delete all` してから
   使う lane-local リスト。`pdata`（binding 8）をレーン×リストで確保し、
   append/replace/insert/delete/deleteall と読み取りをレーン内で完結。
   終端状態は最終レーンから `pout`（binding 9）で CPU へ戻し、dispatch
   成功後に実リストへ反映する。`delete all` 前の読み書きは shader guard。
2. **snapshot-RW**: dispatch 時のリストをスナップショットとして読み、
   各レーンが一意な index を `replace` する方式。レーン内で書いた後の
   読み取りには書いた最新値を返す。write は既存のリストイベントとして
   記録し、CPU が lane 順に適用する。shader は 1 レーン 1 index・
   replace のみを要求し、runtime は適用前に別レーン間の同一 index 重複を
   検出して不一致なら副作用なしで CPU へ戻す。read/write がネストした
   ループ内にある場合はコンパイル時に拒否する（外側レーンが複数 index を
   触るため）。未使用のスナップショットリストは `readLists` に従来どおり
   数値スナップショットされる。

## guarded slot（非 affine な carried 変数）

`analyzeRecurrence` で affine と証明できない carried 変数を拒否せず、
dispatch 時値のスナップショットから初期化する。shader は `defMask` で
初回書き込みを追跡し、書き込み前読み取りが起きたレーンを `flags` 上位
16 bit に記録する。CPU はそのビットが立った変数について、全レーンの
終端値がスナップショットと一致することを確認できた場合だけ結果を採用する
（一致しなければ CPU フォールバック）。これにより「どのレーンもその
変数を読み取り前に読まない」か「全レーンが同じ値のまま終わる」ループだけが
並列実行される。

## recurrence / 条件

- `InductionVar` に `stepGlobal` / `stepSign` を追加し、step がグローバル
  変数（例 `@res`）でも affine 再帰として証明できるようにした。
- 初期値・step・中間/終端値の runtime 検査を `exactDyadic`（|v|<2^33、
  2^-20 の倍数）に緩和し、`pt.py = -1.5` のような半整数初期値と整数 step
  を受理する。while のレーン数導出は従来どおり厳密整数。
- `penDown` が本体先頭にあり得るループは、全レーンが penUp から開始する
  仮定で CFG を再試行し、`Program::penUpStartRequired` を立てて実行時に
  dispatch 時 penDown が true なら CPU へ戻す。

## target Y の carried 進行

本体の唯一の Y 更新が無条件の `motion_changeyby`（定数またはループ外の
数値グローバル）で、他の Y 更新（`sety`/`gotoxy`/`movesteps`）が無い場合、
レーン k の初期 Y を `startY + k*step` として初期化する。runtime は step と
startY/終端値が dyadic 範囲内であることを検査する。pen 属性の carried 進行は
未対応（`pendown before attributes set` で CPU）。

## イベント/レコード容量

- 内側 `control_repeat` の `TIMES` が動的な場合の容量見積もりを、レコードと
  リストイベントとも 512 倍に引き上げた（上限 2048/レーン）。
- 従来 `TIMES` の literal 判定が `shadowOf` で隠れ shadow の 0 を拾っていた
  ため、動的ループなのに 0 倍で見積もられるバグを `blockOf` 優先に修正。

## 検証結果

- `xyo-gpu-tests`: parallel 310 checks / 0 failures、Vulkan live 152 checks /
  0 failures（private list、snapshot-RW の read-after-write・重複 index
  フォールバック、guarded slot の受理/フォールバック、carried Y を追加）。
- `xyo-tests`（`XYO_JIT_MODE=eager`）: GL chunk plan 47 checks / 0 failures を含む
  GPU 関連は 0 failures（最終確認時、並行作業中の scheduler fiber-chain テスト 1 件のみ
  失敗していた。GPU 変更外）。
- プロジェクト実測（`XYO_DANGER=1`、`XYO_GPU_DEBUG=1`）:
  - key p: `kF` 172800 lanes が 1 回、`oP` 3948 lanes が 1 回、内側 `bl`
    480 lanes が行ごとに実行（10 秒で 12 回、exec failed 0）。`k!` は
    外側ループで snapshot-RW の多重 index アクセスになるため CPU に戻り、
    その本体から内側 `bl` が GPU 実行される。
  - key r: `jW`（r.reflect）11 lanes が 10 秒で 141 回実行（exec failed 0）。
    外側 `iH` は pen 属性（色）が行をまたいで carried のため CPU。

## ソフトウェア OpenGL の扱いと負荷対策 (2026-12-17 追加)

- llvmpipe 等のソフトウェア OpenGL では、GPU VM の 480 レーン実行に
  1 dispatch あたり約 130ms かかり（同じ処理を CPU JIT で行うより
  大幅に遅い）、パストレーサーの 360 行で数分オーダーになっていた。
  さらに読み取り 55 リスト（約 130 万要素）のスナップショットを
  行ごとに作り直していた。
- 対策 1: GL レンダラの `gpuComputeAllowed()` で GL_RENDERER が
  llvmpipe / softpipe / swrast / SwiftShader 等なら既定で GPU VM を
  使わない。`XYO_GPU_SOFTWARE=1` / `XYO_GPU_FORCE=1` / `XYO_TEST_GPU=1`
  で明示的に強制できる。runtime は dispatch 前にこの判定を見て、
  スナップショット生成も行わずに CPU ループへ戻す。
  これにより通常の `xyo play` は key p の 2 フレームが 30 秒超から
  約 5.7 秒（CPU JIT と同等）になった。
- 対策 2: 読み取りリストの Value→double スナップショットを
  Value bits 比較でキャッシュする。テクスチャ 648000 要素などの
  数値文字列リストは初回だけ変換し、以降は再利用する。
  GPU イベント適用時は replace をキャッシュへ反映し、構造変更は
  キャッシュを無効化する。
- 対策 3: GL の list SSBO は前回アップロード内容と比較し、変化した
  範囲だけ `glBufferSubData` で更新する（pt:r/g/b の行更新では
  1.3M double 全転送を数 KB に削減）。
- 強制時のタイミング（llvmpipe, key p）: スナップショット 2.6ms/行、
  実行 130〜156ms/行（480 レーン）。ハードウェア GPU では実行側が
  大幅に短くなる。

## 再発防止と CPU 側の追加最適化 (2026-12-17 追記)

- **小レーン GPU 化の撤回**: 11 レーンの `r.reflect` ループ（`jW`）は
  1 画素ごとに呼ばれ、50 リスト（約 130 万要素）のスナップショットを
  毎回作っていた。llvmpipe では 8 秒で 335 dispatch、ハードウェア GPU
  でも 1 フレーム 172800 回の dispatch になる。既定 `XYO_GPU_MIN=16`
  に戻し、11 レーン以下は CPU に残す。runtime は pen 状態だけで拒否
  できるループ（`a@` 等）をリストスナップショット構築前に判定する。
- **CPU JIT のリスト削除/全削除 inline 化**: `r.stack` の
  `delete item (length of r.stack)` は末尾 pop として SList の長さだけ
  を更新する fast path にした（中間削除・特殊 index は helper）。
  `delete all` も非 null・非 adaptive の通常リストは inline。
  llvmpipe 環境の CPU 実行で key r の `xyo_list_delete` 呼出しは
  296M → 0 になり、1 フレームの実時間も短縮。
- **数値⇔キャッシュ済み数値文字列の比較**: `xyo_lt`/`xyo_gt`/`xyo_eq`
  が SStr の `numState`/`numCache` を直接見て比較する。Scratch の
  数値比較（数値と数値文字列）で `cast::compare` の汎用経路に落ちる
  回数を減らした。
- **注意**: ペン描画を伴うキー r は画素間・行間でペン位置/色が
  キャリーするため、現状の汎用解析では GPU ループにできない。CPU JIT
  の実行時間が支配的で、ハードウェア GPU でもこの区間は速くならない
  （GPU 化できているのはペン非依存のループのみ）。

## 実 GPU（RTX 3070）での計測と実時間化 (2026-12-18)

実機 OpenGL 4.6 / NVIDIA RTX 3070 を有効にして測った結果。f64 VM 経路
（`gpuExecParallel`）は 480 レーンの home で 1 行 200〜280ms、360 行で
約 80 秒/フレームだった（CPU JIT は約 3 秒/フレーム）。`--gpu-realtime`
のネイティブ f32 カーネルでも初期状態は path 234ms/フレーム、ray
1.46 秒/フレームと遅かった。以下を実施:

1. **`xnum_()` ラッパーの除去**: 生成 GLSL に 2000 個以上入る
   `xnum_(expr)`（NaN→0）をパーサで再帰的に除去（`XYO_GPU_EXACT_NAN=1`
   で元に戻せる。関数定義自体はテストのソース検査用に残す）。
2. **リストメタデータを uniform 化**: `lmeta[]` を SSBO から
   `uniform uvec2 lmeta[]` にし、dispatch ごとに `glUniform2uiv`。
3. **リストデータを SoA + ビットセット化**: binding5 を `float le[]`、
   binding1 を `uint lnone[]` に分離し、`packLists` で NaN/none を
   0 とビットに正規化。ランダム 4B ロードになり帯域・L2 を節約。
4. **条件の bool 直接生成**: `control_if` / `repeat_until` の
   `(cond ? 1.0 : 0.0) != 0.0` をやめ、比較・and/or/not を bool で emit。
5. **リスト/スタック index の floor 除去**: `idx >= 1 && idx < len+1`
   の後に `uint(idx)`（正の floor と一致）。`xsdel_` は末尾 pop を
   ループ省略。
6. **レイ描画のフレームキャッシュ**: 初回のレンダリング結果を保持し、
   リスト・変数・ペン位置/色/サイズ/penDown が不変なら以降のフレームは
   GPU dispatch を省略（`completed` は進める）。writeBack 後に fp 変数
   スナップショットと accum スナップショットを更新し、自己書き戻しで
   キャッシュが無効化されないようにした。パスモードの累積も同じ
   スナップショット更新で毎フレーム reset されないよう修正。
7. **自動解像度（opt-in）**: `XYO_GPU_REALTIME_AUTO=1` で ray の
   内部解像度を `sqrt(面積/16384)` に下げる。`XYO_GPU_REALTIME_PIXELS`
   で目標画素数を指定。既定はプロジェクトの `@res` のまま。

実測（480×360、ドライバキャッシュ warm、RTX 3070）:

- key p (`--gpu-realtime path`, 1 sample/フレーム): 33〜39ms/フレーム
  （24〜27fps）。CPU JIT 約 3 秒/フレーム、f64 VM 約 80 秒/フレーム。
- key r (`--gpu-realtime ray`, 11 samples): 初回約 325ms、以降は
  フレームキャッシュで表示 60fps（シーン/変数変更時のみ再描画）。
  以前は毎フレーム 1.46 秒掛かっていた。
- 初回の GLSL コンパイルは 15〜25 秒（NVIDIA ドライバのディスクキャッシュ
  後はほぼ 0）。デバッグは `XYO_GPU_TIMING=1` / `XYO_GPU_DEBUG=1`。

注意: `xnum_` 除去と SoA の NaN→0 は通常の描画では高速だが、NaN を
含む比較の厳密再現が必要な場合のみ `XYO_GPU_EXACT_NAN=1` を使う。
