# TXEdit のビルドと検証

インストールと普段の操作は [利用ガイド](USAGE.md)、確認済みの項目と次の作業は [進捗と引き継ぎ](PROGRESS.md) を参照。

## Ubuntuの端末内で試す

```sh
make FONT=diagnostic BUILD=build-ubuntu all test
./build-ubuntu/txedit --terminal /tmp/txedit-terminal.txt
```

端末モードはncurseswで日本語を含むUTF-8を表示する。UTF-8ロケールと日本語を表示できる端末を使う。日本語入力は端末側のIMEで確定する。Ctrl+Sで保存、F4で名前を付けて保存、F2で文書管理、F5で検索、F6で置換、Ctrl+QまたはF12で終了。確認はEnterで実行、Escで取り消す。開発用の `ncursesw` が不足している環境では `libncurses-dev` を追加する。

## Ubuntu / WSLgで試す

開発用パッケージを追加せず編集・保存・文書管理を試す場合は、ASCII表示の診断ビルドを使う。

```sh
make FONT=diagnostic BUILD=build-ubuntu all test
XDG_STATE_HOME="$(mktemp -d)" ./build-ubuntu/txedit --desktop /tmp/txedit-ubuntu-test.txt
```

日本語の表示も試す場合は、Ubuntu側に不足するFreeType開発パッケージと日本語フォントを用意する。

```sh
sudo apt-get install --no-install-recommends libfreetype-dev fonts-noto-cjk
make AI=0 BUILD=build-ubuntu-full all test
XDG_STATE_HOME="$(mktemp -d)" ./build-ubuntu-full/txedit --desktop /tmp/txedit-ubuntu-test.txt
```

デスクトップモードはSDLのソフトウェア描画とOSのテキスト入力を使う。F3またはCtrl+Sで保存、F2で文書管理、F12で終了する。確認ダイアログはEnterで実行、Escで取り消す。セッションをまたぐ復旧を試す場合は、両方の起動で同じ `XDG_STATE_HOME` を使う。

## ビルド

Debian 12 i386 の開発環境で次を実行する。WSL で Docker が使える場合は `./tools/build-i386.sh` が同じビルドとコアテストを行う。成果物は `build-i386/txedit`。

```sh
sudo apt-get install --no-install-recommends g++ make pkg-config libsdl2-dev libglib2.0-dev libxkbcommon-dev libdrm-dev libncurses-dev libpcre2-dev libfreetype-dev libcurl4-openssl-dev libjson-c-dev
make ARCH=i686 BUILD=build-i386 all test
```

AI をビルド時に外す場合は、別の出力先で `make AI=0 BUILD=build-offline ARCH=i686` を実行する。

実機では `ldd ./txedit` と `dpkg-query -W` で不足を確認し、必要なパッケージだけを追加する。次は候補のシミュレーション。

```sh
apt-get -s install --no-install-recommends libsdl2-2.0-0 libglib2.0-0 libxkbcommon0 libdrm2 libncursesw6 libpcre2-8-0 libfreetype6 libcurl4 libjson-c5 fonts-noto-cjk fcitx5 fcitx5-mozc dbus
```

## Debianパッケージをリリースする

配布するコミットに `vMAJOR.MINOR.PATCH` 形式のタグを付けてGitHubへプッシュする。GitHub Actionsの **Build Debian release** がDebian 12 i386でAI有効版をビルドし、コアテストの成功後に `txedit_<バージョン>_i386.deb` を同じタグのReleaseに添付する。

タグを付ける前に確認するには、Actionsの **Run workflow** を使う。パッケージは実行結果のArtifactsに出力される。ローカルで同じ工程を実行する場合は、次の順に実行する。

```sh
./tools/build-i386.sh AI=1 BUILD=build-i386-ai -j2
./tools/package-deb.sh 0.0.0
```

## 実機 PoC

一般ユーザーで物理 VT にログインする。日本語入力は初回に `./txedit --setup` で設定する。TXEditは必要に応じてセッションD-Busを用意し、同じバスでFcitx 5を起動する。

```sh
./txedit --probe --cpu --jis 2> txedit-cpu.log
./txedit --probe --gles2 --jis 2> txedit-gles2.log
```

