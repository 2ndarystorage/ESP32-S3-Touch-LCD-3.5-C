# 統合ファーム設計書 — Waveshare ESP32-S3-Touch-LCD-3.5-C × Muse Gadget SDK

作成：2026-11-28
目的：Waveshare ESP32-S3-Touch-LCD-3.5-C（SKU 30934）に、Muse Gadget SDK の機能を土台として、iPhoneからのBLE転送・フォトフレーム・動画再生・音楽再生を統合したファームウェアを作る。

## 1. 前提と土台

- 土台は作業フォーク `~/workspace/muse-gadget-sdk-xiao-sense-work/esp32`（Muse Gadget SDK）。
- **このボードのサポートはSDKに既に存在する**（2026-11-28 実物確認）：
  - ボード実装：`components/muse/boards/board_waveshare_s3_lcd_35.c`（434行）。ST7796横向き表示、FT6336タッチ、ES8311（マイク＋スピーカー）、AXP2101、TCA9554まで配線済み。
  - 設定：`devices/sdkconfig.muse-waveshare-s3-lcd-35`（フルUIプロファイル、`CONFIG_MUSE_BOARD_WAVESHARE_S3_LCD_35=y`、モデルID `muse-gadget-waveshare-s3-lcd-35`）。
  - ビルド：`tools/board.sh waveshare-s3-lcd-35 build` が対象名として登録済み。
  - 参考：Link系プロファイル `devices/sdkconfig.waveshare-s3-lcd-35`（表示エッジバーで状態表示、BOOT=GPIO0）も存在するが、本設計はフルUI版を採用する。
- よって新規作業は「ボード移植」ではなく「メディア機能の追加」が中心になる。
- ESP-IDF はSDK指定版（VMの v6.0.3 系、board.sh の前提に従う）。

## 2. ハードウェア前提（確定済み）

| 項目 | 仕様 |
|---|---|
| SoC | ESP32-S3R8、Flash 16MB、PSRAM 8MB（Octal） |
| 表示 | ST7796 SPI、320×480（横向き 480×320 で使用）、FT6336タッチ（I2C 0x38） |
| 音声 | ES8311、マイク内蔵、**スピーカーも内蔵（ケース版）で動作確認済み**（2026-11-28夜、Xiaozhiで確認。本人が訂正） |
| 保存 | microSD（SD_MMC 1ビット、CLK11/CMD10/D0 9、MBR+FAT32「ESP32SD」初期化済み） |
| その他 | AXP2101（電源）、PCF85063（RTC）、QMI8658（IMU）、OV5640カメラ |

## 3. 機能設計

### 3.1 Gadget機能（SDK標準、そのまま使う）
- Museアプリとのペアリング、音声会話（マイク→応答はスピーカー接続後に音声化、それまでは画面テキスト）。
- speak.text 等の既存コマンド、avatar表示。
- Phase 0 で標準ビルドのまま書き込み、ペアリングと画面表示まで確認する。

### 3.2 BLE転送（iPhone → 本体）
- 方式は実績のある PhotoDongle / esp-mosaico-photo 方式を流用する：
  - GATTサービス FFF0系、BEGIN（ファイル名・サイズ・CRC32）＋チャンク書き込み＋完了検証。
  - 広告名は本体用に新設（例：`GADGET-FRAME`）。Museリンク用BLEと共存させるため、SDKのBLEサーバへサービス追加する形にし、独立スタックは作らない。
- iPhone側：既存アプリ **PhotoDongle** に DeviceProfile を追加（Mosaico対応時と同じ手順）。送信時に 480×320 へリサイズしたJPEGを送る。
- 保存先：SDカード `/media/photos/`（画像）、`/media/videos/`（動画クリップ）。
- 動画のBLE転送は短尺・小容量専用とする（目安：数百KB〜1MB級。実効速度では1MBで十数秒〜数十秒）。大きな動画は **Wi-Fi高速転送を併用** する（2026-11-28 本人決定）：本体がHTTPアップロード用エンドポイント（同一LAN内）を開き、iPhoneのブラウザ／ショートカットから送信する。受付はフォトフレーム／メディア画面を開いている間だけ有効にし、保存先はBLEと同じ `/media/` 配下に統一する。

