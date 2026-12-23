# ESP32-S3-Touch-LCD-3.5-C 統合ファームウェア

Waveshare ESP32-S3-Touch-LCD-3.5-C（SKU 30934、ケース＋OV5640カメラ付き）向けの
統合ファームウェア。Muse Gadget SDKを土台に、メディアハブ等の機能を追加したもの。

- ボード: ESP32-S3R8 / Flash 16MB / PSRAM 8MB、3.5インチ 320×480 IPS
  （ST7796 SPI）、タッチ FT6336（I2C）、IMU QMI8658、RTC PCF85063、
  電源 AXP2101、音声 ES8311、TFスロット
- 公式ドキュメント: https://docs.waveshare.com/ESP32-S3-Touch-LCD-3.5
- 現在のバージョン: v1.3.21（`esp32/version.txt`）

## 主な機能

- 音声チャット（Muse Gadget）、BLE/Wi-Fi転送、フォトフレーム＋時計
- メディアハブ: 音楽再生（MP3）、動画再生（MJPEG＋WAV）、砂時計タイマー、
  ニュース表示／VOICEVOX読み上げ、読書リーダー、翻訳
- 内蔵カメラのライブ映像、静止画JPEG・マイク音声付きAVI動画の撮影、SD保存、撮影写真のAI送信
- 加速度センサーによる4方向画面回転（横・縦・逆さ）
- ステータス四隅表示（日時・バッテリー残量）
- 省電力: 自動スリープ→ライトスリープ→Deep Sleep（電池駆動時）
- 定期ニュースつぶやき（毎時0分、7〜22時JST）
- Wi-Fi複数AP（最大8件をNVS保持、近くの保存済みAPへ自動接続）
- GadgetのOTA更新（ota_0／ota_2）とXiaozhi（ota_1）への切替

## 構成

- `esp32/` — ファームウェア本体（Muse Gadget SDKフォークの差分スナップショット）
- `waveshare-3.5-unified/` — 設計書（DESIGN.md）、パーティション表、
  sdkconfigオーバーレイ、設定ツール（HTML / Python）

## ビルド

ESP-IDF v6.0.3 と Python 3.12以降が必要。このリポジトリはSDK差分のため、
完全なSDKのローカルGitチェックアウトを指定してビルドする。
ベースは `2ndarystorage/muse-gadget-mosaico` の
`5e77fdf9b6ea5b27133ad8864170d6f7ede9ee48` に固定。
作業用ディレクトリはAPFS/ext4上に作成される（exFATのAppleDoubleによる依存部品の破損判定を回避）。

```sh
. ~/esp/esp-idf-v6/export.sh
python3 waveshare-3.5-unified/tools/build_firmware.py \
  --sdk-root /path/to/muse-gadget-mosaico
```

出力は `.local/firmware/muse-gadget.bin` と `partition-table.bin`。
署名用の開発鍵は `.local/signing/dev_signing_key.pem` に生成・保持し、以後のビルドでも再利用する。
既存の開発鍵を使う場合は `--signing-key /path/to/dev_signing_key.pem` を指定できる。
Secure Boot・eFuseの変更は行わない。SDKトークンは既存のNVS設定を使用できる。

SDKCONFIG_DEFAULTS は `sdkconfig.defaults;devices/sdkconfig.muse;`
`devices/sdkconfig.muse-waveshare-s3-lcd-35;sdkconfig.unified-overlay`。
スクリプトが共通パーティション表とオーバーレイを配置する。

## 書き込み（本体のみ差し替え）

```sh
esptool --port /dev/cu.usbmodemXXXX --baud 921600 write-flash 0x20000 .local/firmware/muse-gadget.bin
```

## 設定

`waveshare-3.5-unified/tools/gadget-settings.html`（Web Serial）または
`gadget_settings.py` で、SDKトークン・Wi-Fi AP（複数）・VOICEVOXを設定できる。
接続直後はデバイスが再起動するため、応答を確認してから送信すること。

## v1.3.10 修正内容

