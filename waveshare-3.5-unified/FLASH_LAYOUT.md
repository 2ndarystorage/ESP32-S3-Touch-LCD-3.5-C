# 書き込みレイアウト — Waveshare ESP32-S3-Touch-LCD-3.5-C デュアルファーム

作成：2026-11-28（ビルドのみ実施。デバイスへの書き込みは未実施）

共通パーティションテーブル：`../partitions_unified.csv`（テーブル offset 0x8000）
両ファームともこのテーブルで再ビルド済みで、生成された partition-table.bin は
両ビルドでバイト一致（MD5 163b6232a303969977268f42c7b30606）。

## ファイルとオフセット

| ファイル | オフセット | サイズ | 内容 |
|---|---|---|---|
| bootloader.bin | 0x0 | 22,800 | Gadgetビルド（ESP-IDF v6.0.3）のブートローダ。テーブル offset 0x8000 でビルド済み |
| partition-table.bin | 0x8000 | 3,072 | 共通テーブル |
| otadata.bin | 0x15000 | 8,192 | otadata初期値（全0xFF＝消去状態） |
| muse-gadget.bin | 0x20000 | 3,477,504 | ota_0：Gadget フルUI版（枠 4MB の 82.9%）。切替コマンド実装済み（下記）。タッチ左右反転の修正済み（2026-11-29、下記）。BLE画像受信（PhotoDongle方式）追加済み（2026-11-29、下記） |
| xiaozhi.bin | 0x420000 | 2,778,800 | ota_1：Xiaozhi ja-JP（枠 0x340000 の 81.5%）。切替ツール＋OTA無効化実装済み（下記） |
| assets.bin | 0x760000 | 1,664,269 | Xiaozhi assets（枠 0x280000 の 63.5%）。旧 generated_assets.bin と同一物 |
| bootloader-xiaozhi-alt.bin | （予備） | 16,624 | Xiaozhiビルド（IDF v6.1）のブートローダ。通常は使わない |

apps（0x9E0000, 1MB）と files（0xAE0000, 1MB）の LittleFS 領域はイメージを
書き込まない。消去状態（0xFF）のままにし、Gadget 初回起動時にフォーマットされる。
nvs（0x9000）も書き込まない（初回起動時に初期化される）。

## 初回起動が ota_0（Gadget）になる仕組み

otadata.bin は全0xFF（有効なOTAシーケンスなし）。この場合 ESP-IDF ブートローダは
factory パーティションを探し、存在しなければ ota_0 を選択する。本テーブルには
factory が無いため、初回起動は必ず ota_0＝Gadget になる。

## 書き込みコマンド（参考。実行は本人のMacで、ポートを名指しすること）

```
/Volumes/M2NVMe/mac-archive/.espressif/python_env/idf6.1_py3.15_env/bin/esptool \
  --chip esp32s3 --port /dev/cu.usbmodem21201 --baud 921600 \
  write-flash --flash-mode dio --flash-freq 80m --flash-size 16MB \
  0x0 bootloader.bin \
  0x8000 partition-table.bin \
  0x15000 otadata.bin \
  0x20000 muse-gadget.bin \
  0x420000 xiaozhi.bin \
  0x760000 assets.bin
```

## 起動切替と自己OTA無効化（2026-11-28 実装・再ビルド済み）

- **Gadget → Xiaozhi**：Linkコマンド `system.switch_to_xiaozhi`
  （`CONFIG_HOMEHUB_DUAL_FIRMWARE_XIAOZHI=y` のときのみ有効・広告される）。
  ota_1 のイメージ検証（app descriptor取得）に成功した場合だけ
  `esp_ota_set_boot_partition(ota_1)` して再起動する。無効な場合は
  エラーを返し、切り替えない。
- **Xiaozhi → Gadget**：MCPツール `self.system.switch_to_gadget`
  （`self.reboot` の隣に追加）。同じく ota_0 の検証後に
  `esp_ota_set_boot_partition(ota_0)` して再起動する。
