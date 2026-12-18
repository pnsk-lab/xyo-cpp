# Scratch MIR 相互コンパイル基盤 仕様書

## 1. 概要

本仕様書は、Scratch とその他のプログラミング言語を相互に変換できる中間言語、およびその最適化ソフトウェアの設計を定義する。

中心となる方針は、Scratch のブロック構造を直接最適化対象にするのではなく、いったん **MIR** に変換し、MIR 上で解析・最適化・変換を行ったあと、Scratch または他言語へ再生成することである。

Scratch は教育向け・イベント駆動型・ブロックベースの実行環境であり、一般的な言語に存在する次のような機能が直接存在しない。

- スレッド内ローカル変数
- 関数の返り値
- 構造化された関数呼び出しスタック
- 任意精度の型システム
- モジュールシステム
- 例外処理
- 高度な配列・構造体・辞書
- 同期・非同期の明示的制御

この仕様では、Scratch に存在しない機能を、必要に応じて **Scratch 上に実装される仮想マシン** または **ランタイムライブラリ** によって補完する。

これにより、Scratch を単なる出力先として扱うだけでなく、Scratch プロジェクトを解析し、他言語へ変換し、さらに最適化して Scratch へ戻すことも可能にする。

---

## 2. 目的

### 2.1 主目的

本ソフトウェアの目的は、次の 4 つである。

1. Scratch プロジェクトを MIR に変換する。
2. TypeScript、Rust、Python などの他言語を MIR に変換する。
3. MIR 上で Scratch 向け・一般言語向けの最適化を行う。
4. MIR から Scratch または他言語へコード生成する。

### 2.2 想定される変換方向

```text
Scratch  -> MIR -> Scratch
Scratch  -> MIR -> TypeScript
Scratch  -> MIR -> Rust
TypeScript -> MIR -> Scratch
Rust subset -> MIR -> Scratch
Python subset -> MIR -> Scratch
MIR -> WebAssembly
MIR -> JavaScript
MIR -> Native backend
```

初期実装では、次の範囲を優先する。

```text
Scratch SB3 -> MIR -> Scratch SB3
MIR -> TypeScript
TypeScript subset -> MIR -> Scratch SB3
```

---

## 3. 設計方針

### 3.1 Scratch を低級ターゲットとして扱う

Scratch は見た目は高水準だが、コンパイラのターゲットとして見ると制約が非常に多い。

そのため、本仕様では Scratch を以下のように扱う。

- イベント駆動型の VM
- グローバル変数とリストを持つ実行環境
- 文字列・数値・真偽値が動的に混ざる型環境
- スレッドを明示できないが、イベント・クローン・broadcast により並行実行が起きる環境
- 関数呼び出しは「カスタムブロック」による制限付きサブルーチン

したがって、一般言語の意味論を Scratch に落とす場合は、Scratch の機能に直接対応できる部分と、VM で補完すべき部分を明確に分ける。

### 3.2 MIR は Scratch 依存にしすぎない

MIR は Scratch 専用ではなく、Scratch と他言語の中間に置く共通表現である。

ただし、Scratch への変換を最重要ターゲットとするため、次の情報は MIR に保持する。

- スプライト
- コスチューム
- 音
- ステージ
- イベントハンドラ
- broadcast
- クローン
- 変数スコープ
- リスト
- ブロック由来のデバッグ情報
- Scratch ブロック ID 由来の source map

### 3.3 VM を使う変換とネイティブ Scratch 変換を分離する

Scratch には直接表現できる処理と、直接表現しにくい処理がある。

そのため、コード生成モードを複数用意する。

```text
native-scratch
  Scratch の標準ブロックだけで可能な限り自然に生成する。

scratch-vm-runtime
  Scratch 上に VM ランタイムを生成し、命令列を解釈実行する。

hybrid
  高頻度・単純な処理は native-scratch にし、複雑な処理だけ VM に落とす。
```

初期実装では `hybrid` を最終目標とし、まず `native-scratch` と `scratch-vm-runtime` を独立して実装する。

---

## 4. 全体アーキテクチャ

