# native stackless coroutine（entry ループと yield する手続き呼出しを Fiber なしで再開）

日付: 2026-12-19
対象: `src/jit/native/`（`lower_native*.cpp`, `native_coro.*`, `backend_native.cpp`）

## 背景

TFG（`TFG_engine2_2.sb3`）の `@fps` が native で LLVM より大きく遅い件を調査した
結果、真因は yield 回数だった。静的 `warp` 属性だけで分岐していた
`Lowerer::emitLoopYield` が、非 warp 手続きを warp 文脈から呼んだ場合も毎反復
`xyo_yield` していた（Scratch の warp は継承。`isWarp = caller.isWarp || def.warp`）。
実行時 `ctx->isWarp` で分岐するよう修正済みで、TFG 200 フレームは native
3.8s 前後 / LLVM 4.2s 前後となり native が逆転している。一方 LLVM の
`XYO_JIT_CORO_GENERAL` は通常の Fiber yield 経路も使っており、TFG はプロシージャ
内 yield 等のため LLVM でも general coro の対象外だった。それでも native 側の
yield 機構自体をスタックレスコルーチン化する。

- Phase 1: entry 関数自身の直接 `loop_yield`/`warp_yield` のみ対応。
- Phase 2: **yield し得る手続き呼出し**もコルーチン化する。entry と到達可能な
  手続きのうち直接 yield を持つもの／それらを推移的に呼ぶものをスタックレス化し、
  呼出しサイトで LLVM の yield-from と同じくサスペンドを親へ伝播・再開時に子を
  resume する。ハンドルは手続きについては初回サスペンドまで遅延確保し、yield
  しない呼出しには割当コストを払わない。
- Phase 2b: **yield helper 系 op** もスタックレス化する。`wait` / `wait_until` /
  `bcastwait` / `empty_repeat`、`snd.setvolume|changevolume`、blocking な
  `xyo.direct`（glide / say・think for secs / ask and wait / play until done /
  music notes / sound effect setter）を begin/step/(suspend) 形へ展開し、
  `xyo.parfor.try` も許可する。残る不適格は `xyo.compat.call|get` と
  再帰・循環グラフ。

## 方式

### 対象プラン（保守的・満たさなければ従来の Fiber 経路）

- 環境ゲート: `XYO_NATIVE_CORO=1` で ON、`=0` で OFF、未設定なら
  `XYO_JIT_CORO_GENERAL=1`（Mega プリセット）に従う。AOT では常に無効。
- entry は hat スクリプト（void、reporter でない）であること。
- entry から `xyo.call` を辿った**到達可能集合**について:
  - `xyo.call` の宛先が全てモジュール内の本体付き関数として解決できること。
  - 呼出しグラフに**循環が無い**こと（`rec` 属性付き call を含めば不適格）。
    再帰は従来どおり Fiber 経路（`rec` フレーム付き lowering）に残す。
  - `xyo.compat.call|get` が無いこと（`xyo_rt_compat` の C++ resume ループは
    内部で yield し得るため。LLVM の stackless lowering も compat を拒否する）。
    `xyo.pfwrite|pfctr` は `xyo.parfor.try` のワーカー region 内だけなら許可し、
    本体外の出現は不適格。
  - blocking な `xyo.direct` は既知の 13 シンボル（下表）だけを許可し、
    `yields!=0` の未知シンボルや `xyo.direct.get` の blocking は不適格。
  - `xyo.wait` / `xyo.wait_until` / `xyo.bcastwait` / `xyo.empty_repeat` /
    `xyo.snd.setvolume|changevolume` / `xyo.matpow.try` / `xyo.parfor.try`
    は許可する（下記 Phase 2b で begin/step/(suspend) 形に展開）。
- 到達可能集合のうち、
  1. 直接のサスペンド点（`loop_yield`/`warp_yield`、上記 wait 系、volume、
     blocking direct、`parfor.try` の逐次フォールバック内の yield）を持つ関数、または
  2. コルーチン化された関数を呼ぶ関数
  を固定点で `coroFn` にし、entry も `coroFn` に入ること（何も suspend
  し得ないなら coroutine 化する意味がないので不適格）。
- 到達不能な関数は `coroFn` にしない。到達可能な関数の呼出し先は必ず到達可能
  なので、到達可能な `coroFn` 関数から呼ぶ先は同じく `coroFn` になっている。
  到達不能な関数から `coroFn` 関数を呼ぶ死コードは通常 call として emit される
  （実行されない）。
