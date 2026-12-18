# SB3 → 完全 WebAssembly AOT → Lambda Web ビルド

## 実行方式

Web exporter は **イベントから実行可能な全スクリプトと到達する手続きを、実行前に Wasm へコンパイル**します。以前の HotCode ハイブリッド出力は廃止しました。

- 分岐、入れ子ループ、手続き呼出し・再帰・return、yield の続きは、生成 Wasm の明示的な PC／レジスタ／呼出しフレームで処理します。実行時に元のブロックグラフや opcode を解釈して進める方式ではありません。
- 数値・文字列・混合リスト・描画・ペン・音声・入力などは、既存ランタイムの固定型付き意味論ヘルパを呼びます。意味論を別の JavaScript VM に再実装していません。
- wait、broadcast-and-wait、glide、バブル・音声・ask の非同期継続、clone、stop、エッジハットは既存のスケジューラ／待機キューと接続します。
- 非 warp 再帰の yield 判定も、静的な制御フレーム深度を使って再現します。中断中の文字列レジスタと再帰呼出し元は GC が走査します。
- **未対応の到達可能ブロックがあればビルドを失敗させます。部分成功やインタプリタへの実行時復帰はありません。** `--allow-interpreter` は削除しました。
- 完全 AOT 実行中にプロジェクトのインタプリタへ入ろうとすると trap します。読み取り用 UI モニタの更新は既存の UI ランタイムです。
- 単独で置かれた未接続の編集用スタック、孤立 reporter/prototype はイベントエントリではないため件数に含めません。手続きは呼出し元から推移的にコンパイルします。コード編集・スタッククリック用のエディタは配布物にありません。

コンパイルはプロジェクトを実行せずに行います。緑旗の起動、代表的な入力による実行記録、JIT ウォームアップは不要です。ブラウザ側では生成済み Wasm をロードするだけで、Scratch コードを生成しません。ブラウザ自身の WebAssembly エンジンによる機械語化は通常どおり行われます。

**完全 AOT は「任意の拡張コードに対応する」という意味ではありません。** コア、ペン、音楽のコンパイル経路を実装していますが、任意の外部／カスタム拡張や翻訳サービス等は別の静的リンク契約が必要です。未対応入力をインタプリタへ回すことはしません。性能最適化や任意の実プロジェクトの完全互換性も保証していません。

実装: [コンパイラ](../../src/wasm/full_aot_compile.cpp)、[継続ランタイム](../../src/wasm/full_aot_runtime.cpp)、[共有 ABI](../../src/wasm/full_aot.hpp)。ネイティブ `xyo aot` の exe 追記形式やブラウザ内 LLVM JIT とは別の形式です。

## 1. ランタイムの事前ビルド

必要なもの: Emscripten SDK、CMake、Ninja、Python 3、Node.js。リポジトリルートで SDK を有効化して実行します。

```sh
source "$HOME/.emsdk/emsdk_env.sh"
python3 tools/web-aot/prepare.py \
  --output .xyo-web-aot/runtime-release \
  --build-root .xyo-web-aot -j 4
```

`--output` は未作成のディレクトリを指定します。compiler と browser は同一の作業ツリーから一緒に生成してください。ビルド中にソースを変更しないでください。旧ハイブリッド資産は流用できません。

```text
runtime-release/
  compiler.js
  compiler.wasm
  browser.js
  browser.wasm
  runtime.json       # SHA-256、aotFormat=full-aot-v1、svgRasterizer=browser-v1
```

Lambda ではこの事前資産を固定して使用します。リクエストごとに LLVM／Emscripten／C++ ランタイム全体を再ビルドする必要はありません。

## 2. SB3 を Web アプリにする

```sh
python3 tools/web-aot/build.py \
  --input /path/to/project.sb3 \
  --output .xyo-web-aot/my-app \
  --runtime .xyo-web-aot/runtime-release
```

出力先は未作成のパスを指定します。ビルドに失敗した場合は途中の出力を公開先へ配置しません。

```text
my-app/
  index.html
  player.js
  browser.js
  browser.wasm
  project.sb3
  aot.json
  svg.json           # 検証対象の SVG ソースとラスタ化スケール
  build.json
```