### 3.3 フォトフレーム
- `/media/photos/` のJPEGをスライドショー表示（全画面 480×320、縦画像は余白付きで縦横比維持）。
- デコードはJPEGDEC（Mosaico/C6系で実績）。LVGLのアプリランチャー（muse_apps）にタイルとして追加し、Gadgetの通常画面と切り替える。
- 操作：タッチで次へ／一時停止、表示間隔は設定値（初期30秒）。BLE転送で新しい画像が来たら一覧へ自動追加。
- 起動方式は **ランチャー起動式**（2026-11-28 本人決定）。常駐はしない。

### 3.4 音楽再生
- SD `/media/music/` のMP3を再生。デコードはSDK同梱の **minimp3** コンポーネントを使用。
- 出力はボード実装済みのES8311→内蔵スピーカー。音声確認まで含めて実施可能。
- UI：曲一覧・再生／停止・次へ・音量。Gadgetの音声出力と競合しないよう、会話中は音楽を止める排他制御を入れる。

### 3.5 動画再生
- 形式は **MJPEG＋WAV**（MP4直接再生は不可。C6 MediaViewerで実績のある方式）。
  - 映像：480×320 MJPEG、15fps目安。音声：16kHzモノラルWAV、音声基準で同期。
- 変換はiPhone側（ESPLCDMedia系の変換フロー）またはMacのffmpegで行い、BLE（短尺）またはWi-Fi/SD経由で `/media/videos/` へ。
- 再生はJPEGDECでフレーム展開しES8311へ音声出力。

### 3.6 音声チャット時の表示画像（2026-11-28 本人指定）
- 音声チャット中の画面の顔は、**きなこスタンプ画像**を使う（本人がZIPで提供）。
- 素材：`~/workspace/waveshare-gadget-media/assets/kinako/`（01〜40.png＝318×320 RGBA透過、main.png＝240×240、tab.png）。LINE提出用セットと同一内容。
- 基本の顔は main.png（手を振るきなこ、オレンジ系サングラス）。状態（聞き取り中／考え中／発話中など）に応じた表情の割り当ては、実装時に40種から選んで対応表を作る。
- 表示は 480×320 画面に背景色を敷いて合成する（スタンプ側は透過PNGのため）。

### 3.8 フィード読み上げ（2026-11-28夜 本人依頼）
- Museフィードの内容を定期的に本体へ送り、内蔵スピーカーで読み上げる。
- 方式：Gadgetリンク経由で `speak.text` コマンド（XIAO向け作業フォークに実装済み、text最大2,000バイト／TTSキュー16）を送り、本体TTSで発話する。生のBLEファイル転送は使わない。
- 内容：フィード全文（1日12〜19件）は長すぎるため、読み上げ用に「タイトル＋一言要約」へ短縮し、複数コマンドに分けてキューへ投入する。
- 前提：Phase 0（統合ファーム書き込み＋ペアリング）完了後に有効化する。配信側は定期ジョブ（フィードのテキスト化ジョブと連動、または毎朝の前日分ダイジェスト。頻度は本人と確定する）。
- 読み上げ中は音楽再生と排他（§3.4の排他制御に含める）。

### 3.7 Xiaozhiモード（2026-11-28 本人決定：上書き可、ただし機能は残す）
- いま本体に入っている Xiaozhi は消さず、**統合ファーム内のメニュー選択で Xiaozhi の機能（xiaozhi.me 連携の音声チャット）が動作する**ようにする。
- 実装方式は次の2案。**推奨はB**：
  - 案A：Xiaozhiプロトコル（認証・WebSocket・Opus）を統合ファーム内のアプリとして再実装する。単一ファームで完結するが、プロトコル実装と音声処理の移植量が大きく、保守も本家追従になる。
  - 案B（推奨）：**デュアルファーム方式**。フラッシュに2つのアプリ領域を持ち、メニューで起動パーティションを切り替えて再起動する（`esp_ota_set_boot_partition`）。Xiaozhi本体と統合ファームはそれぞれ無改造に近く、どちらからも相手へ戻るメニューを置く。代償は再起動の待ち時間（数秒）と、Xiaozhi側パーティション構成の調整。
- この決定により Phase 0 は「単純な上書き」ではなく、パーティション設計を先に確定させてから実施する（§4を改訂済み）。

## 4. フェーズ計画

