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
 * PhotoDongle-compatible photo receive for the Muse gadget
 * (waveshare-gadget-media DESIGN.md section 3.2, Phase 2).
 *
 * The wire protocol and the receive-task structure follow
 * esp-mosaico-photo (main/ble_photo.c), which interoperates with the
 * PhotoDongle iPhone app:
 *
 *   service FFF0, CTRL FFF1 (write), DATA FFF2 (write / write-no-rsp),
 *   STAT FFF3 (read / notify, 21 bytes, same layout and state/error
 *   codes as esp-mosaico-photo's app_state.h).
 *
 * Differences from the Mosaico firmware:
 *   - No own NimBLE stack: the service rides on Home Link's BLE server
 *     as part of the companion registration (ble_server_set_companion),
 *     next to Muse's phone-setup service. Link keeps owning advertising
 *     (as "MuseGadget-XXXXXX"), GAP and the connection; this file only
 *     adds the service definition and a chained GAP handler.
 *   - JPEG only. The legacy raw-frame BEGIN and the RAW type are
 *     refused (the panel is 480x320, not the Mosaico's 480x480).
 *   - Storage is the SD card (SDMMC 1-bit) mounted at /sdcard, files in
 *     /media/photos/IMG_###.jpg, instead of the internal FAT partition.
 *   - A received photo is decoded with the ROM TJpgDec (as in
 *     image_fetch.c) and drawn through muse_ui_image_draw(), the
 *     display.draw_url path: it covers the face until a tap, a talk or
 *     the menu dismisses it.
 *
 * Threading matches the Mosaico design: the GATT access callbacks only
 * copy writes into heap messages and post them to a queue; the receive
 * task is the only place that touches the SD card, the decoder and the
 * display.
 *
 * Photo frame screen (DESIGN.md section 3.3, added on top): a small
 * button in the bottom-left corner of the Muse screen (registered
 * through muse_ui_frame_button_set()) enters a full-screen frame
 * that slides through the stored photos with a clock (HH:MM and the
 * date) overlaid; in the frame the same button, now labelled "Muse",
 * leaves it. A second button in the bottom-right corner switches
 * between the slideshow and a thumbnail grid of the stored photos
 * (tap a thumbnail for a full-screen view, tap that to come back).
 * Taps on the photo itself arrive with coordinates through the UI's
 * tap overlay (muse_ui_tap_overlay_set()): in the slideshow a tap
 * advances the photo, a tap on the clock cycles its pattern
 * (digital / analog, kept in NVS). The callbacks only post messages
 * here; the receive task runs the frame: its queue wait has a short
 * timeout that drives the slideshow and the clock, keeping every
 * SD/decoder/display access on this one task.
 *
 * The frame's clock reads the system time, so photo_rx_start() also
 * starts SNTP (epaper_clock_start(), the e-paper clock's
 * esp_netif_sntp setup): once Wi-Fi has an address the clock sets
 * itself even before the link provides a time.
 */

#include "photo_rx.h"
#include "camera_image.h"
#include "gallery_image.h"

#include <dirent.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_rom_crc.h"
#include "esp_vfs_fat.h"
#include "nvs.h"

#include "driver/sdmmc_host.h"
#include "rom/tjpgd.h"
#include "sdmmc_cmd.h"

#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "os/os_mbuf.h"

#include "epaper_clock.h"
#if CONFIG_HOMEHUB_WEATHER
#include "weather.h"
#endif
#if CONFIG_HOMEHUB_MEDIA_HUB
#include "esp_timer.h"
#include "muse_audio.h"
#include "orientation.h"
#endif
#include "muse_link.h"
#include "muse_state.h"
#include "muse_ui.h"
#include "pixel_font.h"

static const char *TAG = "photo_rx";

#define SVC_UUID  0xFFF0
#define CTRL_UUID 0xFFF1
#define DATA_UUID 0xFFF2
#define STAT_UUID 0xFFF3

#define JPEG_MAX_BYTES   (1536 * 1024)
#define STAT_LEN         21
#define STAT_NOTIFY_STEP (4 * 1024) /* notify every 4 KiB received */

/* CTRL opcodes (esp-mosaico-photo DESIGN.md section 4) */
#define OP_BEGIN    0x01
#define OP_COMMIT   0x02
#define OP_SETTINGS 0x03
#define OP_CLEAR    0x04
#define OP_NEXT     0x05
#define OP_ABORT    0x0A
#define OP_PREV     0x0B

/* File types in BEGIN (esp-mosaico-photo storage.h; types 2..5 are
 * this firmware's media hub extensions) */
#define XFER_TYPE_RAW   0
#define XFER_TYPE_JPEG  1
#define XFER_TYPE_MP3   2   /* -> /media/music/MP3_###.mp3 */
#define XFER_TYPE_MJPEG 3   /* -> /media/videos/VID_###.mjpeg */
#define XFER_TYPE_WAV   4   /* -> /media/videos/VID_###.wav (soundtrack) */
#define XFER_TYPE_TEXT  5   /* -> /media/texts/TXT_###.txt */

#define MP3_MAX_BYTES   (24 * 1024 * 1024)
#define MJPEG_MAX_BYTES (64 * 1024 * 1024)
#define WAV_MAX_BYTES   (16 * 1024 * 1024)
#define TEXT_MAX_BYTES  (256 * 1024)

/* STAT state byte (esp-mosaico-photo app_state.h) */
enum {
    PHOTO_SHOWING = 0,
    PHOTO_RECEIVING = 1,
    PHOTO_ERROR = 2,
    PHOTO_DECODING = 5,
};

/* STAT error byte (esp-mosaico-photo app_state.h) */
enum {
    PHOTO_ERR_NONE = 0,
    PHOTO_ERR_CRC = 1,
    PHOTO_ERR_SIZE = 2,
    PHOTO_ERR_DECODE = 3,
    PHOTO_ERR_FULL = 4,
    PHOTO_ERR_FORMAT = 5,
};

/* SD card: SDMMC 1-bit, the Waveshare ESP32-S3-Touch-LCD-3.5 wiring. */
#define SD_MOUNT_POINT "/sdcard"
#define SD_PIN_CLK     GPIO_NUM_11
#define SD_PIN_CMD     GPIO_NUM_10
#define SD_PIN_D0      GPIO_NUM_9
#define PHOTOS_DIR     SD_MOUNT_POINT "/media/photos"
#define RECV_TMP_PATH  PHOTOS_DIR "/recv.tmp"
#define MUSIC_DIR      SD_MOUNT_POINT "/media/music"
#define MUSIC_TMP_PATH MUSIC_DIR "/recv.tmp"
#define VIDEOS_DIR     SD_MOUNT_POINT "/media/videos"
#define VIDEO_TMP_PATH VIDEOS_DIR "/recv.tmp"
#define WAV_TMP_PATH   VIDEOS_DIR "/recv_wav.tmp"
#define TEXTS_DIR      SD_MOUNT_POINT "/media/texts"
#define TEXT_TMP_PATH  TEXTS_DIR "/recv.tmp"

/* ---------------- shared state (STAT) ---------------------------- */

typedef struct {
    uint8_t state;
    uint8_t err;
    uint32_t recv_bytes;
    uint32_t total_bytes;
    uint16_t photo_count;
    uint16_t current_num;
    uint16_t interval_s;
    uint8_t order;
    uint8_t scale;
} pr_state_t;

static pr_state_t s_state = {
    .state = PHOTO_SHOWING,
    .interval_s = 10,
};
static SemaphoreHandle_t s_state_lock;

static void state_update(void (*fn)(pr_state_t *st, void *arg), void *arg)
{
    xSemaphoreTake(s_state_lock, portMAX_DELAY);
    fn(&s_state, arg);
    xSemaphoreGive(s_state_lock);
}

static void state_snapshot(pr_state_t *out)
{
    xSemaphoreTake(s_state_lock, portMAX_DELAY);
    *out = s_state;
    xSemaphoreGive(s_state_lock);
}

static void fn_set_state(pr_state_t *st, void *arg)
{
    st->state = (uint8_t)(uintptr_t)arg;
    if (st->state != PHOTO_ERROR) {
        st->err = PHOTO_ERR_NONE;
    }
}

static void fn_set_error(pr_state_t *st, void *arg)
{
    st->state = PHOTO_ERROR;
    st->err = (uint8_t)(uintptr_t)arg;
}

static void fn_progress(pr_state_t *st, void *arg)
{
    const uint32_t *v = arg;
    st->recv_bytes = v[0];
    st->total_bytes = v[1];
}

static void set_state(uint8_t state)
{
    state_update(fn_set_state, (void *)(uintptr_t)state);
}

static void set_error(uint8_t err)
{
    state_update(fn_set_error, (void *)(uintptr_t)err);
    ESP_LOGW(TAG, "error %u", err);
}

static void set_progress(uint32_t recv, uint32_t total)
{
    uint32_t v[2] = { recv, total };
    state_update(fn_progress, v);
}

/* ---------------- message queue (callbacks -> receive task) ------ */

typedef enum {
    MSG_CTRL,
    MSG_DATA,
    MSG_CONNECTED,
    MSG_DISCONNECTED,
    MSG_FRAME_TOGGLE,   /* the corner button was tapped (LVGL task) */
    MSG_LIST_BTN,       /* the bottom-right button was tapped (LVGL task) */
    MSG_TAP,            /* tap overlay: data is x/y as u16 LE pairs */
    MSG_MEDIA_VIDEO,    /* APPS panel video event: data is ev + index */
    MSG_MEDIA_TIMER,    /* APPS panel timer event: data is ev + index */
    MSG_VIDEO_TAP,      /* a tap while a video plays: stop it */
    MSG_SHOW_PHOTO,     /* camera preview: data is the saved path */
    MSG_CAMERA_BEGIN,
    MSG_GALLERY_START,
    MSG_OPEN_FOLDER,    /* open the photo folder grid */
} msg_type_t;

typedef struct {
    msg_type_t type;
    uint16_t len;
    uint8_t data[];
} rx_msg_t;

static QueueHandle_t s_queue;

static bool post_msg(msg_type_t type, const uint8_t *data, uint16_t len)
{
    rx_msg_t *m = malloc(sizeof(rx_msg_t) + (len ? len : 1));
    if (m == NULL) {
        return false;
    }
    m->type = type;
    m->len = len;
    if (len > 0 && data != NULL) {
        memcpy(m->data, data, len);
    }
    if (xQueueSend(s_queue, &m, 0) != pdTRUE) {
        free(m);
        return false;
    }
    return true;
}

/* ---------------- connection / STAT notify ----------------------- */

static uint16_t s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_stat_val_handle;

static void build_stat(uint8_t p[STAT_LEN])
{
    pr_state_t st;
    state_snapshot(&st);
    memset(p, 0, STAT_LEN);
    /* PhotoDongle-compatible head (9 bytes) */
    p[0] = st.state;
    p[1] = (uint8_t)(st.photo_count & 0xFF);
    p[2] = (uint8_t)(st.photo_count >> 8);
    p[3] = (uint8_t)(st.current_num & 0xFF);
    p[4] = (uint8_t)(st.current_num >> 8);
    p[5] = (uint8_t)(st.interval_s & 0xFF);
    p[6] = (uint8_t)(st.interval_s >> 8);
    p[7] = st.order;
    p[8] = st.scale;
    /* esp-mosaico-photo extension tail */
    uint32_t free_kb = 0;
    uint64_t total = 0, freeb = 0;
    if (esp_vfs_fat_info(SD_MOUNT_POINT, &total, &freeb) == ESP_OK) {
        free_kb = (uint32_t)(freeb / 1024);
    }
    p[9] = (uint8_t)(st.recv_bytes & 0xFF);
    p[10] = (uint8_t)((st.recv_bytes >> 8) & 0xFF);
    p[11] = (uint8_t)((st.recv_bytes >> 16) & 0xFF);
    p[12] = (uint8_t)((st.recv_bytes >> 24) & 0xFF);
    p[13] = (uint8_t)(free_kb & 0xFF);
    p[14] = (uint8_t)((free_kb >> 8) & 0xFF);
    p[15] = (uint8_t)((free_kb >> 16) & 0xFF);
    p[16] = (uint8_t)((free_kb >> 24) & 0xFF);
    p[17] = st.err;
    /* p[18..20] reserved, zero */
}

static void notify_stat(void)
{
    if (s_conn_handle == BLE_HS_CONN_HANDLE_NONE) {
        return;
    }
    uint8_t p[STAT_LEN];
    build_stat(p);
    struct os_mbuf *om = ble_hs_mbuf_from_flat(p, sizeof(p));
    if (om != NULL) {
        ble_gatts_notify_custom(s_conn_handle, s_stat_val_handle, om);
    }
}

/* ---------------- settings (NVS) --------------------------------- */

#define NVS_NS "photoframe"
static bool s_gallery_home;
static bool s_gallery_booted;
static char (*s_frame_paths)[192];
static int s_gallery_portrait;

/* Frame clock patterns, cycled by tapping the clock and kept in NVS
 * with the other frame settings. */
enum {
    CLOCK_PATTERN_DIGITAL = 0,
    CLOCK_PATTERN_ANALOG = 1,
};
static uint8_t s_clock_pattern = CLOCK_PATTERN_DIGITAL;

static void settings_load(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    uint8_t gallery=0;
    if (nvs_get_u8(h,"gallery",&gallery)==ESP_OK) s_gallery_home=gallery!=0;
    uint16_t iv = 0;
    uint8_t order = 0, scale = 0;
    bool have_iv = nvs_get_u16(h, "interval", &iv) == ESP_OK && iv >= 1 && iv <= 3600;
    bool have_order = nvs_get_u8(h, "order", &order) == ESP_OK && order <= 1;
    bool have_scale = nvs_get_u8(h, "scale", &scale) == ESP_OK && scale <= 2;
    uint8_t pat = 0;
    if (nvs_get_u8(h, "clockpat", &pat) == ESP_OK && pat <= CLOCK_PATTERN_ANALOG) {
        s_clock_pattern = pat;   /* loaded before the task starts */
    }
    nvs_close(h);

    xSemaphoreTake(s_state_lock, portMAX_DELAY);
    if (have_iv) {
        s_state.interval_s = iv;
    }
    if (have_order) {
        s_state.order = order;
    }
    if (have_scale) {
        s_state.scale = scale;
    }
    xSemaphoreGive(s_state_lock);
}

static void settings_save(uint16_t iv, uint8_t order, uint8_t scale)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_u16(h, "interval", iv);
    nvs_set_u8(h, "order", order);
    nvs_set_u8(h, "scale", scale);
    nvs_commit(h);
    nvs_close(h);
}

static void clock_pattern_save(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_u8(h, "clockpat", s_clock_pattern);
    nvs_commit(h);
    nvs_close(h);
}

/* ---------------- SD card ---------------------------------------- */

static sdmmc_card_t *s_card;
static void *s_sd_dma;
static bool s_sd_mounted;
static SemaphoreHandle_t s_sd_lock;   /* mount + photo numbering */

static bool parse_img_name(const char *name, int *num_out)
{
    /* IMG_###.jpg */
    if (strncmp(name, "IMG_", 4) != 0) {
        return false;
    }
    char *end = NULL;
    long n = strtol(name + 4, &end, 10);
    if (end == name + 4 || strcmp(end, ".jpg") != 0 || n < 0 || n > 9999) {
        return false;
    }
    if (num_out) {
        *num_out = (int)n;
    }
    return true;
}

/* Count stored photos and find the highest file number. */
static void scan_photos(uint16_t *count_out, int *max_num_out)
{
    uint16_t count = 0;
    int max_num = 0;
    DIR *dir = opendir(PHOTOS_DIR);
    if (dir != NULL) {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            int num = -1;
            if (parse_img_name(ent->d_name, &num)) {
                count++;
                if (num > max_num) {
                    max_num = num;
                }
            }
        }
        closedir(dir);
    }
    if (count_out) {
        *count_out = count;
    }
    if (max_num_out) {
        *max_num_out = max_num;
    }
}