- 1024×600・24pxで日本語が表示できることを確認する。CPU経路はRGB565のソフトウェア合成結果をGLES2で提示する。GLES2経路はグリフテクスチャをGPUで合成する。どちらも実際のscanout形式はログのDRM FourCCで判定する。
- オフラインでCtrl+SpaceなどのFcitx設定済みのキーを使ってMozcに切り替え、ローマ字入力、未確定文字列、候補、文節の変更、確定、取消を試す。F7で16px・24px・40pxを比較する。
- F11で画面と入力を解放する。8秒以内に別の物理VTへ移り、元のVTへ戻って表示と入力を確認する。SysCtrlがあらかじめ別のVTで起動している場合は `--sysctrl-vt 8` のように指定すると、F11でそのVTへ切り替える。戻る操作は元のVTへの手動切り替えで行う。
- 編集モードで未保存の文書を作り、サスペンドと復帰を試す。復帰後の表示・入力、強制終了後の復旧を別々に確認する。
- `/proc/<PID>/status` のVmRSSと、一定時間の `/proc/<PID>/stat` のCPU時間差をTXEdit・Fcitx・Mozcごとに記録する。ログの初回提示時刻とキーイベントから提示の戻りまでの時間は比較用。物理キー送信から液晶表示までの合否には外部計測も必要。

### SDLで暗転する場合のRGB565直接表示試験

CPU経路の出力が `XR24` のまま暗転した場合やGLES2がクラッシュした場合は、SDLとGLES2を使わないプローブで `RG16`（RGB565）の表示を確認する。

Ubuntu側でビルドして転送する。以下の `user@debian-host` は実機のSSH接続先に置き換える。

```sh
./tools/build-i386.sh --probe-only
scp build-i386/txedit-rgb565-probe user@debian-host:/tmp/txedit-rgb565-probe
```

実機の現在アクティブな物理コンソールで `/tmp/txedit-rgb565-probe` を実行する。白・赤・緑・青・黒の帯を5秒間表示し、元の表示に戻す。色帯が表示されたかと、終了時のメッセージを記録する。複数の出力が同じCRTCを共有している場合は試験を中止する。

### TXEditのRGB565直接表示モード

色帯の表示と復帰に成功した機体では、同じscanout実装を使用するエディターを試せる。

```sh
./tools/build-i386.sh AI=0
scp build-i386/txedit user@debian-host:/tmp/txedit
```

実機の物理コンソールで次を実行する。日本語のサンプルが表示され、F12で元の画面に戻れることを確認する。文字を入力した後の終了確認はEnterで実行する。

```sh
/tmp/txedit --probe --drm-rgb565
```

編集モードでは `/tmp/txedit --drm-rgb565 /tmp/txedit-test.txt` で開き、Ctrl+Sで保存する。この経路では物理コンソールのキー入力を使う。F11で一旦画面を解放できる。

### 実機の初期設定とMozcの確認

実機では推奨パッケージを省いて、Mozcを含めた依存をまとめて確認する。TXEditはセッションD-BusでFcitx 5に接続するため、GTK／Qt向けフロントエンドは不要。

```sh
apt-get -s install --no-install-recommends dbus fcitx5 fcitx5-mozc
sudo apt-get install --no-install-recommends dbus fcitx5 fcitx5-mozc
```

実機の端末で `--setup` を実行する。AI有効版では日本語入力とAIチャットを一度に設定できる。日本語入力の設定は必要に応じてFcitxに `TXEdit-Mozc` グループを用意して選択する。AIを使う場合は接続先、モデル名、APIキーを渡す環境変数名を設定する。

```sh
~/.local/bin/txedit --setup
~/.local/bin/txedit --drm-rgb565 ~/txedit-ime-test.txt
```

RGB565版を起動するには、LOOX本体の画面とキーボードでログインした物理コンソールを使う。TXEditは既存のユーザーD-Busを使い、なければ専用のセッションを作る。そのセッションでFcitxが動いていなければ `fcitx5 -d` を実行する。D-BusはTXEditがFcitxにキーを送り、変換候補や確定文字を受け取る通信路。

転送したバイナリを直接試す場合は次を実行する。

```sh
/tmp/txedit --drm-rgb565 /tmp/txedit-ime-test.txt
```

- 画面右上の入力方式を確認する。通常は `A`、Mozc選択中は `あ`。半角／全角キー、Ctrl+Space、Ctrl+Kのいずれかで切り替え、`nihongo` を打つ。未確定文字とSpaceでの変換候補を確認する。
- RGB565モードの既定はJIS配列。US配列の物理キーボードで左上のバッククォートを使う場合は `--us` で起動する。物理キーコードを取得できない環境では端末入力に切り替わり、Ctrl+SpaceまたはCtrl+Kで切り替えられる。
- F11で画面を解放して戻ったあと、`VT display reacquired` が約4秒で消えることを確認する。保存前などの確認は操作するまで表示する。
- AI有効ビルドでは、F8でAIペインを開き、編集ペイン右端と下端付近で変換する。未確定文字の入力位置と選択中の候補が見えることを確認する。
- Enterで確定し、Ctrl+Zで確定した文字列を一度に取り消せることを確認する。Ctrl+Yで戻してCtrl+Sで保存する。
- 別の文字を入力し、Escで未確定入力を取り消す。F12で終了して、保存したファイルに確定済みの文字列があることを確認する。
- 接続なしで英数字入力を試す場合は `--no-ime` を指定する。物理コンソールからキー押下を読み取り、機能キーや端末が認識する制御キーをFcitxへ渡す。