| Phase | 内容 | 完了条件 |
|---|---|---|
| 0 | パーティション設計（デュアルファーム構成）を確定 → SDK標準の `waveshare-s3-lcd-35` をビルド→書き込み→Museアプリとペアリング。Xiaozhiは別パーティションに残し、メニュー切替で起動できることを確認 | 画面表示・ペアリング・Xiaozhiへの往復切替の確認 |
| 1 | SDマウント＋フォトフレームアプリ | SD内JPEGのスライドショーがタッチ操作で動く |
| 2 | BLE転送サービス＋PhotoDongleのDeviceProfile追加 | iPhoneから送った写真が本体に届きフォトフレームに出る |
| 3 | 音楽再生（MP3） | 内蔵スピーカーでSD内MP3が再生できる |
| 4 | 動画再生（MJPEG）＋転送経路の確定 | 変換済みクリップが音付きで再生できる |
| 5 | フィード読み上げ（§3.8）＋定期配信ジョブ | 定期配信でフィード要約が内蔵スピーカーから読み上げられる |

## 5. リスク・注意

- スピーカーは内蔵・動作確認済み（2026-11-28夜）のため、Phase 3/4 の音の確認に支障はない。
- BLE共存：Museリンク（BLE）と転送サービスは同一スタックに載せる。転送中は大きな帯域を使うため、会話音声との同時使用は避ける設計にする。
- SD_MMC 1ビットは低速。MJPEG 480×320/15fps のビットレートに収まるよう変換パラメータで調整する（C6実績：172×320/15fps。本機は解像度が上がる分、画質とのトレードオフを実測で決める）。
- フラッシュ書き込み経路の監査（従来ルール）：SD書き込み・OTA・設定保存など全書き込み経路をゲート確認してから実機テストに入る。

## 7. 納品手順（2026-11-28 本人指示）

ソフトができたら、まず **GitHubへアップロード** し、その後 **デバイスへダウンロード（書き込み）** する。書き込みは従来どおりMac経由（ポート `/dev/cu.usbmodem21201` を名指し）。

## 8. Phase 0 事前検証メモ（2026-11-28、机上確認）

パーティション実測（各ビルドの実ファイルから）：
- Xiaozhi（本ボード用ビルド）：独自テーブル。`model`（spiffs、ウェイクワード等）＋ app 6MB枠×2（実バイナリ 2,784,176バイト）。merged-binary 全体 10,052,877バイト。
- Gadget（partitions_muse.csv）：app 4MB×2 ＋ apps 2MB ＋ files 4MB、終端 0xE30000（約14.2MB）。
- 含意：単純な共存は不可。デュアルファームには **共通パーティションテーブルへの統一＋両ファームのカスタムビルド** が必要で、OTA枠を片側1本ずつに削る等の節約をしても 16MB 内でギリギリ。Phase 0 で両者の実ビルドサイズを確定させて最終判定する。収まらない場合の代替（案A＝プロトコル再実装、またはXiaozhi側の容量削減ビルド）をその時点で提示する。

### 実ビルド結果（2026-11-28夜、VMで実施）
- `tools/board.sh waveshare-s3-lcd-35 build` 成功（約5分45秒）。**Gadgetアプリ実サイズ＝1,708,032バイト（約1.63MB）**。書き込みはしていない。
- 想定との相違2点：
  1. board.sh の対象名 `waveshare-s3-lcd-35` が読むのは **Link系プロファイル**（`sdkconfig.waveshare-s3-lcd-35`、状態表示は画面エッジバー）。フルUI版（`sdkconfig.muse-waveshare-s3-lcd-35`）はこの対象名では使われない。→ フォトフレーム等のメディアUIをランチャー式にするならフルUI版を土台にする方が近く、ベースプロファイルの選択を設計で見直す（次アクション）。
  2. パーティションは partitions_muse.csv ではなく標準 partitions.csv（app 2MB×2、終端約0x422000）。
- **サイズ判定：共存は可能と判断**。ただし実テーブルの内訳は想定と違った：Xiaozhiの実テーブル（ビルド済みバイナリを復号して確認）は app 4032K×2 ＋ **assets（spiffs）8MB** で、merged の約10MBの主因はassets側。assetsの実コンテンツは約1.7MBなので、枠を2.5MBまで縮小できる。メディア実体はSDに置くため、Gadget側のLittleFS領域（apps/files）も大幅に削れる。

