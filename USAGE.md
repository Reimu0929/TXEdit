# TXEdit 利用ガイド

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

## よく使うキー

| キー | 操作 |
| --- | --- |
| 半角／全角、Ctrl+K | 日本語入力の切り替え。右上に `A`／`あ` を表示 |
| F2 | 文書管理 |
| Ctrl+S、F3 | 保存。新規文書ではファイル名を入力 |
| F5、F6 | 検索、置換 |
| F7 | 文字サイズ変更 |
| F8 | AIチャット |
| F11 | 画面と入力を解放してVTの切り替えを待つ |
| F12 | 終了 |

RGB565モードのキーボード配列はJISが既定です。US配列では `--us` を指定します。物理キーコードを取得できない環境では Ctrl+K または Ctrl+Space で入力方式を切り替えます。

## AIチャット

`--setup` でOpenAI互換APIのベースURL、モデル名、APIキー用の環境変数名を設定します。設定は `${XDG_CONFIG_HOME:-$HOME/.config}/txedit/config.ini` に保存されます。Bashで既定の環境変数 `TXEDIT_API_KEY` を使う場合は、TXEditを起動する前に以下を実行します。

```bash
read -rsp 'APIキー: ' TXEDIT_API_KEY
echo
export TXEDIT_API_KEY
```

F8でチャットペインを開き、Ctrl+Enterでメッセージを入力します。Ctrl+Tで本文の選択範囲をプレビューでき、添付した送信には確認が出ます。F4で回答を文書に挿入し、Escで生成を中断します。F9は新規会話、F10は保存済み会話の読み込みです。APIに送られる内容には、入力したメッセージ、同じ会話の履歴、確認した添付が含まれます。

## トラブルの切り分け

- **`error while loading shared libraries`** — `ldd` で不足を確認し、対応する実行時パッケージを追加します。
- **`Run from the active physical console`** — LOOX本体のアクティブなLinuxコンソールから `--drm-rgb565` で起動します。SSH先の端末から試す場合は `--terminal` が使えます。端末モードの日本語入力は端末側のIMEで行います。
- **英字のまま入力される** — `--setup` の日本語入力を実行し、起動後にCtrl+Kで切り替えます。詳しい確認方法は [実機の初期設定とMozcの確認](IMPLEMENTATION.md#実機の初期設定とmozcの確認) にあります。