- **自己OTA無効化**：
  - Gadget：overlay で `CONFIG_HOMEHUB_OTA_ENABLED` を無効化（OTA要求は
    ダウンロードせずスキップされる）。生成sdkconfigで無効を確認済み。
  - Xiaozhi：`Application::UpgradeFirmware()` の冒頭で常に失敗を返す。
    起動時バージョンチェック（CheckNewVersion）と `self.upgrade_firmware`
    ツールの両経路がこの関数を通るため、全OTA経路が止まる。
    CheckVersion 自体は継続する（応答には認証状態も含まれるため）。

## 注意

- 更新はUSB経由のみ。書き込み後に各ファームの OTA更新機能は使わないこと
  （Xiaozhi 側は上記のとおりコードで無効化済み、Gadget 側は設定で無効）。
- テーブル変更により Xiaozhi の Wi-Fi設定・認証は初期化される。Xiaozhi を初回
  起動したときに再設定が必要。
- Gadget の `CONFIG_GADGET_SDK_TOKEN` は空（全既存ビルドと同条件。転記可能な実値は
  リポジトリ内に存在しなかった）。ペアリング時にアプリから交付される方式。
- 署名について：Gadget は「セキュアブートなしの署名付きアプリ」構成
  （CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT=y）で、ブートローダ側は署名を
  強制しないため、未署名の xiaozhi.bin も起動できる。

## タッチ左右反転の修正（2026-11-29）

実機で Gadget 側のタッチ位置が左右反転していた問題の修正。変更は
`components/muse/boards/board_waveshare_s3_lcd_35.c` の `touch_read_cb`
のみ（muse-gadget.bin を再ビルドして差し替え済み、サイズは不変
3,411,968 バイト、MD5 b906f4a8743bdfccfe3fc89953880fe6）。

- 原因：生タッチ（縦向きフレーム rx∈[0,319]／ry∈[0,479]）から横向き
  座標への変換で、軸交換に加えて X も反転していた
  （旧：`x = 479 - ry`、`y = 319 - rx`）。
- 修正：X の反転を外した（新：`x = ry`、`y = 319 - rx`）。表示側は両
  ファームとも MADCTL swap_xy のみ・mirror なしで同一であり、この
  パネルでは表示の +X はセンサの +Y 方向と一致する。Y は従来どおり。
- Xiaozhi 側との突き合わせ：Xiaozhi のタッチフラグ
  （swap_xy/mirror_x/mirror_y いずれも 1）は esp_lcd_touch 内で
  「生フレームで mirror → 最後に swap」の順に適用されるため、旧コードの
  コメントが前提にした「swap の後に両軸 mirror」とは実変換が異なる。
  旧変換はその写し間違い。なお Xiaozhi 側バイナリは変更していない。

## BLE画像受信（PhotoDongle方式、2026-11-29 追加）

Gadget（ota_0）に、esp-mosaico-photo で実績のある PhotoDongle 方式の
受信側を追加した（`CONFIG_HOMEHUB_PHOTO_RX=y`、muse-gadget.bin
3,477,504 バイト、MD5 acadf5e6afab6b65246238d564dad679、枠の残り
716,800 バイト）。デバイスへの書き込みは未実施。

- **BLE**：GATTサービス FFF0（CTRL FFF1 write／DATA FFF2 write・
  write-no-rsp／STAT FFF3 read・notify、21バイト）を、SDKの
  companion 拡張点経由で Muse リンクのサービス群と同一 GATT サーバに
  追加。広告は既存の Link 広告（名前 `MuseGadget-XXXXXX`）に相乗りし、
  FFF0 UUID は広告パケットに含まれない。アプリ側は名前で検索→接続→
  サービス探索で FFF0 を見つける必要がある（iPhone側 PhotoDongle への
  対応プロファイル追加が別途必要）。
- **プロトコル**：esp-mosaico-photo 互換。BEGIN 拡張形
  `[0x01][type=1(JPEG)][u32 size LE][u16 w][u16 h][u32 crc32 LE]` →
  DATA へ順次書き込み → COMMIT `[0x02]` でサイズ＋CRC32
  （`esp_rom_crc32_le`）検証。その他 SETTINGS 0x03／CLEAR 0x04／
  NEXT 0x05／PREV 0x0B／ABORT 0x0A。JPEG上限 1.5MB。RAW（type 0）・
  レガシーBEGIN は ERR_FORMAT で拒否。