```text
+------------------+
|  Scratch SB3     |
+------------------+
          |
          v
+------------------+        +------------------+
| Scratch Frontend |        | TS/Rust Frontend |
+------------------+        +------------------+
          |                          |
          v                          v
+-------------------------------------------+
|                 HIR                       |
+-------------------------------------------+
          |
          v
+-------------------------------------------+
|                 MIR                       |
+-------------------------------------------+
          |
          v
+-------------------------------------------+
|        Analysis / Optimization            |
+-------------------------------------------+
          |
          v
+------------------+  +------------------+  +------------------+
| Scratch Backend  |  | TypeScript Gen   |  | WASM / Native    |
+------------------+  +------------------+  +------------------+
          |
          v
+------------------+
|  Scratch SB3     |
+------------------+
```

### 4.1 コンポーネント一覧

| コンポーネント | 役割 |
|---|---|
| Scratch Frontend | SB3 の JSON を解析し、Scratch AST/HIR に変換する |
| Language Frontend | TypeScript などを HIR に変換する |
| HIR | 構造化された高水準中間表現 |
| MIR | 制御フロー・変数・スレッドを明示した中間表現 |
| Optimizer | MIR 上で解析・最適化を行う |
| Scratch Backend | MIR から Scratch ブロックまたは VM 命令列を生成する |
| Runtime Generator | Scratch 上に必要な VM・補助ブロック・リストを生成する |
| Source Map | 変換前後の対応関係を保持する |
| CLI | コンパイル、逆コンパイル、最適化、検証を実行する |

---

## 5. 入出力形式

### 5.1 入力形式

初期実装で対応する入力形式は次の通り。

```text
.sb3
.json
.mir
.ts
```

将来的に対応する入力形式は次の通り。

```text
.rs
.py
.wasm
.ll
```

### 5.2 出力形式

```text
.sb3
.mir
.ts
.js
.wasm
.json
```

### 5.3 SB3 の扱い

SB3 は ZIP 形式であり、内部に `project.json`、画像、音声などのアセットを含む。

Scratch Frontend は `project.json` を解析し、次の要素を読み取る。

- targets
- blocks
- variables
- lists
- broadcasts
- comments
- costumes
- sounds
- monitors
- extensions

アセットそのものは MIR に直接埋め込まず、アセットテーブルとして保持する。

```text
asset_id -> file_name -> mime_type -> hash
```

---

## 6. 中間表現の階層

本仕様では、次の 3 層の中間表現を定義する。

```text
Scratch AST / Language AST
        |
        v
HIR
        |
        v
MIR
        |
        v
LIR / Backend IR
```

### 6.1 AST

AST は入力形式に強く依存する表現である。

Scratch の場合、ブロック ID、next、parent、inputs、fields などをほぼそのまま保持する。

### 6.2 HIR

HIR は構造化された高水準表現である。

Scratch の `repeat`、`if`、`forever` などを構造化制御構文として保持する。

例:

```text
event when_green_flag_clicked {
  forever {
    move(10)
    if touching_edge() {
      bounce()
    }
  }
}
```

### 6.3 MIR

MIR は、制御フローグラフ、基本ブロック、命令、ローカル変数、スレッド状態を明示する中間表現である。

MIR は最適化とコード生成の中心となる。

### 6.4 LIR

LIR は各バックエンドに近い低水準表現である。

Scratch 出力の場合、LIR は次のどちらかになる。

```text
Scratch Block IR
Scratch VM Bytecode IR
```

---

## 7. MIR の基本設計

### 7.1 MIR モジュール

MIR はモジュール単位で構成される。

```text
module ScratchProject {
  target scratch_version = "3.0"
  sprites = [...]
  globals = [...]
  functions = [...]
  events = [...]
}
```

### 7.2 MIR の主要要素

| 要素 | 説明 |
|---|---|
| Module | プロジェクト全体 |
| Target | ステージまたはスプライト |
| Function | 関数またはカスタムブロック |
| EventHandler | green flag、broadcast、clone start など |
| BasicBlock | 制御フロー上の基本ブロック |
| Instruction | MIR 命令 |
| Value | 即値、変数、式の結果 |
| Local | スレッド内ローカル変数 |
| Global | Scratch グローバル変数 |
| SpriteLocal | スプライトごとの変数 |
| List | Scratch リスト |
| RuntimeSlot | VM 上で管理する値の格納場所 |

### 7.3 MIR の例

```text
fn main() -> void @sprite("Cat") @event("green_flag") {
entry:
  %x = const.number 0
  local.set $i, %x
  br loop

loop:
  %i = local.get $i
  %cond = lt %i, 10
  br_if %cond, body, exit

body:
  call @motion.move_steps(10)
  %i2 = add %i, 1
  local.set $i, %i2
  br loop

exit:
  ret
}
```

