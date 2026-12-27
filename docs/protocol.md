# USB・Tailnet通信

USB Serial/JTAG（USB-C）を115200bpsで開き、UTF-8 JSONをLFで区切ります。
本体ログと混ぜないためアプリのコンソールは無効。ブートログや不正JSONは次のLFまで破棄します。
1フレーム最大49,152バイト。ブリッジは指定USBポートを排他で開きます。

端末→PC:

```json
{"type":"submit","id":"boot-counter","text":"hello"}
{"type":"new","id":"boot-counter"}
{"type":"ime","id":"boot-ime-counter","text":"nihongo"}
{"type":"usage","id":"boot-counter","chart":true}
{"type":"desk","id":"boot-counter"}
```

PC→端末:

```json
{"type":"ready","clock":"11:56","date":"2026/12/26"}
{"type":"working","id":"boot-counter"}
{"type":"reply","id":"boot-counter","text":"こんにちは"}
{"type":"error","id":"boot-counter","text":"接続エラー"}
{"type":"reset","id":"boot-counter"}
{"type":"usage","id":"boot-counter","text":"利用量","bars":[]}
{"type":"ime","id":"boot-ime-counter","kana":"にほんご","reading":"にほんご","candidates":["日本語","にほんご"],"dictionary":true}
```

PC→端末の`{"type":"ping"}`に対して、端末→PCへ次の状態を返します。

```json
{"type":"status","connected":true,"busy":false,"keyboard_connected":true,"keyboard_events":12,"width":1280,"height":720,"uptime_ms":12000}
```

`ime`は最大96文字のASCIIローマ字をPC内で変換する要求です。`kana`は未確定表示（末尾の`n`などを残す）、
`reading`は確定時のひらがな、`candidates`は単語候補です。`dictionary`は辞書の有無を示します。
チャット送信と別のIDで処理し、最新の入力IDに一致した応答だけを表示します。
変換要求はチャットの重複ID履歴・排他処理には含めません。

`ready`は2秒ごとのブリッジ生存通知で、xangiの正常性は送信時に確認します。
`clock` と `date` は日本時間です。両方がそろう場合のみ、ホーム接続時と更新操作で `desk` を送ります。
ブリッジは xangi-dashboard の天気・予定と xangi-tasks の `GET /api/tasks` を読み、Openの `dateSummaries` で `deadlineToday` または `targetToday` が真のタスクからタイトルのみを選び、同じ `id` の `desk` 応答の `text` にまとめます。会話履歴には追加しません。`independent: true` の要求は会話と別に処理します。
`ping`は画面の初期化後に`status`を返す読み取り専用の診断です。文字の見え方・タッチ精度は証明しません。
8秒間通知がなければ切断表示。端末は現在の要求IDと一致した応答だけを適用します。
IDは起動時乱数とカウンタ。PCは直近64件の重複IDを拒否し、同時に1要求だけ処理します。
再起動をまたぐ重複防止やexactly-onceは保証しません。送信の自動再試行は行いません。

`new`は次の送信時に新しいWeb会話を作る指定。過去会話の削除・クローズではありません。

`avatar_open`は選択済みキャラクターのAgentと画像を取得し、`avatar_ready`（閉じ口）と`avatar_mouth`（開き口）でRGB565の96×96画素を16進数で返します。開き口を取得できない場合は閉じ口画像を使います。`avatar_submit`と`avatar_new`は通常会話と独立したAgentセッションを使用します。
音声認識は`audio_begin`・`audio_chunk`・`audio_commit`で16kHz/mono/PCM16を送ります。`audio_ready`受信後に番号順で分割し、認識結果を`audio_transcript`で返します。端末は現在の録音IDに一致し、下書きがなく有効な認識結果だけを、新しい要求IDで一度だけ`avatar_submit`に送ります。読み上げは`avatar_speak`から`audio_play_begin`・`audio_play_chunk`・`audio_play_end`を受け、各部分を確認応答してから次を送ります。録音と個々の再生区間は最大10秒です。音声を自動再送しません。
USBでは、4096バイトのPCMを16進文字列にしたJSONが送信リングの容量を超えるため、改行まで送信ロックを保ち、1024バイト以下に分割して書き込みます。
`POST /api/sessions`で専用の`sessionId`を取得し、`POST /api/chat`に`appSessionId`と`message`を渡します。
SSEの`done.response`を表示します。進捗の逐次テキスト転送はこの版では行いません。
SSE切断・エラーを成功扱いにせず、入力を残します。Web画面で実行状況を確認してください。

本文は入力2,048バイトまで。返事は12,000バイトでUTF-8境界を保って省略し、続きをWebで読む案内を追加します。
xangiの認証トークンはPCの環境変数だけに置き、端末へ送りません。Wi-Fiの認証情報とTailscale認証キーは、別途USB経由の初期設定で端末へ送ります。

## 顔向き追従の診断

`ping`の`status`に以下を追加します。撮影の開始は画面の追従ボタンで行います。

