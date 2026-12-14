/* Built-in OV5640: shared SCCB, PSRAM DMA, live preview and SD capture.
 * All sensor/filesystem operations belong to this task. UI callbacks enqueue. */
#include "waveshare_camera.h"
#include "camera_avi.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <time.h>
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_camera.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
#include "muse_audio.h"
#include "muse_camera_ui.h"
#include "muse_chat.h"
#include "driver/usb_serial_jtag.h"
#include "esp_jpeg_dec.h"
#include "esp_jpeg_enc.h"
#include "orientation_math.h"
#include "camera_image.h"
#include "muse_state.h"
#include "muse_ui.h"
#include "photo_rx.h"

static const char *TAG = "waveshare_camera";
#define AI_TEXT_MAX 512
#define CAPTURE_DIR "/sdcard/SDcard"
#define PATH_CAP 160
#define FILES_MAX 24
#define AUDIO_BUFFER_BYTES (256 * 1024)
typedef enum { CAM_OPEN, CAM_PHOTO, CAM_RECORD, CAM_STOP, CAM_CLOSE, CAM_FILES,
               CAM_ITEM, CAM_STATUS, CAM_EXPORT, CAM_QUIESCE, CAM_MSG_AI_SEND } cam_msg_type_t;
typedef struct { cam_msg_type_t type; int index; char text[AI_TEXT_MAX]; } cam_msg_t;
static QueueHandle_t s_queue;
static SemaphoreHandle_t s_quiesced;
static atomic_bool s_update_block;
static bool s_active, s_recording, s_photo_request;
static uint8_t *s_last_jpeg;
static size_t s_last_len;
static char s_last_path[PATH_CAP], s_video_path[PATH_CAP], s_error[160];
static char s_names[FILES_MAX][80];
static int s_name_count, s_pid, s_record_rotation;
static uint8_t *s_rgb, *s_encoded;
#define RGB_BYTES (640 * 480 * 2)
#define ENCODED_BYTES (192 * 1024)
static unsigned s_preview_frames, s_saved_photos, s_saved_videos;
static uint16_t *s_preview;
static int64_t s_preview_at, s_record_at, s_notice_until;
static char s_notice[160];
static camera_avi_t s_avi;
static FILE *s_video, *s_index;
static StreamBufferHandle_t s_pcm;
static StaticStreamBuffer_t s_pcm_control;
static atomic_bool s_audio_enabled, s_audio_overflow;
static char *s_video_buffer, *s_index_buffer;
static char s_part_path[PATH_CAP + 8], s_index_path[PATH_CAP + 8];
static void ai_send_cb(const char *text);