- 実行時に漏れた場合に黙って意味が落ちないよう、上記 op の emit 側にも
  `coroFn` ガードを置き FAIL（interp fallback）させる。各コルーチン関数の
  フレームサイズは probe パスと実 emit で一致しなければコンパイルを失敗させる。

### ハンドルレイアウト（`native_coro.hpp`、生成コードと共有）

```
+0  resume (void*)      : サスペンド時に保存する再開位置（コードアドレス）
+8  ctx (JitCtx*)       : 所有 JitCtx
+16 done (u64)          : 正常 epilogue で 1
+24 r12, +32 r13, +40 r14, +48 r15 : 使う callee-saved だけ保存
+56 frame[FRAME]        : その関数の局所フレーム [rsp, rsp+FRAME) のコピー
```

`xyo_native_coro_create(ctx, 56+FRAME, FRAME, flags)`:
- `flags & 1`（entry/root handle）: `ctx->coroHandle`・`coroFrame`・
  `coroFrameSize` を公開する（LLVM コルーチンと同じ scheduler/GC 契約）。
- それ以外（手続きの child frame）: `xyo_coro_push_frame(ctx, h, total)` で
  `JitCtx::coroFrames` に登録し、`xyo_coro_scan_frames` が保守的 GC 走査に
  含める。

`xyo_native_coro_destroy(handle)`: 所有 ctx を読み、`xyo_coro_pop_frame(ctx, h)`
（既に `xyo_coro_clear_frames` がノードを外していた場合は no-op）でリストから
外してから `coroHandle/coroFrame` が一致すれば消し、free する。entry の
`_destroy` wrapper と手続き呼出しサイトの child 解放の両方で使う。

### 手続き呼出しプロトコル（フレームごとのコルーチン）

各コルーチン関数は通常のネイティブ関数として呼ばれ、自身のハンドルを
フレームスロット `coroSelfSlot` に持つ。**entry は初回先頭で eagerly に**
ハンドルを確保し、**手続きは初回 suspend 時に lazily に**確保する。

`JitCtx` に 2 つの per-activation フィールドを追加した（GC 走査対象外）:

- `nativeCoroActive`: resume wrapper がセットし、resume される関数の prologue
  が消費（クリア）する「再開中ハンドル」。
- `nativeCoroSuspended`: suspend 列が自分のハンドルを書き、通常完了 epilogue が
  0 にクリアする「いま suspend/完了したハンドル」。ネイティブ呼出し元は
  coroutine 呼出し直後にこれを読む。

#### prologue / resume 解決

- entry: prologue から out-of-line の解決ブロックへ jump。`nativeCoroActive`
  が null なら初回 → ハンドルを eager 確保して `coroSelfSlot` に入れ、本体先頭へ。
  非 null なら再開 → active/suspended をクリアし、`selfSlot = active`、
  フレームコピーを `[rsp, rsp+FRAME)` へ復元し、r12-r14/r15 と保存 resume
  アドレスを復元して `jmp *rax`。ensure 失敗時は epilogue へ（scheduler が
  `coroHandle==null` を見て fail-closed で retire する）。
- 手続き: prologue で `nativeCoroActive` を検査し、非 null なら同じ解決ブロックへ
  分岐（初回は active==null でそのまま本体へ）。初回は `coroSelfSlot = 0` と
  `ctx->nativeCoroSuspended = 0` を書き、`preparePrologue`→本体へ進む。
  再開時は解決ブロックで `selfSlot = active`・active/suspended クリア・
  フレームとレジスタ復元・resume アドレスへ jump。`preparePrologue` は初回だけ
  走る（復元コピーが変数/list ポインタスロットも戻す）。
- 通常 epilogue: `selfSlot` が非 null なら `handle->done = 1`。常に
  `ctx->nativeCoroSuspended = 0` を書く（rcx/rdx のみ使い、rax の戻り値は保持）。
  suspend 用 epilogue（`coroSuspendRet`）は done を立てず suspended も触らない。
- warp 手続きは prologue の `needWarpSet` が呼出し時点の isWarp を保存して 1 に
  し、epilogue/suspend epilogue が復元する。再開時は呼出し元の warp 状態が
  そのまま prologue に入っているので、そこから再び保存・1 昇格してからフレーム
  復元するため、warp 継承状態（isWarp）が suspend/resume を跨いで一致する。