---

## 8. MIR の型システム

### 8.1 基本型

```text
number
string
boolean
any
void
list<T>
object
sprite
costume
sound
broadcast
```

Scratch の実行時は動的型に近いため、MIR は静的型と動的型の両方を扱う。

### 8.2 型モード

```text
strict
  MIR 上で型を厳密に扱う。

scratch-compatible
  Scratch の暗黙変換を再現する。

dynamic
  すべて any として扱い、実行時変換に任せる。
```

### 8.3 Scratch 互換変換

Scratch では文字列と数値の変換が暗黙に行われる。

そのため、MIR には Scratch 互換演算を用意する。

```text
scratch.add
scratch.eq
scratch.lt
scratch.gt
scratch.to_number
scratch.to_string
scratch.truthy
```

通常の言語から Scratch へ変換する場合は、必要に応じて通常演算を Scratch 互換演算へ lowering する。

---

## 9. 制御フロー

### 9.1 基本命令

```text
br label
br_if value, then_label, else_label
switch value, cases..., default
ret value?
call function(args...)
tail_call function(args...)
yield
stop_thread
stop_all
```

### 9.2 Scratch の制御構文との対応

| Scratch | MIR |
|---|---|
| repeat n | loop + counter |
| forever | infinite loop + yield point |
| if | br_if |
| if else | br_if |
| wait until | loop + condition + yield |
| repeat until | loop + condition |
| stop this script | stop_thread |
| stop all | stop_all |
| broadcast | runtime.broadcast |
| broadcast and wait | runtime.broadcast_wait |

### 9.3 yield point

Scratch は描画更新や他スクリプト実行のため、命令列の途中で暗黙に実行が区切られることがある。

MIR ではこれを `yield` 命令として明示できる。

```text
yield frame
```

また、最適化時には yield の移動・削除が意味論を壊さないか検証する必要がある。

---

## 10. 関数と返り値

### 10.1 Scratch のカスタムブロック制限

Scratch のカスタムブロックには通常の関数返り値が存在しない。

そのため、MIR の関数は Scratch へ変換するときに次のいずれかの方法で実装される。

### 10.2 返り値実装方式

#### 方式 A: グローバル返り値スロット

```text
__ret_value
```

単純だが再帰・並行実行に弱い。

#### 方式 B: スレッド別返り値スロット

```text
__thread_ret[thread_id]
```

broadcast や clone による並行実行に対応しやすい。

#### 方式 C: VM スタック方式

```text
push_frame
call
pop_frame
return_value
```

最も一般言語に近いが、Scratch リスト操作が増える。

### 10.3 推奨

初期実装では、次の方針とする。

```text
native-scratch:
  グローバル返り値スロットまたはスプライトローカル返り値スロットを使う。

scratch-vm-runtime:
  VM スタック方式を使う。

hybrid:
  非再帰・非並行関数は返り値スロット、複雑な関数は VM スタック方式を使う。
```

---

## 11. スレッド内ローカル変数

### 11.1 問題

Scratch の変数は基本的に次のどちらかである。

```text
全スプライト用変数
このスプライトのみの変数
```

一般的な意味での「スクリプト実行ごとのローカル変数」は存在しない。

そのため、同じイベントが複数回起動した場合や、クローンごとに処理が走る場合、単純な変数変換では競合が起きる。

### 11.2 実装方式

#### 方式 A: 名前の一意化

```text
local i -> __main_i
```

単純なスクリプトでは最速。

ただし、再入可能性がない。

#### 方式 B: スレッド ID 付きリスト

```text
__locals_name
index = thread_id
```

各ローカル変数ごとに Scratch リストを持つ。

```text
__local_i[thread_id] = value
```

#### 方式 C: フレームスタック

```text
__stack_values
__stack_base
__stack_top
```

関数呼び出し・再帰・返り値と相性が良い。

### 11.3 推奨

```text
単純な Scratch 再生成:
  名前の一意化

並行性があるイベント:
  スレッド ID 付きリスト

他言語から Scratch への本格コンパイル:
  フレームスタック
```

---

## 12. Scratch VM ランタイム

### 12.1 目的

Scratch VM ランタイムは、Scratch の標準機能だけでは表現しにくい言語機能を実装するための補助実行系である。

実体は Scratch の変数・リスト・カスタムブロックで構成される。

### 12.2 ランタイムが提供する機能

