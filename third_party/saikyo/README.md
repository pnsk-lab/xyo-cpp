# third_party/saikyo — Project SAIKYO (vendored)

`Project-SAIKYO-v0.18-WholeProgram.zip`（v0.17 系、"Mathematical Equality Saturation"）から
`include/` ヘッダをそのまま vendored したもの。解析専用のヘッダオンリーライブラリで、
外部依存なし・C++20（`__int128` 拡張必須）。

上流の README・テスト・CLI は `project-saikyo-program/` を参照（git 管理外の取り込み元）。

## 注意

- 例外を多用するため、取り込む翻訳単位は `-fexceptions` でコンパイルする必要がある。
  xyo 本体は `-fno-exceptions` なので、本ライブラリを触るのは `src/jit/saikyo_bridge.cpp`
  に限る（例外はブリッジ内で catch し、ホスト側 API は no-exception）。
- `-ffp-contract=off -fno-fast-math` 前提（上流 CMakeLists と同じ）。