static void status(const char *text)
{
    snprintf(s_notice, sizeof(s_notice), "%s", text ? text : "");
    s_notice_until = esp_timer_get_time() + 4000000;
    muse_ui_camera_view(s_active, s_recording, s_notice);
}
static void error(const char *text)
{
    snprintf(s_error, sizeof(s_error), "%s", text);
    ESP_LOGE(TAG, "%s", text);
    if (s_active) status(text);
    else muse_ui_media_show_text(MUSE_UI_MEDIA_CAMERA, "カメラ", text);
}
static bool sd_ready(void)
{
    if (photo_rx_ensure_sd() != ESP_OK) { error("SDカードを読み込めません。カードを確認してください"); return false; }
    if (mkdir(CAPTURE_DIR, 0775) && errno != EEXIST) { error("SDcardフォルダを作成できません"); return false; }
    return true;
}
static bool new_path(char *path, const char *prefix, const char *ext)
{
    if (!sd_ready()) return false;
    time_t now = time(NULL) + 9 * 3600; struct tm tm; gmtime_r(&now, &tm);
    char stamp[24]; strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", &tm);
    for (unsigned i = 0; i < 1000; ++i) {
        snprintf(path, PATH_CAP, CAPTURE_DIR "/%s_%s_%03u.%s", prefix, stamp, i, ext);
        char temp[PATH_CAP + 8]; struct stat st;
        snprintf(temp, sizeof(temp), "%s.part", path);
        if (stat(path, &st) && errno == ENOENT && stat(temp, &st) && errno == ENOENT) return true;
    }
    error("保存ファイル名を作成できません"); return false;
}
static bool sync_close(FILE *f)
{
    bool ok = fflush(f) == 0;
    if (ok) ok = fsync(fileno(f)) == 0;
    if (fclose(f)) ok = false;
    return ok;
}
static void audio_tap(const int16_t *samples, size_t frames)
{
    if (atomic_load(&s_audio_enabled) && s_pcm &&
        xStreamBufferSend(s_pcm, samples, frames * 2, 0) != frames * 2)
        atomic_store(&s_audio_overflow, true);
}
static bool drain_audio(bool discard)
{
    int16_t samples[1600]; size_t n;
    size_t left = s_pcm ? xStreamBufferBytesAvailable(s_pcm) : 0;
    while (left && (n = xStreamBufferReceive(s_pcm, samples, left < sizeof(samples) ? left : sizeof(samples), 0)) != 0) {
        left -= n;
        if (!discard && !camera_avi_audio(&s_avi, samples, n)) return false;
    }
    return true;
}
static void stop_recording(void)
{
    if (!s_recording) return;
    atomic_store(&s_audio_enabled, false);
    s_recording = false;
    bool overflow = atomic_load(&s_audio_overflow);
    bool ok = drain_audio(false) && !overflow;
    /* Final SD draining takes time after microphone capture stops. Use
     * the captured sample duration, not that storage latency, for A/V sync. */
    uint64_t elapsed = s_avi.audio_bytes ? (uint64_t)s_avi.audio_bytes * 1000000 / (MUSE_AUDIO_RATE * 2) : esp_timer_get_time() - s_record_at;
    if (!camera_avi_finish(&s_avi, elapsed)) ok = false;
    if (!sync_close(s_video)) ok = false;
    if (fclose(s_index)) ok = false;
    s_video = s_index = NULL;
    if (ok && rename(s_part_path, s_video_path) == 0) {
        unlink(s_index_path); s_saved_videos++;
        char msg[160]; snprintf(msg, sizeof(msg), "動画を保存: %s", strrchr(s_video_path, '/') + 1); status(msg);
        ESP_LOGI(TAG, "saved %s (%lu frames, %lu PCM bytes)", s_video_path,
                 (unsigned long)s_avi.frames, (unsigned long)s_avi.audio_bytes);
    } else {
        /* Preserve incomplete data for recovery; never label it a completed AVI. */
        error(overflow ? "音声の保存が追いつかず録画を停止しました" : "動画を保存できません。SDカードの空き容量を確認してください");
    }
}
static void start_recording(void)
{
    if (!s_active) return;
    if (s_recording) { stop_recording(); return; }
    if (!s_pcm || !s_video_buffer || !s_index_buffer) { error("録音用メモリを確保できません"); return; }
    if (!new_path(s_video_path, "VID", "avi")) return;
    s_record_rotation = camera_image_rotation(orientation_rotation(orientation_current()));
    snprintf(s_part_path, sizeof(s_part_path), "%s.part", s_video_path);
    snprintf(s_index_path, sizeof(s_index_path), "%s.idx", s_video_path);
    ESP_LOGI(TAG, "recording start: %s", s_video_path);
    s_video = fopen(s_part_path, "wb"); s_index = fopen(s_index_path, "w+b");
    if (s_video) setvbuf(s_video, s_video_buffer, _IOFBF, 8192);
    if (s_index) setvbuf(s_index, s_index_buffer, _IOFBF, 2048);
    if (!s_video || !s_index || !camera_avi_begin(&s_avi, s_video, s_index, (s_record_rotation % 180) ? 480 : 640, (s_record_rotation % 180) ? 640 : 480, MUSE_AUDIO_RATE)) {
        if (s_video) fclose(s_video);
        if (s_index) fclose(s_index);
        s_video = s_index = NULL; unlink(s_part_path); unlink(s_index_path);
        error("録画ファイルを作成できません"); return;
    }
    drain_audio(true); atomic_store(&s_audio_overflow, false);
    s_record_at = esp_timer_get_time(); s_recording = true;
    atomic_store(&s_audio_enabled, true);
    status("録画中 00:00  マイク音声あり");
    ESP_LOGI(TAG, "AVI header ready, microphone capture enabled");
}
static bool open_camera(void)
{
    if (atomic_load(&s_update_block)) return false;
    if (s_active) return true;
    muse_ui_photo_ai_set_callback(NULL);
    muse_ui_media_close(); photo_rx_camera_begin(); muse_state_set_asleep(false);
    muse_ui_camera_view(true, false, "カメラを起動中…");
    const camera_config_t cfg = {
        .pin_pwdn=-1, .pin_reset=-1, .pin_xclk=38,
        .pin_sccb_sda=-1, .pin_sccb_scl=-1, .sccb_i2c_port=0,
        .pin_d0=45,.pin_d1=47,.pin_d2=48,.pin_d3=46,
        .pin_d4=42,.pin_d5=40,.pin_d6=39,.pin_d7=21,
        .pin_vsync=17,.pin_href=18,.pin_pclk=41,
        .xclk_freq_hz=10000000,.ledc_timer=LEDC_TIMER_1,.ledc_channel=LEDC_CHANNEL_1,
        .pixel_format=PIXFORMAT_JPEG,.frame_size=FRAMESIZE_VGA,.jpeg_quality=12,
        .fb_count=1,.fb_location=CAMERA_FB_IN_PSRAM,.grab_mode=CAMERA_GRAB_LATEST,
        .jpeg_buffer_size=128*1024,
    };
    esp_err_t err = esp_camera_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "init: %s, internal largest=%u", esp_err_to_name(err),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
        muse_ui_camera_view(false, false, ""); error("カメラを起動できません。再度お試しください"); return false;
    }
    sensor_t *sensor = esp_camera_sensor_get(); s_pid = sensor ? sensor->id.PID : 0;
    s_preview = heap_caps_malloc(480 * 320 * 2, MALLOC_CAP_SPIRAM);
    s_rgb = heap_caps_aligned_alloc(16, RGB_BYTES, MALLOC_CAP_SPIRAM);
    s_encoded = heap_caps_aligned_alloc(16, ENCODED_BYTES, MALLOC_CAP_SPIRAM);
    if (!s_preview || !s_rgb || !s_encoded) {
        heap_caps_free(s_preview); heap_caps_free(s_rgb); heap_caps_free(s_encoded);
        s_preview = NULL; s_rgb = s_encoded = NULL; esp_camera_deinit(); muse_ui_camera_view(false, false, ""); error("プレビュー用メモリが不足しています"); return false; }
    s_active=true; s_error[0]=0; s_preview_at=0;
    status("静止画／動画を撮影できます");
    ESP_LOGI(TAG, "preview active PID=0x%04x", s_pid);
    return true;
}
static void close_camera(bool show_photo)
{
    stop_recording();
    if (s_active) { s_active=false; esp_camera_deinit(); }
    heap_caps_free(s_preview); s_preview=NULL;
    heap_caps_free(s_rgb); heap_caps_free(s_encoded); s_rgb=s_encoded=NULL;
    s_photo_request=false; muse_ui_camera_view(false, false, ""); muse_ui_image_hide();
    if (show_photo && s_last_len) {
        muse_ui_photo_ai_set_callback(ai_send_cb); photo_rx_show_photo(s_last_path);
    }
}
static void save_photo(const camera_fb_t *frame)
{
    char path[PATH_CAP], temp[PATH_CAP + 8];
    if (!new_path(path, "IMG", "jpg")) return;
    snprintf(temp, sizeof(temp), "%s.part", path);
    FILE *f=fopen(temp,"wb");
    if (!f) { error("静止画ファイルを作成できません"); return; }
    bool ok=fwrite(frame->buf,1,frame->len,f)==frame->len;
    if (!sync_close(f)) ok=false;
    if (!ok || rename(temp,path)) { unlink(temp); error("静止画を保存できません"); return; }
    heap_caps_free(s_last_jpeg); s_last_jpeg=heap_caps_malloc(frame->len,MALLOC_CAP_SPIRAM);
    s_last_len=0;
    if (s_last_jpeg) { memcpy(s_last_jpeg,frame->buf,frame->len); s_last_len=frame->len; }
    snprintf(s_last_path,sizeof(s_last_path),"%s",path); s_saved_photos++;
    char msg[160]; snprintf(msg,sizeof(msg),"静止画を保存: %s",strrchr(path,'/')+1); status(msg);
    ESP_LOGI(TAG,"saved %s (%u bytes)",path,(unsigned)frame->len);
}
static bool upright_jpeg(const camera_fb_t *frame, int rotation, camera_fb_t *result)
{
    *result = *frame;
    if (!rotation) return true;
    jpeg_dec_config_t dc = DEFAULT_JPEG_DEC_CONFIG();
    dc.rotate = JPEG_ROTATE_0D; dc.output_type = JPEG_PIXEL_FORMAT_CbYCrY;
    jpeg_dec_handle_t decoder = NULL;
    jpeg_dec_io_t io = {.inbuf = frame->buf, .inbuf_len = frame->len, .outbuf = s_rgb};
    jpeg_dec_header_info_t header;
    bool ok = jpeg_dec_open(&dc, &decoder) == JPEG_ERR_OK;
    int output_size = 0;
    if (ok) ok = jpeg_dec_parse_header(decoder, &io, &header) == JPEG_ERR_OK &&
                 jpeg_dec_get_outbuf_len(decoder, &output_size) == JPEG_ERR_OK && output_size <= RGB_BYTES;
    if (ok) ok = jpeg_dec_process(decoder, &io) == JPEG_ERR_OK;
    if (decoder) jpeg_dec_close(decoder);
    if (!ok) { ESP_LOGE(TAG, "JPEG rotation decode failed"); return false; }
    bool transpose = rotation % 180;
    result->width = transpose ? frame->height : frame->width;
    result->height = transpose ? frame->width : frame->height;
    jpeg_enc_config_t ec = DEFAULT_JPEG_ENC_CONFIG();
    /* Packed UYVY -> YUYV; encode directly in YUV with the encoder's
     * rotation path, avoiding a full RGB conversion and rotated RGB copy. */
    uint16_t *pairs = (uint16_t *)s_rgb;
    for (int i=0; i<output_size/2; ++i) pairs[i]=(uint16_t)((pairs[i]>>8)|(pairs[i]<<8));
    ec.width = frame->width; ec.height = frame->height;
    ec.src_type = JPEG_PIXEL_FORMAT_YCbYCr; ec.subsampling = JPEG_SUBSAMPLE_420; ec.quality = 80;
    ec.rotate = rotation / 90;
    jpeg_enc_handle_t encoder = NULL; int encoded = 0;
    ok = jpeg_enc_open(&ec, &encoder) == JPEG_ERR_OK;
    if (ok) ok = jpeg_enc_process(encoder, s_rgb, output_size, s_encoded, ENCODED_BYTES, &encoded) == JPEG_ERR_OK;
    if (encoder) jpeg_enc_close(encoder);
    if (!ok || encoded <= 0) { ESP_LOGE(TAG, "JPEG rotation encode failed"); return false; }
    result->buf = s_encoded; result->len = encoded;
    return true;
}