- **保存**：SD_MMC 1ビット（CLK=GPIO11／CMD=GPIO10／D0=GPIO9、内部
  プルアップ）を初回受信時に遅延マウントし、`/sdcard/media/photos/`
  へ `IMG_###.jpg`（既存最大番号+1）で保存。受信中は `recv.tmp` に
  書き、検証成功時にリネーム。
- **表示**：受信完了後、ROM TJpgDec でデコードし全画面（480×320、
  縦横比維持・中央寄せ）表示。タップ／通話／メニュー操作で通常画面に
  戻る（既存UIの組込み動作）。
- **変更ファイル**（フォーク `muse-gadget-sdk-xiao-sense-work/esp32`）：
  新規 `main/photo_rx.c`・`main/photo_rx.h`、`main/muse_glue.c`
  （companion 結合＋起動呼び出し）、`main/Kconfig.projbuild`
  （HOMEHUB_PHOTO_RX）、`main/CMakeLists.txt`（ソース＋SD依存）、
  および `../sdkconfig.unified-overlay`（CONFIG_HOMEHUB_PHOTO_RX=y）。

## 時計＋フォトフレーム画面と左下アイコン切替（2026-11-29 追加、同日アイコン方式へ変更）

Gadget（ota_0）の photo_rx にフォトフレーム画面を追加した
（muse-gadget.bin 3,477,504 バイト＝前版と同サイズ、MD5
166c3e78ccae649417d4ebb4ca7c9205、4MB枠の残り 716,800 バイト）。
デバイスへの書き込みは未実施。パーティションテーブルは不変。

当初は BOOT 短押し切替も入れたが、実機で既存動作と競合したため
同日中に完全撤去し、左下アイコンのタップ方式へ置き換えた。
ボタン監視コードは残っておらず、PTT／ペアリング／長押しリセット
への影響はない。

- **フレーム画面**：SD `/media/photos/` の JPEG を番号順にスライド
  ショー表示し、下部の暗くした帯に現在時刻（HH:MM 大＋日付
  `YYYY/MM/DD (曜)`）を重ねる。時刻はシステム時刻を JST（UTC+9、
  epaper_clock.c と同じ流儀）で解釈し、未設定時は `--:--`。
  切替間隔は PhotoDongle の SETTINGS（0x03）の interval（無ければ
  30秒）、order=1 のときはランダム順。写真0枚なら時計のみ。
  描画は PSRAM フレームバッファへ TJpgDec でデコードし、時計は
  pixel_font（5×8）を拡大描画、`muse_ui_image_draw` で帯域転送。
  時計の毎分更新は帯域のみ再描画し、画面スリープと競合しない。
- **左下アイコンで切替**：Muse 通常画面の左下隅に画像グリフ
  （LV_SYMBOL_IMAGE）の小ボタン（48×48）を常設し、タップで
  フレームへ入る。フレーム表示中は同じボタンが閉じるグリフ
  （LV_SYMBOL_CLOSE）になり、タップで通常画面へ戻る。ボタンは
  LVGL のトップレイヤ（lv_layer_top）に置くためタイル切替に
  影響されず、画像レイヤより上・スリープカバーの下に位置する。
  表示条件は「顔タイル表示中、または画像表示中」かつ「メニュー・
  ペアリングカードが閉じている」とき。タップは LVGL タスクから
  受信タスクへメッセージで渡され、SD／デコード／描画は従来どおり
  受信タスクだけが行う。フレーム中のボタン以外のタップは従来
  どおり次の写真へ進む。
- **自動復帰**：フレーム表示中に会話が始まったら（mode が
  LISTENING／THINKING／SPEAKING、またはペアリング確認が来たら）
  通常画面へ自動で戻る。フレーム中のタッチは次の写真へ進む
  （タップで画像レイヤが消える既存動作に、次写真の再描画で応答）。
  フレーム表示中の写真受信は新着を即表示し、CLEAR では時計のみの
  フレームになる。NEXT／PREV（0x05／0x0B）もフレーム中は前後移動
  として働く。
