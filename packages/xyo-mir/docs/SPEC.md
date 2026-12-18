# xyo-mir v2 仕様書（純粋 Scratch 中間表現）

`xyo-mir` はランタイム・GPU コード生成・LLVM に一切依存しない **純粋な Scratch 構造化 SSA 中間表現（IR）ライブラリ & CLI** である。

---

## レイヤー構成

```text
.sb3 / project.json
   │
   ▼  [1] src/parser/   ── パーサー層（型付き Sb3Project AST、IR 非依存）
   │
   ▼  [2] src/lower/    ── Lowering 層（Sb3Project → ir::Module）
   │
   ▼  [3] src/ir/       ── IR コア層（Structured SSA Model / Types / Cast / Verifier）
   │       ▲
   │       │  IR → IR（同一スキーマ上の多段最適化）
   ▼  [4] src/opt/      ── 最適化レイヤー群
   │       ├── type_flow.rs     (14-bit TypeMask 伝播・変数型推論)
   │       ├── const_fold.rs    (演算事前計算・定数分岐/ループ簡約)
   │       ├── cse.rs           (共通部分式除去)
   │       ├── dce.rs           (デッドコード・到達不能 Op 削除)
   │       ├── loop_promote.rs  (ループ変数の F64 SSA iter_args 昇格)
   │       ├── if_hoist.rs      (CtrlIf 重複純粋式の巻き上げ)
   │       └── list_vec.rs      (リスト演算化: ListZip / ListMapScalar)
   │
   ▼  [5] src/printer/  ── 人間可読 IR Printer（片方向出力、パーサー不要）
      + JSON シリアライズ（正本、各バックエンドへ受け渡し）
```

---

## 設計原則

1. **正本は構造化データ（JSON）、テキストは片方向 Printer のみ**
   - 文字列 IR パーサーは持たない。
   - `src/printer/` が変数名・リスト名・文字列定数を解決した人間可読テキストを出力する。
2. **High IR と Optimized IR は同一スキーマ**
   - すべての最適化パスが `Module -> Module` として反復・合成できる。
3. **ランタイム非依存・バックエンド非依存**
   - Value ABI（NaN-boxing / ホストハンドル）、中断実装（状態機械 / ファイバ）、GPU/CPU 実行手段はすべて外部バックエンドの責務とする。
4. **意味的リスト演算（`ListZip` / `ListMapScalar`）**
   - `opt::list_vec` が反復間独立・非中断・リスト長不変な `CtrlForEach` ループを検出し、高レベルなリスト演算 Op へ昇格する。

---

## CLI

```sh
xyo-mir lower project.sb3 [--opt] [--format text|json] [-o out]
xyo-mir opt   input.json  [--format json|text] [-o out]
xyo-mir print input.sb3   [--opt]
xyo-mir verify input.json
```
