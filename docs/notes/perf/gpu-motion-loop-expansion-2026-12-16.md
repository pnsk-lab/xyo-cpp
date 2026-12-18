# GPU 並列 VM: motion / while 条件の対応拡張 (2026-12-16)

## 追加した対応

- `motion_movesteps` — heading 方向へ移動。Scratch 参照と同じ
  `radians = (90 - direction) * π / 180`、`dx = steps*cos(radians)`、
  `dy = steps*sin(radians)` を binary64 で計算し、既存 `gotoXY` の
  fence clamp と pen stroke を通す。
- `motion_pointindirection` / `motion_turnright` / `motion_turnleft` /
  `motion_direction` — heading を lane 状態として持ち、Scratch の
  `wrapClamp(-179, 180)` で正規化する。非有限値は Target::setDirection と
  同様に無視する。
- heading の書き戻しは pen 属性と同じ成分別最終ライタ方式。laneOut の
  末尾に direction を追加し、flags bit13 (`kLaneFlagDirection`) で判定する。
- `control_while` / `control_repeat_until` の条件に `operator_equals`
  （`not` で `!=`）を追加。既存の `<`/`>`/`not` と組み合わせて
  `<=`/`>=`/`==`/`!=` を counted while として扱える。
- 実行時の lane 数導出に `==`（一致時のみ 1 反復）と `!=`（差分が
  step で割り切れるときだけ）を追加。割り切れない・非有限は CPU へ戻す。

## 安全条件

`motion_movesteps` は位置と heading の両方を読む。反復間で位置が
持ち越されると全レーンが同じ dispatch 位置から動いてしまうため、
本体が位置を書く場合は移動前に x/y の両方が反復内で確定していること、
本体が heading を書く場合は移動/参照前に point/turn で確定していることを
CFG 解析で要求する。turn による累積 heading（`turn; move` だけのループ）や
位置未設定の move は CPU にフォールバックする。

## 検証

- `xyo-gpu-tests` — 260 checks / 0 failures（motion の compile 受理・拒否、
  while `==`/`!=` の lane 数導出を含む）
- Vulkan live (`XYO_VK_DEV=llvmpipe`) — 91 checks / 0 failures
  （direction 0 で move 10 が y≈10、turnright 90 で方向 90→180、
  最終 heading/position/writeback の検証）
- `xyo-tests` — 80,466 checks / 0 failures（GL chunk plan 44 checks を含む）