#### suspend（`emitCoroSuspend`, `lower_native_yield.cpp`）

```
handle = selfSlot
if handle == null (手続きのみ):
    handle = xyo_native_coro_create(ctx, 56+FRAME, FRAME, 0)
    if null: ctx->stopped=1; jmp ret()   # OOM は stopped 伝播で fail closed
    selfSlot = handle
handle->resume = resume label            # leaLabel で RIP 相対
save r12-r14 (coroHasRegions), r15 (coroUsesR15)
copy [rsp, rsp+FRAME) -> handle+56       # rep movsq
ctx->nativeCoroSuspended = handle
clobberCoroResume()                      # caller-saved GPR/XMM と sym タグを破棄
jmp coroSuspendRet                       # ret で呼出し元へ
```

`clobberCoroResume()`（`Emitter::symClobberCall()`）は必須。再開後は
callee-saved GPR とスロットが復元済みなのに対し caller-saved XMM は復元
されないため、シンボリックタグを破棄しないと直後の `xaReloadAll()`（xmm 静的
割付の復元）やスロット再読込が「レジスタに既にある」と誤認されて省略される。

#### 呼出しサイト（`emitCall`, `lower_native_call.cpp`）

callee が `coroFn` のとき:

```
# 1) 初回呼出し: 通常の引数 ABI で callee first-run 入口を call
setup args; call callee_entry
xaReloadAll(); reloadFuncListHdr() if needed; cleanup stack args
rcx = ctx->nativeCoroSuspended
if rcx != 0 goto suspendBB
  # 同期完了: rax = 戻り値（reporter の場合）
  stopped 検査（callee が noStop なら省略）
  結果格納; goto afterBB

suspendBB:
  handleSlot = rcx
  emitCoroSuspend(resumeAfter)
resumeAfter:
  rdi = handleSlot
  call callee_resume_wrapper
  xaReloadAll(); reloadFuncListHdr() if needed
  rcx = ctx->nativeCoroSuspended
  if rcx != 0 goto suspendBB       # 再び suspend したら自分も再 suspend
  # callee が完了: rax = 戻り値
  結果を resSlot に退避（必要時）
  rdi = handleSlot; call xyo_native_coro_destroy   # child frame を pop + free
  stopped 検査
  結果格納
afterBB:
```

- `handleSlot`/`resSlot` は呼出しサイトごとに `allocSlot()`。probe/real 両パスで
  同じスロット配置になる。
- 初回 `call callee_entry` は callee が suspend すれば通常の関数 return として
  戻る（`nativeCoroSuspended` が非 0）。完了すれば戻り値が rax に乗り、
  `nativeCoroSuspended==0`。
- 再開ループで callee が完了したときは、release 前に rax を `resSlot` に退避し、
  `xyo_native_coro_destroy`（caller-saved 破壊）後に stopped 検査・結果格納をする。
- 親が suspend するときは `emitCoroSuspend` が自分の `selfSlot` ハンドルを使う
  （entry は eager、手続きは初回ならこの時点で lazy create）。復元後は
  `resumeAfter` から callee resume を再開する。

#### resume wrapper と scheduler 契約

コードブロック末尾に `coroFn` 関数ごとの resume wrapper を置く:

```
rdi = handle
rax = handle->ctx
ctx->nativeCoroActive = handle
rdi = ctx
jmp 関数先頭
```

entry の wrapper のオフセットを `CompiledScript::coroResume` に、entry 用
`_done`（`handle->done` を返す）と `_destroy`（`xyo_native_coro_destroy` 呼出し）
を `coroDone`/`coroDestroy` に設定する（`backend_native.cpp` が
`coroSourceBlocks/coroSourceRevision/mayYield` も設定）。`_destroy` は child
handle にも使える（handle 内の ctx ポインタだけで動作する）。

### yield helper 系 op の展開（Phase 2b）

Fiber 経路ではこれらの op は内部で `xyo_yield` する C++ helper を呼ぶが、
コルーチンでは Fiber が無いため、**生成コード側に suspend 点を出す**か
begin/step 形の runtime helper に分割する（`mlir/lower_llvm.cpp` の
`emitCoroBlockingDirect` と同じ対応）。

