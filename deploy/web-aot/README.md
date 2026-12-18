# Web AOT Lambda worker

認証済みサービスから **Lambda を direct invoke** するためのコンテナです。
Web の匿名公開 API、Function URL、S3 イベントハンドラではありません。
AWS リソースの作成・デプロイはこの実装では行いません。

exporter は現在、全イベントエントリと到達する手続きを Wasm へ事前生成する **完全 AOT 専用**です。部分コンパイルやインタプリタ出力は許可せず、未対応ブロックはビルド失敗になります。事前資産は `aotFormat=full-aot-v1` で揃え、旧ハイブリッド版を流用しないでください。対応範囲と再生成手順は [Web AOT ガイド](../../docs/wasm/web-aot-lambda.md) を参照してください。

## 入出力契約

イベントは次の 2 フィールドだけです。追加のフィールドも拒否します。

```json
{"inputKey":"web-aot/input/example.sb3","jobId":"job-123"}
```

- `inputKey`: 設定した入力 prefix 内の `.sb3` オブジェクトキー。URL、先頭 `/`、空のパス要素、`.`/`..`、バックスラッシュ、制御文字を拒否します。S3 の URL エンコードは行いません。
- `jobId`: ASCII 英数字から始まる 1–64 文字。残りは英数字・`_`・`-`。
- bucket、出力キー、実行コマンド、runtime、コンパイラフラグをイベントで変更することはできません。

成功時は以下を返します（HTTP レスポンス形式ではありません）。

```json
{"jobId":"job-123","bucket":"my-build-bucket","outputKey":"web-aot/output/job-123.zip","sizeBytes":123456}
```

失敗時は例外として direct invoke の FunctionError になります。コンパイラの stdout/stderr は公開しません。失敗時に出力は upload しません。ただし、以前に同じ jobId で成功したオブジェクトは削除しません。再試行時は同じ出力キーを上書きします。呼出側で衝突しない jobId を発行し、重複呼出しを制御してください。排他制御や exactly-once 実行は提供しません。

## Lambda 環境変数

| 変数 | 既定値 | 意味 |
| --- | --- | --- |
| `XYO_WEB_AOT_BUCKET` | **必須** | 入出力用の固定 S3 bucket |
| `XYO_WEB_AOT_INPUT_PREFIX` | `web-aot/input/` | 非空・末尾 `/` 必須 |
| `XYO_WEB_AOT_OUTPUT_PREFIX` | `web-aot/output/` | 非空・末尾 `/` 必須。入力 prefix と包含関係不可 |
| `XYO_WEB_AOT_MAX_INPUT_BYTES` | `0` | 入力 SB3 の運用上限（bytes）。`0` は制限なし |
| `XYO_WEB_AOT_MAX_OUTPUT_BYTES` | `0` | 出力ファイル合計と最終 zip それぞれの運用上限（bytes）。`0` は制限なし |
| `XYO_WEB_AOT_MAX_OUTPUT_FILES` | `0` | 出力ファイル数の運用上限。`0` は制限なし |
| `XYO_WEB_AOT_MAX_EXPANDED_BYTES` | `0` | SB3 ZIP 展開サイズ合計の運用上限（bytes、exporter へ伝播） |
| `XYO_WEB_AOT_MAX_ZIP_ENTRIES` | `0` | SB3 ZIP エントリ数の運用上限（exporter へ伝播） |
| `XYO_WEB_AOT_MAX_PROJECT_JSON_BYTES` | `0` | project.json の運用上限（bytes、exporter へ伝播） |
| `XYO_WEB_AOT_MAX_TARGETS` | `0` | プロジェクトの target 数の運用上限（exporter へ伝播） |
| `XYO_WEB_AOT_MAX_BUNDLE_BYTES` | `0` | 生成 AOT バンドルの運用上限（bytes、exporter へ伝播） |
| `XYO_WEB_AOT_BUILD_TIMEOUT` | `240` | コンパイラ時間上限（秒）、最大 840 |