static void fn_set_count(pr_state_t *st, void *arg)
{
    st->photo_count = (uint16_t)(uintptr_t)arg;
}

static void refresh_count(void)
{
    uint16_t count = 0;
    scan_photos(&count, NULL);
    state_update(fn_set_count, (void *)(uintptr_t)count);
}

/* With s_sd_lock held (or before photo_rx_start() created it). */
static esp_err_t sd_ensure_locked(void)
{
    if (s_sd_mounted) {
        return ESP_OK;
    }
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = SDMMC_FREQ_DEFAULT;
    /* PSRAM buffers need a DMA bounce buffer. Batch 16 sectors instead of
     * the IDF zero/default (one sector and card-ready wait per write). */
    host.unaligned_multi_block_rw_max_chunk_size = 16;
    host.dma_aligned_buffer = s_sd_dma;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 1;
    slot.clk = SD_PIN_CLK;
    slot.cmd = SD_PIN_CMD;
    slot.d0 = SD_PIN_D0;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    const esp_vfs_fat_sdmmc_mount_config_t mount_cfg = {
        .format_if_mount_failed = false,
        .max_files = 8,
        .allocation_unit_size = 0,
    };
    esp_err_t err = esp_vfs_fat_sdmmc_mount(SD_MOUNT_POINT, &host, &slot,
                                            &mount_cfg, &s_card);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SD mount failed: %s", esp_err_to_name(err));
        return err;
    }
    mkdir(SD_MOUNT_POINT "/media", 0775);
    mkdir(PHOTOS_DIR, 0775);
    mkdir(MUSIC_DIR, 0775);
    mkdir(VIDEOS_DIR, 0775);
    mkdir(TEXTS_DIR, 0775);
    s_sd_mounted = true;
    refresh_count();
    ESP_LOGI(TAG, "SD mounted at %s", SD_MOUNT_POINT);
    return ESP_OK;
}

static esp_err_t sd_ensure(void)
{
    if (s_sd_lock) {
        xSemaphoreTake(s_sd_lock, portMAX_DELAY);
    }
    esp_err_t err = sd_ensure_locked();
    if (s_sd_lock) {
        xSemaphoreGive(s_sd_lock);
    }
    return err;
}

static uint32_t sd_free_bytes(void)
{
    uint64_t total = 0, freeb = 0;
    if (!s_sd_mounted || esp_vfs_fat_info(SD_MOUNT_POINT, &total, &freeb) != ESP_OK) {
        return 0;
    }
    return freeb > UINT32_MAX ? UINT32_MAX : (uint32_t)freeb;
}

int photo_rx_ensure_sd(void)
{
    return (int)sd_ensure();
}

/* ---------------- JPEG display ----------------------------------- */

#define JPEG_POOL_BYTES 3100 /* as in image_fetch.c */

/* Defined with the photo frame below: show_photo() renders through
 * the frame's framebuffer so a received photo gets the same
 * orientation handling as the frame's slideshow. */
static bool frame_ensure_fb(void);
static bool frame_decode_photo(const char *path);
#if CONFIG_HOMEHUB_MEDIA_HUB
/* Defined with the media hub code below; handle_commit consults
 * it to leave a playing video on screen. */
#if CONFIG_HOMEHUB_MEDIA_HUB
/* Defined with the media hub code below; handle_commit consults
 * it to leave a playing video on screen. */
static volatile bool s_video_playing;
#endif
#endif
static void frame_push(int y0, int y1);

/* Decode the saved JPEG and put it on screen, fitted inside the
 * panel with its aspect kept (the image layer starts from black),
 * rotated to the device's current hold. Defined with the frame
 * code below, once the framebuffer statics exist. */
static bool show_photo(const char *path);

/* Defined with the transfer handlers below; the frame uses it to
 * keep the STAT current-photo field in step with the slideshow. */
static void fn_set_current(pr_state_t *st, void *arg);

/* Defined at the bottom with photo_rx_start(); the frame enter/exit
 * paths point the corner button's glyph at it. */
static void frame_button_tapped(void);
static void frame_list_button_tapped(void);
static void frame_tap_cb(int x, int y);
static void frame_step(int dir);
#if CONFIG_HOMEHUB_MEDIA_HUB
/* Media hub pieces defined with the transfer handlers below. */
static void timer_tap(void);
static void timer_tick(void);
static void timer_render(void);
static void timer_on_frame_exit(void);
static void video_tick(void);
#endif

/* ---------------- photo frame screen ----------------------------- */

/*
 * The frame keeps a full panel framebuffer in PSRAM: the photo is
 * decoded into it once, the clock is drawn over a saved copy of the
 * band it covers, and bands are pushed through muse_ui_image_draw()
 * exactly like show_photo() does. Only the first push after entering
 * the frame starts a new image (muse_ui_image_hide() first, which is
 * also what wakes the screen); later pushes just update the bands, so
 * the per-minute clock refresh does not fight the screen sleep.
 */

#define FRAME_MAX_PHOTOS 512
#define FRAME_TICK_MS    20

#define CLOCK_BAND_Y0 164 /* clock backdrop top, on the 480x320 panel */

/* The frame's views: the slideshow with its clock, the thumbnail
 * grid, one photo opened from the grid, and the hourglass timer.
 * The bottom-right button moves between the slideshow and the
 * other two photo views. */
typedef enum {
    FRAME_VIEW_SLIDE,
    FRAME_VIEW_GRID,
    FRAME_VIEW_FULL,
    FRAME_VIEW_TIMER,
} frame_view_t;

/* Thumbnail grid: 4x3 per page over the panel, with a pager strip
 * along the bottom (under the strip the floating corner buttons sit
 * at the far left and right, so the pager controls live in the
 * middle). */
#define GRID_COLS     4
#define GRID_ROWS     3
#define GRID_PER_PAGE (GRID_COLS * GRID_ROWS)
#define GRID_STRIP_H  50 /* pager strip height at the panel bottom */

static bool s_frame_on;
static frame_view_t s_frame_view = FRAME_VIEW_SLIDE;
#if CONFIG_HOMEHUB_MEDIA_HUB
static int s_orient_gen_drawn = -1; /* orientation gen last rendered */
#endif
static int s_grid_page;
static uint16_t s_frame_nums[FRAME_MAX_PHOTOS];
static int s_frame_count;
static uint16_t s_frame_num;      /* IMG number on screen; 0 = none */
static uint32_t s_frame_shown_ms; /* tick the photo last changed */
static int s_frame_last_min;      /* minute last drawn; -1 = no time */
static int s_frame_last_sec = -1; /* second last drawn (analog hand) */
#if CONFIG_HOMEHUB_WEATHER
static int s_weather_drawn_gen;   /* weather generation last drawn */
#endif
static int s_panel_w = 480, s_panel_h = 320;
static uint16_t *s_frame_fb;      /* panel framebuffer, swapped RGB565 */
static uint16_t *s_clock_save;    /* photo pixels under the clock band */

/* See the forward declaration above the frame section. */
static bool show_photo(const char *path)
{
    if (!frame_ensure_fb()) {
        return false;
    }
    if (muse_ui_image_bits() != 16) {
        return false;
    }
    memset(s_frame_fb, 0, (size_t)s_panel_w * s_panel_h * sizeof(uint16_t));
    muse_ui_image_hide();   /* fresh canvas; also wakes the screen */
    if (!frame_decode_photo(path)) {
        muse_ui_image_hide();
        return false;
    }
    frame_push(0, s_panel_h);
    return true;
}

static uint32_t now_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

/* JST wall time. Nothing in this firmware sets the TZ environment, so
 * localtime would render UTC; follow epaper_clock.c and shift the UTC
 * clock by +9h instead. False while the system time is unset (before
 * the link has provided one). */
static bool frame_time_now(struct tm *out)
{
    time_t now = time(NULL);
    if (now < 1704067200) { /* 2024-01-01 UTC, epaper_clock.c's bound */
        return false;
    }
    time_t jst = now + 9 * 3600;
    return gmtime_r(&jst, out) != NULL;
}

static int frame_current_minute(void)
{
    struct tm tmv;
    return frame_time_now(&tmv) ? tmv.tm_hour * 60 + tmv.tm_min : -1;
}

static int frame_current_second(void)
{
    struct tm tmv;
    return frame_time_now(&tmv) ? tmv.tm_sec : -1;
}

static bool frame_ensure_fb(void)
{
    (void)muse_ui_image_size(&s_panel_w, &s_panel_h);
    if (s_frame_fb != NULL && s_clock_save != NULL) {
        return true;
    }
    if (muse_ui_image_bits() != 16) {
        return false;
    }
    size_t fb_bytes = (size_t)s_panel_w * s_panel_h * sizeof(uint16_t);
    /* Either hold has the same pixel count; the clock band's area changes.
     * Reserve a full canvas so turning portrait cannot overrun this buffer. */
    size_t save_bytes = fb_bytes;
    if (s_frame_fb == NULL) {
        s_frame_fb = heap_caps_malloc(fb_bytes, MALLOC_CAP_SPIRAM);
    }
    if (s_clock_save == NULL) {
        s_clock_save = heap_caps_malloc(save_bytes, MALLOC_CAP_SPIRAM);
    }
    if (s_frame_fb == NULL || s_clock_save == NULL) {
        ESP_LOGW(TAG, "frame framebuffer alloc failed");
        return false;
    }
    return true;
}

/* Pixels in the framebuffer use the screen path's byte order
 * (RGB565, high byte first), as in dec_out(). */
static uint16_t fb_px(uint8_t r, uint8_t g, uint8_t b)
{
    uint16_t px = (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
    return (uint16_t)((px >> 8) | (px << 8));
}

static void fb_dim_pixel(uint16_t *p)
{
    uint16_t px = (uint16_t)((*p >> 8) | (*p << 8));
    uint32_t r = ((px >> 11) & 0x1F) * 45 / 100;
    uint32_t g = ((px >> 5) & 0x3F) * 45 / 100;
    uint32_t b = (px & 0x1F) * 45 / 100;
    uint16_t v = (uint16_t)((r << 11) | (g << 5) | b);
    *p = (uint16_t)((v >> 8) | (v << 8));
}

static void fb_draw_char(int x, int y, char c, int scale, uint16_t color)
{
    if (c < PIXEL_FONT_FIRST || c > PIXEL_FONT_LAST) {
        c = '?';
    }
    const uint8_t *glyph = pixel_font[c - PIXEL_FONT_FIRST];
    for (int col = 0; col < PIXEL_FONT_WIDTH; col++) {
        uint8_t bits = glyph[col];
        for (int row = 0; row < PIXEL_FONT_HEIGHT; row++) {
            if (!(bits & (1u << row))) {
                continue;
            }
            for (int dy = 0; dy < scale; dy++) {
                for (int dx = 0; dx < scale; dx++) {
                    int px = x + col * scale + dx;
                    int py = y + row * scale + dy;
                    if (px >= 0 && px < s_panel_w && py >= 0 && py < s_panel_h) {
                        s_frame_fb[py * s_panel_w + px] = color;
                    }
                }
            }
        }
    }
}

/* Draw `s` horizontally centred on cx, top edge at y. */
static void fb_draw_text(int cx, int y, const char *s, int scale, uint16_t color)
{
    int advance = (PIXEL_FONT_WIDTH + 1) * scale;
    int w = (int)strlen(s) * advance - scale;
    int x = cx - w / 2;
    for (const char *p = s; *p; p++, x += advance) {
        fb_draw_char(x, y, *p, scale, color);
    }
}

/* ---- minimal rasterizers, for the analog clock and the grid ---- */

static void fb_plot(int x, int y, uint16_t color)
{
    if (x >= 0 && x < s_panel_w && y >= 0 && y < s_panel_h) {
        s_frame_fb[y * s_panel_w + x] = color;
    }
}

static void fb_fill_rect(int x0, int y0, int x1, int y1, uint16_t color)
{
    if (x0 > x1 || y0 > y1) {
        return;
    }
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= s_panel_w) x1 = s_panel_w - 1;
    if (y1 >= s_panel_h) y1 = s_panel_h - 1;
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            s_frame_fb[y * s_panel_w + x] = color;
        }
    }
}

static void fb_rect_outline(int x0, int y0, int x1, int y1, uint16_t color)
{
    for (int x = x0; x <= x1; x++) {
        fb_plot(x, y0, color);
        fb_plot(x, y1, color);
    }
    for (int y = y0; y <= y1; y++) {
        fb_plot(x0, y, color);
        fb_plot(x1, y, color);
    }
}

