# GPU 並列 VM の f64 化とペン対応 (2026-12-16)

## 背景

GPU オフロード VM (`src/gpu/`) は f32 のスタック・変数・レーン出力を持ち、
Scratch の binary64 演算に対して精度不足だった。正確な整数以外は境界の
厳密性ガードで CPU に戻していたため、小数の計算やペン座標・色の誤差も
残っていた。ペンでは `pen down` を既に down の状態で呼んだとき GL シェーダが
点を打たず、Scratch/CPU と結果が異なっていた。

## 実装

- VM の型を f64 に統一した。`Program::constants` + `OP_PUSH64` で f32 に
  収まらないリテラル（例 0.1、2^25+1）を厳密に埋め込み、旧 `OP_PUSH` は
  f32 bits を f64 へ正確に拡張する。
- `ExecRequest` の globals / params / laneOut を double にした。
  laneOut の flags と wbMask は uint32 を厳密に表せる f64 整数として格納する。
- GL の VM シェーダは Vulkan と同じ `src/gpu/shaders/gpu_vm.comp` を
  CMake で C++ raw string へ埋め込み、単一実装にした。GLSL の double には
  sin/cos/tan/asin/acos/atan/log/exp が無いため、多項式実装を追加し、
  Scratch の sin/cos/tan の 1e10 丸め・`Math.round`・tan の ±Infinity を
  再現した。乱数は 53bit の double で [0,1) を返す。
- Vulkan は `shaderFloat64` を有効化し、非対応デバイスは選択しない
  （CPU JIT へフォールバック）。SSBO に定数表 binding 6 を追加した。
- ペン: `pen_penDown` は常に点を打つ（コード・解析コメントも一致させた）。
  本体に penDown/penUp が無いループは、dispatch 時 penDown のまま位置を
  変更すると前レーン終端位置に依存するため CPU へ戻す。移動の無い本体
  （色・サイズ変更だけ等）は dispatch 時の pen 状態で全レーンを開始する。
- induction の step/minOff/maxOff を double で保持するよう修正し、
  厳密整数範囲を ±2^24 から ±2^53 に広げた。

## 検証

```sh
./build/tests/xyo-gpu-tests
XYO_TEST_VULKAN=1 XYO_VK_DEV=llvmpipe ./build/tests/xyo-gpu-tests
XYO_JIT_MODE=eager ./build/tests/xyo-tests
```

- `xyo-gpu-tests`: 239 checks / 0 failures
- Vulkan live (Mesa llvmpipe): 86 checks / 0 failures
  （0.1+0.2、sin/cos/tan/asin/acos/atan/ln/log/exp/10^x の double 精度、
  ペン初期状態のキャリーを含む）
- `xyo-tests`: 80,466 checks / 0 failures（GL chunk plan 44 checks を含む）

## 残課題

- 描画レコード (`recs`) は従来の vec4 float 配列のまま。VM の座標・色は
  double で計算するが、ラスタライズへ渡す直前に float へ落とす。
- `motion_movesteps`/turn、`pen_clear`/`pen_stamp` などは従来どおり
  コンパイル対象外で、CPU ループへ安全にフォールバックする。
- f64 非対応の GL/Vulkan 実装ではオフロードせず CPU で実行する。