サイズ・件数の運用上限は非負の ASCII 十進整数です。すべて既定 `0`、つまりアプリケーションが設ける固定上限はありません。正の値を設定した項目だけを制限します。以前の固定 50 MiB 入力・200 MiB 出力・4096 ファイル上限は撤廃しました。timeout は引き続き `1..840` 秒です。空の入力や S3 ContentLength と実受信量の不一致は、無制限でも拒否します。

**制限なしは、任意の大きさを処理できるという保証ではありません。** このランタイムの WebAssembly メモリ上限は引き続き **2 GiB** です。ロード・JSON 解析・コード生成・アセット処理には入力サイズ以上のメモリが必要になる場合があり、2 GiB 未満の SB3 でも処理できない場合があります。Node/Python のメモリ、Lambda のメモリ・最大実行時間・ephemeral storage、S3 のサービス上限も別に適用されます。これらのプラットフォーム制約をこの変更で撤廃していません。

運用上限は `/tmp` 容量の予約ではありません。Lambda の ephemeral storage は SB3 + exporter の入力コピー + 出力 + zip + その他一時ファイルを収容する必要があります。実プロジェクトの最大メモリ・ディスク使用量を計測して設定してください。匿名/不特定の入力を受けるサービスでは、無制限のままにせず容量・件数の正の運用上限を指定することを推奨します。
Lambda timeout はコンパイラ上限より十分長く設定し、メモリ・同時実行数も運用側で制限してください。
コンパイラ上限は Lambda の残時間から 30 秒を引いた値にも制限しますが、非常に大きい zip や遅い S3 upload が 30 秒で完了する保証ではありません。

## コンパイラ・runtime のイメージ契約

各 invocation は独立した一時ディレクトリを作り、固定名の入力へ S3 オブジェクトをストリーミング取得します。ContentLength と実受信量の両方でサイズを確認します。ハンドラは次の固定 argv を `shell=False` で実行します。

```text
python3 /opt/xyo/tools/web-aot/build.py --input <local.sb3> --output <new output dir> --runtime /opt/xyo/runtime --timeout <trusted-config-seconds>
```

- output ディレクトリは未作成の新規パスです。exporter が作成し、配信用ファイルを格納します。
- exporter は正常終了時だけ成果物を残す契約です。終了コード非 0、timeout、空出力は失敗とします。
- compiler の作業ディレクトリ・`HOME`・`TMPDIR` は invocation の一時ディレクトリです。
- compiler 環境は `PATH`・`LD_LIBRARY_PATH`・`LANG`・`LC_ALL`、上記の一時ディレクトリ指定、表のサイズ/件数運用上限8項目だけを許可リストで引き継ぎます。上限は検証後に十進整数へ正規化し、exporter と同じポリシーを適用します。イベントからの上限指定は許可しません。AWS の資格情報、Lambda runtime API、その他の環境フラグは引き継ぎません。必要なツールは exporter が固定パスで参照するか、イメージの PATH に配置してください。
- timeout と終了時にプロセスグループを kill し、通常の子プロセスを回収します。子が別セッションへ離脱する実装は契約外です。
- 出力ツリーの symlink、FIFO などの特殊ファイルを拒否し、通常ファイルのみ相対パスで zip 化します。zip は固定 `outputPrefix/jobId.zip` に `application/zip` で保存します。
- 各 invocation 後は一時ディレクトリを削除します。Lambda プロセスが強制終了された場合の即時削除は保証できません。

### 事前ビルド runtime は必須

この Dockerfile は **LLVM・Emscripten・ランタイム全体をビルドしません**。Docker BuildKit の名前付きコンテキスト `xyo_runtime` の内容をそのまま `/opt/xyo/runtime/` へコピーします。

