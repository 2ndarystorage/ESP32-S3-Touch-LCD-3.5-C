# iPhoneなしでニュースを読み上げる

本体がニュースRSSを取得し、Mac上のVOICEVOX Nemoで日本語音声を合成して、
本体のスピーカーで再生する。iPhone接続、Museのペアリング、クラウド音声APIキーは不要。
Macはログイン済み・起動中で、スリープしていないことが必要。

## Mac側

既存の展開済みVOICEVOX Nemo Engineの `run` を指定する。
外付けディスクのエンジンを使う場合は `--local-runtime` を付けると、
Macの `~/Library/Application Support/Waveshare35Voicevox/engine/` に実行用コピーを作る。
元のアプリ・モデル・設定は書き換えない。

```sh
python3 waveshare-3.5-unified/tools/voicevox_mac.py install \
  --engine /path/to/voicevox-nemo/run --local-runtime
python3 waveshare-3.5-unified/tools/voicevox_mac.py status
```

ログイン時の起動設定と、停止時に再起動する設定を登録する。
現在のMacでの起動は確認済み。Mac本体を再起動する試験は行っていない。

- 本体向けHTTP窓口: ポート50021。音声合成と音声一覧・バージョンだけを受け付ける。
- 音声エンジン: Mac内の `127.0.0.1:50122` で待ち受ける。
- Mac側の設定・ログ: `~/Library/Application Support/Waveshare35Voicevox/`。
- 元のJarvisで使うポート50121とは分けている。

```sh
python3 waveshare-3.5-unified/tools/voicevox_mac.py stop
python3 waveshare-3.5-unified/tools/voicevox_mac.py start
# 自動起動の登録を解除する（エンジンとログは残す）
python3 waveshare-3.5-unified/tools/voicevox_mac.py uninstall
```

## 本体側

v1.3.21以降を使用する。Macと同じLANへ接続し、USB設定コマンドでMacのIPを指定する。
Nemoの「女声1」の音声IDは `10005`。値は本体のNVSへ保存される。

```text
>vv_url=http://MacのLAN内IP:50021
>vv_speaker=10005
>vv_test
>news_speak
```

`vv_test` は短い日本語テスト、`news_speak` はトップニュース3件の読み上げをキューへ入れる。
通常はNEWS画面の読み上げ操作を使う。既存の毎時ニュースはJSTの7〜22時に動く。
MacのIPが変わったときは `vv_url` を更新する。

これはニュース・テキスト読み上げ用の構成。
チャットボットのSTT→応答→TTSには別途Muse等の会話先の設定が必要。

音声合成: VOICEVOX Nemo。音声を外部へ公開する場合は、利用するエンジンの規約とクレジット表示に従う。