プロジェクト固有 Wasm のバイト列は hex として AOT コンテナに格納します。コンテナの `format=full-aot-v1` とビルド情報の `mode=full-aot` を必須とし、`compiledScripts == totalScripts`、`fallbackScripts == 0` を検証します。空のプロジェクトは 0/0 の有効な AOT アプリです。

配布物へコンパイラ用の資産はコピーしません。ただし、ブラウザランタイムのバイナリから未使用のインタプリタ／コンパイラ機能を完全除去するサイズ最適化は別課題です。これらがバイナリに存在しても、プロジェクトスクリプトの実行経路として使用しません。

```sh
python3 -m http.server 8000 --bind 127.0.0.1 \
  --directory .xyo-web-aot/my-app
# http://127.0.0.1:8000/ を開き「起動」
```

本番は HTTPS を推奨します。ハッシュ検証は Web Crypto が利用できればそれを使い、通常 HTTP などで `crypto.subtle` が存在しない場合は同梱の純 JavaScript SHA-256 を使います。HTTP でも検証を省略することはありません。ただし hash は配信元の認証ではなく、HTTP の改ざん耐性を HTTPS 相当にするものではありません。`file://` 起動は対象外です。COOP/COEP、SharedArrayBuffer、Wasm threads は不要です。CSP を設定する場合は blob スクリプトと WebAssembly の実行を許可してください。

ハッシュ検証処理と SVG 準備処理は配布用プレーヤーへ結合するため、追加の JS ファイルを配信する必要はありません。**Web Crypto 不在対応だけ**ならプレーヤー単体の差し替えで適用できます。一方、**SVG テキスト対応には以下の新しいランタイムと配布物の再生成が必要**です。

### SVG の文字（text／tspan）

Web AOT は起動前に、参照される SVG をブラウザ標準の SVG Image／Canvas でラスタ化します。XML をページのアクティブ DOM へ挿入せず、画像として読み込みます。文字・tspan・日本語を含む straight RGBA を Wasm の通常の Skin へ渡すため、表示だけでなくエフェクト・接触判定・ペンスタンプも同じピクセルを使います。AOT 実行中の非同期デコードやインタプリタ呼出しは行いません。

SVG マニフェストも他の資産と同様に SHA-256 検証します。SVG 内のスクリプトが実行されず、外部画像を取得しないことも Chrome で確認しています。

- `svgRasterizer=browser-v1` の資産を使用してください。旧 NanoSVG だけの Wasm へプレーヤーを差し替えるだけでは文字は表示されません。
- 上の事前ビルド手順で新しい出力ディレクトリへ runtime を作り、SB3 を Web アプリへ再出力して配布物全体を更新してください。Lambda 利用時は事前資産とコンテナイメージも更新します。画像化は利用者のブラウザで行うため、Lambda に Chrome を導入する必要はありません。
- フォントの見た目と利用可能な言語はブラウザ／OS のフォントに依存します。任意の外部 Web フォントや SB3 の customFonts を読み込む機能ではありません。
- 明示的な幅・高さ、または有効な viewBox を持つ SVG が対象です。両方ない古い SVG は既存の図形 bbox デコーダーを維持するため、そのケースの文字は引き続き対象外です。
- 透過、viewBox 原点、bitmapResolution に応じたスケールを保持します。従来の renderer 制限（各辺 8192、64 Mi pixels）は維持します。不正 XML やサイズ超過は失敗画像として扱い、他のスクリプトは継続します。
- CSP を設定する場合は SVG 画像用の `img-src blob:` も許可してください。通常 HTTP でも動作します。

回帰用 SB3 の生成と Chrome 検証:

```sh
python3 tools/web-aot/gen_svg_fixture.py --output .xyo-web-aot/svg-text.sb3
python3 tools/web-aot/build.py --input .xyo-web-aot/svg-text.sb3 \
  --output .xyo-web-aot/svg-demo --runtime .xyo-web-aot/runtime-release
node tools/web-aot/test-svg-browser.cjs .xyo-web-aot/svg-demo
node tools/web-aot/test-svg-browser.cjs .xyo-web-aot/svg-demo --http-origin
# --stamp を生成器へ渡すと、SVG を stamp した後に sprite を隠すケースを生成
```

