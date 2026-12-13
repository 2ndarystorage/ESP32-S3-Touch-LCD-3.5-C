# v1.3.10 コードレビュー・実機検証（2026-12-12）

## 対象

- 同期元: `2ndarystorage/ESP32-S3-Touch-LCD-3.5-C`、main `2cd72f4`（v1.3.9）。
- USB実機: Waveshare ESP32-S3-Touch-LCD-3.5、Flash 16MB / PSRAM 8MB。
- 更新前はv1.3.8。稼働ファームのboardログとMACで対象を確認。
- 完全SDKベース: `2ndarystorage/muse-gadget-mosaico`、`5e77fdf9b6ea5b27133ad8864170d6f7ede9ee48`。
  このリポジトリの差分を上書きする。別機種専用の `esp_driver_cam`、`muse_photo_storage` は取り込まない。

## 見つけた不具合と修正

| 重要度 | 不具合 | 修正 |
|---|---|---|
| 高 | 内部RAM不足でI2S DMA確保が失敗し、スピーカー・マイクが起動しない。更新前はUI構築後8,547B、起動完了時511Bしか空いていなかった | 音声DMAをUIより先に確保。6×160フレームのDMAリング、静的音声・アバターバッファのPSRAM配置、通常mallocの内部RAM優先閾値512B、入力・コンソールのPSRAMスタック（XIP有効時のみ） |
| 高 | ES8311が動いてもNS4150Bスピーカーアンプの有効化がない。P7の出力状態が以前のファームから残ると常時無音になる | TCA9554 P7を明示的に出力設定し、コーデック初期化後・復帰時にHigh、停止前にLowへ制御 |
| 高 | 回転の主軸判定が `axis * 10 >= other * 120` で12倍を要求し、意図した1.2倍より極端に狭い | 同一スケールの100対120へ修正。水平・対角・低加速度で直前の向きを保持 |
| 高 | パネルだけ縦向きになり、画像APIのサイズが480×320のまま。写真を別途90度回していた | 論理サイズを320×480へ同期。画像APIの境界検証とサイズ更新を同じmutexで保護。写真はパネル側の回転に統一し、時計の退避バッファも縦向きの面積を確保 |
| 高 | USB `settings_status` の大きな保存APリストがコンソールの3.5KBスタックを超え、実機でstack overflow | リストをヒープへ移し、使用後に認証情報を消去。コンソールのスタックをPSRAM上で6KBへ拡張 |
| 中 | QMI8658初期化途中で失敗すると、残ったハンドルを「初期化済み」と誤認 | 失敗時にデバイスを削除し、次のポーリングで再初期化。サンプル欠落時は回転候補の継続カウントを解除 |
| 中 | SDK差分のみで、ルートCMake・フォント・SDK基盤が不足。パーティション表の指定も元環境の絶対パス | 固定コミットからSDKを復元するビルドスクリプトを追加。日本語フォントとライセンスを同梱。パーティション指定を相対パス化 |

v1.3.9の縦持ちMADCTLミラー修正も、v1.3.8実機に反映される。
ES8311のI2S GPIO配線と形式は[Waveshare公式例](https://github.com/waveshareteam/ESP32-S3-Touch-LCD-3.5/blob/main/examples/esp-idf/03_lvgl_system/components/esp_port/esp_es8311_port.cpp)と一致。アンプのP7制御は[公式回路図](https://files.waveshare.com/wiki/ESP32-S3-Touch-LCD-3.5/ESP32-S3-Touch-LCD-3.5-Schematic.pdf)および[Xiaozhiボード初期化](https://github.com/78/xiaozhi-esp32/blob/main/main/boards/waveshare/esp32-s3-touch-lcd-3.5/esp32-s3-touch-lcd-3.5.cc)で確認した。

## ビルド・ホスト検証

- ESP-IDF v6.0.3、ESP32-S3ターゲットでビルド成功。4MBのota_0枠内。
- 更新時点のパーティション表は実機から読み出したものとバイト一致。
- 回転分類1件（複数方向・角度・死角を内部で検証）、音声ノート21件、会話セッション36件、写真ノート10件、音声入力2件、アンプ制御1件、合計71件成功。
- SDK復元スクリプトで作ったソースとビルド元の964ファイルの内容一致を確認。
- フォントはNoto Sans JP、SIL OFL 1.1。再生成スクリプトとライセンスを保持。

## USB更新と復旧

- 更新前の全16MB: `.local/backups/before-1.3.8-full-16MB.bin`
- バックアップSHA-256: `d03352de1158c3b09d91516d4906c334ef0d5f7828e7c5ab4c74c09cc127ecba`
- 書込先は `0x20000` のGadgetアプリのみ。ブートローダ・パーティション表・NVS・ota_1/Xiaozhi・assetsは書き換えない。
- 出力: `.local/firmware/muse-gadget.bin`、`.elf`、`sdkconfig`、`dependencies.lock`、`SHA256SUMS`。
- 各書込後、esptoolのフラッシュハッシュ検証に成功。
- 診断ログは `.local/logs/`。バックアップには設定情報が含まれるためGit対象外。

## 実機検証の範囲

- 最終ファームSHA-256: `7755ab8e85400860eae2823ad9bb7bb100097eae328628d389bc875418184a13`、3,346,432B。
- ES8311のADC/DAC両方のopen成功。録音15,978Hz、再生15,999Hz（設定16,000Hz）。
- 音響ループバック: 音量52、入力ゲイン0〜36dB、200〜6,000Hzで約29秒測定し完走。
  ES8311はLが実マイク、Rが内部DAC参照。Rの一致だけでは発音を検証できない。
  P7有効化後、0dBゲインの2kHz実マイク信号が−118dBFS前後から−50dBFSへ改善。
  36dBゲインでは2kHzが−14dBFS、4kHzが−10dBFSで、スピーカー出音と内蔵マイク受音の両方を確認。
- 起動完了時の内部RAM空き20,311B、USB状態取得時28,611B、DMA最大連続空き12,288B。
- 最終ファームで35秒監視し、USB状態取得を4回連続実行。stack overflow・panic・予期しない再起動なし。
- QMI8658の実データを取得。机上の保持状態ではZが優勢で、画面回転角0度を保持。
- 保存済みWi-Fi・SDKトークン・VOICEVOX設定は状態取得で保持を確認。
  保存済みAPが近くに見つからず、Wi-Fi接続およびMuseの音声会話は未検証。
- 横・縦・逆さの実際の見え方と各方向でのタッチ位置は、ユーザーの目視・操作確認待ち。
  センサーの軸マップはv1.3.9のものを維持し、検証済みと断定しない。

詳細ログ: `.local/logs/audio-loopback-final.log`、`.local/logs/stability-final.log`。
