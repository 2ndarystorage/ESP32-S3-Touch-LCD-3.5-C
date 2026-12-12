/*
 * epaper_chat.h - e-Paper I2Cモジュールへのチャット表示 (発話と回答のログ)
 *
 * CONFIG_HOMEHUB_EPAPER_I2C_CHAT が有効なボードで、ボイスノートの
 * ユーザー発話 (STT 結果) と Muse の回答を、会話ログ形式で
 * 200x200 の e-Paper に表示する。描画は専用タスクが行い、
 * 呼び出し側 (音声・通信処理) はブロックしない。
 *
 * 注意: 発話・回答の本文はシリアルログに出力しない
 * (esp32/AGENTS.md の "Caller and reply text go to captions only,
 * never the log" に従う)。ログに出るのは件数とバイト数だけ。
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ブリッジとパネルを初期化し、描画タスクを起動する。起動時に 1 回だけ呼ぶ。
 * モジュールが応答しない場合はログを残して無効化する (post は無害になる)。 */
void epaper_chat_start(void);

/* チャットに 1 件追加する。from_user=true がユーザーの発話、
 * false が Muse の回答。text は UTF-8 (最大 1024 バイトで切り詰める)。
 * 内部でコピーするので、呼び出し側のバッファはすぐ解放してよい。 */
void epaper_chat_post(bool from_user, const char *text);

/* ヘッダー右側の状態表示 (ASCII のみ、13 文字まで)。NULL で消す。 */
void epaper_chat_set_status(const char *status_ascii);

#ifdef __cplusplus
}
#endif