### 共通パーティション案（2026-11-28夜、確定案）
単一テーブル（16MB、テーブルは 0x8000）に統一し、ota_0＝Gadget／ota_1＝Xiaozhi として `esp_ota_set_boot_partition` で切り替える。

```
# Name,     Type, SubType, Offset,   Size
nvs,        data, nvs,     0x9000,   0xC000
otadata,    data, ota,     0x15000,  0x2000
phy_init,   data, phy,     0x17000,  0x1000
ota_0,      app,  ota_0,   0x20000,  0x400000   # Gadget（実1.71MB、フルUI化の余地込みで4MB）
ota_1,      app,  ota_1,   0x420000, 0x340000   # Xiaozhi（実2.78MB）
assets,     data, spiffs,  0x760000, 0x280000   # Xiaozhi assets（実コンテンツ約1.7MB）
files,      data, littlefs,0x9E0000, 0x100000   # Gadget用（最小限）
# 0xAE0000〜0x1000000（約5.1MB）は未割当（将来の拡張・OTA復帰用）
```

条件・注意：
- 両ファームとも、このテーブルでカスタムビルドする。**自己OTAは両側とも無効化**する（相手のスロットを自分の更新先と誤認して上書きするため）。更新はUSB経由のみ。
- 切替アクションを両側に実装する：Gadget側はメニュー／コマンド、Xiaozhi側はフォーク（2ndarystorage/xiaozhi-esp32）に設定項目かMCPツールを追加。
- テーブル変更に伴い、XiaozhiのWi-Fi設定と認証は初期化される（初回のみ再設定が必要）。
- Gadgetの土台プロファイルは **フルUI版（museプロファイル）に決定**（2026-11-28夜、実ビルドで確定）：アプリ実サイズ **3,411,968バイト** で4MB枠の81.3%（残り約780KB）。Link系（1,708,032バイト）にはランチャーが無く、「メニュー選択で切り替える」という要件（メディア機能・Xiaozhi切替）に合うのはフルUI版の muse_apps ランチャー。メディア機能の追加は残り約780KBに収める前提で進め、溢れる場合は files 領域削減や機能側の最適化で調整する。
- ペアリング用ビルドでは `CONFIG_GADGET_SDK_TOKEN` の設定が必要（測定ビルドでは未設定警告のみ）。

### 再ビルドと書き込みパッケージ（2026-11-28夜、完了）
- 共通テーブル（`partitions_unified.csv`）で両ファームの再ビルド成功。両ビルドの partition-table.bin はバイト完全一致。
  - Gadget（フルUI）：3,411,968バイト（4MB枠の81.3%）
  - Xiaozhi：2,784,176バイト（0x340000枠の81.7%）、assets 1,664,269バイト（0x280000枠の63.5%、縮小しても無改造で収まった）
- 書き込みパッケージ：`~/workspace/waveshare-gadget-media/flash/`（bootloader／partition-table／otadata／muse-gadget.bin @0x20000／xiaozhi.bin @0x420000／assets.bin @0x760000、FLASH_LAYOUT.md にオフセットと手順）。初回起動は otadata 空→ota_0（Gadget）。
- SDKトークンは全既存ビルドで空（ペアリング時にアプリから交付される方式）で問題なし。
- 起動切替と自己OTA無効化は実装済み（2026-11-28夜）：Gadget側はLinkコマンド `system.switch_to_xiaozhi`（Kconfigゲート HOMEHUB_DUAL_FIRMWARE_XIAOZHI、イメージ検証ガード付き）＋OTAを設定で無効化。Xiaozhi側はMCPツール `self.system.switch_to_gadget` を追加し、UpgradeFirmware() の合流点でOTAを常時無効化。再ビルド成功（Gadget 3,411,968バイト／Xiaozhi 2,778,800バイト）、パッケージ差し替え済み。画面タッチ用の切替ボタンは両側とも未実装（Gadget=Linkコマンド、Xiaozhi=音声/MCP経由）。

## 6. 決定事項（2026-11-28 本人決定）

1. 動画の転送経路：**BLE＋Wi-Fi高速転送の併用**（§3.2）。
2. Xiaozhi：**上書き可。ただし機能はメニュー選択で動作する形で残す**（§3.7、方式は案B推奨）。
3. フォトフレーム：**ランチャー起動式**（§3.3）。
4. スピーカーは内蔵で動作確認済み（2026-11-28夜、Xiaozhiにて）。Phase 3以降の音の確認に支障なし。