- **`xyo.wait` / `xyo.bcastwait` / `xyo.wait_until`**:
  既存の生成コード内 begin → poll/step → yield ループの `xyo_yield` 呼出しを
  `emitCoroSuspend(resume)` に置き換える。再開後は `xaReloadAll()` と
  `reloadFuncListHdr()` を行いループ先頭へ戻る。待機状態は従来どおり
  `JitCtx::waitStartMs/waitDurationMs/waitImmediate` と
  `coroJoinRefs`/`joinRefs` にあり、フレーム snapshot を跨いで保持される。
- **`xyo.empty_repeat`**（warp 内の空本体 repeat）:
  `xyo_empty_repeat_warp` の LAYQ chunk ループを
  `xyo_empty_repeat_begin` / `xyo_empty_repeat_step` に分割し、残回数・
  カウンタ・observedStopEpoch・pending kind（epoch-kill yield 後 /
  loop_yield 後）を `JitCtx::emptyRepeat*` に保存する。coroutine は
  begin → step が 1 なら suspend → 再開後 step へ戻るループを emit する。
  Fiber 経路の `xyo_empty_repeat_warp` は同じ begin/step を回して step==1 で
  `xyo_yield` するラッパにした（意味論を 1 箇所に保つ）。
- **`xyo.snd.setvolume|changevolume`**:
  `xyo_snd_setvolume_begin` / `xyo_snd_changevolume_begin` を呼び、戻り値が
  非 0（`miscLimits` の 1-tick wait）のときだけ 1 回 suspend する。
- **blocking な `xyo.direct`**（13 シンボル）:
  - glide: `xyo_mot_glidebegin_xy` / `xyo_mot_glidebegin_to` →
    `xyo_mot_glidestep` の step ループ（0=done, 1=suspend, 2=warp busy）。
  - `xyo_looks_switchbackdropwait`: `xyo_looks_backdropbegin` →
    `xyo_looks_backdropstep` の step ループ。
  - `xyo_looks_saysecs` / `xyo_looks_thinksecs`:
    `xyo_looks_saybegin` / `xyo_looks_thinkbegin` の後 1 回 suspend。
  - `xyo_sns_askwait`: `xyo_sns_askbegin` の後 1 回 suspend。
  - `xyo_snd_playwait`: `xyo_snd_playbegin` が非 0 のときだけ suspend。
  - `xyo_music_playnote|playdrum|mididrum|rest`:
    各 `*_begin` が非 0 のときだけ suspend。
  - `xyo_snd_seteffect|changeeffect`:
    `xyo_snd_seteffect_begin` / `xyo_snd_changeeffect_begin` が非 0 のときだけ
    suspend。
  オペランドは既存の direct 呼出しと同じく左→右で frame スロットへ評価してから
  helper に渡す。
- **`xyo.parfor.try`**:
  `xyo_par_for` はワーカーを同期実行して戻る host helper で、ワーカー本体
  （`emitParForBody`）には yield 点が無い。よってコルーチン化された関数内でも
  そのまま許可する。並列化に失敗した場合の逐次フォールバックは同じ function の
  `xyo.if` else region にあり、通常の `loop_yield` として coroutine suspend に
  展開される。probe パスでも `pfLabelVec` を与えて supported/fallback 判定を
  実 emit と一致させ、slots 配置（ひいては FRAME）がずれないようにした。

#### 正しさの根拠（Phase 2b 追加分）

- wait/glide 等のランタイム待機状態は `JitCtx` にあり、サスペンド中も
  scheduler が管理する。フレーム snapshot は SSA スロットを復元し、
  `JitCtx` 側のタイマ・joinRefs・glide 状態は再開後も同じ値を指す。
- suspend を挟む条件分岐（begin の戻り値で suspend するか決める等）の合流点は
  `Emitter::bind` がシンボリックタグをリセットするため、両経路で保守的に
  再ロードされる。
- step ループ内で suspend する経路は `emitCoroSuspend` が caller-saved を
  破棄した後に `xaReloadAll()` / `reloadFuncListHdr()` を行い、再開直後の
  レジスタ・フレーム状態を他経路と揃える。
- `xyo.compat.call|get` は引き続き不適格とし、`coroFn` ガードで FAIL して
  Fiber 経路へフォールバックする（`xyo_rt_compat` は呼出し中だけ合成 EC を
  C++ スタックに置き、YIELD/PROMISE_WAIT のたびに `blockFunction` を再評価する
  構造で、Fiber なしではスタックを保持できない）。

### 正しさの根拠