```sh
# リポジトリルートで実行。これはローカルビルド例であり AWS 操作ではありません。
docker buildx build --platform linux/amd64 --provenance=false \
  --build-context xyo_runtime=/absolute/path/to/prebuilt-runtime \
  -f deploy/web-aot/Dockerfile -t xyo-web-aot:local --load .
```

`xyo_runtime` は次のレイアウトです。exporter と **同一リビジョン・ABI** の資産をまとめてください。

```text
prebuilt-runtime/
  compiler.js
  compiler.wasm
  browser.js
  browser.wasm
  runtime.json
  bin/node
```

`compiler.js` / `compiler.wasm` は Emscripten WASM バックエンドの事前ビルド済みコンパイラ、`browser.js` / `browser.wasm` は成果物へ同梱するブラウザ runtime です。exporter は固定 `/opt/xyo/runtime/bin/node` を優先してコンパイラを動かします。リクエスト時に LLVM や emcc を起動しません。

`bin/node` は実行可能な **Linux x86_64 / Amazon Linux 2023 互換**のネイティブ Node バイナリである必要があります。ホストの macOS バイナリや互換性のない glibc 向けバイナリは使えません。共有ライブラリが必要ならイメージへ明示的に追加してください。Dockerfile は `PATH` へ runtime/bin を追加し、ビルド時に全ファイルの存在と Node の `--version` 実行を確認します。Node をネットワークから暗黙にダウンロードしません。

このチェックは ABI/コンパイル機能の検証ではなく、**本番投入前に実 exporter と事前ビルド資産のローカル結合テストが必要**です。この Lambda ラッパーだけで任意 SB3 の WebAssembly AOT 対応を保証するものではありません。

## 権限・セキュリティ

- Lambda InvokeFunction は認証済みの信頼する呼出元だけに許可し、公開 Function URL は作成しないでください。このハンドラ自体は認証トークンを検証しません。Lambda IAM が認証境界です。
- 実行ロールの S3 権限は指定 bucket の **入力 prefix に `s3:GetObject`、出力 prefix に `s3:PutObject` のみ**を原則とします。`ListBucket` や全 bucket への権限は不要です。SSE-KMS 利用時の KMS 権限、CloudWatch Logs 権限は運用設定に合わせて別途追加します。
- S3 Block Public Access を有効にし、呼出側が入力 upload と成果物ダウンロードを認可してください。ハンドラは署名 URL を発行しません。テナント分離も行いません。同じ prefix を利用する任意の認証済み呼出元が他の jobId を指定できるため、マルチテナントでは認可サービスを前段に置いてください。
- S3 イベントトリガを付けないでください（出力からの再帰起動を防止）。入力と出力の lifecycle retention、同時実行制限、課金アラームは運用側で設定してください。
- 子プロセスから AWS 環境変数を除去しますが、**これは OS サンドボックスではありません**。同一コンテナの悪意あるコードは親やファイルへアクセスし得ます。exporter/runtime 自体を信頼済みとしてイメージへ固定し、SB3 を任意のネイティブコードとして実行しないことが前提です。ネットワーク遮断が必要なら VPC/egress ポリシーを別途設定してください。
- 入力はキー指定のみで、任意 URL の取得、イベント由来コマンド・フラグ・ローカルパスの実行はありません。

## AWS を使わないテスト

リポジトリルートから:

```sh
PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover -s deploy/web-aot -p 'test_*.py' -v
```

Python 標準の unittest/mock だけで、S3 のサイズ検査、51 MiB 超の入力の有界チャンク転送、既定0での入力/出力制限なし、任意の正の運用上限、prefix/jobId 制約、固定 argv、認証情報の除去、timeout/失敗時のプロセス回収、zip、symlink 拒否、temp 分離、失敗時 upload 抑止を検査します。boto3 は Lambda ベースイメージに同梱され、ハンドラ内で遅延 import します。テストは boto3 をモックし、実 AWS API を呼びません。Docker ビルド・実コンパイル・AWS 上の結合動作はこのユニットテストの対象外です。