```text
thread_create
thread_exit
thread_yield
frame_push
frame_pop
local_get
local_set
arg_get
ret_set
ret_get
call_function
return_function
list_alloc
object_alloc
runtime_error
```

### 12.3 VM 状態

```text
__vm_pc
__vm_sp
__vm_fp
__vm_thread
__vm_status
__vm_code
__vm_const
__vm_stack
__vm_call_stack
__vm_locals
__vm_ret
```

### 12.4 VM 命令例

```text
PUSH_CONST 0
STORE_LOCAL 0
LABEL loop
LOAD_LOCAL 0
PUSH_CONST 10
LT
JUMP_IF_FALSE exit
PUSH_CONST 10
CALL_BUILTIN motion.move_steps 1
LOAD_LOCAL 0
PUSH_CONST 1
ADD
STORE_LOCAL 0
JUMP loop
LABEL exit
RET
```

### 12.5 Scratch 上での命令表現

Scratch リスト上では、命令を文字列または数値 opcode として持つ。

```text
__vm_code = [
  1, 0,
  5, 0,
  20, 10,
  ...
]
```

高速化のため、初期実装では文字列命令より数値 opcode を推奨する。

---

## 13. Scratch Backend

### 13.1 Backend の責務

Scratch Backend は MIR を次のいずれかに変換する。

```text
Scratch Block IR
Scratch VM Bytecode IR
Hybrid IR
```

その後、SB3 の `project.json` を生成する。

### 13.2 Scratch Block IR

Scratch Block IR は、Scratch の `project.json` 内の blocks に近い形式である。

```text
Block {
  id: BlockId,
  opcode: ScratchOpcode,
  next: Option<BlockId>,
  parent: Option<BlockId>,
  inputs: Map<String, Input>,
  fields: Map<String, Field>,
  topLevel: bool,
  x: number,
  y: number,
}
```

### 13.3 ブロック生成ルール

MIR の基本ブロックは、可能であれば Scratch の構造化ブロックへ戻す。

```text
br_if + merge -> if / if else
loop pattern -> repeat / forever / repeat until
call custom block -> procedures_call
```

構造復元ができない場合は、VM または状態機械に lowering する。

### 13.4 状態機械 lowering

複雑な CFG は Scratch の構造化ブロックに戻しにくい。

その場合、プログラムカウンタ方式に変換する。

```text
set __pc to 0
repeat until __pc = -1
  if __pc = 0 then ...
  if __pc = 1 then ...
end
```

これは読みやすさは落ちるが、任意の CFG を表現できる。

---

## 14. Scratch Frontend

### 14.1 解析対象

Scratch Frontend は `project.json` のブロックグラフを解析する。

Scratch のブロックは木構造に見えるが、実際には `next` と `parent` によるグラフである。

### 14.2 トップレベルスクリプトの検出

次の条件を満たすブロックをトップレベルとして扱う。

```text
topLevel = true
parent = null
opcode が event_* または procedures_definition
```

### 14.3 HIR 復元

Frontend は次の構造を復元する。

- if
- if else
- repeat
- forever
- repeat until
- wait until
- procedure definition
- procedure call
- expression tree

復元できない壊れたブロックや非標準ブロックは `RawScratchBlock` として保持する。

### 14.4 デバッグ情報

各 HIR/MIR ノードには元ブロック情報を保持する。

```text
source {
  target_id
  block_id
  opcode
  input_name?
  field_name?
}
```

---

## 15. 他言語 Frontend

### 15.1 TypeScript subset

初期対応する TypeScript subset は次の通り。

```ts
let x = 0;
const y = 1;
function add(a: number, b: number): number {
  return a + b;
}
while (x < 10) {
  x += 1;
}
if (x > 5) {
  move(10);
}
```

### 15.2 Rust subset

将来対応する Rust subset は次の通り。

```rust
fn add(a: f64, b: f64) -> f64 {
    a + b
}
```

所有権・ライフタイム・trait は初期対象外とする。

### 15.3 Scratch API バインディング

他言語から Scratch の機能を呼び出すため、標準 API を定義する。

```ts
moveSteps(10)
turnRight(15)
say("hello", 2)
setX(100)
setY(50)
broadcast("event")
whenGreenFlag(async () => {
  forever(() => {
    moveSteps(10)
  })
})
```

---

## 16. MIR 命令セット

### 16.1 定数

```text
const.number n
const.string s
const.boolean b
const.null
```

### 16.2 変数

