# HubShip (Arduino)

[English](README.md)

ESP32 の入ったボードを、自分の [HubShip](https://github.com/HubShip/HubShip) につなぐライブラリです。「これを送る」「届いたら、これをする」だけを書けば、残りはライブラリが受け持ちます。

```cpp
#include <WiFi.h>
#include <HubShip.h>

HubShip hub;

void setup() {
  // … Wi-Fi につなぐ …
  hub.onSettings([](JsonObjectConst s) { /* s["light"] を見て、そのとおりにする */ });
  hub.onCommand("beep", [](JsonObjectConst args) { /* 実行する */ return true; });
  hub.begin("https://<アドレス>/<接続用>");
}

void loop() {
  hub.loop();
  // 送りたいときに hub.send("climate", record);
}
```

見本: [値を送る](examples/Basic/Basic.ino)、[画面とボタンで動かすライト](examples/Control/Control.ino)、[眠るボード](examples/Battery/Battery.ino)。使い方は、ガイドの[ボードをつなぐ](https://github.com/HubShip/HubShip/blob/main/docs/guide/board.ja.md)と[ライブラリ](https://github.com/HubShip/HubShip/blob/main/docs/guide/library.ja.md)にあります。

## 受け持つこと

- 接続して専用の URL を受け取り、電源を切っても、深く眠っても残る所にしまう。断られたら接続し直し、断られた分をもう一度送る。
- つながらない間は、レコードを、測った時刻と一緒にメモリーにためる。いっぱいになったら古いものから捨てる（捨てた数は `hub.dropped()`）。
- やり直す間隔を、だんだん延ばす。
- 受け取るコマンドを HubShip に伝える。`hub.controls(…)` で動かせる設定も書けば、画面にスイッチやスライダーが出る。
- 設定を、いつも全体で渡す。コマンドは、2回届いても、そのコマンドでボードが再起動しても、1回だけ実行する。
- 相手の証明書を、ESP32 のコアに入っているルート証明書で確かめる。
- 新しいプログラムを HubShip から受け取る。5分以内に HubShip につながらないか、その前に止まったら、前のプログラムに戻る。

## 知っておくこと

- 通信は、別のタスクが受け持ちます。通信が遅くても、`hub.loop()` はすぐ戻ります。受け取る所は、`hub.loop()` と `hub.sync()` の中から呼ばれます。
- `hub.onLog(f)` で、ライブラリが何をしているかを、言葉で受け取れます。URL は出ません。
- `begin()` の前に `hub.version("1.0.0")` と書くと、デバイスのページに版が出ます。HubShip から届いたプログラムは、そこで付けた版になります。
- 暗号化した接続には、空きメモリーが約 50 KB 要ります。足りなくなる前に、レコードを捨てます。
- プログラムの入れ替えには、プログラムの置き場所が2つある割り方（Partition Scheme）が要ります。たいていの割り方は、そうなっています。
- このライブラリの入ったプログラムは、ArduinoOTA などほかの方法で送り込んだときも、HubShip につながるまでは「試し」です。5分より長く待たせたいときは、スケッチに `extern "C" uint32_t hubShipTrialSeconds() { return 600; }` と書きます。

[ArduinoJson](https://arduinojson.org/) 7 と、ESP32 のコア 3 が要ります。

## テスト

[pytest-embedded-arduino-cli](https://github.com/tanakamasayuki/pytest-embedded-arduino-cli) を使い、実機で動かします。相手は、[通信の決まり](https://github.com/HubShip/HubShip/blob/main/docs/guide/protocol.ja.md)どおりに答え、わざと具合を悪くもできる代わりのもの（[HubShip](https://github.com/HubShip/HubShip) の `test/stand-in.mjs`）です。そのリポジトリを、となりに `hubship` という名前で置くか、環境変数 `HUBSHIP` で場所を教えます。

```sh
cd tests
cp .env.example .env    # 中身を書きます
uv run --env-file .env pytest device --profile esp32 -s
```

`ONLY="refused away"` を付けると、その部分だけを流します。`TEST_CONNECT_URL` に、Cloudflare に置いた HubShip の接続用の URL を入れると、インターネットごしの接続も確かめます。