- **変更ファイル**：`main/photo_rx.c`・`main/photo_rx.h`
  （フレーム本体。受信タスクのキュー待ちに 20ms タイムアウトを
  追加し、スライドショー・時計を同一タスクで駆動）と、
  `components/muse/muse_ui.c`・`components/muse/muse_ui.h`
  （左下ボタンの実体と公開 API `muse_ui_frame_button_set()` を
  追加。Kconfig／CMakeLists／オーバーレイの変更なし）。
- **時計の書式**：pixel_font は ASCII（0x20〜0x7E）のみのフォント
  で日本語グリフがないため、漢字形式にはせず現行の
  `YYYY/MM/DD (Sun)` ＋ `HH:MM` のまま（年月日・曜日・時・分は
  すべて表示される）。

## フォトフレーム拡張：一覧表示・時計パターン・Museボタン・SNTP（2026-11-29 追加）

Gadget（ota_0）のフォトフレームを拡張した（muse-gadget.bin
3,477,504 バイト＝署名パディングのため前版と同サイズ、MD5
732f0db721ca7637c45894da04d1cc33、4MB枠の残り 716,800 バイト）。
デバイスへの書き込みは未実施。パーティションテーブルは不変
（MD5 163b6232a303969977268f42c7b30606 で従来と一致）。

- **終了ボタンは「Muse」ボタンに**：フレーム表示中の左下ボタンは
  ✕ グリフをやめ、幅広ボタン（88×48）に "Muse" の文字を表示し、
  押すと Muse 通常画面へ戻る。Muse 画面側の入場ボタン（画像
  グリフ、48×48）は従来どおり。`muse_ui` のアイコン種別
  `MUSE_UI_FRAME_BUTTON_EXIT` は `MUSE_UI_FRAME_BUTTON_MUSE` に
  置き換えた。
- **画像一覧表示**：フレームに3ビュー（スライドショー／一覧／
  全画面）を追加。スライドショー中の**右下**にグリッドボタン
  （48×48、2×2の四角グリフ。シンボルフォントにグリッドが無い
  ため小オブジェクト4個で描画）を追加し、タップで一覧へ。
  一覧は SD `/media/photos/` の写真をサムネイル表示（4列×3行＝
  1ページ12枚、セル 120×90、TJpgDec の2の冪スケール＋固定小数点
  の最近傍マッピングでアスペクト維持）。13枚以上は下部ストリップ
  中央の `< ページ/総ページ >` でページ送り（両端で止まる）。
  サムネイルのタップでその写真を全画面表示し、その全画面の
  タップで一覧へ戻る。一覧／全画面では右下ボタンが再生グリフに
  なり、タップでスライドショーへ戻る。左下の Muse ボタンは
  全フレーム状態で有効。BLE の NEXT／PREV は一覧では無効
  （スライドショー／全画面では従来どおり）。
- **タップ座標の取得**：従来の idle poke 検出（座標なし・終了
  ボタン誤爆のクセあり）を廃止し、`muse_ui` に透明なタップ受け
  オーバーレイを追加した。トップレイヤ上で画像より上・左右の
  角ボタンとスリープカバーより下に置き、クリック座標を
  コールバック（`muse_ui_tap_overlay_set()`）で photo_rx へ渡す。
  フレーム表示中だけ有効で、フレーム外の受信写真表示は従来の
  「タップで消える」のまま。スライドショーのタップ＝次写真も
  座標ベースに移行（時計帯のタップは後述のパターン切替）。
- **時計パターンの複数化**：デジタル（従来の帯＋大きな HH:MM）と
  **アナログ**（帯の中に円形文字盤＋時分針＋秒針、日付は文字盤の
  上に併記。線・円の最小ラスタライザを photo_rx 内に実装）を
  追加。時計表示エリア（帯）のタップで巡回切替し、選択は NVS
  （`photoframe` 名前空間の `clockpat`）に保存して次回も維持。
  アナログ時は秒針のため帯を毎秒再描画（デジタルは毎分のまま）。
  時刻未設定時はどちらのパターンでも従来の `--:--` 表示。
