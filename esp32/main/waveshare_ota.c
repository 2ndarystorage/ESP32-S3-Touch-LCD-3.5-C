/* Local binary upload, using only Gadget's ota_0 / ota_2 partitions. */
#include "waveshare_ota.h"
#include "waveshare_ota_policy.h"
#include "sdkconfig.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "cJSON.h"
#include "config_store.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mbedtls/platform_util.h"
#include "psa/crypto.h"
#include "muse_state.h"
#include "muse_ui.h"
#include "muse_ui_health.h"
#if CONFIG_HOMEHUB_PHOTO_RX
#include "photo_rx.h"
#endif
#if CONFIG_HOMEHUB_WAVESHARE_CAMERA
#include "waveshare_camera.h"
#endif
#include "wifi_mgr.h"

#define OTA_PORT 8080
#define OTA_CHUNK 8192
static const char *TAG="waveshare_ota";
/* Referenced by the status response and streaming validator, so it remains in the image. */
static const char s_board_marker[]=WS35_OTA_MARKER;
static httpd_handle_t s_server;
static SemaphoreHandle_t s_token_lock;
static char s_token[WS35_OTA_TOKEN_BYTES+1];
static char s_mac[18];
static atomic_bool s_busy, s_server_ready, s_ui_ready;
static int64_t s_ui_ready_at;
static uint32_t s_ui_start_frame;
static esp_timer_handle_t s_reboot_timer;
extern const unsigned char ota_page_start[] asm("_binary_waveshare_ota_html_start");
extern const unsigned char ota_js_start[] asm("_binary_waveshare_ota_web_js_start");

static bool layout_ready(void)
{
    const esp_partition_t *a=esp_partition_find_first(ESP_PARTITION_TYPE_APP,ESP_PARTITION_SUBTYPE_APP_OTA_0,NULL);
    const esp_partition_t *b=esp_partition_find_first(ESP_PARTITION_TYPE_APP,ESP_PARTITION_SUBTYPE_APP_OTA_2,NULL);
    const esp_partition_t *xiaozhi=esp_partition_find_first(ESP_PARTITION_TYPE_APP,ESP_PARTITION_SUBTYPE_APP_OTA_1,NULL);
    return a && b && xiaozhi && ws35_ota_slot_matches(0,a->address,a->size) &&
        ws35_ota_slot_matches(2,b->address,b->size) && xiaozhi->address==0x420000 && xiaozhi->size==0x340000;
}
static const esp_partition_t *update_partition(void)
{
    const esp_partition_t *running=esp_ota_get_running_partition();
    if (!running || !layout_ready()) return NULL;
    int slot=(int)running->subtype-(int)ESP_PARTITION_SUBTYPE_APP_OTA_0;
    int target=ws35_ota_target(slot);
    if (target<0) return NULL;
    return esp_partition_find_first(ESP_PARTITION_TYPE_APP,ESP_PARTITION_SUBTYPE_APP_OTA_0+target,NULL);
}
static void token_copy(char out[65])
{
    out[0]=0;
    if (!s_token_lock) return;
    xSemaphoreTake(s_token_lock,portMAX_DELAY);
    memcpy(out,s_token,sizeof(s_token));
    xSemaphoreGive(s_token_lock);
}
static bool token_set(const char *value)
{
    uint8_t decoded[32];
    bool valid=ws35_ota_sha_parse(value,decoded);
    mbedtls_platform_zeroize(decoded,sizeof(decoded));
    if (!s_token_lock || !valid) return false;
    if (!config_set_str("ota_token",value)) return false;
    xSemaphoreTake(s_token_lock,portMAX_DELAY);
    memcpy(s_token,value,65);
    xSemaphoreGive(s_token_lock);
    return true;
}
static void reboot_cb(void *arg) { (void)arg; esp_restart(); }

