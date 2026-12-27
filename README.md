# xangi-tab5

M5Stack Tab5を使った[xangi](https://github.com/karaage0703/xangi)の卓上アシスタントです。

<img src="docs/images/xangi-tab5-cover.png" width="640" alt="xangiの青いXと、画面の中でxangiが手を振るTab5のイラスト">

## 主な機能

- **[卓上ホーム](docs/usage.md#卓上ホーム)**　起動時に開き、接続すると天気・予定・今日のタスクとアバターを自動で読み込みます。
- **音声・文字チャット**　相手を選び、マイクや日本語キーボードで会話できます。話し終わると自動送信し、返事を順次表示して読み上げます。
- **アバター**　選んだエージェントの xangi-pets が会話に合わせて動きます。カメラをオンにすると顔の動きにも追従します。
- **モニター**　スワイプで実行中のセッションやトークン使用量、サービスごとの利用枠を確認できます。
- **接続**　Tab5はESP-IDF＋FreeRTOSで動作し、[USB](docs/usage.md#usbで接続する)または[Tailscale](docs/usage.md#tailscale接続)でPC上のブリッジを介してxangiにつながります。

## ドキュメント

- [使い方・ビルド・テスト](docs/usage.md)
- [設計](docs/design.md)
- [端末・ブリッジ間プロトコル](docs/protocol.md)

## License

MIT