```text
local.get name
local.set name, value
global.get name
global.set name, value
sprite.get name
sprite.set name, value
```

### 16.3 算術

```text
add a, b
sub a, b
mul a, b
div a, b
mod a, b
round a
floor a
ceil a
abs a
sqrt a
sin a
cos a
tan a
```

### 16.4 比較

```text
eq a, b
neq a, b
lt a, b
lte a, b
gt a, b
gte a, b
```

### 16.5 論理

```text
and a, b
or a, b
not a
truthy a
```

### 16.6 Scratch 互換演算

```text
scratch.add a, b
scratch.sub a, b
scratch.eq a, b
scratch.lt a, b
scratch.contains a, b
scratch.join a, b
scratch.letter_of index, string
scratch.length string
```

### 16.7 リスト

```text
list.new
list.get list, index
list.set list, index, value
list.push list, value
list.insert list, index, value
list.delete list, index
list.length list
list.contains list, value
```

### 16.8 Scratch 組み込み操作

```text
motion.move_steps n
motion.turn_right deg
motion.turn_left deg
motion.goto_xy x, y
motion.set_x x
motion.set_y y
motion.change_x dx
motion.change_y dy
motion.if_on_edge_bounce

looks.say text
looks.say_for_secs text, secs
looks.think text
looks.switch_costume costume
looks.next_costume
looks.show
looks.hide

sound.play name
sound.play_until_done name
sound.stop_all

events.broadcast name
events.broadcast_wait name

control.create_clone target
control.delete_this_clone
```

---

## 17. 並行実行モデル

### 17.1 Scratch の並行性

Scratch では次のタイミングで複数スクリプトが同時に動く。

- green flag
- key pressed
- sprite clicked
- broadcast
- clone start
- backdrop switch

MIR ではそれぞれを `EventHandler` として扱う。

### 17.2 MIR Thread

MIR 上では、イベントハンドラの起動を thread として扱う。

```text
thread {
  id
  target
  event
  pc
  frame_stack
  locals
  status
}
```

### 17.3 スケジューリング

Scratch の正確なスケジューリングは実装依存だが、MIR では以下の抽象モデルを用いる。

```text
run until yield / wait / end
then next runnable thread
```

Scratch へ再出力する場合は、Scratch の自然な実行順に合わせる。

VM 実行の場合は、ランタイム側で協調的スケジューラを実装する。

### 17.4 Turbo / Warp Mode

Scratch のカスタムブロックには「画面を再描画せずに実行」設定がある。

MIR では次の属性で表す。

```text
@warp
```

`@warp` が付いた関数では、原則として frame yield を挿入しない。

ただし、長時間停止しないループを作ると Scratch 全体が固まるため、コンパイラは必要に応じて安全 yield を挿入できる。

---

## 18. 最適化

### 18.1 最適化レベル

```text
-O0
  変換のみ。デバッグ情報を最大限保持する。

-O1
  安全な局所最適化を行う。

-O2
  CFG 最適化、定数畳み込み、不要変数削除などを行う。

-O3
  Scratch 向けの積極的な最適化を行う。

-Os
  SB3 サイズ削減を優先する。

-Ovm
  VM 命令列の実行効率を優先する。
```

### 18.2 基本最適化

```text
constant folding
constant propagation
copy propagation
dead code elimination
dead store elimination
common subexpression elimination
branch simplification
loop invariant code motion
inline expansion
function outlining
```

### 18.3 Scratch 向け最適化

#### 18.3.1 ブロック数削減

Scratch ではブロック数が多いと編集・読み込み・実行が重くなる。

そのため、同等の意味を保ったままブロック数を減らす。

```text
set x to ((a + b) + c)
```

のように式ブロックへ畳み込める場合は、不要な一時変数を削除する。

#### 18.3.2 変数アクセス削減

Scratch の変数アクセスやリスト操作は比較的重いため、ローカル化できる値は式に畳み込む。

```text
set tmp to 10
move tmp steps
```

を

```text
move 10 steps
```

へ変換する。

#### 18.3.3 リスト操作削減

VM モードではスタックやローカル変数を Scratch リストで実装するため、リスト操作がボトルネックになる。

最適化では次を行う。

- top of stack caching
- local slot caching
- fixed slot allocation
- push/pop fusion
- redundant load elimination

#### 18.3.4 broadcast 最適化

`broadcast and wait` はコストが高い。

