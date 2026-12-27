# 設計

[README](../README.md) / [使い方](usage.md) / [通信プロトコル](protocol.md)

## 構成

```mermaid
flowchart LR
    Keyboard[タッチ・専用キーボード] --> Tab5[Tab5 / ESP-IDF + FreeRTOS + LVGL]
    Tab5 <-->|USBまたはTailnet JSON| Bridge[PC / Pythonブリッジ]
    Bridge <-->|HTTP + SSE| Xangi[xangi Web Chat API]
    Bridge --> Dictionary[PC内の日本語辞書]
```

Tab5は入力・表示・入力状態を管理し、PCはUSBまたはTailnet通信、xangiへの送信、日本語変換を担当します。
推論・ツール実行・会話保存はxangi側で行います。

- `firmware/main/`: 画面、USB・Tailnetトランスポート、音声、専用I2Cキーボード
- `host/bridge.py`: PCブリッジとHTTP/SSEクライアント
- `host/ime.py`: ローマ字→かな変換とSQLite辞書検索
- `tools/`: フォント・辞書生成とPC画面プレビュー
- `tests/`: PC側の単体・HTTP・疑似シリアル統合テスト
- `data/`: 生成した辞書・許諾文・取得情報（Git管理対象外）

## 通信と会話

USBとTailnetは改行区切りJSONです。ブリッジが専用の会話を作り、以降はその会話だけを継続します。
新規会話操作は次の送信先を切り替え、既存会話を削除しません。
同時送信は1件、重複IDは拒否し、切断や失敗時の自動再送は行いません。
ブリッジの生存通知が8秒途切れると入力を無効にします。要求IDが一致しない応答は画面へ反映しません。
xangiの認証トークンはPCの環境変数に保持し、端末へ送りません。遠隔のxangi APIへの接続はHTTPSのみです。

## 日本語入力

入力中のローマ字をブリッジへ送り、かな表示と単語候補を受け取ります。
入力更新ごとにIDを変え、古い応答を無視します。応答前のSpaceは候補表示の要求として保持します。
Enterは未確定文字があれば確定だけを行い、未確定文字がないときに送信します。
変換確定前にチャットAPIは呼びません。入力中の文字を外部変換サービスへ送りません。

Mozc公開辞書の読み・単語・コストをSQLiteへ取り込み、読みの完全一致で候補を検索します。
ローマ字変換は独自のテーブル処理です。Mozcエンジンの文節解析・学習・予測は含みません。
辞書がない場合はひらがな・カタカナ候補を返します。固定コミットからの生成時に許諾文とSHA256を保存します。

## 画面

![画面プレビュー](images/chat-preview.png)

実ファームと共通のLVGLコードで描画したプレビューです。実機写真ではありません。

![日本語入力と変換候補](images/input-preview.png)


机上のTab5から短いメッセージを送り、xangiの返事を読むための画面。
1280×720横向き。上から製品名と新規会話、接続・処理状態、スクロールできる返事、入力と送信、タッチキーボード。

背景#f6f5f4、本文#242424、操作色#245c51。本文24px。ボタン高さ56px。
淡い背景と本文のコントラストを重視し、返事の閲覧領域を確保する。
装飾用ヒーローや重複するカードは作らない。

接続待ち→入力→送信中→処理中→完了→次の入力。処理中と切断時は送信・新規会話を無効化。
失敗時は入力を保持し、切断から復帰しても自動で再送しない。
長文は返事領域内でスクロール。状態は色だけに頼らず文章で示す。
直近の送信文を「あなた」、返事を「xangi」と区別し、返事が来ても送信文を残す。新しい会話で両方をクリアする。
画面描画の検証と、実機のLCD・タッチ・回転・USB接続の検証を区別する。

専用キーボード接続時は画面キーボードを隠し、取り外すと再表示します。
上部ボタンで手動切り替え、左下アイコンで閉じる操作ができます。
入力欄は2行分の高さを取り、その下に入力中の文字と横スクロールできる候補ボタンを表示します。
未入力時は候補欄を隠し、常設の説明・変換・確定行は置きません。候補タッチまたはSpaceとEnterで確定できます。
手動選択は次の接続状態変更まで保持します。カーソルは0.5秒ごとに点滅します。

## ハードウェア

ESP32-P4、16MBフラッシュ・32MB PSRAMのTab5を対象とします。
BSP 1.3.1の機種判定前にLCD・タッチのリセットを解除し、GT911のI2Cアドレスを確定します。
専用キーボードは内部BSPバスと別のI2Cバス（SDA=GPIO0、SCL=GPIO1、0x6D）をポーリングします。
画面の変更はBSPの表示ロックで排他します。