- `face_state`: 0=停止、1=準備中、2=顔を探索中、3=検出、4=停止処理中、5=エラー
- `face_stage`: 1=電源・センサー、2=デバイス、3=形式照会、4=RGB565設定、5=タイムアウト設定、6=バッファ要求、7=マップ、8=縮小用メモリ、9=推論器、10=ストリーム開始、11=取得・処理
- `face_frames` / `face_detections`: 今回の追従開始以降の処理フレーム数 / 検出回数
- `face_candidates` は顔候補のあったフレーム数、`face_rotation` は直近の推論で使った時計回りの回転角（度）。
- `face_box_only` は直近の検出が顔枠だけの位置追従だった場合にtrue。
- `face_x` / `face_y`: 平滑化・基準調整後の相対値（-1〜1）
- `face_roll`: 平滑化・基準調整後の傾き（-25〜25度）

画像・特徴点・顔の識別情報は含めません。停止後は動きの値を0へ戻します。

USB専用の`{"type":"face_status"}`は、Tailscale接続中も読み取り専用で応答します。
`state` / `frames` / `detections` / `x` / `y` / `roll`は上記と同じ意味です。
撮影開始・停止の指示にはなりません。

## ペットと利用量


`avatar_open` に `pet: true` を付けると、ブリッジはAgentの `/api/agents/:id/pet` と同じAgentの画像URLを確認します。1536×1872のWebPから待機・録音・思考・発話（行0・6・8・3）の空でないコマを抽出します。`avatar_ready.counts` は各状態1〜8枚の配列です。省略時は従来のPNG経路です。

`pull: true` かつペットがある場合は `avatar_mouth` を省略し、`avatar_ready` の直後に端末が同じIDの `pet_next` で0始まりの通し番号 `index` を送り、`pet_frame` の同じ番号の `pixels` （96×96 RGB565、リトルエンディアンの16進文字列）を受け取ってから次を要求します。先頭は `avatar_ready` の画像を使い、index 1から要求します。`reuse: true` の要求に対しては既に受信した同一画像の番号を `copy` として返せます。受信済みの範囲で順次再生し、対象の動作が未受信なら待機アニメを表示します。5秒間応答がなければ同じコマを最大2回再要求します。USBブリッジの `--startup-agent-id` で初回のアバター取得時のみ相手を復元できます。診断応答の `pet_loading` と `pet_ready` は読込中・接続済みの表示状態、`pet_frames` は受信枚数、`pet_state` は待機から発話までの0〜3です。

`usage` 要求の `avatar` は会話の選択です。ブリッジが管理中のセッションIDに完全一致する集計と `/api/usage` の利用枠だけを同じIDの `usage.text` に返します。会話の要求IDは使用しません。

`usage` の `chart: true` では応答に利用枠の `bars` と取得できた場合のみ入出力の `tokens` を追加します。USBブリッジの `--check-startup` で起動後60秒だけ接続状態・ホーム受信・ペット受信枚数とコマ位置を記録できます。
各枠の `key` は表示設定用の14桁の識別子です。`chart: true` と `activity: true` を指定するとモニターの作業中セッション（実行中を優先して1ページ12件、title・detail は各240文字、steps は360文字まで）を `activity` に返します。要求の `page` は0始まりで、省略時は先頭です。応答の `page` は実際のページ、`pages` は総ページ数です。

利用枠の `used` は使用率で、期間とリセット時刻がある場合は経過率 `pace` も返します。残量と目安残は端末で計算します。

### セッションの会話閲覧

ブリッジは一覧の各行に一時的な `ref` を付けます。`conversation` 要求の `id` と `ref` に対して同じ要求IDの `conversation.text` を返します。自動更新とタップの競合を考慮し、現在と直前の一覧に発行した参照だけを解決します。セッションIDの直接指定は受け付けません。Web API の末尾12レコードからユーザーとアシスタントの本文を新しい順に最大6件、各900文字まで表示します。

### Tab5のエージェント選択

`agents` は設定のエージェント名とIDを最大96件返します。`avatar_open.agentId` で指定されたIDを最新一覧と照合し、選択成功時に `avatar_ready.chosen` を返します。省略時は従来の選択設定を使います。`avatar_submit`、`avatar_new`、`avatar_speak` に含まれるIDが現在の相手と違う場合は拒否します。

### 返答の逐次表示と分割再生

- 新端末は `avatar_submit` と `avatar_speak` に `stream: true` を指定します。省略時は従来の一括応答です。
- `reply_part.text` は途中の本文全体です。更新ごとに置き換えます。読み上げが有効なら `speech_start` に続き同じ要求IDで区間ごとの再生通信を繰り返します。次の区間を先に受け取り、再生開始時に `audio_play_end` のACKを返します。
- `audio_cancel` は指定IDの読み上げだけを停止します。最終 `reply` の `stream: true` は再読み上げ不要を表します。合成失敗時も本文を返して `speechError` を付けます。手動再生は `audio_speak_done` で終了します。
- ログの `first_text` と `first_play` は要求開始から初回本文、初回再生開始ACKまでの経過時間です。`segment_ready` は前の区間の再生終了待ちを含みます。並列処理のため各時間は合算できません。

### 録音の前処理

ブリッジは16ビットPCMのピークが320以上のとき、最大6倍の整数ゲインで小さい入力を補正します。10秒の上限内で前後に各最大256msの無音を追加し、元の発話は切りません。認識は1回だけ行います。音声や本文を記録せず、ログの `stt.outcome` で成功（ok）、空の結果（empty）、例外（error）を区別します。
