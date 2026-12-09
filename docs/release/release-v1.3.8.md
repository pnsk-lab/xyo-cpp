# v1.3.8 — pen stamp の GPU エフェクト適用

`debug/backrooms_2dgs.sb3` のような、1 フレームに多数の pen stamp を行い、
かつ graphic effect が連続的に変化するプロジェクトの著しい低速化を修正した。

## 変更内容

- pen stamp ごとに CPU で graphic effect 適用済み bitmap を生成して texture
  upload していた経路を、shared OpenGL pen では GPU 側処理へ移した。
- costume サイズの effect texture を GPU で materialize してから pen FBO へ
  stamp する。materialize に失敗した場合は単発 shader、さらに使えない場合は
  従来の CPU 経路へ fallback する。
- stamp shader の初期化を初回だけにし、stamp ごとの不要な GL context switch
  を除去した。
- `GlEffects` は ghost alpha・RGBA8 quantization を扱い、spatial effect が
  あるときだけ bilinear filter を使う。
- HQ pen で nonlinear な effect を使う場合は、CPU 側の effect bitmap 合成
  意味論を維持するため CPU fallback にする。
- color / fisheye / whirl / pixelate / mosaic / brightness / ghost の
  CPU/GPU stamp parity 回帰テストを追加した。

## 計測

X11 / RTX 3070 / 90 frames:

- `debug/backrooms_2dgs.sb3` wall time: 約 30〜33 s → 3.3〜3.5 s
- frame interval median: 33.4 ms
- `effect_build_ms`: 0
- `stamps=16556 gpuStamps=16556`
- `readbacks=0`

このプロジェクト自体が 30 fps に pacing しているため、ほぼその下限に達する。

## 検証

- `ctest -R '^(xyo-runtime-pen-journal-parity|xyo-render-tests)$'`: PASS
- `xyo-gpu-tests`: 345 checks / 0 failures
- X11 `stamp-fx-parity`: PASS（negative color を含む）

## 既知の残課題

X11 の `svg-usage` text stamp には 1 件の残存差分がある。CPU forced では
pass し、今回の effect parity とは独立した GPU stamp の text 描画差分である。
