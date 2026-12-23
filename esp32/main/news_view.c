/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 * News browser data side. See news_view.h for the shape of it.
 *
 * Feeds: NHK's per-category RSS (cat0..cat7) for the core news
 * categories and Google News RSS (top stories and per-topic searches)
 * for the rest. Both are plain RSS 2.0, so one small scanner over
 * <item> blocks covers both: title, pubDate and description are the
 * only fields the panel shows. The scanner is deliberately forgiving
 * (string search, CDATA unwrap, entity decode, tag strip) rather than
 * a real XML parser; a malformed item is skipped, never fatal.
 */

#include "news_view.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "muse_state.h"
#include "muse_ui.h"
#if CONFIG_HOMEHUB_MEDIA_HUB
#include "speech_feed.h"
#endif

static const char *TAG = "news_view";

#define GNEWS "https://news.google.com/rss/search?hl=ja&gl=JP&ceid=JP:ja&q="

typedef struct {
    const char *name;
    const char *url;
} news_category_t;

static const news_category_t CATEGORIES[] = {
    { "トップニュース", "https://news.google.com/rss?hl=ja&gl=JP&ceid=JP:ja" },
    { "速報", "https://www3.nhk.or.jp/rss/news/cat0.xml" },
    { "社会", "https://www3.nhk.or.jp/rss/news/cat1.xml" },
    { "科学・医療", "https://www3.nhk.or.jp/rss/news/cat2.xml" },
    { "政治", "https://www3.nhk.or.jp/rss/news/cat3.xml" },
    { "経済", "https://www3.nhk.or.jp/rss/news/cat4.xml" },
    { "国際", "https://www3.nhk.or.jp/rss/news/cat5.xml" },
    { "スポーツ", "https://www3.nhk.or.jp/rss/news/cat6.xml" },
    { "文化・エンタメ", "https://www3.nhk.or.jp/rss/news/cat7.xml" },
    { "芸能", GNEWS "%E8%8A%B8%E8%83%BD" },
    { "AIニュース", GNEWS "AI+%E4%BA%BA%E5%B7%A5%E7%9F%A5%E8%83%BD" },
    { "ITニュース", GNEWS "%E3%83%86%E3%82%AF%E3%83%8E%E3%83%AD%E3%82%B8%E3%83%BC" },
    { "ガジェット", GNEWS "%E3%82%AC%E3%82%B8%E3%83%A3%E3%83%83%E3%83%88" },
    { "天気・防災", GNEWS "%E5%A4%A9%E6%B0%97+%E9%98%B2%E7%81%BD" },
    { "マーケット", GNEWS "%E6%A0%AA%E4%BE%A1+%E5%B8%82%E5%A0%B4" },
    { "暮らし", GNEWS "%E6%9A%AE%E3%82%89%E3%81%97" },
    { "グルメ", GNEWS "%E3%82%B0%E3%83%AB%E3%83%A1" },
    { "アニメ・ゲーム", GNEWS "%E3%82%A2%E3%83%8B%E3%83%A1+%E3%82%B2%E3%83%BC%E3%83%BC%E3%83%A0" },
    { "音楽", GNEWS "%E9%9F%B3%E6%A5%BD" },
    { "映画", GNEWS "%E6%98%A0%E7%94%BB" },
};
#define NEWS_CAT_COUNT ((int)(sizeof(CATEGORIES) / sizeof(CATEGORIES[0])))

#define NEWS_MAX_ITEMS 10
#define NEWS_TITLE_MAX 192
#define NEWS_BODY_MAX 640
#define NEWS_WHEN_MAX 40
#define NEWS_FETCH_MAX (256 * 1024)
#define NEWS_CACHE_TTL_US (10LL * 60 * 1000 * 1000)

typedef struct {
    char title[NEWS_TITLE_MAX];
    char body[NEWS_BODY_MAX];
    char when[NEWS_WHEN_MAX];
} news_item_t;

typedef struct {
    news_item_t items[NEWS_MAX_ITEMS];
    int count;
    int64_t fetched_us;
    bool ok;
} news_cache_t;

static news_cache_t *s_cache;   /* NEWS_CAT_COUNT entries, in PSRAM */

typedef struct {
    int event;
    int index;
} news_msg_t;

/* Internal event, past the muse_ui news events: speak the murmur. */
#define NEWS_EV_MURMUR 100

static QueueHandle_t s_queue;

bool news_view_speak_headlines(void)
{
#if CONFIG_HOMEHUB_MEDIA_HUB
    if (!s_queue) return false;
    news_msg_t msg = { .event = NEWS_EV_MURMUR, .index = -1 };
    return xQueueSend(s_queue, &msg, 0) == pdTRUE;
#else
    return false;
#endif
}

