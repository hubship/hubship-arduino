# HubShip (Arduino)

[English](README.md)

端末の側の約束を、Arduino のライブラリにしたものです。ESP32 向けに書いてあります。

- ほかのライブラリを使いません。TLS を話せる `Client`（ESP32 なら `NetworkClientSecure`）だけが要ります。WebSocket、HTTP、JSON の読み取りは、[src/HubShip.cpp](src/HubShip.cpp) の中に入っています。
- 根の証明書は、ESP32 のコアに入っている束を使います（`net.useBuiltinCACertBundle()`）。貼りつけるものも、期限で入れ替えるものもありません。
- 道は2つです。`wss://…` はつないだまま（言ったことが1秒以内に届く）。`https://…` はときどき送る（眠る端末向け）。
- **値とできごとは、HubShip が「書いた」「聞いた」と答えるまで、手放しません。** 線が切れても、HubShip が置き直されても、入れ物に空きがあるかぎり失いません。眠る端末は、これを眠りで消えないところに置きます（`RTC_DATA_ATTR HubShipKeep<200, 2> kept;`）。
- 数は、7桁まで残します（1つ4バイト）。電力量計の合計のような長い数は、`HubShipKeepLong<200, 2> kept;` にすると、12桁まで残ります（1つ8バイト。同じメモリーに入る数は、半分近くになります）。
- 時計は合わせなくてかまいません。「何秒前に」で送ります。
- 動きはじめたあとは、メモリを取りません（`String` を使いません）。
- 画面に出す絵などのファイルを、HubShip から受け取れます（`device.onFile("image", …)`）。線が切れたら、続きから受け取ります。
- **中継になれます。** インターネットに直接つながらない端末の分を、まとめて話します（`HubShipSide c1; device.behind("c1", c1);`）。後ろの端末にも、値、できごと、状態、指示があり、`device` と同じ呼び方で使えます。1つの通に入りきらない分は、続けて次の通で送ります。メモリは、後ろの1台につき約 3 KB です。
- **自分のプログラムも、HubShip から受け取れます**（ESP32。[src/HubShipUpdate.h](src/HubShipUpdate.h)）。新しいプログラムは、HubShip と話せて、はじめて本採用になります。動かなければ、前のプログラムに自分で戻ります。

使い方は [src/HubShip.h](src/HubShip.h) のはじめと、見本（[つないだまま](examples/Connected/Connected.ino)、[眠る端末](examples/Sleeping/Sleeping.ino)、[何台も、自分で加わる](examples/Joining/Joining.ino)、[プログラムを受け取る](examples/Updating/Updating.ino)、[中継](examples/Relay/Relay.ino)）にあります。

## 電波

同じ名前の Wi-Fi の親機が何台もあるとき、ESP32 は、強い親機ではなく、先に見つけた親機につなぎます。遠い親機につながると、小さな値は送れても、プログラムのような大きなファイルは途中で止まります（実機で、-41 dBm が再起動のあと -80 dBm になり、受け取りが進まなくなりました）。`WiFi.begin()` の前に `WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);` を書くと、全部を探してから、いちばん強い親機を選びます。その分、つながるまでに時間がかかるので、電池で眠る端末の見本には入れていません。

## 確かめ

`tests/` は pytest で動きます（[pytest-embedded-arduino-cli](https://github.com/tanakamasayuki/pytest-embedded-arduino-cli)）。コアの取り寄せ、書き込み、機材のロックは、pytest がします。相手になる本体は、テストが自分で起動します（[hubship](https://github.com/hubship/hubship) の `test/stage.mjs`。となりに `hubship` として置くか、環境変数 `HUBSHIP` で場所を教えます）。

```sh
cd tests
uv run pytest device                                    # パソコンの上で（host-arduino-core）。機材は要りません
uv run --env-file .env pytest device --profile esp32    # 実機。本体はこのパソコンの上（ローカルのネットワーク越し、TLS なし）
uv run --env-file .env pytest update --profile esp32    # 実機だけ。プログラムの入れ替えと、動かないプログラムからの戻り
TEST_STAGE=account uv run --env-file .env pytest device --profile esp32   # 実機と、自分の Cloudflare のアカウント（TLS）
```

`.env` は [tests/.env.example](tests/.env.example) を写して作ります。`TEST_STAGE=account` は、ログインしているアカウントにワーカーを1つ置き、終わると消します。

## まだないもの

- 中継の後ろの端末に、ファイルを届けること（`onFile` は、線を持つ端末だけ）。JavaScript と Python のライブラリには、あります。
- ESP32 のほかのボードでの確かめ。
- 1つの通が `HUBSHIP_BUFFER`（既定 2048 バイト）を超えたときは、その通を捨てます。中継は、1つの通に入れる台数を減らして、もう一度聞きます。
