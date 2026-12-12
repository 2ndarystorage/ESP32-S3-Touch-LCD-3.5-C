/* Google Cloud Text-to-Speech provider: LINEAR16 16 kHz mono. */
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "cJSON.h"
#include "config_store.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "mbedtls/base64.h"
#include "mbedtls/platform_util.h"
#include "voice_player.h"

#define RESPONSE_LIMIT (1800 * 1024)
static const char *TAG = "link.xiao_tts_google";
/* Loaded on the NVS-safe caller's internal stack at startup. */
static char api_key[256];
bool xiao_tts_google_ready(void) {
    return config_get_str("google_tts_key", api_key, sizeof(api_key)) && api_key[0];
}
static uint32_t le32(const unsigned char *p) {
    return (uint32_t)p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}
static void speak_once(const char *text) {
    cJSON *req=cJSON_CreateObject();
    if (!req) return;
    cJSON *input=cJSON_AddObjectToObject(req,"input");
    cJSON *voice=cJSON_AddObjectToObject(req,"voice");
    cJSON *audio=cJSON_AddObjectToObject(req,"audioConfig");
    if (!input || !voice || !audio) { cJSON_Delete(req); return; }
    cJSON_AddStringToObject(input,"text",text);
    cJSON_AddStringToObject(voice,"languageCode","ja-JP");
    cJSON_AddStringToObject(voice,"name","ja-JP-Standard-A");
    cJSON_AddStringToObject(audio,"audioEncoding","LINEAR16");
    cJSON_AddNumberToObject(audio,"sampleRateHertz",16000);
    char *body=cJSON_PrintUnformatted(req); cJSON_Delete(req);
    if (!body) return;
    esp_http_client_config_t cfg={.url="https://texttospeech.googleapis.com/v1/text:synthesize",
        .crt_bundle_attach=esp_crt_bundle_attach, .timeout_ms=60000, .buffer_size=4096};
    esp_http_client_handle_t http=esp_http_client_init(&cfg);
    if (!http) { free(body); return; }
    esp_http_client_set_method(http,HTTP_METHOD_POST);
    esp_http_client_set_header(http,"Content-Type","application/json");
    esp_http_client_set_header(http,"x-goog-api-key",api_key);
    esp_err_t err=esp_http_client_open(http,strlen(body));
    if (err == ESP_OK && esp_http_client_write(http,body,strlen(body)) != (int)strlen(body)) err=ESP_FAIL;
    free(body);
    if (err != ESP_OK) { ESP_LOGW(TAG,"request failed: %s",esp_err_to_name(err)); goto done; }
    int64_t len=esp_http_client_fetch_headers(http);
    if (esp_http_client_get_status_code(http)!=200) { ESP_LOGW(TAG,"HTTP status %d",esp_http_client_get_status_code(http)); goto done; }
    if (len > RESPONSE_LIMIT) { ESP_LOGW(TAG,"response too large"); goto done; }
    size_t cap=len > 0 ? (size_t)len+1 : RESPONSE_LIMIT+1;
    char *json=heap_caps_malloc(cap,MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!json) { ESP_LOGW(TAG,"response allocation failed"); goto done; }
    size_t used=0;
    while (used < cap-1) {
        int n=esp_http_client_read(http,json+used,cap-1-used);
        if (n<=0) break;
        used+=(size_t)n;
    }
    json[used]='\0';
    if (!esp_http_client_is_complete_data_received(http)) { ESP_LOGW(TAG,"incomplete response"); free(json); goto done; }
    /* audioContent contains base64 only, so no escaped quote occurs. */
    char *field=strstr(json,"\"audioContent\"");
    char *value=field ? strchr(field,':') : NULL;
    value=value ? strchr(value,'"') : NULL;
    char *end=value ? strchr(++value,'"') : NULL;
    if (!end) { ESP_LOGW(TAG,"audioContent missing"); free(json); goto done; }
    size_t encoded=(size_t)(end-value), decoded=0, max=encoded/4*3+3;
    unsigned char *wav=heap_caps_malloc(max,MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!wav || mbedtls_base64_decode(wav,max,&decoded,(unsigned char *)value,encoded)!=0) {
        ESP_LOGW(TAG,"audio decode failed"); free(wav); free(json); goto done;
    }
    free(json);
    if (decoded < 44 || memcmp(wav,"RIFF",4) || memcmp(wav+8,"WAVE",4)) {
        ESP_LOGW(TAG,"invalid WAV"); free(wav); goto done;
    }
    size_t off=12; bool format_ok=false, played=false;
    while (off+8 <= decoded) {
        uint32_t chunk=le32(wav+off+4);
        if ((size_t)chunk > decoded-off-8) break;
        if (!memcmp(wav+off,"fmt ",4) && chunk>=16) {
            const unsigned char *f=wav+off+8;
            format_ok=f[0]==1 && f[1]==0 && f[2]==1 && f[3]==0 && le32(f+4)==16000 && f[14]==16 && f[15]==0;
        }
        if (!memcmp(wav+off,"data",4) && format_ok) {
            const unsigned char *p=wav+off+8;
            for (size_t i=0;i+1<chunk;) {
                int16_t samples[320]; size_t n=0;
                while (n<320 && i+1<chunk) { samples[n++]=(int16_t)((uint16_t)p[i] | (uint16_t)p[i+1]<<8); i+=2; }
                if (voice_player_write(samples,n)!=ESP_OK) break;
            }
            played=true; break;
        }
        off+=8+(size_t)chunk+(chunk&1);
    }
    if (!played) ESP_LOGW(TAG,"unsupported WAV format");
    else ESP_LOGI(TAG,"speech audio sent to player");
    free(wav);
done:
    esp_http_client_close(http); esp_http_client_cleanup(http);
}