typedef enum {
    VIEW_CATS,
    VIEW_ITEMS,
    VIEW_DETAIL,
} news_view_state_t;

static news_view_state_t s_state;
static int s_cat = -1;
static int s_item = -1;

/* ---- text cleaning -------------------------------------------------- */

/* Decode the handful of entities RSS feeds actually use, in place.
 * Numeric references are dropped except &#39;. */
static void decode_entities(char *s)
{
    char *r = s, *w = s;
    while (*r) {
        if (*r == '&') {
            if (strncmp(r, "&amp;", 5) == 0) { *w++ = '&'; r += 5; continue; }
            if (strncmp(r, "&lt;", 4) == 0) { *w++ = '<'; r += 4; continue; }
            if (strncmp(r, "&gt;", 4) == 0) { *w++ = '>'; r += 4; continue; }
            if (strncmp(r, "&quot;", 6) == 0) { *w++ = '"'; r += 6; continue; }
            if (strncmp(r, "&apos;", 6) == 0) { *w++ = '\''; r += 6; continue; }
            if (strncmp(r, "&#39;", 5) == 0) { *w++ = '\''; r += 5; continue; }
            if (strncmp(r, "&nbsp;", 6) == 0) { *w++ = ' '; r += 6; continue; }
        }
        *w++ = *r++;
    }
    *w = '\0';
}

/* Strip HTML tags and collapse whitespace runs to one space, in place. */
static void strip_tags_collapse(char *s)
{
    char *r = s, *w = s;
    bool in_tag = false, last_space = true;   /* trims the lead too */
    while (*r) {
        char c = *r++;
        if (c == '<') { in_tag = true; continue; }
        if (c == '>') { in_tag = false; continue; }
        if (in_tag) continue;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!last_space) { *w++ = ' '; last_space = true; }
            continue;
        }
        *w++ = c;
        last_space = false;
    }
    *w = '\0';
    if (w > s && w[-1] == ' ') w[-1] = '\0';   /* trailing space */
}

static void copy_trunc(char *dst, size_t cap, const char *src, size_t len)
{
    if (len >= cap) len = cap - 1;
    /* Do not split a UTF-8 sequence at the cut. */
    while (len > 0 && (src[len] & 0xC0) == 0x80) len--;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

/* Extract the text of the first <tag>...</tag> inside [begin, end).
 * Unwraps CDATA. Returns false when the tag is absent. */
static bool extract_tag(const char *begin, const char *end, const char *tag,
                        char *out, size_t cap)
{
    char open[24];
    snprintf(open, sizeof(open), "<%s>", tag);
    const char *p = strstr(begin, open);
    if (!p || p >= end) {
        snprintf(open, sizeof(open), "<%s ", tag);
        p = strstr(begin, open);
        if (!p || p >= end) return false;
        p = strchr(p, '>');
        if (!p || p >= end) return false;
        p++;
    } else {
        p += strlen(open);
    }
    char close[24];
    snprintf(close, sizeof(close), "</%s>", tag);
    const char *q = strstr(p, close);
    if (!q || q > end) q = end;
    if (strncmp(p, "<![CDATA[", 9) == 0) {
        p += 9;
        const char *c = strstr(p, "]]>");
        if (c && c < q) q = c;
    }
    copy_trunc(out, cap, p, (size_t)(q - p));
    return true;
}

/* "Mon, 01 Dec 2026 00:30:00 +0900" -> "01 Dec 2026 00:30". */
static void format_when(const char *pubdate, char *out, size_t cap)
{
    const char *p = strchr(pubdate, ',');
    p = p ? p + 2 : pubdate;
    copy_trunc(out, cap, p, 17);
}

/* ---- feed fetch and parse ------------------------------------------- */

static bool fetch_url(const char *url, char **out_buf, size_t *out_len)
{
    char *buf = heap_caps_malloc(NEWS_FETCH_MAX + 1, MALLOC_CAP_SPIRAM);
    if (!buf) return false;
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = 15000,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .user_agent = "Mozilla/5.0 (ESP32S3; MuseGadget news)",
        .buffer_size = 4096,
    };
    esp_http_client_handle_t http = esp_http_client_init(&cfg);
    if (!http) {
        heap_caps_free(buf);
        return false;
    }
    bool ok = false;
    if (esp_http_client_open(http, 0) == ESP_OK) {
        esp_http_client_fetch_headers(http);
        int status = esp_http_client_get_status_code(http);
        size_t have = 0;
        int n;
        while (have < NEWS_FETCH_MAX &&
               (n = esp_http_client_read(http, buf + have,
                                         NEWS_FETCH_MAX - have)) > 0) {
            have += (size_t)n;
        }
        buf[have] = '\0';
        ok = status == 200 && have > 0;
        *out_buf = buf;
        *out_len = have;
    }
    esp_http_client_cleanup(http);
    if (!ok) heap_caps_free(buf);
    return ok;
}