呼び出し先が静的に分かる場合、直接 call または inline へ変換する。

#### 18.3.5 clone 最適化

クローンごとの状態が固定サイズであれば、clone local table を事前確保する。

#### 18.3.6 描画更新最適化

連続する見た目変更・座標変更をまとめる。

```text
set x
set y
switch costume
```

を、yield を挟まない範囲で並べ替える。

#### 18.3.7 ループ最適化

Scratch ではループ内部のブロック数とリストアクセスが非常に重要である。

次を行う。

- ループ不変式の外出し
- repeat count の定数化
- 条件式の単純化
- wait/yield の最小化
- 安全な unroll

---

## 19. MIR 解析

### 19.1 CFG 解析

各関数・イベントハンドラについて CFG を構築する。

解析内容は次の通り。

- predecessor
- successor
- dominator
- post-dominator
- loop detection
- reachability

### 19.2 データフロー解析

```text
liveness analysis
reaching definitions
available expressions
constant analysis
escape analysis
alias analysis
```

### 19.3 Scratch 特有解析

```text
broadcast target analysis
clone escape analysis
yield safety analysis
variable scope collision analysis
list mutation analysis
costume/sound asset usage analysis
```

---

## 20. コード生成モード

### 20.1 native-scratch mode

通常の Scratch ブロックとして出力する。

長所:

- 読みやすい
- Scratch エディタで編集しやすい
- 標準 Scratch に近い

短所:

- 関数返り値が扱いにくい
- ローカル変数が扱いにくい
- 複雑な CFG に弱い

### 20.2 scratch-vm-runtime mode

Scratch 上に VM を出力し、MIR を命令列として実行する。

長所:

- ローカル変数、返り値、再帰、複雑な CFG を扱える
- 他言語からの変換に向いている
- コンパイラ実装が単純化しやすい

短所:

- 実行速度が落ちやすい
- Scratch エディタ上で読みにくい
- リスト操作が多くなる

### 20.3 hybrid mode

単純な部分は native-scratch、複雑な部分は VM に落とす。

長所:

- 実行速度と表現力のバランスが良い
- Scratch らしい部分を残せる

短所:

- 実装が複雑
- デバッグが難しい

---

## 21. ランタイム ABI

### 21.1 関数呼び出し ABI

VM モードでは次の ABI を使う。

```text
arguments are pushed left-to-right
CALL function_id, argc
return value is pushed to stack
```

例:

```text
PUSH 1
PUSH 2
CALL add, 2
STORE_LOCAL result
```

### 21.2 フレーム構造

```text
Frame {
  function_id
  return_pc
  base_pointer
  local_count
  arg_count
}
```

Scratch リスト上では次のように格納する。

```text
__call_stack = [function_id, return_pc, base_pointer, local_count, arg_count, ...]
```

### 21.3 ローカル変数配置

```text
local_slot = frame_base + local_index
```

### 21.4 返り値

返り値はスタックトップに置く。

```text
RET
```

実行後:

```text
stack[top] = return_value
```

---

## 22. Scratch 互換性

### 22.1 対応対象

```text
Scratch 3.0 project.json
TurboWarp 互換プロジェクト
PenguinMod 互換プロジェクトの一部
```

### 22.2 拡張機能

Scratch 標準拡張は、MIR の external builtin として扱う。

```text
external scratch.pen.clear
external scratch.music.play_note
external scratch.translate.text
```

未対応拡張は `opaque external` として保持する。

### 22.3 未知ブロック

未知ブロックは変換時に失わないように Raw Block として保持する。

```text
raw_scratch_block {
  opcode
  fields
  inputs
  mutation
}
```

最適化対象にはしない。

---

## 23. ソースマップとデバッグ

### 23.1 目的

Scratch から他言語へ変換した場合、または他言語から Scratch へ変換した場合でも、元のコードとの対応を追跡できるようにする。

### 23.2 SourceMap 形式

```json
{
  "version": 1,
  "mappings": [
    {
      "source": "sprite:Cat:block:abc123",
      "mir": "fn main block body.2 inst.4",
      "output": "block:def456"
    }
  ]
}
```

### 23.3 デバッグ機能

```text
mir dump
cfg dump
optimization trace
scratch block map
runtime stack viewer
thread viewer
```

---

## 24. CLI 仕様

### 24.1 基本コマンド