/* Bresenham, any slope. */
static void fb_draw_line(int x0, int y0, int x1, int y1, uint16_t color)
{
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        fb_plot(x0, y0, color);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

static void fb_fill_circle(int cx, int cy, int r, uint16_t color)
{
    for (int y = -r; y <= r; y++) {
        int xr = (int)sqrtf((float)(r * r - y * y));
        for (int x = -xr; x <= xr; x++) {
            fb_plot(cx + x, cy + y, color);
        }
    }
}

/* Midpoint circle outline, `thick` rings deep. */
static void fb_ring(int cx, int cy, int r, int thick, uint16_t color)
{
    for (int rr = r - thick + 1; rr <= r; rr++) {
        int x = rr, y = 0, err = 1 - rr;
        while (x >= y) {
            fb_plot(cx + x, cy + y, color);
            fb_plot(cx + y, cy + x, color);
            fb_plot(cx - y, cy + x, color);
            fb_plot(cx - x, cy + y, color);
            fb_plot(cx - x, cy - y, color);
            fb_plot(cx - y, cy - x, color);
            fb_plot(cx + y, cy - x, color);
            fb_plot(cx + x, cy - y, color);
            y++;
            if (err < 0) {
                err += 2 * y + 1;
            } else {
                x--;
                err += 2 * (y - x) + 1;
            }
        }
    }
}

static void clock_band_save(void)
{
    size_t bytes = (size_t)s_panel_w * (s_panel_h - CLOCK_BAND_Y0) * sizeof(uint16_t);
    memcpy(s_clock_save, &s_frame_fb[CLOCK_BAND_Y0 * s_panel_w], bytes);
}

static void clock_band_restore(void)
{
    size_t bytes = (size_t)s_panel_w * (s_panel_h - CLOCK_BAND_Y0) * sizeof(uint16_t);
    memcpy(&s_frame_fb[CLOCK_BAND_Y0 * s_panel_w], s_clock_save, bytes);
}

static void frame_format_date(const struct tm *tmv, char *buf, size_t cap)
{
    static const char *wd[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    snprintf(buf, cap, "%04d/%02d/%02d (%s)",
             tmv->tm_year + 1900, tmv->tm_mon + 1, tmv->tm_mday,
             wd[tmv->tm_wday % 7]);
}

/* The digital pattern: the date over a big HH:MM in the band. A NULL
 * time draws the unset placeholder. */
static void frame_draw_clock_digital(const struct tm *tmv)
{
    char tbuf[8];
    char dbuf[40];
    if (tmv) {
        snprintf(tbuf, sizeof(tbuf), "%02d:%02d", tmv->tm_hour, tmv->tm_min);
        frame_format_date(tmv, dbuf, sizeof(dbuf));
        s_frame_last_min = tmv->tm_hour * 60 + tmv->tm_min;
    } else {
        snprintf(tbuf, sizeof(tbuf), "--:--");
        dbuf[0] = '\0';
        s_frame_last_min = -1;
    }
    if (dbuf[0]) {
        fb_draw_text(s_panel_w / 2, CLOCK_BAND_Y0 + 8, dbuf, 3, fb_px(200, 200, 200));
    }
    fb_draw_text(s_panel_w / 2, CLOCK_BAND_Y0 + 40, tbuf, 11, fb_px(255, 255, 255));
#if CONFIG_HOMEHUB_WEATHER
    /* Weather line under the time: current conditions/temperature
     * and today's and tomorrow's high/low (ASCII: the pixel font
     * has no Japanese glyphs). Absent until the first fetch lands. */
    char wbuf[48];
    if (weather_line(wbuf, sizeof(wbuf))) {
        fb_draw_text(s_panel_w / 2, CLOCK_BAND_Y0 + 134, wbuf, 2,
                     fb_px(170, 200, 255));
    }
#endif
}

#define FRAME_PI 3.14159265f

/* The analog pattern: a dial in the band, the date above it. Hands
 * are lines from the centre; the second hand is why the band is
 * redrawn every second while this pattern is up. */
static void frame_draw_clock_analog(const struct tm *tmv)
{
    const int cx = s_panel_w / 2;
    const int cy = CLOCK_BAND_Y0 + 88;   /* dial centre */
    const int r = 62;
    uint16_t face = fb_px(16, 16, 24);
    uint16_t rim = fb_px(215, 215, 225);
    uint16_t hand = fb_px(255, 255, 255);
    uint16_t accent = fb_px(255, 110, 80);

    char dbuf[40];
    frame_format_date(tmv, dbuf, sizeof(dbuf));
    fb_draw_text(cx, CLOCK_BAND_Y0 + 6, dbuf, 2, fb_px(200, 200, 200));

    fb_fill_circle(cx, cy, r, face);
    fb_ring(cx, cy, r, 2, rim);
    for (int i = 0; i < 12; i++) {
        float a = i * FRAME_PI / 6.0f;
        int len = (i % 3 == 0) ? 11 : 6;
        int x0 = cx + (int)lrintf(sinf(a) * (float)(r - 4));
        int y0 = cy - (int)lrintf(cosf(a) * (float)(r - 4));
        int x1 = cx + (int)lrintf(sinf(a) * (float)(r - 4 - len));
        int y1 = cy - (int)lrintf(cosf(a) * (float)(r - 4 - len));
        fb_draw_line(x0, y0, x1, y1, rim);
    }
    float sa = tmv->tm_sec * FRAME_PI / 30.0f;
    float ma = (tmv->tm_min + tmv->tm_sec / 60.0f) * FRAME_PI / 30.0f;
    float ha = ((tmv->tm_hour % 12) + tmv->tm_min / 60.0f) * FRAME_PI / 6.0f;
    /* Hour hand, doubled for weight; minute hand; second hand. */
    int hx = cx + (int)lrintf(sinf(ha) * (float)(r * 55 / 100));
    int hy = cy - (int)lrintf(cosf(ha) * (float)(r * 55 / 100));
    fb_draw_line(cx, cy, hx, hy, hand);
    fb_draw_line(cx + 1, cy, hx + 1, hy, hand);
    int mx = cx + (int)lrintf(sinf(ma) * (float)(r * 80 / 100));
    int my = cy - (int)lrintf(cosf(ma) * (float)(r * 80 / 100));
    fb_draw_line(cx, cy, mx, my, hand);
    int sx = cx + (int)lrintf(sinf(sa) * (float)(r * 88 / 100));
    int sy = cy - (int)lrintf(cosf(sa) * (float)(r * 88 / 100));
    fb_draw_line(cx, cy, sx, sy, accent);
    fb_fill_circle(cx, cy, 3, hand);

    s_frame_last_min = tmv->tm_hour * 60 + tmv->tm_min;
    s_frame_last_sec = tmv->tm_sec;
}

/* Dim the clock band for legibility and draw the time into the
 * framebuffer, in the selected pattern. The band's photo pixels must
 * have been saved (or restored) before this runs. */
static void frame_draw_clock(void)
{
    for (int y = CLOCK_BAND_Y0; y < s_panel_h; y++) {
        for (int x = 0; x < s_panel_w; x++) {
            fb_dim_pixel(&s_frame_fb[y * s_panel_w + x]);
        }
    }
    struct tm tmv;
    bool have = frame_time_now(&tmv);
    if (have && s_clock_pattern == CLOCK_PATTERN_ANALOG) {
        frame_draw_clock_analog(&tmv);
    } else {
        /* The digital pattern also covers "no time yet" (--:--),
         * whichever pattern is selected. */
        frame_draw_clock_digital(have ? &tmv : NULL);
        s_frame_last_sec = -1;
    }
#if CONFIG_HOMEHUB_WEATHER
    s_weather_drawn_gen = weather_generation();
#endif
}

static void frame_push(int y0, int y1)
{
    for (int y = y0; y < y1; y += 16) {
        int h = (y1 - y < 16) ? (y1 - y) : 16;
        muse_ui_image_draw(0, y, s_panel_w, h, &s_frame_fb[y * s_panel_w]);
    }
    muse_ui_image_done();
}

/* TJpgDec into a caller-provided RGB565 buffer (show_photo() used
 * to decode straight to the screen; writing into a buffer instead
 * is what lets the frame rotate the photo and lets the video
 * player reuse the decoder). */
typedef struct {
    const uint8_t *data;
    size_t len;
    size_t pos;
    int x0, y0;
    uint16_t *fb;   /* target buffer, fb_w x fb_h pixels */
    int fb_w, fb_h;
    int rotation, source_w, source_h;
} fb_dec_ctx_t;

static UINT fb_dec_in(JDEC *jd, BYTE *buf, UINT len)
{
    fb_dec_ctx_t *d = jd->device;
    size_t avail = d->len - d->pos;
    size_t n = len < avail ? len : avail;
    if (buf) {
        memcpy(buf, d->data + d->pos, n);
    }
    d->pos += n;
    return (UINT)n;
}

static UINT fb_dec_out(JDEC *jd, void *bitmap, JRECT *rect)
{
    fb_dec_ctx_t *d = jd->device;
    int w = rect->right - rect->left + 1;
    int h = rect->bottom - rect->top + 1;
    const uint8_t *rgb = bitmap;
    for (int dy = 0; dy < h; dy++) {
        for (int dx = 0; dx < w; dx++, rgb += 3) {
            int x, y;
            camera_image_point(rect->left + dx, rect->top + dy, d->source_w, d->source_h, d->rotation, &x, &y);
            x += d->x0; y += d->y0;
            if (x < 0 || x >= d->fb_w || y < 0 || y >= d->fb_h) {
                continue;
            }
            uint16_t px = (uint16_t)(((rgb[0] & 0xF8) << 8) | ((rgb[1] & 0xFC) << 3) | (rgb[2] >> 3));
            d->fb[y * d->fb_w + x] = (uint16_t)((px >> 8) | (px << 8));
        }
    }
    return 1;
}

/* Decode a JPEG held in memory into fb (fb_w x fb_h), shrunk by the
 * decoder's power-of-two scale to fit and centred. */
static bool fb_decode_rotated(const uint8_t *buf, size_t size,
                          uint16_t *fb, int fb_w, int fb_h, int rotation)
{
    bool ok = false;
    void *pool = malloc(JPEG_POOL_BYTES);
    if (pool == NULL) {
        return false;
    }
    fb_dec_ctx_t d = { .data = buf, .len = size, .fb = fb, .fb_w = fb_w, .fb_h = fb_h, .rotation = rotation };
    JDEC jd = { 0 };
    if (jd_prepare(&jd, fb_dec_in, pool, JPEG_POOL_BYTES, &d) == JDR_OK) {
        uint8_t scale = 0;
        bool transpose = rotation == 90 || rotation == 270;
        int ow = transpose ? jd.height : jd.width, oh = transpose ? jd.width : jd.height;
        while (scale < 3 && ((ow >> scale) > fb_w || (oh >> scale) > fb_h)) {
            scale++;
        }
        d.source_w = jd.width >> scale; d.source_h = jd.height >> scale;
        int w = ow >> scale, h = oh >> scale;
        if (w > 0 && h > 0 && w <= fb_w && h <= fb_h) {
            d.x0 = (fb_w - w) / 2;
            d.y0 = (fb_h - h) / 2;
            ok = jd_decomp(&jd, fb_dec_out, scale) == JDR_OK;
        }
    }
    free(pool);
    return ok;
}

static bool fb_decode_mem(const uint8_t *buf, size_t size, uint16_t *fb, int w, int h)
{ return fb_decode_rotated(buf, size, fb, w, h, 0); }

bool photo_rx_decode_jpeg(const uint8_t *jpeg, size_t len, uint16_t *fb, int w, int h, int rotation)
{
    if (!jpeg || !fb || w <= 0 || h <= 0) return false;
    memset(fb, 0, (size_t)w * h * 2);
    return fb_decode_rotated(jpeg, len, fb, w, h, rotation);
}

/* Read a stored photo into PSRAM. The caller frees with
 * heap_caps_free(). */
static uint8_t *load_photo_file(const char *path, size_t *len_out)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0 || size > JPEG_MAX_BYTES) {
        fclose(f);
        return NULL;
    }
    uint8_t *buf = heap_caps_malloc((size_t)size, MALLOC_CAP_SPIRAM);
    if (buf == NULL || fread(buf, 1, (size_t)size, f) != (size_t)size) {
        fclose(f);
        heap_caps_free(buf);
        return NULL;
    }
    fclose(f);
    *len_out = (size_t)size;
    return buf;
}

static bool frame_decode_into_fb(const char *path)
{
    size_t size = 0;
    uint8_t *buf = load_photo_file(path, &size);
    if (buf == NULL) {
        return false;
    }
    bool ok = fb_decode_mem(buf, size, s_frame_fb, s_panel_w, s_panel_h);
    heap_caps_free(buf);
    return ok;
}

#if CONFIG_HOMEHUB_MEDIA_HUB && !CONFIG_MUSE_BOARD_WAVESHARE_S3_LCD_35
/* Portrait canvas: the panel turned 90 degrees (panel_h wide,
 * panel_w tall — the same pixel count as the panel framebuffer). A
 * photo is decoded into it in the held orientation, then rotated
 * into the panel framebuffer for the push. */
static uint16_t *s_rot_fb;

static bool frame_ensure_rot_fb(void)
{
    if (s_rot_fb != NULL) {
        return true;
    }
    s_rot_fb = heap_caps_malloc((size_t)s_panel_w * s_panel_h * sizeof(uint16_t),
                                MALLOC_CAP_SPIRAM);
    return s_rot_fb != NULL;
}

/* Rotate the portrait canvas into the panel framebuffer. cw picks
 * the turn direction (PORTRAIT_A); the other hold uses the mirror
 * turn (PORTRAIT_B). If a hold comes out rotated the wrong way on
 * the real board, swap the two at the call site — the IMU axis map
 * in orientation.c is the other half of the same question. */
static void rot_canvas_to_fb(bool cw)
{
    int pw = s_panel_h;   /* canvas width  (320) */
    int ph = s_panel_w;   /* canvas height (480) */
    for (int y = 0; y < s_panel_h; y++) {
        for (int x = 0; x < s_panel_w; x++) {
            uint16_t px = cw ? s_rot_fb[(ph - 1 - x) * pw + y]
                             : s_rot_fb[x * pw + (pw - 1 - y)];
            s_frame_fb[y * s_panel_w + x] = px;
        }
    }
}
#endif /* CONFIG_HOMEHUB_MEDIA_HUB */

/* Decode the photo at `path` into s_frame_fb, rotated to the
 * device's current hold: portrait holds get the photo upright,
 * upside down flips it 180 degrees. The framebuffer must already
 * be cleared by the caller when a full-canvas result is wanted. */