## 9. v1.2.0 メディアハブ実装記録（2026-12-05 本人依頼）

本人の追加依頼（MP3転送・再生／画像・動画再生＋ジャイロ連動表示／時計・天気・気温・砂時計タイマー／ニュース取得・順次読み上げ＋タッチ選択／英語・日本語・中国語のリアルタイム翻訳／転送文章の読書リーダー／GitHubへ適宜アップロード）を、Kconfigゲート `HOMEHUB_MEDIA_HUB` で一括実装。UIは左下の「APPS」ボタンから開くハブパネル（音楽／動画／タイマー／読書リーダー／翻訳）に集約。

- **転送拡張**（photo_rx.c、BEGIN type追加）：2=MP3→`/media/music/MP3_###.mp3`（上限24MB）、3=MJPEG→`/media/videos/VID_###.mjpeg`（上限64MB）、4=WAV→直近のVIDと同番号の`.wav`（上限16MB）、5=テキスト→`/media/texts/TXT_###.txt`（上限256KB）。CRC・サイズ検証は写真と同じ経路。
- **音楽**（music_player.c）：minimp3でデコードし、ダウンミックス＋線形リサンプルでSDK音声バス（16kHzモノラル）へ。会話が始まったら停止。曲一覧はAPPSパネル、タップで再生、末尾まで来たら次の曲へ。
- **動画**（photo_rx.c内）：MJPEGをSOI/EOI走査でフレーム抽出しROM TJpgDecで再生（15fps固定）。WAV音声は別タスクで壁時計に合わせて再生。タップ／会話開始で停止。
- **向き連動**（orientation.c＝QMI8658自前ドライバ、photo_rx.cの回転描画）：写真表示は保持向きに合わせて縦／横／上下逆へ回転。軸マップ（gx=x、gy=-y）とPORTRAIT_A/Bの回転方向は仮定で、実機シリアルログ（`orient:` 行）で要検証。
- **砂時計タイマー**（photo_rx.c内）：APPS→タイマーで分数を設定するとタイマー画面（フレームの第4ビュー）が開き、上下逆さまへの反転で開始、横向きに戻すと取消、終了でアラーム音（880Hz×3回を最大60秒）。タップでも開始／停止可。
- **ニュース読み上げ**（news_view.c＋speech_feed.c）：ニュースパネルのスピーカーボタンで、カテゴリ表示中はそのカテゴリ、詳細表示中はその記事、カテゴリ一覧では速報／AI／芸能／経済／ITの5カテゴリを順にVOICEVOXへ投入（speech_feedがキュー空きを待って順次投入）。「テクノロジー」は「ITニュース」へ改名。
- **読書リーダー**（reader.c）：`/media/texts` の文章を文単位（最大600バイト）に分割しspeech_feedで順次読み上げ。停止はパネルの■ボタン（キュー済み分は再生され切る）。
- **翻訳**（translate.c）：方向（日英・日中・英中の6通り）を選ぶと、次のボイスノートの文字起こし（`muse_chat_heard_text`）をGoogle翻訳のgtxエンドポイントで翻訳し、原文＋訳文をパネル表示。訳文が日本語の場合はVOICEVOXでも読み上げ。ノート自体は通常どおりClaudeへ送られる（翻訳は文字起こしのサイドビュー）。
- **iPhone側**（PhotoDongle）：BLEManagerの送信キューを型付き（type 1〜5）に一般化。ガジェット向けセクションからMP3／テキストをファイル選択で送信、動画はMediaConverter（AVAssetReader）で15fps MJPEG（480×320内）＋16kHzモノラルWAVへ変換して type 3→4 の順に送信（60秒まで）。
- 時計／天気／気温は v1.0.0〜v1.1.0 で実装済み（ニュース20カテゴリ、フォトフレーム時計帯の天気行）。

## 10. v1.2.1 USB設定コンソール＋HTML設定ツール（2026-12-05 本人依頼）