実際の SDL canvas の PNG を検査して、英字・tspan 2 行・日本語の色画素を確認しています。単独表示とスタンプ後にスプライトを隠したケースの両方を検証しました。viewBox-only、非ゼロ原点、分数サイズ、半透明、不正 XML、サイズ超過、SVG マニフェスト改変の起動拒否も確認しています。

## 3. 固定サイズ制限の撤廃

**入力の固定 50 MiB 制限を撤廃しました。** 出力・ZIP 展開量・JSON・件数・AOT バンドルの旧固定上限も、任意の運用ポリシーへ移しました。既定の `0` はアプリケーションによる上限なしです。

| 環境変数 | 既定値 | 任意に制限する対象 |
| --- | ---: | --- |
| `XYO_WEB_AOT_MAX_INPUT_BYTES` | 0 | 圧縮 SB3 のサイズ |
| `XYO_WEB_AOT_MAX_EXPANDED_BYTES` | 0 | ZIP 内の展開サイズ合計 |
| `XYO_WEB_AOT_MAX_ZIP_ENTRIES` | 0 | ZIP エントリ数 |
| `XYO_WEB_AOT_MAX_PROJECT_JSON_BYTES` | 0 | プロジェクト JSON のサイズ |
| `XYO_WEB_AOT_MAX_TARGETS` | 0 | ターゲット数 |
| `XYO_WEB_AOT_MAX_BUNDLE_BYTES` | 0 | AOT コンテナのサイズ |
| `XYO_WEB_AOT_MAX_OUTPUT_BYTES` | 0 | 出力合計サイズ（Lambda は ZIP サイズも検査） |
| `XYO_WEB_AOT_MAX_OUTPUT_FILES` | 0 | 出力ファイル数 |

正の値を設定した場合だけ上限を適用します。任意設定例:

```sh
XYO_WEB_AOT_MAX_INPUT_BYTES=536870912 \
  python3 tools/web-aot/build.py --input project.sb3 --output out \
  --runtime .xyo-web-aot/runtime-release
```

無制限は「どの大きさでも実行できる」という意味ではありません。Wasm32 のアドレス空間と現在の 2 GiB メモリ構成、Node／Python／ブラウザのメモリ、Lambda のメモリ・実行時間・一時ストレージの制約は残ります。SB3・Wasm・JSON には処理中のコピーも必要です。最適な設定や課金額は未計測です。

ZIP のファイルをローカルパスへ展開しない設計、重複エントリ・暗号化・不正 JSON の拒否、Lambda の metadata／実受信量の整合検査は維持しています。匿名の公開サービスでは任意ポリシーを設定してリソース消費を制御してください。

## 4. Lambda

[Lambda worker の契約](../../deploy/web-aot/README.md) に入出力・環境変数・IAM・Docker コマンドをまとめています。

```text
認証済み Web API（別途用意）
  → S3 へ SB3 upload
  → Lambda direct invoke {inputKey, jobId}
  → 固定 Node + compiler.wasm で全イベントエントリを AOT 化
  → プレーヤー／browser.wasm／SB3／AOT コンテナを ZIP 化
  → 固定 S3 output prefix へ保存
```

Lambda 用の事前資産には、Linux x86_64／Amazon Linux 2023 と互換性がある実行可能な `bin/node` を追加します。開発機の Node を無条件にコピーしないでください。

```sh
docker buildx build --platform linux/amd64 --provenance=false \
  --build-context xyo_runtime=/absolute/path/to/runtime-with-node \
  -f deploy/web-aot/Dockerfile -t xyo-web-aot:local --load .
```

AWS のリソース作成・イメージ push・デプロイは行いません。HTTP API、認証サービス、署名 URL、キュー、進捗表示、CloudFront 自動公開は別工程です。Docker イメージのビルドと AWS 上の結合検証も未実施です。