- **SNTP 時刻同期**：`photo_rx_start()` から既存の
  `epaper_clock_start()`（e-Paper 時計の `esp_netif_sntp` 設定、
  `IP_EVENT_STA_GOT_IP` で開始・再開）を呼ぶようにした。Wi-Fi が
  アドレスを得ればリンク経由の時刻を待たずに時計が合う。SNTP は
  UTC を設定し、表示側の +9h（JST）方式とは矛盾しない。
  `main/CMakeLists.txt` の PHOTO_RX ブロックで、EPAPER_I2C_CHAT
  が無効なときだけ `epaper_clock.c` を追加（あちらが有効な構成
  では重複しない）。
- **変更ファイル**：`main/photo_rx.c`・`main/photo_rx.h`（ビュー
  状態機械、一覧描画、fit デコード、ラスタライザ、アナログ時計、
  タップ処理、SNTP 起動）、`main/CMakeLists.txt`（epaper_clock.c
  の追加）、`components/muse/muse_ui.c`・`components/muse/muse_ui.h`
  （Muse テキストボタン、右下リストボタン `muse_ui_frame_list_
  button_set()`、タップオーバーレイ `muse_ui_tap_overlay_set()`）。
- **実機未検証**：書き込み後の実機確認が必要（特に一覧の描画
  速度、タップオーバーレイと角ボタンの当たり判定、SNTP 同期）。

## VOICEVOX読み上げ（2026-11-29 追加）

Gadget（ota_0）に、LAN上の VOICEVOX ENGINE で合成した音声を本体
スピーカーで読み上げる機能を追加した。VOICEVOX 自体は ESP32 では
動かず、本ファームは ENGINE の HTTP API クライアントになる。

- **エンジン側の前提**：VOICEVOX ENGINE をホスト（Mac mini 等）で
  起動し、標準ポート 50021 で LAN から到達できること。デバイスと
  同じ LAN に置く。
- **デバイス側の設定（シリアル、sdk_token と同じ `>` コマンド）**：
  - `>vv_url=http://192.168.x.x:50021` → `@vv_url ok`（末尾スラッシュ
    なし。NVS に保存され再起動後も維持）
  - `>vv_speaker=3` → `@vv_speaker ok`（既定の話者＝スタイル ID。
    初期値は 3＝ずんだもん ノーマル）
- **読み上げの起動**：Link コマンド `voicevox.say`（パラメータ：
  `text`＝UTF-8 で最大 2,000 バイト、`speaker`＝任意の話者 ID）。
  noise_control.cpp で広告済み。テキストは文単位（。！？改行、
  長い場合は、や 450 バイトで分割）に分け、文ごとに
  `POST /audio_query` → `POST /synthesis` で WAV（24kHz mono）を
  取得し、16kHz へリサンプルして `muse_audio_write()` で再生する。
  キューは深さ 4。会話中（LISTENING／THINKING／SPEAKING）は再生を
  待ち、会話が始まったら文の途中でも再生を譲る。エンジン未設定
  なら `not_configured` エラー、到達不可／タイムアウト（10 秒）時は
  その文を諦めてログに残すだけで、リンクや他機能は止めない。
- **変更ファイル**：`main/voicevox.c`・`main/voicevox.h`（新規）、
  `main/app.c`（コマンドのルーティング）、`main/noise_control.cpp`
  （広告）、`main/sdk_token_console.c`（`vv_url`／`vv_speaker` の
  ハンドラ）、`main/muse_glue.c`（起動）、`main/Kconfig.projbuild`
  （`HOMEHUB_VOICEVOX`、default n）、`main/CMakeLists.txt`、
  `sdkconfig.unified-overlay`（`CONFIG_HOMEHUB_VOICEVOX=y`）。
- **サイズ**：muse-gadget.bin は 3,477,504 バイト（署名パディング
  のため前版と同サイズ。未署名アプリは 3,473,408 バイト、4MB 枠の
  残り 716,800 バイト）。MD5 `bc471e7efea9e5527c22eed10b7f1946`。
  partition-table.bin は従来とバイト一致（変更なし）。
- **注記**：VOICEVOX の利用には、利用規約によりクレジット表記
  （例：`VOICEVOX:ずんだもん`）が必要です。
- **実機未検証**：書き込み後の実機確認が必要（エンジン到達性、
  再生音量・速度、会話との譲り合い）。