static void frame_tick(void)
{
    muse_state_poke();
    camera_fb_t *frame=esp_camera_fb_get();
    if (!frame || frame->format!=PIXFORMAT_JPEG || frame->len<4 ||
        frame->buf[0]!=0xff || frame->buf[1]!=0xd8) {
        if (frame) esp_camera_fb_return(frame);
        close_camera(false); error("カメラ画像を取得できません。開き直してください"); return;
    }
    int64_t phase_begin=esp_timer_get_time(), phase_encoded=phase_begin, phase_written=phase_begin;
    int rotation = camera_image_rotation(orientation_rotation(orientation_current()));
    camera_fb_t corrected;
    if (s_photo_request || s_recording) {
        if (upright_jpeg(frame, s_recording ? s_record_rotation : rotation, &corrected)) {
            if (s_photo_request) save_photo(&corrected);
        } else {
            stop_recording(); error("画像の向きを補正できません"); corrected.len = 0;
        }
        s_photo_request = false;
        phase_encoded=esp_timer_get_time();
    }
    if (s_recording && (!camera_avi_video(&s_avi,corrected.buf,corrected.len) ||
                       !drain_audio(false) || atomic_load(&s_audio_overflow))) {
        stop_recording();
    }
    phase_written=esp_timer_get_time();
    if (s_recording && phase_written-phase_begin>300000) ESP_LOGI(TAG,"record frame: JPEG %ld ms, SD+audio %ld ms",(long)((phase_encoded-phase_begin)/1000),(long)((phase_written-phase_encoded)/1000));
    int64_t now=esp_timer_get_time();
    if (now-s_preview_at>=200000) {
        int w,h;
        if (muse_ui_image_size(&w,&h) && w*h<=480*320 &&
            photo_rx_decode_jpeg(frame->buf,frame->len,s_preview,w,h,rotation)) {
            muse_ui_image_draw(0,0,w,h,s_preview); s_preview_frames++;
        }
        s_preview_at=now;
        if (s_recording) {
            unsigned sec=(now-s_record_at)/1000000; char text[100];
            snprintf(text,sizeof(text),"● 録画中 %02u:%02u  マイク音声あり",sec/60,sec%60);
            muse_ui_camera_view(true,true,text);
        } else if (now>s_notice_until) muse_ui_camera_view(true,false,"静止画／動画を撮影できます");
    }
    esp_camera_fb_return(frame);
}
static int compare_names(const void *a,const void *b) { return strcmp((const char *)b+4,(const char *)a+4); }
static void show_files(void)
{
    close_camera(false); if (!sd_ready()) return;
    DIR *dir=opendir(CAPTURE_DIR); if (!dir) { error("SDcardフォルダを開けません"); return; }
    s_name_count=0; struct dirent *e;
    while ((e=readdir(dir))) {
        size_t n=strlen(e->d_name);
        if (n>=80 || n<5 || (strcmp(e->d_name+n-4,".jpg") && strcmp(e->d_name+n-4,".avi"))) continue;
        if (s_name_count<FILES_MAX) snprintf(s_names[s_name_count++],80,"%s",e->d_name);
        else if (strcmp(e->d_name,s_names[s_name_count-1])>0) snprintf(s_names[s_name_count-1],80,"%s",e->d_name);
        qsort(s_names,s_name_count,80,compare_names);
    }
    closedir(dir);
    if (!s_name_count) { muse_ui_media_show_text(MUSE_UI_MEDIA_CAMERA,"SDcard","撮影したデータはまだありません"); return; }
    const char *items[FILES_MAX]; for(int i=0;i<s_name_count;i++) items[i]=s_names[i];
    muse_ui_media_show_list(MUSE_UI_MEDIA_CAMERA,"SDcard（新しい順）",items,s_name_count);
}
static void print_status(void)
{
    printf("@camera {\"active\":%s,\"recording\":%s,\"sensor_id\":%d,\"preview_frames\":%u,\"photos\":%u,\"videos\":%u,\"video_frames\":%lu,\"audio_bytes\":%lu,\"photo\":\"%s\",\"video\":\"%s\",\"error\":\"%s\"}\n",
        s_active?"true":"false",s_recording?"true":"false",s_pid,s_preview_frames,s_saved_photos,s_saved_videos,
        (unsigned long)s_avi.frames,(unsigned long)s_avi.audio_bytes,s_last_path,s_video_path,s_error); fflush(stdout);
}
static void export_file(const char *name)
{
    if (s_active || !name[0] || strchr(name,'/') || strstr(name,"..")) { printf("@camera_export error busy_or_name\n"); return; }
    if (!sd_ready()) return;
    char path[PATH_CAP]; snprintf(path,sizeof(path),CAPTURE_DIR "/%.79s",name);
    FILE *f=fopen(path,"rb"); if (!f) { printf("@camera_export error open\n"); return; }
    struct stat st; if (fstat(fileno(f),&st)) { fclose(f); return; }
    printf("@camera_begin %s %ld\n",name,(long)st.st_size); fflush(stdout);
    uint8_t data[96]; char line[160]; size_t n,written; unsigned offset=0;
    while ((n=fread(data,1,sizeof(data),f))) {
        int prefix=snprintf(line,sizeof(line),"@camera_data %u ",offset);
        if (mbedtls_base64_encode((unsigned char *)line+prefix,sizeof(line)-prefix-2,&written,data,n)) break;
        line[prefix+written]='\n';
        if (usb_serial_jtag_write_bytes(line,prefix+written+1,pdMS_TO_TICKS(1000)) != prefix+written+1) break;
        offset+=n;
    }
    bool ok=!ferror(f) && offset==st.st_size; fclose(f);
    printf("@camera_end %s %u\n",ok?"ok":"error",offset); fflush(stdout);
}