bool waveshare_ota_busy(void) { return atomic_load(&s_busy); }
void waveshare_ota_ui_ready(void)
{
    s_ui_ready_at=esp_timer_get_time();
    s_ui_start_frame=muse_ui_frame_count();
    atomic_store(&s_ui_ready,true);
}
bool waveshare_ota_boot_healthy(void)
{
    bool ready=atomic_load(&s_ui_ready);
    if (!ready) return false;
    return ws35_ota_health(ready,atomic_load(&s_server_ready),update_partition()!=NULL,
        ready ? esp_timer_get_time()-s_ui_ready_at : 0,
        muse_ui_frame_count()-s_ui_start_frame, muse_ui_frame_age_ms());
}
bool waveshare_ota_confirm_running(void)
{
    if (!waveshare_ota_boot_healthy()) return false;
    const esp_partition_t *running=esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    /* A fresh USB migration has erased OTA data and boots the first slot.
     * Establish its valid entry only after the same local health check. */
    if (esp_ota_get_state_partition(running,&state)!=ESP_OK || state==ESP_OTA_IMG_UNDEFINED) {
        if (esp_ota_set_boot_partition(running)!=ESP_OK) return false;
    }
    return esp_ota_mark_app_valid_cancel_rollback()==ESP_OK;
}
static cJSON *status_json(void)
{
    cJSON *root=cJSON_CreateObject();
    if (!root) return NULL;
    const esp_app_desc_t *app=esp_app_get_description();
    const esp_partition_t *running=esp_ota_get_running_partition(), *target=update_partition();
    esp_ota_img_states_t state=ESP_OTA_IMG_UNDEFINED;
    if (running) esp_ota_get_state_partition(running,&state);
    char token[65]; token_copy(token);
    cJSON_AddStringToObject(root,"model",WS35_OTA_MODEL);
    cJSON_AddStringToObject(root,"mac",s_mac);
    cJSON_AddStringToObject(root,"version",app->version);
    char elf_sha[65];
    for (int i=0;i<32;++i) snprintf(elf_sha+i*2,3,"%02x",app->app_elf_sha256[i]);
    cJSON_AddStringToObject(root,"elf_sha256",elf_sha);
    cJSON_AddStringToObject(root,"running",running ? running->label : "unknown");
    cJSON_AddStringToObject(root,"target",target ? target->label : "unavailable");
    cJSON_AddBoolToObject(root,"layout_ready",layout_ready());
    cJSON_AddBoolToObject(root,"server",atomic_load(&s_server_ready));
    cJSON_AddBoolToObject(root,"token_configured",strlen(token)==64);
    cJSON_AddBoolToObject(root,"busy",atomic_load(&s_busy));
    cJSON_AddBoolToObject(root,"healthy",waveshare_ota_boot_healthy());
    cJSON_AddBoolToObject(root,"pending_verify",state==ESP_OTA_IMG_PENDING_VERIFY || state==ESP_OTA_IMG_NEW);
    cJSON_AddNumberToObject(root,"max_bytes",target ? target->size : 0);
    esp_netif_ip_info_t ip={0};
    esp_netif_t *netif=wifi_mgr_get_netif();
    if (netif && esp_netif_get_ip_info(netif,&ip)==ESP_OK && ip.ip.addr) {
        char url[48]; snprintf(url,sizeof(url),"http://" IPSTR ":%d/",IP2STR(&ip.ip),OTA_PORT);
        cJSON_AddStringToObject(root,"url",url);
    }
    mbedtls_platform_zeroize(token,sizeof(token));
    return root;
}
static esp_err_t send_error(httpd_req_t *req,const char *status,const char *code)
{
    httpd_resp_set_status(req,status);
    httpd_resp_set_type(req,"application/json");
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    char text[128]; snprintf(text,sizeof(text),"{\"ok\":false,\"error\":\"%s\"}",code);
    return httpd_resp_sendstr(req,text);
}
static esp_err_t page_get(httpd_req_t *req)
{
    httpd_resp_set_type(req,"text/html; charset=utf-8");
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    httpd_resp_set_hdr(req,"X-Content-Type-Options","nosniff");
    httpd_resp_set_hdr(req,"Content-Security-Policy","default-src 'self'; script-src 'self'; style-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'");
    return httpd_resp_sendstr(req,(const char *)ota_page_start);
}
static esp_err_t javascript_get(httpd_req_t *req)
{
    httpd_resp_set_type(req,"application/javascript; charset=utf-8");
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    return httpd_resp_sendstr(req,(const char *)ota_js_start);
}
static esp_err_t status_get(httpd_req_t *req)
{
    cJSON *root=status_json();
    char *text=root ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    if (!text) return send_error(req,"503 Service Unavailable","memory");
    httpd_resp_set_type(req,"application/json");
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    esp_err_t err=httpd_resp_sendstr(req,text);
    cJSON_free(text); return err;
}
static bool request_header(httpd_req_t *req,const char *key,char *value,size_t size)
{
    size_t n=httpd_req_get_hdr_value_len(req,key);
    return n>0 && n<size && httpd_req_get_hdr_value_str(req,key,value,size)==ESP_OK;
}
static int receive(httpd_req_t *req,uint8_t *buffer,int count)
{
    int retries=0;
    for (;;) {
        int n=httpd_req_recv(req,(char *)buffer,count);
        if (n==HTTPD_SOCK_ERR_TIMEOUT && ++retries<3) continue;
        return n;
    }
}
static esp_err_t upload_post(httpd_req_t *req)
{
    char expected_token[65],supplied_token[65],target_mac[18],sha_text[65];
    token_copy(expected_token);
    bool authorized=request_header(req,"X-OTA-Token",supplied_token,sizeof(supplied_token)) &&
        ws35_ota_secret_equal(expected_token,supplied_token);
    mbedtls_platform_zeroize(expected_token,sizeof(expected_token));
    mbedtls_platform_zeroize(supplied_token,sizeof(supplied_token));
    if (!authorized) return send_error(req,"401 Unauthorized","token");
    if (!request_header(req,"X-OTA-Target",target_mac,sizeof(target_mac)) || strcasecmp(target_mac,s_mac))
        return send_error(req,"409 Conflict","wrong_device");
    uint8_t expected_sha[32];
    if (!request_header(req,"X-OTA-SHA256",sha_text,sizeof(sha_text)) || !ws35_ota_sha_parse(sha_text,expected_sha))
        return send_error(req,"400 Bad Request","sha256_required");
    const esp_partition_t *target=update_partition();
    if (!target) return send_error(req,"409 Conflict","initial_usb_install_required");
    if (req->content_len<WS35_OTA_PREFIX_BYTES || req->content_len>target->size)
        return send_error(req,"413 Content Too Large","image_size");
    if (!waveshare_ota_boot_healthy()) return send_error(req,"409 Conflict","boot_check_pending");
    bool was_busy=false;
    if (!atomic_compare_exchange_strong(&s_busy,&was_busy,true)) return send_error(req,"409 Conflict","busy");
    esp_ota_handle_t handle=0;
    uint8_t *buffer=heap_caps_malloc(OTA_CHUNK,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    psa_hash_operation_t sha=PSA_HASH_OPERATION_INIT;
    const char *failure="receive";
    esp_err_t result=ESP_FAIL;
    if (!buffer) { failure="memory"; goto done; }
    /* Validate enough header bytes before erasing any flash. */
    int first=0;
    while (first<(int)WS35_OTA_PREFIX_BYTES) {
        int n=receive(req,buffer+first,WS35_OTA_PREFIX_BYTES-first);
        if (n<=0) goto done;
        first+=n;
    }
    if (!ws35_ota_image_prefix(buffer,first)) { failure="wrong_firmware"; goto done; }
#if CONFIG_HOMEHUB_WAVESHARE_CAMERA
    if (!waveshare_camera_quiesce(30000)) { failure="camera_busy"; goto done; }
#endif
#if CONFIG_HOMEHUB_PHOTO_RX
    (void)photo_rx_camera_begin();
#endif
    muse_state_set_asleep(false);
    muse_state_set_caption("ソフトを更新しています…");
    const esp_partition_t *running=esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(running,&state)==ESP_OK && state==ESP_OTA_IMG_PENDING_VERIFY) {
        failure="boot_check_pending"; goto done;
    }
    /* A valid entry for the current Gadget is the rollback target; never ota_1. */
    if (esp_ota_get_state_partition(running,&state)!=ESP_OK || state!=ESP_OTA_IMG_VALID) {
        if (esp_ota_set_boot_partition(running)!=ESP_OK || esp_ota_mark_app_valid_cancel_rollback()!=ESP_OK) {
            failure="rollback_target"; goto done;
        }
    }
    if (esp_ota_begin(target,req->content_len,&handle)!=ESP_OK) { failure="flash_begin"; goto done; }
    if (psa_hash_setup(&sha,PSA_ALG_SHA_256)!=PSA_SUCCESS) { failure="sha256"; goto done; }
    size_t matched=0; bool board_found=false;
    size_t received=(size_t)first; int n=first;
    int64_t started=esp_timer_get_time();
    for (;;) {
        if (psa_hash_update(&sha,buffer,n)!=PSA_SUCCESS || esp_ota_write(handle,buffer,n)!=ESP_OK) {
            failure="flash_write"; goto done;
        }
        if (!board_found) board_found=ws35_ota_marker_feed(&matched,buffer,n);
        muse_state_poke();
        if (received==req->content_len) break;
        if (esp_timer_get_time()-started>600000000LL) { failure="timeout"; goto done; }
        size_t left=req->content_len-received;
        n=receive(req,buffer,(int)(left<OTA_CHUNK ? left : OTA_CHUNK));
        if (n<=0) goto done;
        received+=n;
    }
    uint8_t actual_sha[32]; size_t hash_size=0;
    if (psa_hash_finish(&sha,actual_sha,sizeof(actual_sha),&hash_size)!=PSA_SUCCESS || hash_size!=32 || memcmp(actual_sha,expected_sha,32)) {
        failure="checksum"; goto done;
    }
    if (!board_found) { failure="wrong_board"; goto done; }
    esp_err_t validated=esp_ota_end(handle); handle=0;
    if (validated!=ESP_OK) { failure="signature_or_image"; goto done; }
    if (esp_ota_set_boot_partition(target)!=ESP_OK) { failure="boot_partition"; goto done; }
    ESP_LOGI(TAG,"validated update for %s into %s (%u bytes)",s_mac,target->label,(unsigned)received);
    httpd_resp_set_type(req,"application/json");
    result=httpd_resp_sendstr(req,"{\"ok\":true,\"restarting\":true}");
    /* Retain the busy gate even if the host disconnects while receiving the reply. */
    esp_timer_start_once(s_reboot_timer,1500000);
    psa_hash_abort(&sha); heap_caps_free(buffer);
    return result;
done:
    if (handle) esp_ota_abort(handle);
    psa_hash_abort(&sha); heap_caps_free(buffer);
#if CONFIG_HOMEHUB_WAVESHARE_CAMERA
    waveshare_camera_resume_after_update();
#endif
    atomic_store(&s_busy,false);
    ESP_LOGW(TAG,"update rejected: %s",failure);
    muse_state_set_hint("ソフトの更新に失敗しました");
    return send_error(req,"400 Bad Request",failure);
}