```bash
scratch-mir compile input.sb3 -o output.sb3
scratch-mir compile input.ts -o output.sb3
scratch-mir disasm input.sb3 -o output.mir
scratch-mir opt input.mir -O2 -o optimized.mir
scratch-mir emit input.mir --target typescript -o output.ts
scratch-mir verify input.mir
```

### 24.2 Scratch 向けオプション

```bash
--scratch-mode native
--scratch-mode vm
--scratch-mode hybrid
--opt-level O2
--preserve-block-layout
--generate-source-map
--runtime compact
--runtime debug
--warp-threshold 1000
```

### 24.3 例

```bash
scratch-mir compile main.ts \
  --target scratch \
  --scratch-mode hybrid \
  -O2 \
  -o project.sb3
```

---

## 25. MIR テキスト形式

### 25.1 目的

MIR は JSON だけでなく、人間が読み書きしやすいテキスト形式を持つ。

### 25.2 例

```text
module "example" {
  target sprite "Cat" {
    var sprite score: number

    event green_flag {
    entry:
      %0 = const.number 0
      local.set $i, %0
      br loop

    loop:
      %1 = local.get $i
      %2 = const.number 10
      %3 = lt %1, %2
      br_if %3, body, exit

    body:
      call scratch.motion.move_steps(%2)
      %4 = const.number 1
      %5 = add %1, %4
      local.set $i, %5
      br loop

    exit:
      ret
    }
  }
}
```

---

## 26. JSON MIR 形式

機械処理向けには JSON MIR を用意する。

```json
{
  "version": 1,
  "module": "example",
  "targets": [
    {
      "kind": "sprite",
      "name": "Cat",
      "events": [
        {
          "kind": "green_flag",
          "blocks": [
            {
              "label": "entry",
              "instructions": [
                { "op": "const.number", "out": "%0", "value": 0 },
                { "op": "local.set", "name": "i", "value": "%0" },
                { "op": "br", "target": "loop" }
              ]
            }
          ]
        }
      ]
    }
  ]
}
```

---

## 27. 検証器

### 27.1 MIR verifier

MIR 変換後、必ず verifier を通す。

検証項目:

```text
未定義ラベルがない
未定義変数がない
型不整合がない
ret の型が関数型と一致する
CFG が破損していない
phi / local 使用が正しい
yield 禁止領域に yield がない
Scratch 非対応機能に lowering plan がある
```

### 27.2 Scratch verifier

Scratch 出力前に、Scratch の制約を検証する。

```text
block id が一意
next/parent が整合
procedure mutation が整合
variable id が一意
list id が一意
broadcast id が一意
asset 参照が存在
```

---

## 28. テスト方針

### 28.1 単体テスト

```text
Scratch block parser
HIR builder
MIR builder
CFG builder
optimizer passes
Scratch codegen
VM runtime generator
```

### 28.2 変換テスト

```text
Scratch -> MIR -> Scratch
TypeScript -> MIR -> Scratch
Scratch -> MIR -> TypeScript
MIR -> VM bytecode -> Scratch
```

### 28.3 実行結果比較

可能な範囲で、変換前後の実行結果を比較する。

```text
variable values
list values
broadcast order
clone count
sprite position
costume state
output text
```

### 28.4 ゴールデンテスト

特定の入力に対して、出力される MIR または SB3 JSON の構造を固定する。

```text
tests/golden/simple_loop/input.sb3
tests/golden/simple_loop/output.mir
tests/golden/simple_loop/output.project.json
```

### 28.5 fuzzing

Scratch block graph は壊れやすいため、fuzzing を行う。

```text
random block graph
random expression tree
random CFG
random type coercion
```

---

## 29. 実装言語

推奨実装言語は Rust と TypeScript である。

### 29.1 Rust 実装

Rust はコンパイラ本体に向く。

```text
parser
MIR
optimizer
verifier
codegen
CLI
```

### 29.2 TypeScript 実装

TypeScript は Scratch エディタ連携や Web UI に向く。

```text
visualizer
playground
Scratch block preview
MIR editor
source map viewer
```

### 29.3 推奨クレート構成

```text
crates/
  scratch-mir-core/
  scratch-mir-parser/
  scratch-mir-opt/
  scratch-mir-scratch/
  scratch-mir-ts/
  scratch-mir-cli/
  scratch-mir-runtime/
```

---

## 30. Rust API 案