static void do_ai_send(const char *text)
{
    if (!s_last_jpeg || s_last_len == 0) {
        muse_ui_photo_ai_status("送信する写真がありません");
        return;
    }
    if (!muse_hatch_ready()) {
        muse_ui_photo_ai_status("Museに接続できていません");
        return;
    }
    size_t b64_cap = 4 * ((s_last_len + 2) / 3) + 1;
    if (b64_cap - 1 > MUSE_CHAT_PHOTO_MAX) {
        muse_ui_photo_ai_status("画像が大きすぎて送信できません");
        return;
    }
    char *b64 = heap_caps_malloc(b64_cap, MALLOC_CAP_SPIRAM);
    char *text_copy = strdup(text ? text : "");
    size_t written = 0;
    if (!b64 || !text_copy ||
        mbedtls_base64_encode((unsigned char *)b64, b64_cap, &written,
                              s_last_jpeg, s_last_len) != 0) {
        heap_caps_free(b64);
        free(text_copy);
        muse_ui_photo_ai_status("送信の準備に失敗しました");
        return;
    }
    b64[written] = '\0';
    muse_state_set_asleep(false);   /* the voice task plays the reply */
    if (!muse_chat_image_turn(text_copy, b64, written)) {
        /* Ownership passed either way. */
        muse_ui_photo_ai_status("AIが使用中です。少し待ってください");
        return;
    }
    ESP_LOGI(TAG, "photo sent to AI: %s (%u JPEG bytes, %u text bytes)",
             s_last_path, (unsigned)s_last_len,
             (unsigned)strlen(text ? text : ""));
    muse_ui_photo_ai_set_callback(NULL);
    heap_caps_free(s_last_jpeg);
    s_last_jpeg = NULL;
    s_last_len = 0;
}