- **ファーム側**（settings_console.c/.h、sdk_token_consoleのディスパッチャへ接続）：`settings_status`（状態を `@settings {json}` で返す。版数／SDKトークン設定有無／Wi-Fi接続SSID・IP・RSSI・接続試行中SSID・保存済みSSID一覧／VOICEVOXのURLと話者。トークン値とWi-Fiパスワードは出さない）、`wifi_set=<ssid>\t<pass>`（wifi_known_rememberで保存、Museアプリのプロビジョニングと同一ストア）、`wifi_forget=<ssid>`、`settings_reboot`。SDKトークンとVOICEVOXは既存コマンド（sdk_token=／vv_url=／vv_speaker=）を併用。
- **HTMLツール**（tools/gadget-settings.html、単体ファイル）：Chrome／EdgeのWeb SerialでUSB Serial/JTAGコンソールへ接続し、状態表示・各設定の送信・保存済みネットワーク削除・再起動ができる。入力内容はlocalStorageへ自動保存され、名前付きプロファイル／JSONエクスポート・インポート／保存全消去に対応。ログではトークンとパスワードを伏せ字表示。Macの ~/Downloads/waveshare-gadget-flash/ へ配置済み。

## 11. v1.3.0 ニュース表示修正＋内蔵カメラ（2026-12-06 本人依頼）

- **ニュースが表示されない原因**：RSS取得ではなくUI側の不具合。`muse_ui.c` の `news_apply()` がリスト行ラベルを作りながら `lv_label_set_text()` を呼んでおらず、見出し行が空白になっていた。同じ欠落がAPPS側 `media_apply()` にもあり、両方を修正。
- **カメラ**（waveshare_camera.c、Kconfig `HOMEHUB_WAVESHARE_CAMERA`）：APPS先頭に「カメラ」「データフォルダ」を追加。OV5640をSVGA（800×600）JPEG品質12で撮影し、露出安定のため2フレーム破棄後に取得。ピンはWaveshare公式Arduinoサンプル／xiaozhiボード設定と一致（XCLK38、D0〜D7=45/47/48/46/42/40/39/21、VSYNC17、HREF18、PCLK41）。SCCBは共有I2Cバス（port 0、SDA8/SCL7）を再利用し、XCLKはバックライトと競合しないLEDC timer/channel 1。カメラ電源レール（BLDO1 1.5V／BLDO2 2.8V）はボード初期化で既に有効。
- **保存・閲覧**：撮影JPEGは受信写真と同じ `/sdcard/media/photos/IMG_###.jpg` の次番号で保存（camera.tmpへ書いてrename、番号採番はSDロックで受信側と直列化）。撮影直後に全画面プレビュー。データフォルダはフォトフレームのサムネイルグリッドを最新ページで開く。
- **AI送信**：プレビュー右下に「AI」ボタン。押すとかな（清音／濁音・半濁音・小書き）・ABC（大小切替）・数字記号のキーボードが開き、そのままEnterで画像のみ、文字入力＋Enterで画像＋テキストを送信。ファーム側は `muse_chat_image_turn()` を新設し、image item＋messageを1リクエストで `/chat/stream` へ送り、返信は音声ノートと同じ経路で画面表示（読み上げペース）する。送信中・使用中・未接続はパネルに状態表示し、入力文字は保持する。
- 実機確認待ち：NEWSボタン／見出し／詳細表示、カメラの向き・色・露出、SD保存とグリッド反映、AIボタン・空欄Enter・テキスト付きEnter、AI返信表示。

## §12 v1.3.1 BLE初期化パニック修正（2026-12-06）
- 実機ログで確定：v1.3.0は起動後895msで `BLE_INIT: Malloc failed` → `esp_bt_controller_init -4` → LoadProhibitedパニックの再起動ループ。原因はメディアハブ＋カメラのタスクスタック合計約52KBが内部RAMに確保され、BLEコントローラ初期化前に内部RAMが不足したこと（noise初期化時点で内部空き29KB）。
- 修正：orientation／speech_feed／music_player（2）／reader／translate（2）／waveshare_camera のタスクを `xTaskCreateWithCaps(..., MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)` でPSRAMスタック化。機能・UIは変更なし。

