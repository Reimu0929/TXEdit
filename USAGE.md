# TXEdit 利用ガイド

## debパッケージでインストール

[GitHub Releases](https://github.com/Reimu0929/TXEdit/releases) から `txedit_<バージョン>_i386.deb` を取得し、Debian 12 i386実機でインストールします。下のファイル名は例です。

```sh
sudo apt install ./txedit_0.3.0_i386.deb
/usr/bin/txedit --setup
```

パッケージ版は `/usr/bin/txedit` に入ります。以前作った `tx` 関数が `~/.local/bin/txedit` を指定している場合は、実行ファイルのパスを `/usr/bin/txedit` に変更します。

## Debian 12 i386にインストール

Dockerのある開発機で、リポジトリのルートからビルドします。AIを外す場合は `AI=0 BUILD=build-i386-offline` を指定します。

```sh
./tools/build-i386.sh AI=1 BUILD=build-i386-ai
```

SSHで転送する場合の例です。`user@debian-host` を実機のユーザー名とホスト名に置き換えます。

```sh
scp build-i386-ai/txedit user@debian-host:/tmp/txedit-ai
```

実機でバイナリを配置し、足りないライブラリを確認します。

```sh
mkdir -p ~/.local/bin
install -m 755 /tmp/txedit-ai ~/.local/bin/txedit
ldd ~/.local/bin/txedit | grep 'not found'
```

| 不足している共有ライブラリ | Debian 12のパッケージ |
| --- | --- |
| `libcurl.so.4` | `libcurl4` |
| `libjson-c.so.5` | `libjson-c5` |
| `libxkbcommon.so.0` | `libxkbcommon0` |
| `libfreetype.so.6` | `libfreetype6` |

不足しているものだけ追加します。たとえば `libcurl.so.4` が見つからない場合は `sudo apt-get install --no-install-recommends libcurl4` を実行します。実機依存の一覧は [ビルドと検証](IMPLEMENTATION.md#ビルド) を参照してください。

## 初期設定と起動

日本語入力には `dbus`、`fcitx5`、`fcitx5-mozc` が必要です。既定の日本語フォントがない場合は `fonts-noto-cjk` を追加します。

実機の画面とキーボードでLinuxの物理コンソールにログインし、以下を実行します。

```sh
~/.local/bin/txedit --setup
~/.local/bin/txedit --drm-rgb565
```

AI有効版のメニューでは `1` で日本語入力とAIチャット、`2` で日本語入力のみ、`3` でAIチャットのみを設定できます。日本語入力の設定は、必要に応じて `TXEdit-Mozc` 入力グループを作成して選択します。コンソール版は同じセッションD-Bus上のFcitx 5を再利用し、動作していなければ起動します。

ファイル名を省略すると、復旧データがある場合はその内容を復元し、なければ空の新規文書を開きます。既存のファイルを開く場合は、末尾にファイル名を指定します。

Bashで `tx` と短く入力したい場合は、以下を `~/.bashrc` に追加し、`source ~/.bashrc` を実行します。

```bash
tx() {
    ~/.local/bin/txedit --drm-rgb565 "$@"
}
```

## 設定TUI

```sh
txedit --config
```

実機コンソールやSSH端末で開けます。上下キーで項目を選び、Enterで編集、F2で保存、Escで終了します。システムプロンプトの編集ではEnterで改行し、F2で入力を確定します。ショートカットの `Default` を選ぶと、その操作の既定キーに戻ります。

API、フォントの絶対パス、文字サイズ、編集ショートカット、IME、配列、SysCtrlの切り替え先VTを設定できます。保存した設定は次回のエディター起動で適用され、`--font` や `--us` などの起動オプションが優先されます。端末版のフォントは端末側で設定します。端末入力で判別できない `Ctrl+Shift+文字` の割り当てには、利用可能な既定キーが使われます。Mozcの初期設定には `--setup` を使います。

## よく使う既定キー

| キー | 操作 |
| --- | --- |
| 半角／全角、Ctrl+K | 日本語入力の切り替え。右上に `A`／`あ` を表示 |
| F2 | 文書管理。画面内で Ctrl+S は保存、F8 は名前を付けて保存 |
| Ctrl+S、F3 | 保存。新規文書ではファイル名を入力 |
| F5、F6 | 検索、置換 |
| F7 | 文字サイズ変更 |
| F8 | 保存したAIチャットの一覧を開く |
| F11 | 画面と入力を解放してVTの切り替えを待つ |
| F12 | 終了 |

RGB565モードのキーボード配列はJISが既定です。US配列では `--us` を指定します。物理キーコードを取得できない環境では Ctrl+K または Ctrl+Space で入力方式を切り替えます。

画面上部に作業フォルダーが表示されます。F2の文書管理画面で保存する場合、Ctrl+Sは編集中の文書を元の場所へ保存します。名前のない文書やF8での保存では、入力した相対パスを画面上部のフォルダーから解決します。別のフォルダーに保存する場合は、F2で移動してからF8を押すか、絶対パスを入力します。

## AIチャット

AIペインを開いて **Tab** でペインに移ると、**PgUp／PgDn** でスクロールできます。**Shift＋矢印キー**、または **Space** で選択を開始して矢印キーで範囲を指定し、**Ctrl+C** でコピーします。もう一度 **Tab** で本文に戻り、**Ctrl+V** で貼り付けます。本文入力中のMozcの変換候補は、本文の入力位置を避けて左ペインに表示します。

`--config` または `--setup` でOpenAI互換APIのベースURL、モデル名、APIキー用の環境変数名を設定します。設定は `${XDG_CONFIG_HOME:-$HOME/.config}/txedit/config.ini` に保存されます。Bashで既定の環境変数 `TXEDIT_API_KEY` を使う場合は、TXEditを起動する前に以下を実行します。

```bash
read -rsp 'APIキー: ' TXEDIT_API_KEY
echo
export TXEDIT_API_KEY
```

F8でチャット一覧を開きます。上下キーで選んでEnterで再開、F9で新規作成、F2で名前を変更できます。名前欄の文字を消すにはCtrl+Uを使います。チャットを開いた後は、Ctrl+Enter（端末モードではF7）でメッセージを入力し、F8またはF10で一覧に戻ります。

チャット名、モデル、送受信した会話は `~/.TXEdit/chat-*.json` に保存します。再開したチャットでは保存済みのモデルと履歴を使い、新規チャットでは現在の設定のモデルを使います。旧版の履歴は初回表示時に取り込みます。旧版で記録されていなかったモデル名には現在の設定値を使います。

Ctrl+Tで本文の選択範囲をプレビューでき、添付した送信には確認が出ます。F4は最新の回答を本文に挿入します。Escは生成中に中断し、操作中のペインから戻るときにも使えます。APIに送られる内容には、入力したメッセージ、同じ会話の履歴、確認した添付が含まれます。

## トラブルの切り分け

- **`error while loading shared libraries`** — `ldd` で不足を確認し、対応する実行時パッケージを追加します。
- **`Run from the active physical console`** — LOOX本体のアクティブなLinuxコンソールから `--drm-rgb565` で起動します。SSH先の端末から試す場合は `--terminal` が使えます。端末モードの日本語入力は端末側のIMEで行います。
- **英字のまま入力される** — `--setup` の日本語入力を実行し、起動後にCtrl+Kで切り替えます。詳しい確認方法は [実機の初期設定とMozcの確認](IMPLEMENTATION.md#実機の初期設定とmozcの確認) にあります。