static void parse_feed(char *xml, news_cache_t *cache)
{
    cache->count = 0;
    const char *p = xml;
    while (cache->count < NEWS_MAX_ITEMS) {
        const char *item = strstr(p, "<item");
        if (!item) break;
        const char *item_end = strstr(item, "</item>");
        if (!item_end) break;
        news_item_t *it = &cache->items[cache->count];
        char raw_when[64] = "";
        if (extract_tag(item, item_end, "title", it->title,
                        sizeof(it->title))) {
            extract_tag(item, item_end, "description", it->body,
                        sizeof(it->body));
            extract_tag(item, item_end, "pubDate", raw_when,
                        sizeof(raw_when));
            decode_entities(it->title);
            strip_tags_collapse(it->title);
            decode_entities(it->body);
            strip_tags_collapse(it->body);
            /* Google News descriptions lead with the headline again;
             * drop a body that adds nothing over the title. */
            if (it->body[0] &&
                strncmp(it->body, it->title, strlen(it->title)) == 0 &&
                strlen(it->body) <= strlen(it->title) + 2) {
                it->body[0] = '\0';
            }
            format_when(raw_when, it->when, sizeof(it->when));
            if (it->title[0]) cache->count++;
        }
        p = item_end + 7;
    }
}

static bool category_fresh(int cat)
{
    news_cache_t *c = &s_cache[cat];
    return c->ok && c->count > 0 &&
           esp_timer_get_time() - c->fetched_us < NEWS_CACHE_TTL_US;
}

static bool fetch_category(int cat)
{
    char *xml = NULL;
    size_t len = 0;
    if (!fetch_url(CATEGORIES[cat].url, &xml, &len)) {
        ESP_LOGW(TAG, "fetch failed: %s", CATEGORIES[cat].name);
        return false;
    }
    parse_feed(xml, &s_cache[cat]);
    heap_caps_free(xml);
    s_cache[cat].ok = s_cache[cat].count > 0;
    s_cache[cat].fetched_us = esp_timer_get_time();
    ESP_LOGI(TAG, "%s: %d items", CATEGORIES[cat].name,
             s_cache[cat].count);
    return s_cache[cat].ok;
}

/* ---- panel driving ---------------------------------------------------- */

static void show_categories(void)
{
    const char *names[NEWS_CAT_COUNT];
    for (int i = 0; i < NEWS_CAT_COUNT; i++) names[i] = CATEGORIES[i].name;
    s_state = VIEW_CATS;
    muse_ui_news_show_list("ニュース", names, NEWS_CAT_COUNT, false);
}

static void show_items(int cat)
{
    news_cache_t *c = &s_cache[cat];
    const char *titles[NEWS_MAX_ITEMS];
    for (int i = 0; i < c->count; i++) titles[i] = c->items[i].title;
    s_state = VIEW_ITEMS;
    muse_ui_news_show_list(CATEGORIES[cat].name, titles, c->count, true);
}

static void show_detail(int cat, int idx)
{
    news_item_t *it = &s_cache[cat].items[idx];
    char body[NEWS_WHEN_MAX + NEWS_BODY_MAX + 8];
    if (it->body[0]) {
        snprintf(body, sizeof(body), "%s\n\n%s", it->when, it->body);
    } else {
        snprintf(body, sizeof(body), "%s", it->when);
    }
    s_state = VIEW_DETAIL;
    muse_ui_news_show_text(it->title, body, true);
}

static void open_category(int cat)
{
    s_cat = cat;
    if (category_fresh(cat)) {
        show_items(cat);
        return;
    }
    muse_ui_news_show_text(CATEGORIES[cat].name, "読み込み中…", true);
    if (fetch_category(cat)) {
        show_items(cat);
    } else {
        muse_ui_news_show_text(CATEGORIES[cat].name,
                               "取得に失敗しました。\n"
                               "Wi-Fi接続を確認して、もう一度お試しください。",
                               true);
        s_state = VIEW_ITEMS;   /* back returns to the category list */
    }
}

/* ---- read-aloud (media hub) ------------------------------------------- */

#if CONFIG_HOMEHUB_MEDIA_HUB
#define SPEAK_MAX_TEXTS 40
#define SPEAK_TEXT_MAX 1024