## テスト

```sh
python3 -m unittest discover -s tools/web-aot -p 'test_*.py' -v
python3 -m unittest discover -s deploy/web-aot -p 'test_*.py' -v

# 実 Wasm: 値・入れ子制御フロー・待機・再帰・clone・broadcast の比較
XYO_WEB_AOT_TEST_RUNTIME=.xyo-web-aot/runtime-release \
  python3 -m unittest discover -s tools/web-aot -p 'test_*.py' -v

# 移植元の実 SB3 を各々ビルドし、インタプリタ禁止状態でテスト
python3 tools/web-aot/check_fixtures.py \
  --runtime .xyo-web-aot/runtime-release --jobs 2 --timeout 8 \
  --report .xyo-web-aot/execute-full-aot.json

# ブラウザフィクスチャ（fallback-ok は旧テスト由来の出力ラベルだけ）
python3 -c "import sys; from pathlib import Path; sys.path.insert(0,'tools/web-aot'); from test_build import fixture; fixture(Path('.xyo-web-aot/demo.sb3'), fallback=True, loop=True)"
python3 tools/web-aot/build.py --input .xyo-web-aot/demo.sb3 \
  --output .xyo-web-aot/demo --runtime .xyo-web-aot/runtime-release
node tools/web-aot/test-browser.cjs .xyo-web-aot/demo
# SHA-256 標準ベクトル／Node 標準実装との差分、Web Crypto 不在経路
node tools/web-aot/test_sha256.cjs
node tools/web-aot/test-browser.cjs .xyo-web-aot/demo --no-webcrypto
node tools/web-aot/test-browser.cjs .xyo-web-aot/demo --http-origin

# SVG text/tspan/日本語を実 SDL canvas で検証
python3 tools/web-aot/gen_svg_fixture.py --output .xyo-web-aot/svg-text.sb3
python3 tools/web-aot/build.py --input .xyo-web-aot/svg-text.sb3 \
  --output .xyo-web-aot/svg-demo --runtime .xyo-web-aot/runtime-release
node tools/web-aot/test-svg-browser.cjs .xyo-web-aot/svg-demo --http-origin
# CPU ピクセル経路も確認する場合は生成時に --stamp を指定（別の出力名を使う）
```

移植元の execute フィクスチャのうち **SB3 全 71 件を完全 AOT でコンパイル・実行し、71/71 成功**しました（SB2 はこの Web exporter の入力対象外）。インタプリタ禁止の検査も有効にした結果です。レポートは checker の `--report` で再生成できます。

Python の exporter／制限ポリシー／SVG 素材収集／実 Wasm 比較は 53 件、Lambda モックは 21 件で成功。実際に 53,478,046 バイトの SB3 を完全 AOT ビルドすることも確認しました。Chrome で SDL canvas の起動、完全 AOT のロード、ループ結果 42、コンパイル済み副作用後の継続、コンパイラ資産の取得なし、改変した配布資産の拒否を検証しています。

## セキュリティと残る制約

- ランタイムと生成物は ABI 固定です。SHA-256 は取り違えや改変の検出であり署名ではありません。悪意ある配信元の認証にはなりません。
- 生成 Wasm は runtime とメモリを共有する信頼済み実行コードです。任意の第三者が作った AOT コンテナを読み込むサービスには使わないでください。入力は SB3 のみとし、固定したコンパイラから生成してください。
- UI モニタや SDL／音声・入力などの既存ライブラリは、コンパイルされたスクリプトが利用するランタイムサービスです。JIT の最適化がすべて利用できるわけではなく、PC ディスパッチや helper 呼出しの性能最適化は今後の課題です。
- SVG テキストは上記ブラウザ経路で対応します。ネイティブの NanoSVG フォールバックや古い単独ブラウザシェルは従来の制約を引き継ぎます。音声は `XYO_AUDIO_SYNC=1` で単一スレッドデコードするため、大きな音声のデコード時に停止が生じる場合があります。
- 元 SB3 を配布物へ同梱します。暗号化やソース秘匿の仕組みではありません。プロジェクトに秘密を入れないでください。