```rust
pub struct CompileOptions {
    pub target: TargetKind,
    pub opt_level: OptLevel,
    pub scratch_mode: ScratchMode,
    pub source_map: bool,
}

pub enum TargetKind {
    Scratch,
    TypeScript,
    JsonMir,
}

pub enum ScratchMode {
    Native,
    Vm,
    Hybrid,
}

pub fn compile(input: SourceInput, options: CompileOptions) -> Result<CompileOutput, CompileError>;
```

---

## 31. TypeScript API 案

```ts
type ScratchMode = "native" | "vm" | "hybrid";

type CompileOptions = {
  target: "scratch" | "typescript" | "mir";
  scratchMode?: ScratchMode;
  optLevel?: "O0" | "O1" | "O2" | "O3" | "Os";
  sourceMap?: boolean;
};

export async function compile(
  input: Uint8Array | string,
  options: CompileOptions,
): Promise<CompileOutput>;
```

---

## 32. セキュリティと安全性

### 32.1 SB3 入力の扱い

SB3 は ZIP であり、入力ファイルは信用しない。

対策:

```text
zip slip 防止
巨大ファイル制限
展開サイズ制限
JSON サイズ制限
不正 block graph の検証
未知拡張の隔離
```

### 32.2 実行安全性

VM モードでは無限ループや巨大スタックを防止する。

```text
max_steps_per_frame
max_stack_size
max_call_depth
max_threads
max_list_size
```

### 32.3 変換安全性

変換時に意味が変わる可能性がある最適化は、明示的に unsafe optimization として扱う。

```text
--allow-unsafe-fast-math
--allow-yield-reordering
--allow-scratch-coercion-change
```

---

## 33. 最小実装ロードマップ

### Phase 1: SB3 読み込みと MIR 出力

- SB3 展開
- project.json parse
- top-level script 検出
- expression tree 復元
- HIR 生成
- MIR 生成
- MIR text dump

### Phase 2: MIR verifier と基本最適化

- CFG 構築
- verifier
- constant folding
- dead code elimination
- branch simplification

### Phase 3: Scratch 再生成

- Scratch Block IR
- block id 生成
- variable/list/broadcast table 再構築
- project.json 生成
- SB3 再圧縮

### Phase 4: TypeScript subset 対応

- TypeScript parser
- Scratch API binding
- TS AST -> HIR
- HIR -> MIR
- MIR -> Scratch

### Phase 5: VM ランタイム

- VM bytecode IR
- stack runtime
- call frame runtime
- local variable runtime
- return value runtime
- scheduler

### Phase 6: hybrid backend

- native 可能判定
- VM lowering 判定
- 関数単位 hybrid
- basic block 単位 hybrid

---

## 34. 実装上の優先順位

最初に作るべき最小構成は次の通り。

```text
1. SB3 parser
2. Scratch block graph normalizer
3. HIR builder
4. MIR builder
5. MIR verifier
6. MIR text printer
7. simple optimizer
8. Scratch native backend
9. SB3 writer
```

VM は強力だが、最初から VM に寄せすぎると Scratch らしさが消える。

そのため、初期実装では native backend を先に作り、表現できないケースを VM に逃がす構成が望ましい。

---

## 35. 非目標

初期段階では、次は非目標とする。

```text
Scratch の全拡張完全対応
任意 Rust の完全対応
任意 TypeScript の完全対応
高速なネイティブコード生成
Scratch VM の完全再実装
Scratch エディタ UI の完全互換
```

---

## 36. まとめ

このシステムの中核は、Scratch を直接いじるのではなく、Scratch と他言語のあいだに MIR を置くことである。

MIR は次を明示する。

- 制御フロー
- ローカル変数
- 関数呼び出し
- 返り値
- スレッド
- yield
- Scratch 固有イベント
- Scratch 互換演算

Scratch に存在しない機能は、VM ランタイムまたは lowering によって補完する。

これにより、Scratch プロジェクトの最適化、他言語への変換、他言語から Scratch へのコンパイルを同じ基盤で扱えるようになる。

最終的には、次のような開発体験を目指す。

```bash
scratch-mir compile game.ts --target scratch --scratch-mode hybrid -O2 -o game.sb3
scratch-mir disasm game.sb3 -o game.mir
scratch-mir opt game.mir -O3 -o game.opt.mir
scratch-mir emit game.opt.mir --target scratch -o game.fast.sb3
```

Scratch を教育用ブロック環境としてだけでなく、制約の強いが面白いコンパイルターゲットとして扱うことで、Scratch と一般言語の相互変換・最適化・解析を実現する。