## §13 v1.3.2 ニュース／タイマー修正（2026-12-06）
- **フォント**：ニュース等の日本語は GNU Unifont 16（1bppビットマップ）で表示されギザギザだった。SDK同梱の Noto Sans SC Medium 16px（4bppアンチエイリアス）へ切替（`CONFIG_MUSE_CJK_FONT_NOTO=y`）。注意：中国語字形になる漢字が一部ある。
- **NHKカテゴリ表示不可**：`www.nhk.or.jp/rss/news/catN.xml` が全て301で `news.web.nhk` へ移転し、転送先は403（HTMLエラー頁）を返すため、NHK系8カテゴリ全て取得失敗していた（Google系は正常）。URLを `www3.nhk.or.jp/rss/news/catN.xml`（200・正規RSS）へ変更。あわせて取得上限を128KB→256KBに拡大（社会cat1は約179KB）。
- **タイマー追従**：タイマー描画（photo_rx.c timer_render）で、本体が逆さのときフレームバッファを180度反転してから表示するよう変更（写真表示と同じ方式）。向き変化時の再描画も追加。

## §14 v1.3.3 JPフォント＋全画面回転（2026-12-06）
- **フォント差し替え**：Noto Sans SC（GB2312）は日本語の漢字が多数欠け豆腐が多発。Noto Sans **JP** Medium 16px／4bppをJIS X 0208（漢字・記号6,878字）＋かな＋全角で生成し直し（`muse_font_cjk_jp_16`、Kconfig `MUSE_CJK_FONT_JP`、生成スクリプトはSDKの tools/muse/gen_cjk_jp_font.sh）。字形も日本語用になる。
- **全画面回転**：タイマー個別の反転はやめ、向き検出（orientation.c）が逆さを確定したら `muse_ui_set_display_rotation()` でLVGL表示全体を180度回転させる方式に変更。タッチ座標もLVGLが表示回転に合わせて変換する。写真側の個別180度反転も二重反転になるため撤去（縦持ちの90度回転は従来どおり）。

## §15 v1.3.4 回転の実装方式変更（2026-12-06）
- v1.3.3の `lv_display_set_rotation()` はesp_lv_adapter経由の表示では効かず、実機で回転しなかった。
- 方式変更：ボードフック `muse_board_t.set_display_flip` を新設し、WaveshareボードはST7796のパネルミラー（両軸）で180度回転＋タッチ座標も両軸反転で追従。muse_uiのdisplay_rotation_syncはフック優先、無いボードはLVGL回転にフォールバック。

## §16 v1.3.5 字幕の英数字フォント差し替え（2026-12-06）
- 字幕・返信の基本フォントはLVGLのunscii-16（1bppのドット絵フォント）で、英数字だけドットが目立ち大きく見えた（日本語はJPフォントのフォールバックで滑らか）。
- 新フォント muse_font_caption_14（Montserrat Medium 14px/4bpp、ASCII＋Latin拡張＋記号類）を生成し、Kconfig `MUSE_CAPTION_FONT_SMOOTH` で字幕の基本フォントを差し替え（本ビルドで有効化）。レイアウト計算はフォント実測ベースのため構造変更なし。

## §17 v1.3.6 ステータス四隅表示（2026-12-12 本人依頼）
- 本人がリチウムイオンバッテリーを接続。画面左上に年月日・曜日・時刻、右上にバッテリー残量アイコン＋数値を常時表示する。
- 実装：Kconfig `MUSE_UI_STATUS_CORNERS`（muse_ui.c）。左上ラベル（マイクヒントアイコンを避けて x=40）は「2026年12月12日（土）01:45」形式、字幕フォント＋JPフォールバック。システム時刻（SNTP、UTC）に+9時間してJST表示、未同期（2025年未満）は空白。右上ラベルはLV_SYMBOL_BATTERY_*（残量で5段階、充電中はLV_SYMBOL_CHARGE）＋「85%」、20%未満・非充電時は赤字。どちらも既存の update_power()（1秒周期）で更新し、テキストが変わった時だけ再描画。残量はAXP2101の燃料計（muse_state_power()）で、電池なし（pct<0）は右上を空白にする。