static bool frame_decode_photo(const char *path)
{
#if CONFIG_HOMEHUB_MEDIA_HUB && !CONFIG_MUSE_BOARD_WAVESHARE_S3_LCD_35
    orient_t o = orientation_current();
    if (o == ORIENT_PORTRAIT_A || o == ORIENT_PORTRAIT_B) {
        if (!frame_ensure_rot_fb()) {
            return frame_decode_into_fb(path);
        }
        memset(s_rot_fb, 0, (size_t)s_panel_w * s_panel_h * sizeof(uint16_t));
        size_t size = 0;
        uint8_t *buf = load_photo_file(path, &size);
        if (buf == NULL) {
            return false;
        }
        bool ok = fb_decode_mem(buf, size, s_rot_fb, s_panel_h, s_panel_w);
        heap_caps_free(buf);
        if (ok) {
            rot_canvas_to_fb(o == ORIENT_PORTRAIT_A);
        }
        return ok;
    }
    /* Upside-down holds need no flip here any more: the whole
     * display (this frame included) rotates 180 degrees with the
     * device via muse_ui_set_display_rotation(). */
    return frame_decode_into_fb(path);
#else
    return frame_decode_into_fb(path);
#endif
}

/* TJpgDec fitted into a framebuffer rectangle (the grid's
 * thumbnails): the decoder's power-of-two scale gets close, then a
 * fixed-point nearest-neighbour map takes the rest, so any source
 * size lands inside the box with its aspect kept, centred. A source
 * smaller than the box is drawn 1:1, centred. */
typedef struct {
    const uint8_t *data;
    size_t len;
    size_t pos;
    int ox, oy;       /* framebuffer position of the output's (0, 0) */
    int out_w, out_h; /* output size in framebuffer pixels */
    int dec_w, dec_h; /* decoded size the output maps from */
    bool map;         /* false: 1:1 draw (source smaller than the box) */
} fit_dec_ctx_t;

static UINT fit_dec_in(JDEC *jd, BYTE *buf, UINT len)
{
    fit_dec_ctx_t *d = jd->device;
    size_t avail = d->len - d->pos;
    size_t n = len < avail ? len : avail;
    if (buf) {
        memcpy(buf, d->data + d->pos, n);
    }
    d->pos += n;
    return (UINT)n;
}

static UINT fit_dec_out(JDEC *jd, void *bitmap, JRECT *rect)
{
    fit_dec_ctx_t *d = jd->device;
    int w = rect->right - rect->left + 1;
    int h = rect->bottom - rect->top + 1;
    const uint8_t *rgb = bitmap;
    for (int dy = 0; dy < h; dy++) {
        int sy = rect->top + dy;
        int fy = d->map ? d->oy + sy * d->out_h / d->dec_h : d->oy + sy;
        for (int dx = 0; dx < w; dx++, rgb += 3) {
            int sx = rect->left + dx;
            int fx = d->map ? d->ox + sx * d->out_w / d->dec_w : d->ox + sx;
            if (fx < 0 || fx >= s_panel_w || fy < 0 || fy >= s_panel_h) {
                continue;
            }
            uint16_t px = (uint16_t)(((rgb[0] & 0xF8) << 8) | ((rgb[1] & 0xFC) << 3) | (rgb[2] >> 3));
            s_frame_fb[fy * s_panel_w + fx] = (uint16_t)((px >> 8) | (px << 8));
        }
    }
    return 1;
}

static bool frame_decode_fit(const char *path, int dx, int dy, int dw, int dh)
{
    bool ok = false;
    size_t size = 0;
    uint8_t *buf = load_photo_file(path, &size);
    if (buf == NULL) {
        return false;
    }
    void *pool = malloc(JPEG_POOL_BYTES);
    if (pool == NULL) {
        heap_caps_free(buf);
        return false;
    }
    fit_dec_ctx_t d = { .data = buf, .len = size };
    JDEC jd = { 0 };
    if (jd_prepare(&jd, fit_dec_in, pool, JPEG_POOL_BYTES, &d) == JDR_OK) {
        /* The largest decoder scale that still covers the box. */
        uint8_t scale = 0;
        while (scale < 3 && (int)(jd.width >> (scale + 1)) >= dw &&
               (int)(jd.height >> (scale + 1)) >= dh) {
            scale++;
        }
        d.dec_w = (int)(jd.width >> scale);
        d.dec_h = (int)(jd.height >> scale);
        if (d.dec_w >= dw && d.dec_h >= dh) {
            /* Shrink to fit, aspect kept: the limiting axis rules. */
            if (dw * d.dec_h <= dh * d.dec_w) {
                d.out_w = dw;
                d.out_h = d.dec_h * dw / d.dec_w;
            } else {
                d.out_h = dh;
                d.out_w = d.dec_w * dh / d.dec_h;
            }
            if (d.out_w < 1) d.out_w = 1;
            if (d.out_h < 1) d.out_h = 1;
            d.map = true;
            d.ox = dx + (dw - d.out_w) / 2;
            d.oy = dy + (dh - d.out_h) / 2;
        } else {
            d.map = false;
            d.ox = dx + (dw - d.dec_w) / 2;
            d.oy = dy + (dh - d.dec_h) / 2;
        }
        ok = jd_decomp(&jd, fit_dec_out, scale) == JDR_OK;
    }
    free(pool);
    heap_caps_free(buf);
    return ok;
}

static void frame_rebuild_list(void)
{
    s_frame_count = 0;
    s_gallery_portrait = orientation_current()==ORIENT_PORTRAIT_A || orientation_current()==ORIENT_PORTRAIT_B;
    if (!s_frame_paths) s_frame_paths=heap_caps_calloc(FRAME_MAX_PHOTOS,sizeof(*s_frame_paths),MALLOC_CAP_SPIRAM);
    DIR *dir = s_gallery_home ? NULL : opendir(PHOTOS_DIR);
    if (dir != NULL) {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL && s_frame_count < FRAME_MAX_PHOTOS) {
            int num = -1;
            if (parse_img_name(ent->d_name, &num)) {
                s_frame_nums[s_frame_count++] = (uint16_t)num;
            }
        }
        closedir(dir);
    }
    for (int i = 1; i < s_frame_count; i++) {
        uint16_t v = s_frame_nums[i];
        int j = i - 1;
        while (j >= 0 && s_frame_nums[j] > v) {
            s_frame_nums[j + 1] = s_frame_nums[j];
            j--;
        }
        s_frame_nums[j + 1] = v;
    }
    if (s_frame_paths) {
        for (int i=0;i<s_frame_count;i++) snprintf(s_frame_paths[i],192,PHOTOS_DIR "/IMG_%03d.jpg",s_frame_nums[i]);
        FILE *catalog=fopen("/sdcard/SDcard/gallery/catalog.tsv","r");
        if (catalog) {
            char line[256],name[120]; unsigned w,h,row=0;
            while (fgets(line,sizeof(line),catalog) && s_frame_count<FRAME_MAX_PHOTOS && row<5000) {
                unsigned id=60000+row++;
                if (sscanf(line,"%u\t%u\t%119[^\r\n]",&w,&h,name)!=3 || !w || !h || strchr(name,'/') || strstr(name,"..")) continue;
                if (s_gallery_home && !gallery_image_matches(w,h,s_gallery_portrait)) continue;
                char path[192]; snprintf(path,sizeof(path),"/sdcard/SDcard/gallery/%s",name);
                struct stat st; if (stat(path,&st) || st.st_size<=0) continue;
                s_frame_nums[s_frame_count]=(uint16_t)id;
                snprintf(s_frame_paths[s_frame_count],192,"%s",path);
                s_frame_count++;
            }
            fclose(catalog);
        }
    }
}

static int frame_index_of(uint16_t num)
{
    for (int i = 0; i < s_frame_count; i++) {
        if (s_frame_nums[i] == num) {
            return i;
        }
    }
    return -1;
}

/* Compose the frame (photo + clock) and push it whole. The caller
 * handles the fresh-canvas hide() when entering the frame. */
static void frame_render(void)
{
    if (!frame_ensure_fb()) return;
    memset(s_frame_fb, 0, (size_t)s_panel_w * s_panel_h * sizeof(uint16_t));
    if (s_frame_count > 0) {
        int idx = frame_index_of(s_frame_num);
        if (idx < 0) {
            idx = 0;
            s_frame_num = s_frame_nums[0];
        }
        char path[192];
        int photo_index=frame_index_of(s_frame_num);
        if (s_frame_paths && photo_index>=0) snprintf(path,sizeof(path),"%s",s_frame_paths[photo_index]);
        else snprintf(path,sizeof(path),PHOTOS_DIR "/IMG_%03d.jpg",s_frame_num);
        if (!frame_decode_photo(path)) {
            ESP_LOGW(TAG, "frame: %s not decodable; clock only", path);
        }
    }
    if (!s_gallery_home) { clock_band_save(); frame_draw_clock(); }
    frame_push(0, s_panel_h);
    s_frame_shown_ms = now_ms();
}

static int grid_pages(void)
{
    int pages = (s_frame_count + GRID_PER_PAGE - 1) / GRID_PER_PAGE;
    return pages < 1 ? 1 : pages;
}

static int grid_cell_w(void)
{
    return s_panel_w / GRID_COLS;
}

static int grid_cell_h(void)
{
    return (s_panel_h - GRID_STRIP_H) / GRID_ROWS;
}

/* The thumbnail grid: one page of photos fitted into their cells,
 * and a pager strip (page count, with < > when there is somewhere
 * to go) along the bottom. */
static void frame_render_grid(void)
{
    if (!frame_ensure_fb()) return;
    uint16_t bg = fb_px(14, 14, 20);
    uint16_t border = fb_px(80, 80, 100);
    uint16_t lit = fb_px(230, 230, 235);
    uint16_t dim = fb_px(105, 105, 115);
    fb_fill_rect(0, 0, s_panel_w - 1, s_panel_h - 1, bg);

    int pages = grid_pages();
    if (s_grid_page >= pages) {
        s_grid_page = pages - 1;
    }
    if (s_grid_page < 0) {
        s_grid_page = 0;
    }
    int cw = grid_cell_w(), ch = grid_cell_h();
    if (s_frame_count == 0) {
        fb_draw_text(s_panel_w / 2, s_panel_h / 2 - 12, "NO PHOTOS", 3, dim);
    }
    for (int slot = 0; slot < GRID_PER_PAGE; slot++) {
        int idx = s_grid_page * GRID_PER_PAGE + slot;
        if (idx >= s_frame_count) {
            break;
        }
        int x0 = (slot % GRID_COLS) * cw;
        int y0 = (slot / GRID_COLS) * ch;
        char path[192];
        if (s_frame_paths) snprintf(path,sizeof(path),"%s",s_frame_paths[idx]);
        else snprintf(path,sizeof(path),PHOTOS_DIR "/IMG_%03d.jpg",s_frame_nums[idx]);
        if (!frame_decode_fit(path, x0 + 3, y0 + 3, cw - 6, ch - 6)) {
            /* An undecodable photo still gets its cell, marked. */
            fb_draw_text(x0 + cw / 2, y0 + ch / 2 - 8, "?", 4, dim);
        }
        fb_rect_outline(x0 + 1, y0 + 1, x0 + cw - 2, y0 + ch - 2, border);
    }
    int strip_y = s_panel_h - GRID_STRIP_H;
    char pbuf[24];
    snprintf(pbuf, sizeof(pbuf), "%d/%d", s_grid_page + 1, pages);
    fb_draw_text(s_panel_w / 2, strip_y + 15, pbuf, 3, lit);
    if (pages > 1) {
        fb_draw_text(s_panel_w / 2 - 70, strip_y + 15, "<", 3,
                     s_grid_page > 0 ? lit : dim);
        fb_draw_text(s_panel_w / 2 + 70, strip_y + 15, ">", 3,
                     s_grid_page < pages - 1 ? lit : dim);
    }
    frame_push(0, s_panel_h);
}

/* One photo opened from the grid: full screen, no clock. */
static void frame_render_full(void)
{
    if (!frame_ensure_fb()) return;
    memset(s_frame_fb, 0, (size_t)s_panel_w * s_panel_h * sizeof(uint16_t));
    if (s_frame_count > 0) {
        if (frame_index_of(s_frame_num) < 0) {
            s_frame_num = s_frame_nums[0];
        }
        char path[192];
        int photo_index=frame_index_of(s_frame_num);
        if (s_frame_paths && photo_index>=0) snprintf(path,sizeof(path),"%s",s_frame_paths[photo_index]);
        else snprintf(path,sizeof(path),PHOTOS_DIR "/IMG_%03d.jpg",s_frame_num);
        if (!frame_decode_photo(path)) {
            ESP_LOGW(TAG, "frame full: %s not decodable", path);
        }
    }
    frame_push(0, s_panel_h);
}

static void frame_enter(void)
{
    muse_ui_photo_ai_set_callback(NULL);
    if (s_frame_on) {
        return;
    }
    if (!frame_ensure_fb()) {
        ESP_LOGW(TAG, "photo frame unavailable (no framebuffer)");
        return;
    }
    (void)sd_ensure(); /* no card: the frame is the clock alone */
    frame_rebuild_list();
    pr_state_t st;
    state_snapshot(&st);
    if (st.current_num != 0 && frame_index_of(st.current_num) >= 0) {
        s_frame_num = st.current_num;
    } else if (s_frame_count > 0) {
        s_frame_num = s_frame_nums[0];
    } else {
        s_frame_num = 0;
    }
    s_frame_on = true;
    s_frame_view = FRAME_VIEW_SLIDE;
#if CONFIG_HOMEHUB_MEDIA_HUB
    s_orient_gen_drawn = orientation_generation();
#endif
#if CONFIG_HOMEHUB_WEATHER
    weather_request();   /* refresh the clock band's weather line */
#endif
    muse_ui_frame_button_set(MUSE_UI_FRAME_BUTTON_MUSE, frame_button_tapped);
    muse_ui_frame_list_button_set(MUSE_UI_FRAME_LIST_BUTTON_GRID,
                                  frame_list_button_tapped);
    muse_ui_tap_overlay_set(frame_tap_cb);
    muse_ui_image_hide(); /* fresh canvas; dismisses a received photo */
    frame_render();
    ESP_LOGI(TAG, "photo frame on (%d photos)", s_frame_count);
}

