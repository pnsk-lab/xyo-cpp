# GPU 並列 VM のリスト対応 (2026-12-16)

## 読み取り

`data_lengthoflist` / `data_itemoflist` / `data_itemnumoflist` /
`data_listcontainsitem` を GPU VM の `OP_LIST_LEN/ITEM/INDEXOF/CONTAINS`
として lower する。

- dispatch 時に、ループ本体が **書かない** リストだけをスナップショットする。
- スナップショットは `ExecRequest::listItems`（double 配列）と
  `listOffsets`（累積先頭、nReadLists+1 個）。
- 全要素が数値のリストだけ受け付ける。文字列などが混ざる場合は
  GPU を諦めて CPU ループへ戻す。
- 数値インデックスは Scratch と同じ `floor` + 1 始まり。
  範囲外の item は 0、item # of / contains は数値の値比較
  （NaN は SameValueZero で一致扱い）。
- パラメータの末尾に `maxListEvents` / `nReadLists` / 累積 offsets を追加し、
  shader は binding 7 のリスト buffer を読む。

## 書込み

`data_addtolist` / `data_replaceitemoflist` / `data_insertatlist` /
`data_deleteoflist` / `data_deletealloflist` は、レーン内でインデックスと
値を評価し、イベント列として `laneOut` の末尾へ記録する。

- イベントは 4 double: `(kind, writeListIndex, index, value)`。
  kind 0=append 1=replace 2=insert 3=delete 4=deleteall。
- dispatch 成功後に runtime が lane 昇順・レーン内イベント順で
  `SList` へ適用する。append は `SList::push`、その他は
  `rt::listReplace/listInsert/listDelete/listDeleteAll` と同一実装。
  `--list-limit` の上限も `push` 経由でそのまま効く。
- イベント容量は静的な書込み op 数から見積もる（内側 `repeat` は
  TIMES で乗算）。上限 2048、容量超過は shader が guarded を立て、
  runtime は副作用なしで CPU へ戻す。
- 書込みリストは読み取りリストと別管理。**同じリストを読む＋書く本体は
  コンパイル不可**（前反復の書込みを次の反復が観測するため）。
  書込み専用ならリストの既存要素が文字列でも適用できる。

## ABI / サイズ

- `Program`: `readLists` / `writeLists` / `maxListEvents`。
- `ExecRequest`: `listItems/nListItems/nReadLists/listOffsets` と
  `maxListEvents/nWriteLists`。
- `laneOutStride(nWb, listEventCap)`: `listEventCap==0` なら従来と同じ。
  イベントがある場合だけ末尾に count 1 個 + 4*cap を追加する。
- パラメータ数は `32 + nWb + nReadLists`。
- GL は VM shader の SSBO binding 7、Vulkan は descriptor binding 7 を追加。
- Vulkan executor でも `validateBytecode` を通すようにした。

## 検証

- `xyo-gpu-tests`: 293 checks / 0 failures
  （リスト reporter/書込みのコンパイル受理・同一リスト読書き拒否・生バイトコード境界）
- Vulkan live (`XYO_VK_DEV=llvmpipe`): 122 checks / 0 failures
  （length/item/index/contains、append イベント、runtime の
  append/replace/insert/delete/deleteall 適用順）
- `xyo-tests`: 80,466 checks / 0 failures（GL chunk plan 47 checks）
- GL live executor のリスト request テストを追加（offscreen GL 環境で pass）。

## 残課題

- `data_listcontents` は文字列を返すため対象外（CPU フォールバック）。
- 非数値の読み取りリスト、同一リストの読み書き混在、イベント数が
  容量を超える本体は CPU で実行される。
- リスト monitor の描画更新は従来どおり `monitorDirty` 経由。