void waveshare_ota_start(void)
{
    if (s_server) return;
    if (psa_crypto_init()!=PSA_SUCCESS) return;
    if (!s_token_lock) s_token_lock=xSemaphoreCreateMutex();
    if (!s_token_lock) return;
    uint8_t mac[6]; esp_read_mac(mac,ESP_MAC_WIFI_STA);
    snprintf(s_mac,sizeof(s_mac),"%02X:%02X:%02X:%02X:%02X:%02X",mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
    xSemaphoreTake(s_token_lock,portMAX_DELAY);
    config_get_str("ota_token",s_token,sizeof(s_token));
    xSemaphoreGive(s_token_lock);
    uint8_t decoded[32];
    if (!ws35_ota_sha_parse(s_token,decoded)) s_token[0]=0;
    mbedtls_platform_zeroize(decoded,sizeof(decoded));
    esp_timer_create_args_t timer={.callback=reboot_cb,.name="ota_restart"};
    if (!s_reboot_timer && esp_timer_create(&timer,&s_reboot_timer)!=ESP_OK) return;
    httpd_config_t config=HTTPD_DEFAULT_CONFIG();
    config.server_port=OTA_PORT; config.ctrl_port=32769;
    config.stack_size=10240; config.task_caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
    config.max_open_sockets=2; config.max_uri_handlers=4;
    config.lru_purge_enable=true; config.recv_wait_timeout=10; config.send_wait_timeout=10;
    if (httpd_start(&s_server,&config)!=ESP_OK) { s_server=NULL; ESP_LOGE(TAG,"OTA server start failed"); return; }
    const httpd_uri_t routes[]={
        {.uri="/",.method=HTTP_GET,.handler=page_get},
        {.uri="/api/status",.method=HTTP_GET,.handler=status_get},
        {.uri="/ota.js",.method=HTTP_GET,.handler=javascript_get},
        {.uri="/api/update",.method=HTTP_POST,.handler=upload_post},
    };
    for (unsigned i=0;i<sizeof(routes)/sizeof(routes[0]);++i) {
        if (httpd_register_uri_handler(s_server,&routes[i])!=ESP_OK) {
            httpd_stop(s_server); s_server=NULL; return;
        }
    }
    atomic_store(&s_server_ready,true);
    ESP_LOGI(TAG,"local OTA port %d, %s; model marker %s",OTA_PORT,s_mac,s_board_marker);
}
bool waveshare_ota_console(const char *line)
{
    if (!strcmp(line,"ota_status")) {
        cJSON *root=status_json(); char *text=root ? cJSON_PrintUnformatted(root) : NULL;
        printf("@ota %s\n",text ? text : "error memory"); cJSON_free(text); cJSON_Delete(root);
    } else if (!strncmp(line,"ota_token=",10)) {
        if (waveshare_ota_busy()) puts("@ota_token error busy");
        else puts(token_set(line+10) ? "@ota_token ok" : "@ota_token error invalid_or_storage");
    } else return false;
    fflush(stdout); return true;
}