/* Feed one category's headlines (or a single item) to VOICEVOX via
 * the shared speech feeder. Runs on the news task; the feeder copies
 * the texts, so the scratch block is freed on return. */
static void speak_items(int cat, int only_item)
{
    news_cache_t *c = &s_cache[cat];
    char *block = heap_caps_malloc(SPEAK_MAX_TEXTS * SPEAK_TEXT_MAX,
                                   MALLOC_CAP_SPIRAM);
    if (!block) return;
    const char *texts[SPEAK_MAX_TEXTS];
    int n = 0;
    char *w = block;
    snprintf(w, SPEAK_TEXT_MAX, "%sのニュースです。", CATEGORIES[cat].name);
    texts[n++] = w;
    w += SPEAK_TEXT_MAX;
    for (int i = 0; i < c->count && n < SPEAK_MAX_TEXTS; i++) {
        if (only_item >= 0 && i != only_item) continue;
        news_item_t *it = &c->items[i];
        if (it->body[0]) {
            snprintf(w, SPEAK_TEXT_MAX, "%s。%s", it->title, it->body);
        } else {
            snprintf(w, SPEAK_TEXT_MAX, "%s。", it->title);
        }
        texts[n++] = w;
        w += SPEAK_TEXT_MAX;
    }
    if (n > 1) {
        speech_feed_play(texts, n, NULL, NULL);
    }
    heap_caps_free(block);
}

/* The day's key categories in order: breaking, AI, entertainment,
 * economy, IT. Each is fetched first when its cache is stale. */
static void speak_highlights(void)
{
    static const int cats[] = { 1, 10, 9, 5, 11 };
    for (size_t i = 0; i < sizeof(cats) / sizeof(cats[0]); i++) {
        if (!category_fresh(cats[i])) {
            fetch_category(cats[i]);
        }
    }
    /* One combined list, so the five categories play back to back. */
    char *block = heap_caps_malloc(SPEAK_MAX_TEXTS * SPEAK_TEXT_MAX,
                                   MALLOC_CAP_SPIRAM);
    if (!block) return;
    const char *texts[SPEAK_MAX_TEXTS];
    int n = 0;
    char *w = block;
    for (size_t ci = 0; ci < sizeof(cats) / sizeof(cats[0]); ci++) {
        news_cache_t *c = &s_cache[cats[ci]];
        if (c->count == 0) continue;
        if (n >= SPEAK_MAX_TEXTS) break;
        snprintf(w, SPEAK_TEXT_MAX, "%sのニュースです。",
                 CATEGORIES[cats[ci]].name);
        texts[n++] = w;
        w += SPEAK_TEXT_MAX;
        for (int i = 0; i < c->count && n < SPEAK_MAX_TEXTS; i++) {
            news_item_t *it = &c->items[i];
            if (it->body[0]) {
                snprintf(w, SPEAK_TEXT_MAX, "%s。%s", it->title, it->body);
            } else {
                snprintf(w, SPEAK_TEXT_MAX, "%s。", it->title);
            }
            texts[n++] = w;
            w += SPEAK_TEXT_MAX;
        }
    }
    if (n > 0) {
        speech_feed_play(texts, n, NULL, NULL);
    }
    heap_caps_free(block);
}

/* The periodic murmur: a short spoken digest, the top category's
 * first few headlines only. */
#define MURMUR_HEADLINES 3

static void speak_murmur(void)
{
    if (!category_fresh(0)) {
        fetch_category(0);
    }
    news_cache_t *c = &s_cache[0];
    if (c->count == 0) return;
    char *block = heap_caps_malloc((MURMUR_HEADLINES + 1) * SPEAK_TEXT_MAX,
                                   MALLOC_CAP_SPIRAM);
    if (!block) return;
    const char *texts[MURMUR_HEADLINES + 1];
    int n = 0;
    char *w = block;
    snprintf(w, SPEAK_TEXT_MAX, "ニュースです。");
    texts[n++] = w;
    w += SPEAK_TEXT_MAX;
    for (int i = 0; i < c->count && i < MURMUR_HEADLINES; i++) {
        snprintf(w, SPEAK_TEXT_MAX, "%s。", c->items[i].title);
        texts[n++] = w;
        w += SPEAK_TEXT_MAX;
    }
    speech_feed_play(texts, n, NULL, NULL);
    heap_caps_free(block);
}