static void frame_exit(void)
{
    if (!s_frame_on) {
        return;
    }
#if CONFIG_HOMEHUB_MEDIA_HUB
    timer_on_frame_exit();   /* leaving the timer view cancels it */
#endif
    s_frame_on = false;
    s_frame_view = FRAME_VIEW_SLIDE;
    muse_ui_tap_overlay_set(NULL);
    muse_ui_frame_list_button_set(MUSE_UI_FRAME_LIST_BUTTON_GRID, NULL);
    muse_ui_frame_button_set(MUSE_UI_FRAME_BUTTON_ENTER, frame_button_tapped);
    muse_ui_image_hide();
    ESP_LOGI(TAG, "photo frame off");
}

/* The bottom-right button: slideshow <-> list (grid or the photo
 * opened from it). Runs on the receive task. */
static void frame_list_toggle(void)
{
    if (!s_frame_on) {
        return;
    }
    if (s_frame_view == FRAME_VIEW_TIMER) {
        return;   /* the timer view has no list */
    }
    if (s_frame_view == FRAME_VIEW_SLIDE) {
        int idx = frame_index_of(s_frame_num);
        s_grid_page = idx > 0 ? idx / GRID_PER_PAGE : 0;
        s_frame_view = FRAME_VIEW_GRID;
        muse_ui_frame_list_button_set(MUSE_UI_FRAME_LIST_BUTTON_PLAY,
                                      frame_list_button_tapped);
        frame_render_grid();
    } else {
        s_frame_view = FRAME_VIEW_SLIDE;
        muse_ui_frame_list_button_set(MUSE_UI_FRAME_LIST_BUTTON_GRID,
                                      frame_list_button_tapped);
        frame_render();
    }
}

/* A tap on the frame, with coordinates (tap overlay). Runs on the
 * receive task. */
static void frame_handle_tap(int x, int y)
{
    if (!s_frame_on) {
        return;
    }
    switch (s_frame_view) {
    case FRAME_VIEW_SLIDE:
        if (!s_gallery_home && y >= CLOCK_BAND_Y0) {
            /* The clock itself is the pattern switch. */
            s_clock_pattern = s_clock_pattern == CLOCK_PATTERN_ANALOG
                                  ? CLOCK_PATTERN_DIGITAL
                                  : CLOCK_PATTERN_ANALOG;
            clock_pattern_save();
            clock_band_restore();
            frame_draw_clock();
            frame_push(CLOCK_BAND_Y0, s_panel_h);
            ESP_LOGI(TAG, "clock pattern: %s",
                     s_clock_pattern == CLOCK_PATTERN_ANALOG ? "analog" : "digital");
        } else if (s_frame_count > 1) {
            frame_step(1);
        }
        break;
    case FRAME_VIEW_GRID: {
        int strip_y = s_panel_h - GRID_STRIP_H;
        if (y < strip_y) {
            int slot = (y / grid_cell_h()) * GRID_COLS + (x / grid_cell_w());
            int idx = s_grid_page * GRID_PER_PAGE + slot;
            if (idx >= 0 && idx < s_frame_count) {
                s_frame_num = s_frame_nums[idx];
                state_update(fn_set_current, (void *)(uintptr_t)s_frame_num);
                s_frame_view = FRAME_VIEW_FULL;
                frame_render_full();
                notify_stat();
            }
        } else if (grid_pages() > 1) {
            /* The pager controls sit in the middle of the strip,
             * clear of the floating corner buttons. */
            if (x >= s_panel_w / 2 - 115 && x < s_panel_w / 2 - 25 && s_grid_page > 0) {
                s_grid_page--;
                frame_render_grid();
            } else if (x >= s_panel_w / 2 + 25 && x < s_panel_w / 2 + 115 &&
                       s_grid_page < grid_pages() - 1) {
                s_grid_page++;
                frame_render_grid();
            }
        }
        break;
    }
    case FRAME_VIEW_FULL:
        s_frame_view = FRAME_VIEW_GRID;
        frame_render_grid();
        break;
#if CONFIG_HOMEHUB_MEDIA_HUB
    case FRAME_VIEW_TIMER:
        timer_tap();
        break;
#endif
    }
}

static void frame_step(int dir)
{
    if (s_frame_count == 0) {
        return;
    }
    int idx = frame_index_of(s_frame_num);
    if (idx < 0) {
        idx = 0;
    }
    pr_state_t st;
    state_snapshot(&st);
    if (st.order == 1 && s_frame_count > 1) {
        int next = idx;
        while (next == idx) {
            next = (int)(esp_random() % (uint32_t)s_frame_count);
        }
        idx = next;
    } else {
        idx = (idx + dir + s_frame_count) % s_frame_count;
    }
    s_frame_num = s_frame_nums[idx];
    state_update(fn_set_current, (void *)(uintptr_t)s_frame_num);
    if (s_frame_view == FRAME_VIEW_FULL) {
        frame_render_full();
    } else {
        frame_render();
    }
    notify_stat();
}

/* Run every FRAME_TICK_MS from the receive task while the frame is
 * on: leave for a conversation, and in the slideshow view advance
 * the photo and keep the clock current (the analog pattern's second
 * hand redraws the band every second; the digital one, every
 * minute). Taps no longer pass through here: they arrive with
 * coordinates as MSG_TAP. */
static void frame_tick(void)
{
    if (s_gallery_home && !s_gallery_booted && now_ms()>5000 && muse_state_mode(NULL)!=MUSE_MODE_BOOT) {
        s_gallery_booted=true;
        frame_enter();
    }
    if (!s_frame_on) {
#if CONFIG_HOMEHUB_MEDIA_HUB
        video_tick();   /* the video player runs outside the frame */
#endif
        return;
    }
    muse_mode_t mode = muse_state_mode(NULL);
    if (mode == MUSE_MODE_LISTENING || mode == MUSE_MODE_THINKING ||
        mode == MUSE_MODE_SPEAKING || muse_link_state() == MUSE_LINK_CONFIRM) {
        frame_exit();
        return;
    }
#if CONFIG_HOMEHUB_MEDIA_HUB
    int panel_w = s_panel_w, panel_h = s_panel_h;
    (void)muse_ui_image_size(&panel_w, &panel_h);
    bool resized = panel_w != s_panel_w || panel_h != s_panel_h;
    if (s_frame_view == FRAME_VIEW_TIMER) {
        if (resized) timer_render();
        timer_tick();
        return;
    }
    if (resized || orientation_generation() != s_orient_gen_drawn) {
        if (s_gallery_home) frame_rebuild_list();
        /* The hold changed: re-render the photo upright for it.
         * The clock band is landscape-fixed, so the slideshow's
         * clock stays as it is; the photo under it rotates. */
        s_orient_gen_drawn = orientation_generation();
        if (s_frame_view == FRAME_VIEW_SLIDE) {
            frame_render();
        } else if (s_frame_view == FRAME_VIEW_GRID) {
            frame_render_grid();
        } else {
            frame_render_full();
        }
        return;
    }
#endif
    if (s_frame_view != FRAME_VIEW_SLIDE) {
        return;
    }
    uint32_t now = now_ms();
    pr_state_t st;
    state_snapshot(&st);
    bool clock_stale = !s_gallery_home && (frame_current_minute() != s_frame_last_min ||
                       (s_clock_pattern == CLOCK_PATTERN_ANALOG &&
                        frame_current_second() != s_frame_last_sec));
#if CONFIG_HOMEHUB_WEATHER
    if (weather_generation() != s_weather_drawn_gen) {
        clock_stale = true;   /* new weather: redraw the band for it */
    }
#endif
    if (s_frame_count > 1 && now - s_frame_shown_ms >= (uint32_t)st.interval_s * 1000) {
        frame_step(1);
    } else if (clock_stale) {
        clock_band_restore();
        frame_draw_clock();
        frame_push(CLOCK_BAND_Y0, s_panel_h);
    }
}

/* ---------------- transfer state (receive task only) ------------- */

static bool s_xfer_active;
static uint8_t s_xfer_type;
static const char *s_xfer_tmp = RECV_TMP_PATH;
static uint32_t s_xfer_total;
static uint32_t s_xfer_recv;
static uint32_t s_xfer_crc;
static uint32_t s_expected_crc;
static uint32_t s_last_notified;
static FILE *s_xfer_file;
#if CONFIG_HOMEHUB_MEDIA_HUB
static int s_last_video_num;   /* VID number a WAV soundtrack joins */
#endif

static void xfer_discard(void)
{
    if (s_xfer_file != NULL) {
        fclose(s_xfer_file);
        s_xfer_file = NULL;
    }
    if (s_xfer_active) {
        unlink(s_xfer_tmp);
    }
    s_xfer_active = false;
    s_xfer_recv = 0;
    s_xfer_total = 0;
    s_xfer_crc = 0;
}

