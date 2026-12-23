# Waveshare 3.5-C のOTA更新（v1.3.20以降）

初期実装v1.3.17〜18はホスト検証のみ。実機で見つかったPSRAMスタックからの
フラッシュMMU操作を修正したv1.3.20以降を使用する。

## 構成

Gadgetの更新先は `ota_0` と `ota_2` で、両方4MB。`ota_1` のXiaozhiには書き込まない。
既存の全領域の位置とサイズを維持し、未使用だった `0xBE0000..0xFDFFFF` に `ota_2` を追加する。

| 領域 | オフセット | サイズ | 用途 |
|---|---:|---:|---|
| ota_0 | 0x20000 | 0x400000 | Gadget A |
| ota_1 | 0x420000 | 0x340000 | Xiaozhi（保持） |
| ota_2 | 0xBE0000 | 0x400000 | Gadget B |

初回はUSBで新しいパーティション表と対応ファームを導入する。以後は同じLANのブラウザー／Pythonから`.bin`のみ更新する。
更新APIはポート8080。キーを設定するまで更新要求を受け付けない。

## ビルドと署名鍵

```sh
. ~/esp/esp-idf-v6/export.sh
python3 waveshare-3.5-unified/tools/build_firmware.py --sdk-root /path/to/muse-gadget-mosaico
```

出力: `.local/firmware/muse-gadget.bin`、`partition-table.bin`、`SHA256SUMS`。
既定の署名鍵は `.local/signing/dev_signing_key.pem` に保持される。別の鍵を使った端末では、以後も同じ鍵を
`--signing-key /path/to/dev_signing_key.pem` で指定する。キーやバックアップはGitへ含めない。
署名が一致しないイメージは更新時の検証で失敗する。

## 初回USB導入

対象本体をGadgetで起動し、意図した本体のMACを確認して指定する。USB接続名だけで対象を判断しない。
Pythonに `esptool` と `pyserial` が必要（ESP-IDFのPython環境を使用できる）。

```sh
python3 waveshare-3.5-unified/tools/ota_bootstrap.py \
  --port /dev/cu.usbmodemXXXX --mac AA:BB:CC:DD:EE:FF
```

このツールは次を順番に実施する。

1. Gadgetからの応答と、実際のUSBチップのMACを確認。
2. 全16MBを `.local/backups/ota-bootstrap/` へ保存。
3. 元の8領域の構成が想定と一致し、追加OTA領域が全て未使用であることを確認。
4. `ota_0` のアプリを書き込み、検証。
5. OTA選択データ8KBを初期化し、`ota_0` を選ぶ状態にする。
6. 新しいパーティション表を書き込み、再起動。

アプリ領域数が2個から3個になると、以前の`ota_seq`の意味が変わるため、選択データの初期化が必要。
初期化した状態では新旧どちらの表でも`ota_0`から起動できる。
NVS、Xiaozhi本体、assets、apps、files、SDカードは書き換えない。
既に3領域の構成であればこのツールを再実行せず、OTAを使う。

## Wi-FiとOTAキー

既存の `gadget-settings.html` または `gadget_settings.py` でWi-Fiを設定する。
接続後、USBからキーを生成・保存する。保存ファイルは権限0600で作成され、キーを端末へ送る前にMACを照合する。

```sh
python3 waveshare-3.5-unified/tools/ota_update.py configure \
  --port /dev/cu.usbmodemXXXX --mac AA:BB:CC:DD:EE:FF \
  --key-file .local/ota-device.json
```

表示されたURLを開く。ブラウザーでは、対象MAC、保存ファイルの`token`、更新する`.bin`を入力する。
キーはURL・HTTP状態応答・通常のUSBログには含まれない。ローカルLANで使用するHTTP更新画面であり、公開ネットワークへ転送しない。

USBの `>ota_status` で機種、MAC、IP、現在のバージョン、更新先、初回導入状態を確認できる。
`>ota_token=<64桁の16進数>` はキーを変更するコマンド。設定済みキーの読み出しコマンドはない。

## 無線更新

```sh
python3 waveshare-3.5-unified/tools/ota_update.py update \
  .local/firmware/muse-gadget.bin --key-file .local/ota-device.json
```

IPが変わった場合は `--host http://新しいIP:8080` を追加する。
キー保存ファイルなしでも `--host` と `--mac` を指定でき、キーは対話入力する。

アップローダーはモデルとMACを確認してからバイナリを送り、再起動後はELFハッシュと起動確認状態を照合する。
ファイルはこの機種のOTA対応ビルドに限定し、サイズ・SHA-256・ESP-IDFのイメージ検証後に起動先を切り替える。
カメラの録画は停止・保存してから更新を始める。
途中切断や不正なファイルでは稼働中のアプリを保持する。

新しいアプリは、画面の更新が続き、更新サーバーが起動して30秒経過した後に確定する。
自動ロールバックには対応するブートローダーが必要。本ビルドでは `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` が有効で、初回導入時は既存ブートローダーの動作も確認する。
Museやインターネットへの接続はこの判定に使わない。起動に失敗した場合はESP-IDFのロールバックを使う。
[ESP-IDF v6.0.3 OTA仕様](https://docs.espressif.com/projects/esp-idf/en/v6.0.3/esp32s3/api-reference/system/ota.html)。

## 検証範囲

- ビルドとホストテストを実施。
- 実際のHTTP受信コードを模擬ソケット・模擬フラッシュで実行し、拒否条件、途中切断、検証失敗時の起動先維持、両方向の更新先を確認。
- 初回導入ツールのバックアップ順序、3回の書込先と順序、MAC不一致時の書込拒否を確認。
- ブラウザーのSHA-256はローカルHTTPでも動く実装を使い、既知ベクターとNodeのSHA-256に照合。
- v1.3.20でMAC照合・16MBバックアップ後のUSB初回導入を確認。
- Wi-Fi経由で3,543,040バイトを転送し、署名・イメージ検証後に `ota_0` から `ota_2` へ切り替えて起動。
  再接続、ELFハッシュ一致、PENDING_VERIFYから30秒後の有効化を確認。
- 2026-12-24、`ota_2` から `ota_0` への逆方向の更新も実機確認。
  続けてv1.3.21を `ota_0` から `ota_2` へ更新し、起動確定とハッシュ一致を確認した。
- 実機での意図的な起動失敗・ロールバックは未試験。対象デバイスの特定前には書き込まない。
