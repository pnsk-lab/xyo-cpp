# インタプリタ経路の SAIKYO 閉形式ループ（2026-12-19）

## 背景

SAIKYO 閉形式ループ（`src/jit/closedform.*` + `xyo_saikyo_eval`）は
これまで JIT コンパイル経路（`emitClosedFormPlan`）にしか載っていなかった。
`--jit=off` や HotSpot 昇格前のインタプリタ実行では、多項式ループが
逐次のままだった。

## 変更

`ctlRepeat`（`src/blocks/core.cpp`）のループ初回エントリで、warp モードの
`control_repeat` に対して `analyzeClosedForm` を試し、証明書が取れたら
`xyo_saikyo_eval` で最終値を直接評価してループを 0 反復で終了する。

- **warp 中のみ**（`StackFrame::warpMode`）。非 warp ループは反復ごとに
  yield する意味論なので、他スレッドからの中間状態観測を変えないよう
  対象外（JIT 側と同じ判断）。
- **安全構造は JIT と同じ**: コンパイル時（ここでは初回実行時）に証明、
  実行時に初期値・反復回数が証明ドメイン内か検査、外なら逐次フォールバック。
- 解析結果は `BlockCached` に型消去でキャッシュ（`saikyoChecked` /
  `saikyoPlan`）。判定は mutex 付きで 1 回だけ。eval の成否は実行時の
  初期値に依存するので、ドメイン外 reject はキャッシュしない（安い）。
- trip は `ctlRepeat` が使う `jsRound`（JS Math.round）後の値を渡す。
  証明書の count 式と一致しなければ eval 側が拒否するので bit 一致。
- `TIMES=0`（eval 戻り値 2 = 書き込み無し）は変数を一切書き換えずに
  ループ終了する（初版は out=0 を書き戻して変数を 0 に潰すバグがあった。
  `test_saikyo_interp` の zero-trip テストで検出）。
- `runtime.blockCountEnabled` 時は無効（ブロックカウント計測を壊さない）。
- `XYO_SAIKYO=0` で無効、`XYO_SAIKYO_DEBUG=1` で評価ログ（既存と共通）。
- `closedform.cpp` は LLVM/JIT 非依存なのでコアへ移動し、
  `XYO_JIT=OFF` ビルドでも interp 経路が使える。

## 検証

- `tests/unit/test_saikyo_interp.cpp`（25 checks）: JIT off で
  - `repeat(1000){y+=x*x; x+=1}` が閉形式で走り逐次シミュレーションと一致
  - 非整数初期値（x=0.5）はドメイン外で逐次フォールバック・結果一致
  - TIMES=0 は書き込み無し
  - 非 warp 手続きでは適用しない（結果は一致）
- `test_saikyo` 22 checks、`xyo-tests` 全体 0 failures。
- execute フィクスチャ 115/116（interp / eager 両方）。
  `control-stop-all-leaks.sb2` の 1 件は `XYO_SAIKYO=0` でも同じ表示で、
  assert は通っている pre-existing のハーネス表示上の失敗。
- 実測 `repeat(100000){y+=x*x; x+=1}`、JIT off: saikyo 有り 25ms / 無し 66ms
  （プロセス起動込み。証明は状態 32bit 箱ラダーで通る）。

## 残課題

- ctest の `xyo-plamo-native-*` 数件は「xyo-jit: compiled」ログ文字列を
  期待するが native バックエンドは「compile top=」を出す pre-existing の
  不整合で、本変更とは無関係。
- ドメイン外で逐次へ落ちる場合の解析キャッシュは plan 有りのまま毎回
  eval を試す（eval 自体は blob パース程度で安いが、巨大 blob だと
  反復ごとのコストになる。必要なら reject カウンタで閾値停止も検討）。