- フレームスロットはすべて `rbp` 相対。再開時も prologue が同じ `nPush`/`FRAME`
  でフレームを作るため、`[rsp, rsp+FRAME)` を戻せば全スロットが同じ位置に復元
  される。prologue の引数 spill は復元コピーで上書きされる。
- 各関数の `FRAME` は probe パスの `EmitFrameInfo` から `Shared::fnFrameSize`
  に記録し、実 emit はその値を suspend サイトの即値とコピー量に使い、末尾で
  実 FRAME と不一致ならエラーにする。
- レジスタ: 生成コードの SSA 値はスロット住み。callee-saved の割付
  （pin/gpr/lsa gpr は r12-r14、yield カウンタは r15）は各関数の使用フラグに
  応じて保存・復元。LSA は fence（call/loop_yield/warp_yield）を跨ぐ値を
  割り付けない。xmm の静的割付は `xaReloadAll()` で戻す。callee-saved の
  呼出し先保存は通常の関数 prologue/epilogue が行う（resume wrapper は
  自身では何も保存せず関数先頭へ jump し、関数 epilogue が呼出し元へ戻る）。
- 手続きが suspend しない呼出しではハンドルを作らず、通常の call/ret に
  数命令のチェックが乗るだけ。suspend した呼出しだけが child handle を持ち、
  再開ループで完了時に pop+free する。
- 再開チェーンの warp 状態は各関数の prologue の `needWarpSet` が呼出し元の
  現在 isWarp を新たに保存してから 1 にし、既存フレームの warpSaveSlot は
  フレームコピーが上書きする。epilogue が元の isWarp を復元するため、
  entry→warp 手続き→非 warp 手続きのような継承も suspend/resume を跨いで保たれる。
- `xyo.stop` は関数 epilogue へ jump して戻るので、通常完了と同じく
  suspended=0・呼出し元の stopped 検査へ伝播する。「stop this script」は
  手続きではその手続きの終了（呼出し元は続行）、「stop all」はスクリプト全体の
  停止として既存意味論と一致する。停止で呼出しサイトの child 解放を飛ばしても、
  entry 終了後の scheduler 経路が `coroDestroy(root)` → `releaseJitCtx` →
  `xyo_coro_clear_frames` で残った child ハンドルとリストノードを全て破棄する
  （retireThread の `coroDestroyFn` 経路も同様）。
- サスペンド中の entry フレームは `ctx->coroFrame`、child フレームは
  `ctx->coroFrames` として保守的 GC 走査に含まれる（ハンドル自体は malloc 領域
  なので GC 管理外）。child 解放は `xyo_native_coro_destroy` が mutex 下で
  リストから外してから free するので、GC 走査とのデータ競合はない。
- `releaseJitCtx` と `~Thread` は既存の `xyo_coro_clear_frames` を呼ぶため、
  retire 時に若干の child フレームが残っていてもリークしない。
- 初回 entry 呼び出し後も `coroHandle` が無い場合は scheduler が fail-closed で
  retireThread する。

### あわせて修正した native の既存バグ（var_id_name_mismatch）

検証中に `tests/differential/repro/var_id_name_mismatch.sb3` が native だけで
不一致になるのを見つけた。原因は native のストア転送キャッシュ `varFw` が
スロット index キーなのに、実行時の変数解決が id 不在時に name へフォールバック
するため、別スロットが同じ `Variable` を指し得ること。`xyo.setvar` で他スロット
の転送を全破棄し（同一スロットへの書戻しのみ残す）、`xyo.list.*` の転送無効化も
誤ったキー書式で一度も一致していなかったため全クリアに直した。これで native でも
`run_repros.py` が 19/19 一致する。

## 実測

10M 反復の非 warp `repeat { change a by 1 }`（10M yield、`xyo run --fps 0` の
プロセス wall。起動・ロード込み、Phase 1 時点）:

| 経路 | wall |
|---|---|
| native Fiber（`XYO_NATIVE_CORO=0`） | 1.046s |
| native coroutine（`XYO_NATIVE_CORO=1`） | **0.790s** |
| LLVM eager（通常 Fiber） | 0.961s |

1M 反復 + 内側 1000×100 の入れ子（約 1.1M yield、`a=1000000`, `b=200000` 一致）:
native Fiber 0.142s / native coroutine 0.127s / LLVM 0.148s。

Phase 2 後の TFG（`.tfg.sb3`、200 フレーム、`--fps 0`、3 回中央値、
全モード TU/eager）:

| 経路 | wall |
|---|---|
| native Fiber（coro=0） | 3.12s |
| native coroutine（coro=1。script_2 は 7 関数、script_5 は 9 関数を coroutine 化） | **3.07s** |
| LLVM eager | 4.02s |

`--fps 30` + `XYO_SEED=42` の決定的 200 フレーム比較では、native Fiber と
native coroutine の 235 変数中 234 個が完全一致し、残る 1 個は実行速度そのものの
計測変数 `Stage/cpu f` のみ（LLVM は general coro 不適格のままなので比較対象外の
タイミング差が多数）。60 フレームの同条件では `Stage/@fps` と `Stage/cpu f` の
2 個のみ差。TFG は Phase 2 で script_2/script_5 がスタックレス化された。

## 検証

- 新規回帰: `tests/differential/native_coroutine.py`（ctest `xyo-native-coroutine`）。
  Phase 1 の loops / stop-this-script in forever / 非 yield 手続き呼出し /
  GC ストレス / stop all 中断に加え、Phase 2 で
  yield する手続き呼出し（entry→outer→spin の 3 段伝播）、yield する reporter
  （引数・戻り値）、6 引数（2 個がスタック引数）の reporter、warp 継承
  （warp→非 warp yield 手続き、entry→非 warp yield 手続き）、手続き内
  stop this script / stop all、手続き内で suspend 中の別スプライトによる外部
  stop all（retire 時に root handle 破棄 + `clear_frames` で child handle 解放）、
  再帰の coro=0 フォールバック、手続き内ループでの GC ストレス
  （`XYO_GC_THRESHOLD=1` で collect 実行確認）を追加。さらに Phase 2b で
  wait ループ（`coro=1` へ変更）、wait_until、bcastwait、glide、saysecs、
  empty_repeat、parfor、`XYO_MLIR_COMPAT_FORCE` による compat の coro=0
  フォールバックを追加。interp・LLVM・native Fiber・native coroutine で
  全変数ダンプ一致、native 側の `coro=1`/`coro=0` を確認。
  **126 checks / 0 failures**。
- `tests/differential/native_warp_yield_inheritance.py`（ctest
  `xyo-native-warp-yield-inheritance`）: 12 checks / 0 failures。
- `build_mega_general_fixture.py` の全 49 fixture（general 42 + no_lower 7）を
  interp / LLVM eager / native Fiber / native coroutine / native Mega+coro で比較:
  49/49 全モード一致、うち **35** が native coroutine を使用（Phase 1 は 12、
  Phase 2 は 17）。wait / wait_until / bcastwait / glide / saysecs / backdropwait /
  warp empty repeat / sound effects / play until done 系を含む。
- execute フィクスチャ（native, coroutine 有効）: 115/116 files、326/326
  assertions（ベースラインと同じ。`control-stop-all-leaks.sb2` のみ既知）。
  `coro=1` は **88** スクリプト（Phase 1 は 12、Phase 2 は 19）。
- `run_repros.py`（native, coroutine 有効）: 19/19 が全モード一致。
- native 構成ユニットテスト（`build-native/tests/xyo-tests`）:
  `XYO_NATIVE_CORO` 未設定 / `=1` の両方で 0 failures。
  `test_lower_native` は coroutine 経路を明示的に駆動するよう更新し、
  Phase 2 の複数関数ケース（entry → 非 yield 手続き + yield 手続き、
  `coroFrames` の child ハンドルが呼出し完了後に解放されて空になること）を追加。
  **32 checks / 0 failures**。
- LLVM 構成 `build/tests/xyo-tests`（`XYO_JIT_MODE=eager`）: native 由来の失敗は
  無し。既知の `list codegen bounds`（他エージェント作業中の `codegen.cpp`）と、
  LLVM 専用 scheduler テスト `broadcast receivers exercise direct fiber chain`
  の 1 件（native 構成ではコンパイル対象外。native 変更とは独立に再現）を除き通過。
- ctest（`build-native`）: `xyo-native-warp-yield-inheritance`、
  `xyo-native-coroutine`、`xyo-mega-preset` の 3/3 PASS。
- TFG 60 フレーム決定的比較（`--fps 30 XYO_SEED=42`）: Phase 2b 後も
  native Fiber と native coroutine の差分は `@fps` と `cpu f` の計測変数のみ。