static uint32_t rd_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t rd_u16le(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static void handle_begin(const uint8_t *buf, uint16_t len)
{
    uint8_t type;
    uint32_t total;

    if (len >= 14) {
        /* Extended form: [01][u8 type][u32 size][u16 w][u16 h][u32 crc32]
         * (w/h are advisory; the decoder re-reads them from the JPEG). */
        type = buf[1];
        total = rd_u32le(&buf[2]);
        s_expected_crc = rd_u32le(&buf[10]);
    } else {
        /* The legacy PhotoDongle form ([01][u32 size]) is a raw frame
         * for the dongle's panel; this firmware takes JPEG only. */
        set_error(PHOTO_ERR_FORMAT);
        notify_stat();
        return;
    }

    xfer_discard();

    uint32_t max_bytes;
    const char *tmp_path;
    switch (type) {
    case XFER_TYPE_JPEG:
        max_bytes = JPEG_MAX_BYTES;
        tmp_path = RECV_TMP_PATH;
        break;
#if CONFIG_HOMEHUB_MEDIA_HUB
    case XFER_TYPE_MP3:
        max_bytes = MP3_MAX_BYTES;
        tmp_path = MUSIC_TMP_PATH;
        break;
    case XFER_TYPE_MJPEG:
        max_bytes = MJPEG_MAX_BYTES;
        tmp_path = VIDEO_TMP_PATH;
        break;
    case XFER_TYPE_WAV:
        max_bytes = WAV_MAX_BYTES;
        tmp_path = WAV_TMP_PATH;
        break;
    case XFER_TYPE_TEXT:
        max_bytes = TEXT_MAX_BYTES;
        tmp_path = TEXT_TMP_PATH;
        break;
#endif
    default:
        set_error(PHOTO_ERR_FORMAT);
        notify_stat();
        return;
    }
    if (total == 0 || total > max_bytes) {
        ESP_LOGW(TAG, "BEGIN type %u size %lu out of range", type,
                 (unsigned long)total);
        set_error(PHOTO_ERR_SIZE);
        notify_stat();
        return;
    }
    if (sd_ensure() != ESP_OK) {
        set_error(PHOTO_ERR_FULL);
        notify_stat();
        return;
    }
    if ((uint64_t)total > (uint64_t)sd_free_bytes()) {
        set_error(PHOTO_ERR_FULL);
        notify_stat();
        return;
    }
    s_xfer_file = fopen(tmp_path, "wb");
    if (s_xfer_file == NULL) {
        set_error(PHOTO_ERR_FULL);
        notify_stat();
        return;
    }

    s_xfer_active = true;
    s_xfer_type = type;
    s_xfer_tmp = tmp_path;
    s_xfer_total = total;
    s_xfer_recv = 0;
    s_xfer_crc = 0;
    s_last_notified = 0;
    set_progress(0, total);
    set_state(PHOTO_RECEIVING);
    ESP_LOGI(TAG, "BEGIN type=%u total=%lu", type, (unsigned long)total);
    notify_stat();
}

static void fn_set_current(pr_state_t *st, void *arg)
{
    st->current_num = (uint16_t)(uintptr_t)arg;
}

bool photo_rx_save_jpeg(const uint8_t *jpeg, size_t len,
                        char *path_out, size_t path_cap, int *num_out)
{
    if (!jpeg || len < 4 || len > JPEG_MAX_BYTES ||
        jpeg[0] != 0xFF || jpeg[1] != 0xD8 ||
        jpeg[len - 2] != 0xFF || jpeg[len - 1] != 0xD9 || !s_sd_lock) {
        return false;
    }
    xSemaphoreTake(s_sd_lock, portMAX_DELAY);
    bool ok = false;
    int num = 0;
    char final_path[sizeof(PHOTOS_DIR) + 32];
    if (sd_ensure_locked() == ESP_OK && (uint64_t)len <= sd_free_bytes()) {
        int max_num = 0;
        scan_photos(NULL, &max_num);
        num = max_num + 1;
        if (num <= 9999) {
            snprintf(final_path, sizeof(final_path),
                     PHOTOS_DIR "/IMG_%03d.jpg", num);
            const char *tmp_path = PHOTOS_DIR "/camera.tmp";
            FILE *f = fopen(tmp_path, "wb");
            if (f != NULL) {
                ok = fwrite(jpeg, 1, len, f) == len && fflush(f) == 0;
                if (fclose(f) != 0) {
                    ok = false;
                }
                if (ok && rename(tmp_path, final_path) != 0) {
                    ok = false;
                }
                if (!ok) {
                    unlink(tmp_path);
                }
            }
        }
    }
    if (ok) {
        refresh_count();
        state_update(fn_set_current, (void *)(uintptr_t)num);
        if (path_out && path_cap > 0) {
            snprintf(path_out, path_cap, "%s", final_path);
        }
        if (num_out) {
            *num_out = num;
        }
        ESP_LOGI(TAG, "camera photo saved: %s (%u bytes)",
                 final_path, (unsigned)len);
    } else {
        ESP_LOGW(TAG, "camera photo save failed (%u bytes)", (unsigned)len);
    }
    xSemaphoreGive(s_sd_lock);
    if (ok) {
        notify_stat();
    }
    return ok;
}

#if CONFIG_HOMEHUB_MEDIA_HUB
/* The highest NNN among PREFIX###.ext files in a media folder. */
static int scan_media_max(const char *dir_path, const char *prefix,
                          const char *ext)
{
    int max_num = 0;
    DIR *dir = opendir(dir_path);
    if (dir != NULL) {
        struct dirent *ent;
        size_t plen = strlen(prefix);
        while ((ent = readdir(dir)) != NULL) {
            const char *name = ent->d_name;
            if (strncmp(name, prefix, plen) != 0) {
                continue;
            }
            char *end = NULL;
            long n = strtol(name + plen, &end, 10);
            if (end != name + plen && strcmp(end, ext) == 0 && n > max_num) {
                max_num = (int)n;
            }
        }
        closedir(dir);
    }
    return max_num;
}

/* COMMIT for the media types: rename the temp file to its numbered
 * final name. A WAV joins the most recent video (the app sends the
 * video first, then its soundtrack). */
static void commit_media_file(void)
{
    char final_path[300];
    const char *kind = "";
    switch (s_xfer_type) {
    case XFER_TYPE_MP3: {
        int num = scan_media_max(MUSIC_DIR, "MP3_", ".mp3") + 1;
        snprintf(final_path, sizeof(final_path), MUSIC_DIR "/MP3_%03d.mp3", num);
        kind = "music";
        break;
    }
    case XFER_TYPE_MJPEG: {
        int num = scan_media_max(VIDEOS_DIR, "VID_", ".mjpeg") + 1;
        snprintf(final_path, sizeof(final_path), VIDEOS_DIR "/VID_%03d.mjpeg", num);
        s_last_video_num = num;
        kind = "video";
        break;
    }
    case XFER_TYPE_WAV: {
        int num = s_last_video_num;
        if (num <= 0) {
            num = scan_media_max(VIDEOS_DIR, "VID_", ".mjpeg");
        }
        if (num <= 0) {
            num = 1;
        }
        snprintf(final_path, sizeof(final_path), VIDEOS_DIR "/VID_%03d.wav", num);
        kind = "soundtrack";
        break;
    }
    case XFER_TYPE_TEXT: {
        int num = scan_media_max(TEXTS_DIR, "TXT_", ".txt") + 1;
        snprintf(final_path, sizeof(final_path), TEXTS_DIR "/TXT_%03d.txt", num);
        kind = "text";
        break;
    }
    default:
        unlink(s_xfer_tmp);
        set_error(PHOTO_ERR_FORMAT);
        notify_stat();
        return;
    }
    if (rename(s_xfer_tmp, final_path) != 0) {
        unlink(s_xfer_tmp);
        set_error(PHOTO_ERR_FULL);
        notify_stat();
        return;
    }
    set_progress(s_xfer_total, s_xfer_total);
    set_state(PHOTO_SHOWING);
    ESP_LOGI(TAG, "COMMIT ok: %s (%s)", final_path, kind);
    notify_stat();
}
#endif /* CONFIG_HOMEHUB_MEDIA_HUB */

static void handle_commit(void)
{
    if (!s_xfer_active) {
        set_error(PHOTO_ERR_FORMAT);
        notify_stat();
        return;
    }
    if (s_xfer_recv != s_xfer_total) {
        ESP_LOGW(TAG, "COMMIT incomplete: %lu / %lu",
                 (unsigned long)s_xfer_recv, (unsigned long)s_xfer_total);
        xfer_discard();
        set_error(PHOTO_ERR_FORMAT);
        notify_stat();
        return;
    }
    if (s_xfer_crc != s_expected_crc) {
        ESP_LOGW(TAG, "COMMIT CRC mismatch: got %08lx want %08lx",
                 (unsigned long)s_xfer_crc, (unsigned long)s_expected_crc);
        xfer_discard();
        set_error(PHOTO_ERR_CRC);
        notify_stat();
        return;
    }

    fclose(s_xfer_file);
    s_xfer_file = NULL;
    s_xfer_active = false;

#if CONFIG_HOMEHUB_MEDIA_HUB
    if (s_xfer_type != XFER_TYPE_JPEG) {
        commit_media_file();
        return;
    }
#endif

    if (s_sd_lock) {
        xSemaphoreTake(s_sd_lock, portMAX_DELAY);
    }
    int max_num = 0;
    scan_photos(NULL, &max_num);
    int num = max_num + 1;
    char final_path[sizeof(PHOTOS_DIR) + 32];
    snprintf(final_path, sizeof(final_path), PHOTOS_DIR "/IMG_%03d.jpg", num);
    if (rename(RECV_TMP_PATH, final_path) != 0) {
        if (s_sd_lock) {
            xSemaphoreGive(s_sd_lock);
        }
        unlink(RECV_TMP_PATH);
        set_error(PHOTO_ERR_FULL);
        notify_stat();
        return;
    }
    refresh_count();
    state_update(fn_set_current, (void *)(uintptr_t)num);
    if (s_sd_lock) {
        xSemaphoreGive(s_sd_lock);
    }
    muse_ui_photo_ai_set_callback(NULL);   /* a received photo replaces the preview */
    set_progress(s_xfer_total, s_xfer_total);
    set_state(PHOTO_DECODING);
    notify_stat();
    ESP_LOGI(TAG, "COMMIT ok: %s", final_path);

    if (s_frame_on) {
        /* The frame is up: the new photo joins the list. In the
         * slideshow it is shown at once, clock overlay included; in
         * the grid the page is redrawn; a photo opened from the grid
         * stays open. */
        frame_rebuild_list();
        set_state(PHOTO_SHOWING);
        if (s_frame_view == FRAME_VIEW_SLIDE) {
            s_frame_num = (uint16_t)num;
            frame_render();
        } else if (s_frame_view == FRAME_VIEW_GRID) {
            frame_render_grid();
        }
    }
#if CONFIG_HOMEHUB_MEDIA_HUB
    else if (s_video_playing) {
        /* Stored; the video on screen keeps playing. */
        set_state(PHOTO_SHOWING);
    }
#endif
    else if (show_photo(final_path)) {
        set_state(PHOTO_SHOWING);
    } else {
        /* The file is stored; only the display failed. */
        set_error(PHOTO_ERR_DECODE);
    }
    notify_stat();
}

static void handle_clear(void)
{
    xfer_discard();
    if (sd_ensure() == ESP_OK) {
        DIR *dir = opendir(PHOTOS_DIR);
        if (dir != NULL) {
            struct dirent *ent;
            char path[sizeof(PHOTOS_DIR) + 264];
            while ((ent = readdir(dir)) != NULL) {
                if (parse_img_name(ent->d_name, NULL)) {
                    snprintf(path, sizeof(path), PHOTOS_DIR "/%s", ent->d_name);
                    unlink(path);
                }
            }
            closedir(dir);
        }
    }
    refresh_count();
    state_update(fn_set_current, (void *)(uintptr_t)0);
    set_state(PHOTO_SHOWING);
    if (s_frame_on) {
        /* The frame stays up, back in the slideshow showing the
         * clock alone (a photo opened from the grid is gone too). */
        frame_rebuild_list();
        s_frame_num = 0;
        if (s_frame_view != FRAME_VIEW_SLIDE) {
            s_frame_view = FRAME_VIEW_SLIDE;
            muse_ui_frame_list_button_set(MUSE_UI_FRAME_LIST_BUTTON_GRID,
                                          frame_list_button_tapped);
        }
        frame_render();
    } else {
        muse_ui_image_hide();
    }
    ESP_LOGI(TAG, "CLEAR done");
    notify_stat();
}

static void handle_ctrl(const uint8_t *buf, uint16_t len)
{
    if (len < 1) {
        return;
    }
    uint8_t op = buf[0];
    ESP_LOGI(TAG, "CTRL op=0x%02x len=%u", op, len);
    switch (op) {
    case OP_BEGIN:
        handle_begin(buf, len);
        break;
    case OP_COMMIT:
        handle_commit();
        break;
    case OP_SETTINGS: {
        if (len < 5) {
            return;
        }
        uint16_t iv = rd_u16le(&buf[1]);
        if (iv < 1) iv = 1;
        if (iv > 3600) iv = 3600;
        uint8_t order = buf[3] <= 1 ? buf[3] : 0;
        uint8_t scale = buf[4] <= 2 ? buf[4] : 0;
        xSemaphoreTake(s_state_lock, portMAX_DELAY);
        s_state.interval_s = iv;
        s_state.order = order;
        s_state.scale = scale;
        xSemaphoreGive(s_state_lock);
        settings_save(iv, order, scale);
        ESP_LOGI(TAG, "SETTINGS interval=%u order=%u scale=%u", iv, order, scale);
        notify_stat();
        break;
    }
    case OP_CLEAR:
        handle_clear();
        break;
    case OP_ABORT:
        xfer_discard();
        set_state(PHOTO_SHOWING);
        ESP_LOGI(TAG, "ABORT");
        notify_stat();
        break;
    case OP_NEXT:
        if (s_frame_on && s_frame_view != FRAME_VIEW_GRID) {
            frame_step(1);
        } else {
            notify_stat();
        }
        break;
    case OP_PREV:
        if (s_frame_on && s_frame_view != FRAME_VIEW_GRID) {
            frame_step(-1);
        } else {
            notify_stat();
        }
        break;
    default:
        ESP_LOGW(TAG, "unknown CTRL op 0x%02x", op);
        break;
    }
}

static void handle_data(const uint8_t *buf, uint16_t len)
{
    if (!s_xfer_active || s_xfer_file == NULL) {
        return;
    }
    if (s_xfer_recv + len > s_xfer_total) {
        ESP_LOGW(TAG, "DATA overrun: %lu + %u > %lu",
                 (unsigned long)s_xfer_recv, len, (unsigned long)s_xfer_total);
        xfer_discard();
        set_error(PHOTO_ERR_SIZE);
        notify_stat();
        return;
    }
    if (fwrite(buf, 1, len, s_xfer_file) != len) {
        xfer_discard();
        set_error(PHOTO_ERR_FULL);
        notify_stat();
        return;
    }
    s_xfer_crc = esp_rom_crc32_le(s_xfer_crc, buf, len);
    s_xfer_recv += len;
    set_progress(s_xfer_recv, s_xfer_total);
    if (s_xfer_recv - s_last_notified >= STAT_NOTIFY_STEP ||
        s_xfer_recv == s_xfer_total) {
        s_last_notified = s_xfer_recv;
        notify_stat();
    }
}

#if CONFIG_HOMEHUB_MEDIA_HUB
/* ---------------- media hub: MJPEG video player ------------------ */

#define VIDEO_MAX        64
#define VID_READ_BYTES   (256 * 1024)
#define VID_FRAME_MAX    (1536 * 1024)
#define VIDEO_FRAME_MS   66   /* 15 fps */

static uint16_t s_video_nums[VIDEO_MAX];
static int s_video_count;

static void scan_videos(void)
{
    s_video_count = 0;
    DIR *dir = opendir(VIDEOS_DIR);
    if (dir != NULL) {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL && s_video_count < VIDEO_MAX) {
            const char *name = ent->d_name;
            if (strncmp(name, "VID_", 4) != 0) {
                continue;
            }
            char *end = NULL;
            long n = strtol(name + 4, &end, 10);
            if (end != name + 4 && strcmp(end, ".mjpeg") == 0 && n > 0) {
                s_video_nums[s_video_count++] = (uint16_t)n;
            }
        }
        closedir(dir);
    }
    for (int i = 1; i < s_video_count; i++) {
        uint16_t v = s_video_nums[i];
        int j = i - 1;
        while (j >= 0 && s_video_nums[j] > v) {
            s_video_nums[j + 1] = s_video_nums[j];
            j--;
        }
        s_video_nums[j + 1] = v;
    }
}

/* Streaming MJPEG frame extractor: a read window over the file,
 * scanned for SOI/EOI marker pairs. Entropy data byte-stuffs its
 * FF bytes, so FFD9 only ever appears as a frame end. */
typedef struct {
    FILE *f;
    uint8_t *buf;
    size_t len;
    bool eof;
} mjpeg_t;

static mjpeg_t s_mjpeg;
static uint8_t *s_vid_frame;
static volatile bool s_wav_stop;
static uint32_t s_video_next_ms;

static bool mjpeg_fill(void)
{
    if (s_mjpeg.eof) {
        return s_mjpeg.len > 0;
    }
    size_t n = fread(s_mjpeg.buf + s_mjpeg.len, 1,
                     VID_FRAME_MAX + VID_READ_BYTES - s_mjpeg.len, s_mjpeg.f);
    if (n == 0) {
        s_mjpeg.eof = true;
        return s_mjpeg.len > 0;
    }
    s_mjpeg.len += n;
    return true;
}

/* Copy the next complete frame into s_vid_frame. False at the end
 * of the stream or on an oversized frame. */
static bool mjpeg_next(size_t *len_out)
{
    bool have_soi = false;
    for (;;) {
        if (!have_soi) {
            size_t soi = SIZE_MAX;
            for (size_t i = 0; i + 1 < s_mjpeg.len; i++) {
                if (s_mjpeg.buf[i] == 0xFF && s_mjpeg.buf[i + 1] == 0xD8) {
                    soi = i;
                    break;
                }
            }
            if (soi == SIZE_MAX) {
                /* Keep a trailing FF: it may be half of a split SOI. */
                if (s_mjpeg.len > 0 && s_mjpeg.buf[s_mjpeg.len - 1] == 0xFF) {
                    s_mjpeg.buf[0] = 0xFF;
                    s_mjpeg.len = 1;
                } else {
                    s_mjpeg.len = 0;
                }
                if (!mjpeg_fill()) {
                    return false;
                }
                continue;
            }
            if (soi > 0) {
                memmove(s_mjpeg.buf, s_mjpeg.buf + soi, s_mjpeg.len - soi);
                s_mjpeg.len -= soi;
            }
            have_soi = true;
        }
        size_t eoi = SIZE_MAX;
        for (size_t i = 2; i + 1 < s_mjpeg.len; i++) {
            if (s_mjpeg.buf[i] == 0xFF && s_mjpeg.buf[i + 1] == 0xD9) {
                eoi = i + 2;
                break;
            }
        }
        if (eoi != SIZE_MAX) {
            if (eoi > VID_FRAME_MAX) {
                return false;
            }
            memcpy(s_vid_frame, s_mjpeg.buf, eoi);
            memmove(s_mjpeg.buf, s_mjpeg.buf + eoi, s_mjpeg.len - eoi);
            s_mjpeg.len -= eoi;
            *len_out = eoi;
            return true;
        }
        if (s_mjpeg.len >= VID_FRAME_MAX) {
            return false;
        }
        if (!mjpeg_fill()) {
            return false;
        }
    }
}

/* The video's WAV soundtrack: streamed on its own task, downmixed
 * and linearly resampled to the audio path's 16 kHz mono, paced
 * against the wall clock so it stays with the frames. */