/* LVGL task: hand the typed text to the camera task. */
static void ai_send_cb(const char *text)
{
    cam_msg_t msg = { .type = CAM_MSG_AI_SEND };
    snprintf(msg.text, sizeof(msg.text), "%s", text ? text : "");
    if (!s_queue || xQueueSend(s_queue, &msg, 0) != pdTRUE) {
        muse_ui_photo_ai_status("AIが使用中です。少し待ってください");
    }
}

static void enqueue(cam_msg_type_t type)
{
    cam_msg_t msg={.type=type};
    if (!s_queue || xQueueSend(s_queue,&msg,0)!=pdTRUE) muse_state_set_hint("カメラが使用中です");
}
static void camera_action(muse_camera_action_t action)
{
    static const cam_msg_type_t types[]={CAM_PHOTO,CAM_RECORD,CAM_FILES,CAM_CLOSE};
    if ((unsigned)action<4) enqueue(types[action]);
}
static void camera_ui_cb(muse_ui_media_event_t ev,int index)
{
    if (ev==MUSE_UI_MEDIA_EV_OPEN) enqueue(CAM_OPEN);
    else if (ev==MUSE_UI_MEDIA_EV_BACK) enqueue(CAM_CLOSE);
    else if (ev==MUSE_UI_MEDIA_EV_ITEM) {
        cam_msg_t msg={.type=CAM_ITEM,.index=index}; xQueueSend(s_queue,&msg,0);
    } else if (ev==MUSE_UI_MEDIA_EV_STOP || ev==MUSE_UI_MEDIA_EV_CLOSE) enqueue(CAM_CLOSE);
}
bool waveshare_camera_console(const char *line)
{
    const char *names[]={"camera_open","camera_photo","camera_record","camera_stop","camera_close","camera_files","camera_status"};
    const cam_msg_type_t types[]={CAM_OPEN,CAM_PHOTO,CAM_RECORD,CAM_STOP,CAM_CLOSE,CAM_FILES,CAM_STATUS};
    cam_msg_t msg={0}; bool found=false;
    for(unsigned i=0;i<sizeof(types)/sizeof(types[0]);i++) if(!strcmp(line,names[i])) { msg.type=types[i]; found=true; break; }
    if (!strncmp(line,"camera_export=",14)) { msg.type=CAM_EXPORT; snprintf(msg.text,sizeof(msg.text),"%s",line+14); found=true; }
    if(!found) return false;
    printf("@camera_command %s\n",s_queue && xQueueSend(s_queue,&msg,0)==pdTRUE?"queued":"busy"); fflush(stdout); return true;
}
static void camera_task(void *arg)
{
    (void)arg;
    for (;;) {
        cam_msg_t msg;
        TickType_t tick=xTaskGetTickCount();
        if (xQueueReceive(s_queue,&msg,s_active?0:portMAX_DELAY)==pdTRUE) {
            switch(msg.type) {
                case CAM_OPEN: open_camera(); break;
                case CAM_PHOTO: if(open_camera()) s_photo_request=true; break;
                case CAM_RECORD: if(open_camera()) start_recording(); break;
                case CAM_STOP: stop_recording(); break;
                case CAM_CLOSE: close_camera(true); break;
                case CAM_QUIESCE: close_camera(false); xSemaphoreGive(s_quiesced); break;
                case CAM_FILES: show_files(); break;
                case CAM_ITEM:
                    if(msg.index>=0 && msg.index<s_name_count) {
                        char path[PATH_CAP]; snprintf(path,sizeof(path),CAPTURE_DIR "/%s",s_names[msg.index]);
                        if(strstr(path,".jpg")) { muse_ui_media_close(); photo_rx_show_photo(path); }
                        else muse_ui_media_show_text(MUSE_UI_MEDIA_CAMERA,"動画", "AVI形式でSDcardフォルダに保存しました。\nSDカードをパソコンに接続して再生できます。");
                    } break;
                case CAM_STATUS: print_status(); break;
                case CAM_EXPORT: export_file(msg.text); break;
                case CAM_MSG_AI_SEND: do_ai_send(msg.text); break;
            }
        }
        muse_mode_t mode=muse_state_mode(NULL);
        if(s_active && (mode==MUSE_MODE_LISTENING || mode==MUSE_MODE_THINKING || mode==MUSE_MODE_SPEAKING)) close_camera(false);
        if(s_active) { frame_tick(); vTaskDelayUntil(&tick,pdMS_TO_TICKS(100)); }
    }
}
void waveshare_camera_start(void)
{
    if(s_queue) return;
    s_quiesced=xSemaphoreCreateBinary();
    s_video_buffer=heap_caps_malloc(8192,MALLOC_CAP_SPIRAM);
    s_index_buffer=heap_caps_malloc(2048,MALLOC_CAP_SPIRAM);
    uint8_t *pcm=heap_caps_malloc(AUDIO_BUFFER_BYTES+1,MALLOC_CAP_SPIRAM);
    if(pcm) s_pcm=xStreamBufferCreateStatic(AUDIO_BUFFER_BYTES+1,2,pcm,&s_pcm_control);
    s_queue=xQueueCreate(8,sizeof(cam_msg_t));
    if(!s_queue || xTaskCreateWithCaps(camera_task,"waveshare_cam",12288,NULL,4,NULL,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)!=pdPASS) {
        ESP_LOGE(TAG,"camera task start failed"); return;
    }
    muse_audio_capture_callback(audio_tap);
    muse_ui_media_set_callback(MUSE_UI_MEDIA_CAMERA,camera_ui_cb);
    muse_ui_camera_callback(camera_action);
    ESP_LOGI(TAG,"camera controls registered; saves to SDcard");
}

bool waveshare_camera_quiesce(unsigned timeout_ms)
{
    atomic_store(&s_update_block,true);
    if (!s_queue) return true;
    if (!s_quiesced) return false;
    while (xSemaphoreTake(s_quiesced,0)==pdTRUE) {}
    cam_msg_t msg={.type=CAM_QUIESCE};
    return xQueueSend(s_queue,&msg,pdMS_TO_TICKS(100))==pdTRUE &&
           xSemaphoreTake(s_quiesced,pdMS_TO_TICKS(timeout_ms))==pdTRUE;
}
void waveshare_camera_resume_after_update(void) { atomic_store(&s_update_block,false); }