static void handle_speak(void)
{
    if (speech_feed_active()) {
        speech_feed_stop();
        return;
    }
    if (s_state == VIEW_DETAIL && s_cat >= 0 && s_item >= 0) {
        speak_items(s_cat, s_item);
    } else if (s_state == VIEW_ITEMS && s_cat >= 0) {
        if (!category_fresh(s_cat)) fetch_category(s_cat);
        speak_items(s_cat, -1);
    } else {
        speak_highlights();
    }
}
#endif /* CONFIG_HOMEHUB_MEDIA_HUB */

static void news_task(void *arg)
{
    (void)arg;
    news_msg_t msg;
    while (true) {
        if (xQueueReceive(s_queue, &msg, portMAX_DELAY) != pdTRUE) continue;
        switch (msg.event) {
        case MUSE_UI_NEWS_EV_OPEN:
            show_categories();
            break;
        case MUSE_UI_NEWS_EV_CLOSE:
            s_state = VIEW_CATS;
            s_cat = -1;
            break;
        case MUSE_UI_NEWS_EV_BACK:
            if (s_state == VIEW_DETAIL && s_cat >= 0) {
                show_items(s_cat);
            } else if (s_state == VIEW_ITEMS) {
                show_categories();
            }
            break;
        case MUSE_UI_NEWS_EV_ITEM:
            if (s_state == VIEW_CATS && msg.index >= 0 &&
                msg.index < NEWS_CAT_COUNT) {
                open_category(msg.index);
            } else if (s_state == VIEW_ITEMS && s_cat >= 0 &&
                       msg.index >= 0 &&
                       msg.index < s_cache[s_cat].count) {
                s_item = msg.index;
                show_detail(s_cat, msg.index);
            }
            break;
#if CONFIG_HOMEHUB_MEDIA_HUB
        case MUSE_UI_NEWS_EV_SPEAK:
            handle_speak();
            break;
        case NEWS_EV_MURMUR:
            if (!speech_feed_active()) {
                speak_murmur();
            }
            break;
#endif
        default:
            break;
        }
    }
}

static void on_news_event(muse_ui_news_event_t event, int index)
{
    if (!s_queue) return;
    news_msg_t msg = { .event = (int)event, .index = index };
    xQueueSend(s_queue, &msg, 0);
}

#if CONFIG_HOMEHUB_NEWS_MURMUR
/* Hourly, on the hour (JST), 07:00-22:00: murmur the top headlines.
 * Skipped while a conversation or read-aloud is running (retried for
 * ten minutes), and while asleep on battery, so it never drains the
 * battery or talks over the user. On USB power it speaks even with
 * the screen dark. */
#define MURMUR_FIRST_HOUR 7
#define MURMUR_LAST_HOUR 22

static void murmur_task(void *arg)
{
    (void)arg;
    int done_day = -1, done_hour = -1;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(20000));
        time_t now = time(NULL);
        if (now < 1735689600) continue;   /* clock not set yet */
        time_t jst = now + 9 * 3600;
        struct tm tm;
        gmtime_r(&jst, &tm);
        if (tm.tm_hour < MURMUR_FIRST_HOUR || tm.tm_hour > MURMUR_LAST_HOUR
            || tm.tm_min >= 10
            || (tm.tm_yday == done_day && tm.tm_hour == done_hour)) {
            continue;
        }
        muse_power_t p = muse_state_power();
        if (muse_state_asleep() && muse_state_on_battery() && !p.charging) {
            done_day = tm.tm_yday;   /* resting: not this hour */
            done_hour = tm.tm_hour;
            continue;
        }
        if (speech_feed_active()
            || muse_state_mode(NULL) != MUSE_MODE_IDLE) {
            continue;   /* busy: try again within the ten minutes */
        }
        done_day = tm.tm_yday;
        done_hour = tm.tm_hour;
        ESP_LOGI(TAG, "hourly news murmur");
        news_msg_t msg = { .event = NEWS_EV_MURMUR, .index = -1 };
        xQueueSend(s_queue, &msg, 0);
    }
}
#endif /* CONFIG_HOMEHUB_NEWS_MURMUR */

void news_view_start(void)
{
    s_cache = heap_caps_calloc(NEWS_CAT_COUNT, sizeof(news_cache_t),
                               MALLOC_CAP_SPIRAM);
    s_queue = xQueueCreate(8, sizeof(news_msg_t));
    if (!s_cache || !s_queue) {
        ESP_LOGE(TAG, "alloc failed");
        return;
    }
    muse_ui_news_set_callback(on_news_event);
    if (xTaskCreate(news_task, "news_view", 8192, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "task create failed");
    }
#if CONFIG_HOMEHUB_NEWS_MURMUR
    if (xTaskCreateWithCaps(murmur_task, "news_murmur", 3072, NULL, 2, NULL,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "murmur task create failed");
    }
#endif
}