## §18 v1.3.7 センサー4方向回転（2026-12-12 本人依頼）
- 本人が「逆さ回転が効かない＋縦持ちでも回転させたい」の両方を依頼。
- 逆さが効かなかった主因：orientation.c の軸マップ符号が両軸とも逆だった。加速度センサーは静止時に上向き軸へ+1gを出す（比力）ため、重力方向は生値の符号反転になる。gx=-x、gy=+y に修正（センサー+X=画面右、+Y=画面上という実装仮定自体は未検証のまま。実機で4方向の見え方を確認し、ずれていれば orient ログの生値からマップを確定する）。
- 4方向対応：muse_ui_set_display_rotation(bool) を degrees（0/90/180/270）化。ボードフック set_display_flip を set_display_rotation(int) に置換し、WaveshareボードはMADCTL（swap_xy＋mirror両軸）で4方向を切り替え、タッチ座標も方向ごとに再マップ。muse_uiは縦持ちでLVGL解像度を320×480へ切り替え（esp_lv_adapterのflushは座標をそのままdraw_bitmapへ渡すため成立）、写真AIキーボード等の固定サイズ部品も追従させる。パネル類は%サイズなので自動追従。キャプション帯256px・メーターは縦持ちでも収まる。
- 未検証：センサー実装軸の仮定、縦持ち時のレイアウト崩れ（設定画面等）、回転直後の描画残り。

## §19 v1.3.8 日時右上・回転調査・省電力・定期ニュース（2026-12-12 本人依頼）
- 日時表示を右上へ移動、バッテリーは左上（マイクアイコンの右）へ入れ替え。
- 加速度センサーと画面回転が合っていないとの報告。公式資料にIMU実装軸の記載がなく確定できないため、画面右下に生値デバッグ表示（x/y/z milli-g＋rot、CONFIG_MUSE_UI_ORIENT_DEBUG、weakシンボル muse_orient_debug 経由）を追加。4方向の持ち方で値を報告してもらい軸マップを確定する。確定後にデバッグ表示は外す。
- 省電力：既存の自動スリープ（既定120秒で画面消灯）＋Wi-Fiナップに加え、Waveshareボードに display_pause フック（esp_lv_adapter_pause/resume）を実装し、電池駆動・画面消灯時にLVGL停止＋CPUライトスリープが効くようにした。さらに main/power_idle.c：電池駆動（充電中・USB接続中を除く）で30分間眠り続けたら Deep Sleep へ移行、起床はBOOTボタン（再起動）。USB給電中は Deep Sleep しない。
- 定期ニュースつぶやき（CONFIG_HOMEHUB_NEWS_MURMUR）：毎時0分（7:00〜22:00 JST）にトップニュースの見出し3件をVOICEVOXで読み上げ。会話中・読み上げ中は10分間リトライ、電池駆動で眠っている間はスキップ（USB給電中は画面消灯でも話す）。
- 設定HTML（tools/gadget-settings.html）：Wi-Fi APを優先順に最大8件まで行追加で入力可能にし、「まとめて設定」ボタン（Wi-Fi→VOICEVOX→トークンの順、トークンは再起動するため最後）を追加。入力値はブラウザに保持され、旧形式（単一SSID）の保存も読み込める。設定スクリプト gadget_settings.py も複数AP＋非秘密値保持に対応済み（同日）。
- ソフトバージョン表示の修正（同日、本人の指摘）：バージョン文字列が未設定（PROJECT_VERなし）で表示が更新されていなかった。overlayに CONFIG_APP_PROJECT_VER_FROM_CONFIG=y／CONFIG_APP_PROJECT_VER="1.3.8" を追加し、settings_status・起動ログ・設定画面に反映。以後は版を上げるたびにoverlayのこの値を更新すること。再ビルド版MD5 4d41c6b9d73048bc6b9504ff746c130e。

## §20 v1.3.9 縦持ちミラー修正（2026-12-12 本人報告）
- 縦持ちでアイコン等が反転しているとの報告。原因はMADCTLのミラービット選択：横持ち基準（swap_xy=1、ミラーなし）はパネル本来座標では反射変換のため、縦持ち（swap_xy=0）ではミラービットがちょうど1つ必要で、両方／なしでは鏡像になる。右辺下（270）を mirror(true,false)、左辺下（90）を mirror(false,true) に修正。タッチ座標マップは現行のままで整合する（タッチ生座標のX軸がパネルと逆向きのため）。
- Deep Sleep移行を「電池駆動で眠ってから30分」→「10分」に短縮。画面消灯までの時間は本体設定の自動スリープ（ログでは600秒に設定されていた）に従う。
- 設定HTML不反映の真因も同日確定：接続リセット後の起動中に送った wifi_set が捨てられ、最後のトークンだけ届いていた。HTML側に応答待ち・再送・応答前の送信ボタン無効化を実装済み。