static void wav_task(void *arg)
{
    char path[300];
    snprintf(path, sizeof(path), "%s", (const char *)arg);
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        vTaskDelete(NULL);
        return;
    }
    uint8_t hdr[128];
    size_t hn = fread(hdr, 1, sizeof(hdr), f);
    uint32_t rate = 0;
    int channels = 0, bits = 0;
    long data_off = -1;
    if (hn >= 44 && memcmp(hdr, "RIFF", 4) == 0) {
        size_t off = 12;
        while (off + 8 <= hn) {
            uint32_t csize = rd_u32le(hdr + off + 4);
            if (memcmp(hdr + off, "fmt ", 4) == 0 && csize >= 16) {
                channels = rd_u16le(hdr + off + 10);
                rate = rd_u32le(hdr + off + 12);
                bits = rd_u16le(hdr + off + 22);
            } else if (memcmp(hdr + off, "data", 4) == 0) {
                data_off = (long)(off + 8);
                break;
            }
            if (csize > sizeof(hdr)) {
                break;   /* header chunks past the window: unsupported */
            }
            off += 8 + csize + (csize & 1);
        }
    }
    if (data_off < 0 || bits != 16 || channels < 1 || channels > 2 || rate == 0) {
        ESP_LOGW(TAG, "wav unsupported: rate=%lu ch=%d bits=%d",
                 (unsigned long)rate, channels, bits);
        fclose(f);
        vTaskDelete(NULL);
        return;
    }
    fseek(f, data_off, SEEK_SET);
    int16_t *raw = heap_caps_malloc(2048 * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    int16_t *mono = heap_caps_malloc(2049 * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    int16_t *out = heap_caps_malloc(4352 * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (!raw || !mono || !out) {
        heap_caps_free(raw);
        heap_caps_free(mono);
        heap_caps_free(out);
        fclose(f);
        vTaskDelete(NULL);
        return;
    }
    double step = (double)rate / MUSE_AUDIO_RATE, phase = 0;
    int16_t prev = 0;
    int64_t t0 = esp_timer_get_time();
    int64_t out_total = 0;
    while (!s_wav_stop) {
        size_t got = fread(raw, sizeof(int16_t) * (size_t)channels, 2048, f);
        if (got == 0) {
            break;
        }
        for (size_t i = 0; i < got; i++) {
            mono[i + 1] = channels == 2
                              ? (int16_t)(((int32_t)raw[2 * i] + raw[2 * i + 1]) / 2)
                              : raw[i];
        }
        int produced = 0;
        for (;;) {
            int i0 = (int)phase;
            if (i0 >= (int)got) {
                break;
            }
            double frac = phase - i0;
            int32_t a = i0 == 0 ? prev : mono[i0];
            int32_t b = mono[i0 + 1];
            out[produced++] = (int16_t)(a + (int32_t)((b - a) * frac));
            phase += step;
            if (produced == 4352) {
                muse_audio_write(out, 4352);
                out_total += 4352;
                produced = 0;
            }
        }
        prev = mono[got];
        phase -= (double)got;
        if (phase < 0) {
            phase = 0;
        }
        for (int off = 0; off < produced; off += MUSE_AUDIO_CHUNK) {
            int n = produced - off;
            if (n > MUSE_AUDIO_CHUNK) {
                n = MUSE_AUDIO_CHUNK;
            }
            muse_audio_write(out + off, (size_t)n);
        }
        out_total += produced;
        /* Pace: never run more than ~150 ms ahead of the clock. */
        int64_t elapsed_ms = (esp_timer_get_time() - t0) / 1000;
        int64_t target_ms = out_total / 16;
        if (target_ms > elapsed_ms + 150) {
            int64_t wait = target_ms - elapsed_ms - 150;
            vTaskDelay(pdMS_TO_TICKS(wait > 500 ? 500 : (uint32_t)wait));
        }
    }
    heap_caps_free(raw);
    heap_caps_free(mono);
    heap_caps_free(out);
    fclose(f);
    vTaskDelete(NULL);
}

static void video_tap_cb(int x, int y)
{
    (void)x;
    (void)y;
    if (s_queue != NULL) {
        post_msg(MSG_VIDEO_TAP, NULL, 0);
    }
}

static void video_stop(bool hide)
{
    if (!s_video_playing) {
        return;
    }
    s_video_playing = false;
    s_wav_stop = true;
    if (s_mjpeg.f != NULL) {
        fclose(s_mjpeg.f);
        s_mjpeg.f = NULL;
    }
    muse_ui_tap_overlay_set(NULL);
    if (hide) {
        muse_ui_image_hide();
    }
    ESP_LOGI(TAG, "video stop");
}

static bool video_start(int num)
{
    if (!frame_ensure_fb()) {
        return false;
    }
    char path[300];
    snprintf(path, sizeof(path), VIDEOS_DIR "/VID_%03d.mjpeg", num);
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return false;
    }
    if (s_mjpeg.buf == NULL) {
        s_mjpeg.buf = heap_caps_malloc(VID_FRAME_MAX + VID_READ_BYTES,
                                       MALLOC_CAP_SPIRAM);
    }
    if (s_vid_frame == NULL) {
        s_vid_frame = heap_caps_malloc(VID_FRAME_MAX, MALLOC_CAP_SPIRAM);
    }
    if (s_mjpeg.buf == NULL || s_vid_frame == NULL) {
        fclose(f);
        return false;
    }
    video_stop(false);
    muse_ui_photo_ai_set_callback(NULL);
    if (s_frame_on) {
        frame_exit();
    }
    s_mjpeg.f = f;
    s_mjpeg.len = 0;
    s_mjpeg.eof = false;
    s_video_playing = true;
    s_video_next_ms = now_ms();
    muse_ui_image_hide();
    muse_ui_tap_overlay_set(video_tap_cb);
    static char wav_path[300];
    snprintf(wav_path, sizeof(wav_path), VIDEOS_DIR "/VID_%03d.wav", num);
    if (access(wav_path, F_OK) == 0) {
        s_wav_stop = false;
        xTaskCreate(wav_task, "vid_wav", 6144, wav_path, 5, NULL);
    }
    ESP_LOGI(TAG, "video start VID_%03d", num);
    return true;
}

/* Per idle tick from the receive task while a video plays: leave
 * for a conversation, otherwise decode the next frame at 15 fps. */
static void video_tick(void)
{
    if (!s_video_playing) {
        return;
    }
    muse_mode_t mode = muse_state_mode(NULL);
    if (mode == MUSE_MODE_LISTENING || mode == MUSE_MODE_THINKING ||
        mode == MUSE_MODE_SPEAKING || muse_link_state() == MUSE_LINK_CONFIRM) {
        video_stop(true);
        return;
    }
    uint32_t now = now_ms();
    if ((int32_t)(now - s_video_next_ms) < 0) {
        return;
    }
    size_t len = 0;
    if (!mjpeg_next(&len)) {
        video_stop(false);   /* end of stream: keep the last frame */
        return;
    }
    if (!frame_ensure_fb()) return;
    memset(s_frame_fb, 0, (size_t)s_panel_w * s_panel_h * sizeof(uint16_t));
    if (fb_decode_mem(s_vid_frame, len, s_frame_fb, s_panel_w, s_panel_h)) {
        frame_push(0, s_panel_h);
    }
    s_video_next_ms += VIDEO_FRAME_MS;
    if ((int32_t)(now - s_video_next_ms) > 200) {
        s_video_next_ms = now;   /* fell behind: resync, don't spiral */
    }
}

static void video_show_list(void)
{
    scan_videos();
    static char rows[VIDEO_MAX][40];
    const char *items[VIDEO_MAX];
    int n = s_video_count;
    if (n == 0) {
        items[0] = "動画がありません（iPhoneから転送してください）";
        n = 1;
    } else {
        for (int i = 0; i < n; i++) {
            snprintf(rows[i], sizeof(rows[i]), "VID_%03d.mjpeg",
                     s_video_nums[i]);
            items[i] = rows[i];
        }
    }
    muse_ui_media_show_list(MUSE_UI_MEDIA_VIDEO, "動画", items, n);
}

static void handle_media_video(int ev, int index)
{
    switch (ev) {
    case MUSE_UI_MEDIA_EV_OPEN:
        video_show_list();
        break;
    case MUSE_UI_MEDIA_EV_ITEM:
        if (index >= 0 && index < s_video_count) {
            muse_ui_media_close();
            video_start(s_video_nums[index]);
        }
        break;
    case MUSE_UI_MEDIA_EV_STOP:
        video_stop(true);
        break;
    default:
        break;
    }
}

static void video_ui_cb(muse_ui_media_event_t ev, int index)
{
    if (s_queue != NULL) {
        uint8_t b[4] = { (uint8_t)ev, (uint8_t)(index & 0xFF),
                         (uint8_t)((index >> 8) & 0xFF), 0 };
        post_msg(MSG_MEDIA_VIDEO, b, sizeof(b));
    }
}

/* ---------------- media hub: hourglass timer --------------------- */

typedef enum {
    TIMER_ARMED,    /* set; starts on the flip (or a tap) */
    TIMER_RUNNING,
    TIMER_DONE,     /* alarming until flipped again or tapped */
} timer_state_t;

static timer_state_t s_timer_state = TIMER_ARMED;
static int s_timer_minutes = 3;
static uint32_t s_timer_deadline_ms;
static int s_timer_last_shown_sec = -1;
static orient_t s_timer_done_orient;
static volatile bool s_alarm_on;

static void timer_settings_load(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    uint16_t v = 0;
    if (nvs_get_u16(h, "timer_min", &v) == ESP_OK && v >= 1 && v <= 180) {
        s_timer_minutes = v;
    }
    nvs_close(h);
}

static void timer_settings_save(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_u16(h, "timer_min", (uint16_t)s_timer_minutes);
    nvs_commit(h);
    nvs_close(h);
}

static void timer_render(void)
{
    if (!frame_ensure_fb()) return;
    fb_fill_rect(0, 0, s_panel_w - 1, s_panel_h - 1, fb_px(10, 10, 16));
    int remain_s;
    if (s_timer_state == TIMER_RUNNING) {
        int32_t left = (int32_t)(s_timer_deadline_ms - now_ms());
        remain_s = left > 0 ? (int)((left + 999) / 1000) : 0;
    } else if (s_timer_state == TIMER_DONE) {
        remain_s = 0;
    } else {
        remain_s = s_timer_minutes * 60;
    }
    char buf[16];
    snprintf(buf, sizeof(buf), "%02d:%02d", remain_s / 60, remain_s % 60);
    fb_draw_text(s_panel_w / 2, s_panel_h / 2 - 50, buf, 12, fb_px(235, 235, 240));
    const char *hint = s_timer_state == TIMER_RUNNING ? "FLIP BACK TO CANCEL"
                       : s_timer_state == TIMER_DONE ? "TIME UP"
                                                     : "FLIP TO START";
    fb_draw_text(s_panel_w / 2, s_panel_h / 2 + 60, hint, 2, fb_px(120, 120, 135));
    frame_push(0, s_panel_h);
    s_timer_last_shown_sec = remain_s;
}

static void alarm_task(void *arg)
{
    (void)arg;
    int16_t *tone = heap_caps_malloc(3200 * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (tone != NULL) {
        for (int i = 0; i < 3200; i++) {
            tone[i] = (int16_t)(sinf(2.0f * 3.14159265f * 880.0f *
                                     (float)i / MUSE_AUDIO_RATE) *
                                12000);
        }
    }
    uint32_t until = now_ms() + 60000;
    while (s_alarm_on && (int32_t)(until - now_ms()) > 0) {
        for (int b = 0; b < 3 && s_alarm_on && tone != NULL; b++) {
            muse_audio_write(tone, 3200);   /* one 200 ms beep */
            vTaskDelay(pdMS_TO_TICKS(120));
        }
        vTaskDelay(pdMS_TO_TICKS(700));
    }
    heap_caps_free(tone);
    s_alarm_on = false;
    vTaskDelete(NULL);
}

static void timer_start_count(void)
{
    s_timer_state = TIMER_RUNNING;
    s_timer_deadline_ms = now_ms() + (uint32_t)s_timer_minutes * 60000u;
    s_timer_last_shown_sec = -1;
    timer_render();
    ESP_LOGI(TAG, "timer start: %d min", s_timer_minutes);
}

static void timer_cancel(void)
{
    s_alarm_on = false;
    s_timer_state = TIMER_ARMED;
    s_timer_last_shown_sec = -1;
    if (s_frame_on && s_frame_view == FRAME_VIEW_TIMER) {
        timer_render();
    }
}

static void timer_finish(void)
{
    s_timer_state = TIMER_DONE;
    s_timer_done_orient = orientation_current();
    timer_render();
    s_alarm_on = true;
    xTaskCreate(alarm_task, "timer_alarm", 4096, NULL, 5, NULL);
    ESP_LOGI(TAG, "timer done");
}

/* Per idle tick from frame_tick() while the timer view is up. */
static void timer_tick(void)
{
    orient_t o = orientation_current();
    static orient_t last_o = ORIENT_LANDSCAPE;
    if (o != last_o) {
        last_o = o;
        s_timer_last_shown_sec = -1;   /* redraw in the new hold */
        if (s_timer_state != TIMER_RUNNING) {
            timer_render();
        }
    }
    switch (s_timer_state) {
    case TIMER_ARMED:
        if (o == ORIENT_UPSIDE_DOWN) {
            timer_start_count();
        }
        break;
    case TIMER_RUNNING:
        if (o == ORIENT_LANDSCAPE) {
            timer_cancel();
            return;
        }
        if ((int32_t)(s_timer_deadline_ms - now_ms()) <= 0) {
            timer_finish();
            return;
        }
        {
            int32_t left = (int32_t)(s_timer_deadline_ms - now_ms());
            int remain_s = (int)((left + 999) / 1000);
            if (remain_s != s_timer_last_shown_sec) {
                timer_render();
            }
        }
        break;
    case TIMER_DONE:
        if (o != s_timer_done_orient) {
            timer_cancel();
        }
        break;
    }
}

static void timer_tap(void)
{
    if (s_timer_state == TIMER_ARMED) {
        timer_start_count();
    } else {
        timer_cancel();
    }
}

static void timer_on_frame_exit(void)
{
    if (s_frame_view == FRAME_VIEW_TIMER) {
        s_alarm_on = false;
        s_timer_state = TIMER_ARMED;
    }
}

/* Enter the frame in its timer view (from the APPS panel). */
static void timer_enter_view(void)
{
    if (!frame_ensure_fb()) {
        return;
    }
    if (!s_frame_on) {
        (void)sd_ensure();
        s_frame_on = true;
        muse_ui_frame_button_set(MUSE_UI_FRAME_BUTTON_MUSE, frame_button_tapped);
        muse_ui_frame_list_button_set(MUSE_UI_FRAME_LIST_BUTTON_GRID,
                                      frame_list_button_tapped);
        muse_ui_tap_overlay_set(frame_tap_cb);
        muse_ui_image_hide();
    }
    s_frame_view = FRAME_VIEW_TIMER;
    s_timer_last_shown_sec = -1;
    timer_render();
}

static const int TIMER_PRESETS[] = { 1, 3, 5, 10, 15, 30, 60 };
#define TIMER_PRESET_COUNT ((int)(sizeof(TIMER_PRESETS) / sizeof(TIMER_PRESETS[0])))

static void timer_show_list(void)
{
    static char rows[TIMER_PRESET_COUNT + 1][48];
    const char *items[TIMER_PRESET_COUNT + 1];
    int n = 0;
    snprintf(rows[n], sizeof(rows[n]), "今すぐスタート（%d分）", s_timer_minutes);
    items[n] = rows[n];
    n++;
    for (int i = 0; i < TIMER_PRESET_COUNT; i++) {
        snprintf(rows[n], sizeof(rows[n]), "%s%d分",
                 TIMER_PRESETS[i] == s_timer_minutes ? "> " : "",
                 TIMER_PRESETS[i]);
        items[n] = rows[n];
        n++;
    }
    muse_ui_media_show_list(MUSE_UI_MEDIA_TIMER, "タイマー", items, n);
}

static void handle_media_timer(int ev, int index)
{
    switch (ev) {
    case MUSE_UI_MEDIA_EV_OPEN:
        timer_show_list();
        break;
    case MUSE_UI_MEDIA_EV_ITEM:
        if (index == 0) {
            muse_ui_media_close();
            timer_enter_view();
            if (s_frame_view == FRAME_VIEW_TIMER) {
                timer_start_count();
            }
        } else if (index >= 1 && index - 1 < TIMER_PRESET_COUNT) {
            s_timer_minutes = TIMER_PRESETS[index - 1];
            timer_settings_save();
            s_timer_state = TIMER_ARMED;
            muse_ui_media_close();
            timer_enter_view();
        }
        break;
    case MUSE_UI_MEDIA_EV_STOP:
        timer_cancel();
        break;
    default:
        break;
    }
}

static void timer_ui_cb(muse_ui_media_event_t ev, int index)
{
    if (s_queue != NULL) {
        uint8_t b[4] = { (uint8_t)ev, (uint8_t)(index & 0xFF),
                         (uint8_t)((index >> 8) & 0xFF), 0 };
        post_msg(MSG_MEDIA_TIMER, b, sizeof(b));
    }
}
#endif /* CONFIG_HOMEHUB_MEDIA_HUB */

/* Camera preview and photo folder, on the receive task. */
static void handle_show_photo(const char *path)
{
#if CONFIG_HOMEHUB_MEDIA_HUB
    if (s_video_playing) {
        video_stop(true);
    }
#endif
    if (s_frame_on) {
        frame_exit();
    }
    if (show_photo(path)) {
        set_state(PHOTO_SHOWING);
    } else {
        set_error(PHOTO_ERR_DECODE);
    }
    notify_stat();
}

static void handle_open_folder(void)
{
#if CONFIG_HOMEHUB_MEDIA_HUB
    if (s_video_playing) {
        video_stop(true);
    }
#endif
    if (!s_frame_on) {
        frame_enter();
    }
    if (!s_frame_on) {
        return;
    }
#if CONFIG_HOMEHUB_MEDIA_HUB
    timer_on_frame_exit();   /* leaving the timer view cancels it */
#endif
    frame_rebuild_list();
    s_frame_view = FRAME_VIEW_GRID;
    s_grid_page = s_frame_count > 0
                      ? (s_frame_count - 1) / GRID_PER_PAGE : 0;
    muse_ui_frame_list_button_set(MUSE_UI_FRAME_LIST_BUTTON_PLAY,
                                  frame_list_button_tapped);
    frame_render_grid();
    ESP_LOGI(TAG, "photo folder open (%d photos)", s_frame_count);
}

bool photo_rx_camera_begin(void) { return s_queue && post_msg(MSG_CAMERA_BEGIN, NULL, 0); }

bool photo_rx_show_photo(const char *path)
{
    if (!path || !s_queue) {
        return false;
    }
    size_t len = strlen(path) + 1;
    return len <= 512 && post_msg(MSG_SHOW_PHOTO,
                                  (const uint8_t *)path, (uint16_t)len);
}

bool photo_rx_open_photo_folder(void)
{
    return s_queue && post_msg(MSG_OPEN_FOLDER, NULL, 0);
}

#if CONFIG_HOMEHUB_MEDIA_HUB
static void photos_ui_cb(muse_ui_media_event_t ev, int index)
{
    (void)index;
    if (ev == MUSE_UI_MEDIA_EV_OPEN) {
        muse_ui_media_close();
        (void)photo_rx_open_photo_folder();
    }
}
#endif

static void rx_task(void *arg)
{
    (void)arg;
    for (;;) {
        rx_msg_t *m = NULL;
        if (xQueueReceive(s_queue, &m, pdMS_TO_TICKS(FRAME_TICK_MS)) != pdTRUE) {
            /* Idle tick: the photo frame's slideshow and clock.
             * Messages still wake the receive at once, so transfer
             * throughput is unaffected. */
            frame_tick();
            continue;
        }
        switch (m->type) {
        case MSG_CTRL:
            handle_ctrl(m->data, m->len);
            break;
        case MSG_FRAME_TOGGLE:
#if CONFIG_HOMEHUB_MEDIA_HUB
            if (s_video_playing) {
                video_stop(true);
            }
#endif
            if (s_frame_on) {
                frame_exit();
            } else {
                frame_enter();
            }
            break;
        case MSG_LIST_BTN:
            frame_list_toggle();
            break;
        case MSG_TAP:
            if (m->len >= 4) {
                frame_handle_tap(rd_u16le(&m->data[0]), rd_u16le(&m->data[2]));
            }
            break;
#if CONFIG_HOMEHUB_MEDIA_HUB
        case MSG_MEDIA_VIDEO:
            if (m->len >= 3) {
                handle_media_video(m->data[0],
                                   (int)(int16_t)(m->data[1] | (m->data[2] << 8)));
            }
            break;
        case MSG_MEDIA_TIMER:
            if (m->len >= 3) {
                handle_media_timer(m->data[0],
                                   (int)(int16_t)(m->data[1] | (m->data[2] << 8)));
            }
            break;
        case MSG_VIDEO_TAP:
            video_stop(true);
            break;
#endif
        case MSG_GALLERY_START: {
            frame_exit();
            s_gallery_home=true; s_gallery_booted=true;
            nvs_handle_t nvs;
            if (nvs_open(NVS_NS,NVS_READWRITE,&nvs)==ESP_OK) {
                nvs_set_u8(nvs,"gallery",1); nvs_set_u8(nvs,"order",0); nvs_set_u16(nvs,"interval",10); nvs_commit(nvs); nvs_close(nvs);
            }
            xSemaphoreTake(s_state_lock,portMAX_DELAY); s_state.interval_s=10; s_state.order=0; xSemaphoreGive(s_state_lock);
            frame_enter();
            break;
        }
        case MSG_CAMERA_BEGIN:
#if CONFIG_HOMEHUB_MEDIA_HUB
            video_stop(true);
#endif
            frame_exit();
            break;
        case MSG_SHOW_PHOTO:
            if (m->len > 0) {
                m->data[m->len - 1] = '\0';
                handle_show_photo((const char *)m->data);
            }
            break;
        case MSG_OPEN_FOLDER:
            handle_open_folder();
            break;
        case MSG_DATA:
            handle_data(m->data, m->len);
            break;
        case MSG_CONNECTED:
            notify_stat();
            break;
        case MSG_DISCONNECTED:
            if (s_xfer_active) {
                ESP_LOGW(TAG, "disconnect mid-transfer; discarding");
                xfer_discard();
                set_state(PHOTO_SHOWING);
            }
            break;
        }
        free(m);
    }
}

/* ---------------- GATT ------------------------------------------- */

static int ctrl_access(uint16_t conn_handle, uint16_t attr_handle,
                       struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)arg;
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    uint8_t buf[16];
    uint16_t len = 0;
    if (ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &len) != 0) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    if (!post_msg(MSG_CTRL, buf, len)) {
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    return 0;
}

static int data_access(uint16_t conn_handle, uint16_t attr_handle,
                       struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)arg;
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
    uint8_t *buf = malloc(len ? len : 1);
    if (buf == NULL) {
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    uint16_t out_len = 0;
    if (ble_hs_mbuf_to_flat(ctxt->om, buf, len, &out_len) != 0) {
        free(buf);
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    rx_msg_t *m = malloc(sizeof(rx_msg_t) + out_len);
    if (m == NULL) {
        free(buf);
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    m->type = MSG_DATA;
    m->len = out_len;
    memcpy(m->data, buf, out_len);
    free(buf);
    if (xQueueSend(s_queue, &m, 0) != pdTRUE) {
        free(m);
        /* Queue full: drop the chunk. The size check at COMMIT will
         * fail and the sender retries the photo. */
        ESP_LOGW(TAG, "rx queue full; DATA chunk dropped");
    }
    return 0;
}

static int stat_access(uint16_t conn_handle, uint16_t attr_handle,
                       struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)arg;
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        uint8_t p[STAT_LEN];
        build_stat(p);
        return os_mbuf_append(ctxt->om, p, sizeof(p)) == 0
                   ? 0
                   : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static const struct ble_gatt_svc_def s_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(SVC_UUID),
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid = BLE_UUID16_DECLARE(CTRL_UUID),
                .access_cb = ctrl_access,
                .flags = BLE_GATT_CHR_F_WRITE,
            },
            {
                .uuid = BLE_UUID16_DECLARE(DATA_UUID),
                .access_cb = data_access,
                .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
            },
            {
                .uuid = BLE_UUID16_DECLARE(STAT_UUID),
                .access_cb = stat_access,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
                .val_handle = &s_stat_val_handle,
            },
            { 0 },
        },
    },
    { 0 },
};

