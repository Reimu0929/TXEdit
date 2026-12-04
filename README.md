# TXEdit

TXEditは、旧世代のPCで日本語の文章を書くための軽量テキストエディターです。Debian 12 i386の FMV-BIBLO LOOX P70R を基準とし、実機ではX11やWaylandを介さず、物理コンソールからRGB565で表示します。

UTF-8の `.txt`／`.md` の編集、検索・置換、文書管理、自動復旧に対応します。日本語入力には Fcitx 5 と Mozc を使います。AIチャットはオプションで、OpenAI互換APIに接続できます。

## はじめに

Debian 12 i386向けの配布パッケージは、バージョンタグをプッシュすると [GitHub Releases](https://github.com/Reimu0929/TXEdit/releases) に公開されます。インストール手順は [利用ガイド](USAGE.md#debパッケージでインストール) を参照してください。

Dockerのある開発機で、Debian 12 i386向けのAI有効版をビルドできます。

```sh
./tools/build-i386.sh AI=1 BUILD=build-i386-ai
```

実機にインストールしたら、物理コンソールで初期設定を行い、起動します。ファイル名を省略すると空の文書を開きます。復旧データがある場合は前回の文書を復元します。

```sh
~/.local/bin/txedit --setup
~/.local/bin/txedit --drm-rgb565
```

インストール、共有ライブラリ、日本語入力、AIの設定は [利用ガイド](USAGE.md) を参照してください。

## ドキュメント

- [利用ガイド](USAGE.md) — インストール、操作、トラブルの切り分け
- [ビルドと検証](IMPLEMENTATION.md) — Ubuntu・Debianでのビルドと実機試験
- [暫定仕様書 v0.3.0](SPECIFICATION.md) — 開発目的、設計、要求仕様
- [実装計画](PLAN.md)・[進捗と引き継ぎ](PROGRESS.md) — 開発順序、確認済みの項目、残りの検証
- [GitHub Wiki](https://github.com/Reimu0929/TXEdit/wiki) — 初回起動、日本語入力、AIチャット

## ライセンス

[MIT](LICENSE)