## 検証の範囲

GitHub Actionsはpush・PRでPythonのLintとTestを実行します。実USBやxangi認証は不要です。
疑似シリアルと模擬HTTP/SSEサーバーでCLIから応答までを検査し、IMEはテスト用辞書で検証します。
実機向けビルドとLVGL描画テストは[使い方](usage.md#検証)の手順で実行します。
ファーム書き込みやタッチ精度、キー操作、画面の目視は実機で別途確認します。

## 参照・依存

- [専用キーボード仕様](https://docs.m5stack.com/en/tab5/Tab5_Keyboard)と[M5Stack公式レジスタ定義](https://github.com/m5stack/M5Unit-KEYBOARD/blob/main/src/unit/unit_Tab5Keyboard.hpp)を参照し、ESP-IDF用のI2Cポーリングを実装。
- [Mozc公開辞書](https://github.com/google/mozc/tree/master/src/data/dictionary_oss)（辞書付属のIPAdic/NAIST・ICOT、沖縄辞書の許諾文を保持）
- [Tab5仕様](https://docs.m5stack.com/en/core/Tab5)
- [Tab5 BSP](https://github.com/espressif/esp-bsp/tree/master/bsp/m5stack_tab5)（Apache-2.0）
- [メーカーのパネル初期化](https://github.com/m5stack/M5GFX/blob/master/src/M5GFX.cpp)を参照。BSP 1.3.1の機種判定前にLCD・タッチのリセットを解除し、GT911のアドレス選択を確定します。
- ESP-IDF（Apache-2.0）、LVGL（MIT）、pyserial（BSD-3-Clause）
- M5StackのTab5デモと同じESP-Hosted 1.4.0とESP Wi-Fi Remote 0.8.5（Apache-2.0）、StopWatchと同じMicroLink固定版（MIT、同梱コードはBSD等）を使用。RFC由来のBLAKE2sはApache-2.0の公式実装へ置換。
- Noto Sans JP（SIL OFL 1.1）。許諾文は[`firmware/main/FONT_LICENSE.txt`](../firmware/main/FONT_LICENSE.txt)。

`tools/package_firmware.py`がビルド構成を読み、依存コンポーネント・SDK・ランタイム・フォントの許諾文と著作権表示を収集します。配布ZIPのハッシュ・必須ファイルを検証し、未コミット変更があれば生成を止めます。手順は[配布物の作成](usage.md#配布物を作成する)を参照してください。

## 顔向きによるアバター追従

`tab5_face.cpp`がBSP 1.3.1 / esp_video 2.0.1経由でSC202CSのRGB565映像を取得します。
推論前に縦横を各4分の1へ縮小します。横向きのセンサー画像から開始し、未検出時は1フレームごとに時計回りに0、90、180、270度の順で試します。検出後は同じ向きを維持し、連続4回見失うと探索を再開します。
取得・推論は別タスク、LVGLの操作は既存の表示タスク内の80msタイマーで行います。
取得のタイムアウトは0.5秒、連続4回取得できなければ停止してエラーを表示します。

縮小したRGB565をRGB888に展開して推論します。ホームの160×90プレビューは追従中だけ端末内で更新し、非表示時に消去します。画像を保存・送信しません。

`human_face_detect` 0.5.2のMSR/MNPモデルとESP-DLを使い、最大の顔の5特徴点から
左右・上下の向きの代理値と傾きを計算します。特徴点順序はESP-DLの顔認識用の正規化テンプレートに従います。
特徴点から姿勢を推定できない場合、同じコンポーネントのESPDet Pico 224で顔枠の中心を使って位置のみ追従します。
正面の相対調整、平滑化、左右・上下のデッドゾーン、移動量・傾きの制限を設けます。
画像の移動はレイアウトと独立させ、口パクの画像切り替えでも変換を維持します。

依存は`firmware/dependencies.lock`で固定します。
[ESP-DL / Human Face Detect](https://github.com/espressif/esp-dl/tree/master/models/human_face_detect)はMIT、
推移依存のesp_new_jpegはEspressif製品向けの利用条件を含みます。対象はEspressif製SoC搭載のTab5です。
配布時は既存の`tools/package_firmware.py`でコンポーネント内の許諾文と著作権表示を収集します。

`dl_fft` 0.8.0の配布アーカイブには許諾文ファイルがないため、宣言された上流commit
`1ab1e264d4270bfad6a45760ea19273dca0cedfc`のMIT許諾文と、アセンブリ内で指定される
Apache-2.0許諾文を`firmware/vendor/dl_fft/`から配布物へ収集します。
元の著作権表示はSOURCE-NOTICESにも保持します。