#### 接続済みでも切り替わらない場合

TXEditを終了して、Fcitxと同じD-Busセッションのシェルで現在の入力メソッドグループを確認する。

```sh
fcitx_call() {
    busctl --address="$DBUS_SESSION_BUS_ADDRESS" call \
        org.fcitx.Fcitx5 /controller org.fcitx.Fcitx.Controller1 "$@"
}

fcitx_call InputMethodGroupInfo s "$(fcitx5-remote -q)"
```

一覧に `mozc` がなければ、既存グループを残したまま専用グループを追加できる。以下は `TXEdit-Mozc` が未使用の場合の例。

```sh
fcitx_call AddInputMethodGroup s TXEdit-Mozc &&
fcitx_call SetInputMethodGroupInfo 'ssa(ss)' TXEdit-Mozc us 2 keyboard-us '' mozc '' &&
fcitx5-remote -g TXEdit-Mozc
```

TXEditを起動し、Ctrl+Kを押す。ステータスが `Fcitx: mozc` になれば変換を試す。もう一度押すとキーボード入力に戻る。Ctrl+KはD-Busの切り替え操作を呼び、コンソールのCtrl+Spaceの設定を使わない。`Fcitx: mozc` と出ても入力が変換されない場合は、TXEditの標準エラーに `ProcessKeyEventBatch` のエラーが出ていないか確認する。

## 編集モード

`./txedit --jis 文書.txt` で起動する。F2は文書管理、F3は保存、Ctrl+Shift+Sは名前を付けて保存、F5／F6は検索／一件置換、F7は文字サイズ。初期実装はUTF-8の `.txt` と `.md`、上限16 MiB、単一文書、LF保存に対応する。クリップボードはアプリ内で共有する。

原本は明示保存で更新する。未保存の変更がある場合は `${XDG_STATE_HOME:-$HOME/.local/state}/txedit/` に復旧データを保存し、次回起動時に復元する。フォントサイズ、最後に開いたディレクトリ、並べ替え、最近開いた文書も同じディレクトリに記録する。

### AI チャット

`txedit --setup` のAIチャット設定は `${XDG_CONFIG_HOME:-$HOME/.config}/txedit/config.ini` に保存される。手動で設定する場合は次の形式を使う。APIキー本体は指定した環境変数に入れる。既定の `TXEDIT_API_KEY` を使う場合は、Bashで起動前に `read -rs TXEDIT_API_KEY; export TXEDIT_API_KEY; printf '\n'` と実行するとキーを画面に表示せずに入力できる。

```ini
[ai]
enabled=true
base_url=https://your-provider.example/v1
model=your-model
api_key_env=TXEDIT_API_KEY
system_prompt=文章作成を支援してください。
timeout=120
```

F8でチャット一覧を開く。Enterで再開、F9で新規作成、F2で名前を変更する。名前、モデル、会話内容はチャットごとのJSONとして `~/.TXEdit` に保存する。ペインを開いた状態ではF8またはF10で一覧に戻る。以前の状態ディレクトリの `chat.json` と `chat-*.json` は取り込み元に残る。

Ctrl+Enter（端末モードではF7）で入力する。Ctrl+Tで本文の選択範囲をプレビューする。添付付きの送信には確認が出る。送信時は保存済みのモデルと同じ会話の履歴をAPIへ渡す。Escで生成を中断する。F4で回答の挿入を確認し、本文にフォーカスした状態でCtrl+Shift+Cを押すと最新の回答全体をコピーする。

TabでAIペインに移動し、PgUp／PgDnでページを送る。Shiftと矢印キーで範囲を選ぶ。端末が修飾キーを区別できない場合はSpaceで選択を開始し、矢印キーで範囲を広げる。Ctrl+Cで範囲をアプリ内クリップボードにコピーし、Tabで本文に戻ってCtrl+Vで貼り付ける。

## 検証結果

確認済みの環境と残項目は [進捗と引き継ぎ](PROGRESS.md) を参照。Ubuntuの `--smoke` はSDLのダミー画面を使用し、実機のDRM表示とは別に確認する。

Fcitxの通信仕様は [Fcitx 5.0.21 の D-Bus フロントエンド](https://github.com/fcitx/fcitx5/blob/5.0.21/src/frontend/dbusfrontend/dbusfrontend.cpp) および [capability flags](https://github.com/fcitx/fcitx5/blob/5.0.21/src/lib/fcitx-utils/capabilityflags.h) に合わせた。
