# ESP32-S3-Touch-LCD-3.5-C 統合ファームウェア

Waveshare ESP32-S3-Touch-LCD-3.5-C（SKU 30934、ケース＋OV5640カメラ付き）向けの
統合ファームウェア。Muse Gadget SDKを土台に、メディアハブ等の機能を追加したもの。

- ボード: ESP32-S3R8 / Flash 16MB / PSRAM 8MB、3.5インチ 320×480 IPS
  （ST7796 SPI）、タッチ FT6336（I2C）、IMU QMI8658、RTC PCF85063、
  電源 AXP2101、音声 ES8311、TFスロット
- 公式ドキュメント: https://docs.waveshare.com/ESP32-S3-Touch-LCD-3.5
- 現在のバージョン: v1.3.9（`esp32/version.txt`）

## 主な機能

- 音声チャット（Muse Gadget）、BLE/Wi-Fi転送、フォトフレーム＋時計
- メディアハブ: 音楽再生（MP3）、動画再生（MJPEG＋WAV）、砂時計タイマー、
  ニュース表示／VOICEVOX読み上げ、読書リーダー、翻訳
- 内蔵カメラ撮影→SD保存→AIボタン（画像／画像＋テキスト送信）
- 加速度センサーによる4方向画面回転（横・縦・逆さ）
- ステータス四隅表示（日時・バッテリー残量）
- 省電力: 自動スリープ→ライトスリープ→Deep Sleep（電池駆動時）
- 定期ニュースつぶやき（毎時0分、7〜22時JST）
- Wi-Fi複数AP（最大8件をNVS保持、近くの保存済みAPへ自動接続）
- デュアルファーム: ota_0=Gadget / ota_1=Xiaozhi（切替対応）

## 構成

- `esp32/` — ファームウェア本体（Muse Gadget SDKフォークの差分スナップショット）
- `waveshare-3.5-unified/` — 設計書（DESIGN.md）、パーティション表、
  sdkconfigオーバーレイ、設定ツール（HTML / Python）

## ビルド

ESP-IDF v6.0.3 が必要。

```sh
. ~/esp/esp-idf-v6/export.sh
idf.py -B build-unified-waveshare-s3-lcd-35 build
```

SDKCONFIG_DEFAULTS は `sdkconfig.defaults;devices/sdkconfig.muse;`
`devices/sdkconfig.muse-waveshare-s3-lcd-35;waveshare-3.5-unified/sdkconfig.unified-overlay`。

## 書き込み（本体のみ差し替え）

```sh
esptool --port /dev/cu.usbmodemXXXX --baud 921600 write-flash 0x20000 muse-gadget.bin
```

## 設定

`waveshare-3.5-unified/tools/gadget-settings.html`（Web Serial）または
`gadget_settings.py` で、SDKトークン・Wi-Fi AP（複数）・VOICEVOXを設定できる。
接続直後はデバイスが再起動するため、応答を確認してから送信すること。