/* Google Cloud TTS takes at most 5000 bytes of input per request, and a
 * response is capped above (RESPONSE_LIMIT): at 16 kHz LINEAR16 that cap is
 * roughly 40 seconds of speech. A long reply sent as one request therefore
 * failed outright - HTTP 400, or "response too large" - and played nothing
 * at all. Synthesize in segments of at most SEGMENT_MAX bytes of text
 * (about 20 seconds of speech each), cut at sentence ends where possible,
 * and play the segments back to back. */
#define SEGMENT_MAX 600

static size_t utf8_char_len(unsigned char c) {
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

/* Classify the character at text[i] (cl bytes long, i+cl <= total):
 * 2 = sentence end (。！？ ! ? newline), 1 = soft break (、 , space). */
static int break_class(const char *text, size_t total, size_t i, size_t cl) {
    unsigned char c = (unsigned char)text[i];
    if (cl == 1) {
        if (c == '\n' || c == '!' || c == '?') return 2;
        if (c == ' ' || c == ',') return 1;
        return 0;
    }
    if (cl == 3 && i + 3 <= total) {
        const unsigned char *p = (const unsigned char *)text + i;
        if (p[0] == 0xE3 && p[1] == 0x80 && p[2] == 0x82) return 2;  /* 。 */
        if (p[0] == 0xEF && p[1] == 0xBC && (p[2] == 0x81 || p[2] == 0x9F)) return 2;  /* ！ ？ */
        if (p[0] == 0xE3 && p[1] == 0x80 && p[2] == 0x81) return 1;  /* 、 */
    }
    return 0;
}

/* Copy the next segment starting at *pos into buf (SEGMENT_MAX + 1 bytes).
 * Returns the segment length, or 0 when nothing but blanks remain. */
static size_t next_segment(const char *text, size_t total, size_t *pos, char *buf) {
    size_t start = *pos;
    while (start < total && (text[start] == ' ' || text[start] == '\t' ||
                             text[start] == '\r' || text[start] == '\n')) start++;
    if (start >= total) { *pos = start; return 0; }
    if (total - start <= SEGMENT_MAX) {
        size_t n = total - start;
        memcpy(buf, text + start, n); buf[n] = '\0';
        *pos = total;
        return n;
    }
    size_t limit = start + SEGMENT_MAX, i = start, cut_sentence = 0, cut_soft = 0;
    while (i < limit) {
        size_t cl = utf8_char_len((unsigned char)text[i]);
        if (i + cl > limit) break;
        int bc = break_class(text, total, i, cl);
        i += cl;
        if (bc == 2) cut_sentence = i;
        else if (bc == 1) cut_soft = i;
    }
    size_t end = i;
    if (cut_sentence >= start + SEGMENT_MAX / 3) end = cut_sentence;
    else if (cut_soft >= start + SEGMENT_MAX / 3) end = cut_soft;
    size_t n = end - start;
    memcpy(buf, text + start, n); buf[n] = '\0';
    *pos = end;
    return n;
}

void xiao_tts_google_speak(const char *text) {
    if (!text || !*text) return;
    size_t total = strlen(text);
    if (total <= SEGMENT_MAX) { speak_once(text); return; }
    char *seg = heap_caps_malloc(SEGMENT_MAX + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!seg) { speak_once(text); return; }
    size_t pos = 0, n; int idx = 0;
    while ((n = next_segment(text, total, &pos, seg)) > 0) {
        ESP_LOGI(TAG, "segment %d: %u bytes of %u", ++idx, (unsigned)n, (unsigned)total);
        speak_once(seg);
    }
    free(seg);
}
