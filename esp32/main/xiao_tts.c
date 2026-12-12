/* Provider-independent TTS queue. The provider receives text and emits PCM
 * through voice_player; only xiao_tts_google.c knows the cloud API. */
#include "xiao_tts.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "voice_player.h"
#if CONFIG_HOMEHUB_EPAPER_I2C_CHAT
#include "epaper_chat.h"
#endif

extern bool xiao_tts_google_ready(void);
extern void xiao_tts_google_speak(const char *text);
static QueueHandle_t queue;
static atomic_int pending;
static const char *TAG = "link.xiao_tts";
static void speak_text(const char *text) {
#if CONFIG_HOMEHUB_EPAPER_I2C_CHAT
    if (epaper_chat_is_ready()) {
        char page[EPAPER_SPEECH_PAGE_BYTES];
        size_t offset = 0; unsigned total = 0;
        while (epaper_chat_next_page(text, &offset, page, sizeof(page))) total++;
        if (total > 1 || epaper_chat_reply_needs_page(text)) {
            uint32_t generation = voice_player_generation();
            uint32_t previous = voice_player_written_frames();
            offset = 0; unsigned number = 0;
            while (epaper_chat_next_page(text, &offset, page, sizeof(page))) {
                if (!voice_player_active() || voice_player_generation() != generation) break;
                uint32_t start = voice_player_written_frames();
                if (!epaper_chat_schedule_page(page, ++number, total, generation, start, previous))
                    ESP_LOGW(TAG, "display page %u/%u unavailable", number, total);
                ESP_LOGI(TAG, "speech page %u/%u: %u bytes", number, total, (unsigned)strlen(page));
                xiao_tts_google_speak(page);
                if (voice_player_written_frames() == start) {
                    ESP_LOGW(TAG, "speech page %u produced no audio", number);
                    break;
                }
                previous = start;
            }
            return;
        }
    }
#endif
    xiao_tts_google_speak(text);
}
static void worker(void *arg) {
    (void)arg;
    char *text;
    for (;;) {
        if (xQueueReceive(queue, &text, portMAX_DELAY) != pdTRUE) continue;
        speak_text(text);
        free(text);
        atomic_fetch_sub(&pending, 1);
    }
}
void xiao_tts_init(void) {
    if (!xiao_tts_google_ready()) { ESP_LOGW(TAG, "Google TTS key not configured"); return; }
    queue = xQueueCreate(16, sizeof(char *));
    if (!queue || xTaskCreateWithCaps(worker, "xiao_tts", 12288, NULL, 4, NULL,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        if (queue) vQueueDelete(queue);
        queue = NULL;
        ESP_LOGE(TAG, "TTS worker unavailable");
    }
}
bool xiao_tts_submit(const char *text) {
    if (!queue || !text || !*text) return false;
    char *copy = strdup(text);
    if (!copy) return false;
    atomic_fetch_add(&pending, 1);
    if (xQueueSend(queue, &copy, 0) != pdTRUE) {
        atomic_fetch_sub(&pending, 1); free(copy); return false;
    }
    return true;
}
bool xiao_tts_pending(void) { return atomic_load(&pending) > 0; }