const struct ble_gatt_svc_def *photo_rx_services(void)
{
    return s_svcs;
}

/* ---------------- GAP (chained from muse_glue) ------------------- */

int photo_rx_gap_event(struct ble_gap_event *ev)
{
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            s_conn_handle = ev->connect.conn_handle;
            if (s_queue != NULL) {
                post_msg(MSG_CONNECTED, NULL, 0);
            }
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
        if (s_queue != NULL) {
            post_msg(MSG_DISCONNECTED, NULL, 0);
        }
        break;
    default:
        break;
    }
    return 0;
}

/* ---------------- init ------------------------------------------- */

/* The corner button's tap callback, run in the LVGL task: hand the
 * toggle to the receive task, which owns the SD card, the decoder
 * and the display. */
static void frame_button_tapped(void)
{
    if (s_queue != NULL) {
        post_msg(MSG_FRAME_TOGGLE, NULL, 0);
    }
}

/* The bottom-right button's tap callback, run in the LVGL task. */
static void frame_list_button_tapped(void)
{
    if (s_queue != NULL) {
        post_msg(MSG_LIST_BTN, NULL, 0);
    }
}

/* The tap overlay's callback, run in the LVGL task: forward the
 * coordinates to the receive task. */
static void frame_tap_cb(int x, int y)
{
    if (s_queue != NULL && x >= 0 && y >= 0) {
        uint8_t b[4] = {
            (uint8_t)(x & 0xFF), (uint8_t)((x >> 8) & 0xFF),
            (uint8_t)(y & 0xFF), (uint8_t)((y >> 8) & 0xFF),
        };
        post_msg(MSG_TAP, b, sizeof(b));
    }
}

void photo_rx_start(void)
{
    static bool started;
    if (started) {
        return;
    }
    started = true;

    s_sd_dma = heap_caps_malloc(8192, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    s_state_lock = xSemaphoreCreateMutex();
    s_sd_lock = xSemaphoreCreateMutex();
    settings_load();

    s_queue = xQueueCreate(48, sizeof(rx_msg_t *));
    if (s_queue == NULL) {
        ESP_LOGE(TAG, "queue create failed");
        return;
    }
#if CONFIG_MUSE_BOARD_WAVESHARE_S3_LCD_35 && CONFIG_SPIRAM_XIP_FROM_PSRAM
    BaseType_t created=xTaskCreateWithCaps(rx_task,"photo_rx",8192,NULL,5,NULL,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
#else
    BaseType_t created=xTaskCreate(rx_task,"photo_rx",8192,NULL,5,NULL);
#endif
    if (created != pdPASS) {
        ESP_LOGE(TAG, "task create failed");
        return;
    }
    /* The frame's door: a photo glyph in the screen's bottom-left
     * corner (see muse_ui.h). The UI applies it once it is up. */
    muse_ui_frame_button_set(MUSE_UI_FRAME_BUTTON_ENTER, frame_button_tapped);
#if CONFIG_HOMEHUB_MEDIA_HUB
    muse_ui_media_set_callback(MUSE_UI_MEDIA_VIDEO, video_ui_cb);
    muse_ui_media_set_callback(MUSE_UI_MEDIA_TIMER, timer_ui_cb);
    muse_ui_media_set_callback(MUSE_UI_MEDIA_PHOTOS, photos_ui_cb);
    timer_settings_load();
#endif
    /* The frame's clock reads the system time: start SNTP so it is
     * set as soon as Wi-Fi has an address, without waiting for the
     * link to provide one. This is the e-paper clock's setup (it
     * hooks IP_EVENT_STA_GOT_IP and restarts sync on each address
     * gain); it only ever sets the UTC clock, which the frame keeps
     * rendering as JST by its +9h shift, so the two agree. */
    /* muse_glue_link_ready starts SNTP after Wi-Fi creates the event loop. */
#if CONFIG_HOMEHUB_WEATHER
    weather_start();
#endif
    ESP_LOGI(TAG, "photo receive ready (service FFF0)");
}

bool photo_rx_gallery_start(void) { return s_queue && post_msg(MSG_GALLERY_START,NULL,0); }
void photo_rx_gallery_status(int *count,int *interval,int *current,int *portrait)
{
    pr_state_t state; state_snapshot(&state);
    *count=s_frame_count; *interval=state.interval_s; *current=s_frame_num; *portrait=s_gallery_portrait;
}