- 回転の主軸判定を12倍から1.2倍に修正。水平・斜め・低加速度では直前の向きを維持。
- IMU初期化失敗時にハンドルを破棄して再試行できるよう修正。
- 画面と画像APIの縦横サイズを同期。写真の二重回転を解消し、時計バッファも縦持ちへ対応。
- I2S DMAをUIより先に確保。DMA量を削減し、音声・アバターの静的バッファと入力タスクをPSRAMへ配置。
- TCA9554のP7でスピーカーアンプを明示的に有効化。音声停止時はアンプも停止。
- USB `>settings_status` に内部RAM・DMA空き最大ブロック・加速度・回転角を追加。
- USB `>audio_test` でスピーカー音をマイクで測定する約30秒のループバックテストを実行。

実機検証結果と残る確認事項は [修正・検証記録](waveshare-3.5-unified/REVIEW-1.3.10.md) を参照。

## v1.3.11 横向きの上下判定修正

実機を正しい横向きで保持したときの加速度 `(1, -974, -87) mg` を基準に、
Y軸の符号を修正。以前はこの姿勢を逆さと誤判定し、画面全体を180度回していた。
縦方向の回転とタッチ変換は維持。実測値と反対向きの値を回帰テストへ追加。
`>settings_status` に音量とスピーカーのオン・オフも表示する。

内蔵MP3音声（通常の音声再生経路）の再生と、実際に声が聞こえることをユーザーが確認済み。
ニュースのVOICEVOX読み上げにはWi-Fiと設定先エンジンへの接続、Muse会話にはペアリングが必要。
[追加の検証記録](waveshare-3.5-unified/REVIEW-1.3.11.md)。

## v1.3.12 左上の日時

- 通常画面・写真表示の左上に `12月12日(土) 22:34` の形式で、日本時間の月日・曜日・時刻を表示。
- 横長レイアウトでも表示し、写真の上で更新する。縦向きでは接続状態の行を下へ移して重なりを防止。
- PCF85063の内蔵RTCへUTCを保存し、再起動後の時計を復元。日本時間への変換は表示時に行う。
- `>clock_set=<UTC Unix秒>` でUSB時刻合わせ。`>settings_status` の `clock_jst`・`clock_epoch`・`rtc_epoch` で確認できる。
- SNTPの開始をWi-Fi初期化後へ移し、Wi-Fiで同期できた時刻もRTCへ保存する。

## v1.3.15 カメラ・SD保存・表示調整

- **APPS → カメラ** でライブ映像を表示。「静止画」でJPEG保存、「動画録画」で録画開始、
  「録画停止」でもう一度押してマイク音声付きAVIを保存。「閉じる」でも録画を終了する。
- 保存先はSDカード直下の **`SDcard` フォルダ**（本体側 `/sdcard/SDcard`）。
  `IMG_年月日_時分秒_連番.jpg` / `VID_年月日_時分秒_連番.avi` として保存し、同名ファイルを上書きしない。
  「保存一覧」で写真を開ける。AVIはSDカードをパソコンに接続して再生できる。
- カメラの取付方向を補正。通常の横向きで被写体の上が左へ倒れる画像を90度時計回りへ戻す。
  プレビューと保存JPEG／AVIの実画素へ反映。動画の向き・解像度は録画開始時に固定する。
- APPSとNEWSのボタン幅を48pxに統一。バージョン表示を左へ移し、バッテリー表示の領域を確保。
- カメラDMAをPSRAMへ配置。SDはDMA用のバッファで複数セクタをまとめて転送し、録画時の遅延を抑える。
  音声は既存のマイク読み取りから非同期に複製し、音声チャットとのI2S競合を防ぐ。
- 動画は停止時にAVI索引・ヘッダーを確定してから正式なファイル名へ変更する。
  録画中の電源断やSDエラー時は `.part` / `.idx` を残す。SDカードのフォーマットは行わない。

USB診断: `>camera_open` / `>camera_photo` / `>camera_record` / `>camera_stop` /
`>camera_close` / `>camera_files` / `>camera_status`。

詳細は [v1.3.15の修正・検証記録](waveshare-3.5-unified/REVIEW-1.3.15.md) を参照。

## v1.3.16 USB画像転送とホームのスライドショー

- SDの `SDcard/gallery` に表示用JPEGを保存し、ホームで10秒ごとに順番に表示。
- 横置き・逆さ横置きでは横画像、縦置きでは縦画像のみを選ぶ。向きが変わると一覧を選び直す。
- ギャラリー設定をNVSへ保存し、次回起動後もホームの写真表示を開始する。
  日付・時刻は左上に表示し、ギャラリー画像の下部に大きい時計は重ねない。
- USB転送はサイズ・CRC32検証後に確定。再実行時は一致するファイルを省略し、全画像の読み戻しCRCを確認する。
  元画像・端末バックアップ・個別の画像ファイルはGitHubに含めない。

```sh
# Pillow / pyserial が必要。元の画像はそのまま残し、表示用JPEGを作る。
python3 waveshare-3.5-unified/tools/gallery_usb.py prepare /path/to/images --output .local/gallery
python3 waveshare-3.5-unified/tools/gallery_usb.py upload --port /dev/cu.usbmodemXXXX --directory .local/gallery
```

[修正・検証記録](waveshare-3.5-unified/REVIEW-1.3.16.md)。

## v1.3.17 OTA更新

同じWi-Fiから `http://本体IP:8080/` を開き、OTAキー・対象MAC・`.bin` を指定して更新できる。
USBによる初回導入後は、ブラウザーまたはPythonツールから更新する。

- 更新先はGadgetの `ota_0`（4MB）／`ota_2`（4MB）のみ。Xiaozhiの `ota_1` へ書き込まない。
- 対象MAC、機種マーカー、サイズ、SHA-256、ESP-IDFのイメージ検証を行ってから起動先を切り替える。
- 更新後は画面タスクと更新サーバーの動作を30秒以上確認して確定。起動に失敗した場合はロールバックする。
- SDKの汎用OTAは無効のままにし、この機種専用の更新処理を使う。

初回導入・OTAキー設定・更新コマンドは [OTA手順](waveshare-3.5-unified/OTA.md) を参照。
v1.3.20でUSB初回導入とWi-Fi経由の更新を実機確認済み。
更新先 `ota_2` からの起動、ELFハッシュ一致、30秒後の起動確定まで確認した。

## v1.3.18 放置時の診断

`>settings_status` に稼働時間、リセット理由、起床原因、電源状態、画面更新、チャット接続状態を追加。
USBログは時刻を付け、切断後も自動で接続し直して保存できる。

```sh
python3 waveshare-3.5-unified/tools/diagnose_usb.py /dev/cu.usbmodemXXXX \
  --seconds 1800 --follow --timestamp --poll 60 > .local/logs/idle.log 2>&1
```

このコマンドはリセットや会話開始を行わない。再起動と画面の自動スリープはログで区別する。
確認状況と音声会話の確認手順は [診断記録](waveshare-3.5-unified/REVIEW-1.3.18.md) を参照。

## v1.3.20 再起動・Wi-Fi・音声会話

- 起動5分後の天気取得で起きるスタックオーバーフローを修正。受信バッファをヒープへ移し、
  PSRAM上の12KBスタックを使う。未接続時はHTTP/TLSへ進まず、取得失敗時は前の天気を保持。
- OTAの状態取得・書き込み・検証は内部RAMの専用タスクで実行。
  PSRAM上のUSB／HTTPタスクからフラッシュMMUを変更して起きる再起動を修正。
- 選択したAPのスキャン結果がWPAの場合、そのAPの認証方式に合わせる。
  方式不明・WPA2以降のパスワード付きAPはWPA2以上を使う。
- Museの音声会話を有効化。Museのペアリング後、TALKを押して話し、離して音声返信を聞く。
  Soundの「Voice notes」を有効にした場合は従来の音声ノート経路を使う。

[実機ログ・検証記録](waveshare-3.5-unified/REVIEW-1.3.20.md)。

## v1.3.21 iPhoneなしのニュース読み上げ

Wi-Fi接続中の本体がニュースを取得し、MacのVOICEVOX Nemoで合成した日本語音声を本体で再生する。
iPhone・Museペアリング・クラウド音声APIキーは不要。Macは起動・ログイン済みでスリープしていないことが必要。

Nemoの音声ID `10005` に対応し、日本語テスト文とニュース3件の取得・音声合成・PCM出力を実機確認した。
この構成はニュース読み上げ用で、チャットボットのSTTとは別の設定となる。

[Mac音声サーバーの設定](waveshare-3.5-unified/VOICEVOX-MAC.md)・[実機確認記録](waveshare-3.5-unified/REVIEW-1.3.21.md)。
