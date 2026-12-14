#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

typedef int esp_err_t;
#define ESP_OK 0
#define CONFIG_HOMEHUB_WAVESHARE_CAMERA 1
#define CONFIG_HOMEHUB_PHOTO_RX 1
#define ESP_FAIL -1
#define ESP_PARTITION_TYPE_APP 0
#define ESP_PARTITION_SUBTYPE_APP_OTA_0 16
#define ESP_PARTITION_SUBTYPE_APP_OTA_1 17
#define ESP_PARTITION_SUBTYPE_APP_OTA_2 18
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define ESP_MAC_WIFI_STA 0
#define HTTP_GET 0
#define HTTP_POST 1
#define HTTPD_SOCK_ERR_TIMEOUT -3
#define portMAX_DELAY 0xffffffffu
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
#define IPSTR "%u.%u.%u.%u"
#define IP2STR(ip) 0u,0u,0u,0u

typedef struct { int type,subtype; uint32_t address,size; char label[17]; } esp_partition_t;
typedef enum { ESP_OTA_IMG_NEW,ESP_OTA_IMG_PENDING_VERIFY,ESP_OTA_IMG_VALID,ESP_OTA_IMG_UNDEFINED=255 } esp_ota_img_states_t;
typedef unsigned esp_ota_handle_t;
typedef void *httpd_handle_t;
typedef void *SemaphoreHandle_t;
typedef void *esp_timer_handle_t;
typedef struct { char version[32]; uint8_t app_elf_sha256[32]; } esp_app_desc_t;
typedef struct { unsigned dummy; } cJSON;
typedef struct { unsigned dummy; } esp_netif_t;
typedef struct { struct { uint32_t addr; } ip; } esp_netif_ip_info_t;
typedef struct { void(*callback)(void*); const char *name; } esp_timer_create_args_t;
typedef struct {
 size_t content_len,offset;const uint8_t *body;
 const char *token,*mac,*sha;
 int fragment,fail_after,status;
 char response[128];
} httpd_req_t;
typedef struct { const char *uri;int method;esp_err_t(*handler)(httpd_req_t*); } httpd_uri_t;
typedef struct {int server_port,ctrl_port,stack_size,task_caps,max_open_sockets,max_uri_handlers,lru_purge_enable,recv_wait_timeout,send_wait_timeout;} httpd_config_t;
#define HTTPD_DEFAULT_CONFIG() ((httpd_config_t){0})

typedef struct {size_t count;} psa_hash_operation_t;
#define PSA_HASH_OPERATION_INIT {0}
#define PSA_ALG_SHA_256 1
#define PSA_SUCCESS 0

static esp_partition_t slots[3]={{0,16,0x20000,0x400000,"ota_0"},{0,17,0x420000,0x340000,"ota_1"},{0,18,0xBE0000,0x400000,"ota_2"}};
static int running_slot,has_slot2=1,frame_count=1000,frame_age=0,camera_ready=1;
static esp_ota_img_states_t current_state=ESP_OTA_IMG_VALID;
static int begins,writes,ends,aborts,boot_count,boot_slots[8],timer_calls,signature_bad,select_bad,mark_bad;
static size_t written;
static uint8_t flash_bytes[4096];
static httpd_req_t *current_request;
static const esp_partition_t *esp_partition_find_first(int type,int subtype,const char *label) {
 (void)type;(void)label;int slot=subtype-16;return slot>=0 && slot<=2 && (slot!=2 || has_slot2)?&slots[slot]:NULL;
}
static const esp_partition_t *esp_ota_get_running_partition(void){return &slots[running_slot];}
static esp_err_t esp_ota_get_state_partition(const esp_partition_t *p,esp_ota_img_states_t *state){(void)p;*state=current_state;return ESP_OK;}
static esp_err_t esp_ota_set_boot_partition(const esp_partition_t *p){assert(p==&slots[0] || p==&slots[2]);if(select_bad)return ESP_FAIL;boot_slots[boot_count++]=p->subtype-16;return ESP_OK;}
static esp_err_t esp_ota_mark_app_valid_cancel_rollback(void){if(mark_bad)return ESP_FAIL;current_state=ESP_OTA_IMG_VALID;return ESP_OK;}
static esp_err_t esp_ota_begin(const esp_partition_t *p,size_t size,esp_ota_handle_t *h){
 assert(p==&slots[running_slot==0?2:0]);assert(size==current_request->content_len);begins++;written=0;*h=1;return ESP_OK;
}
static esp_err_t esp_ota_write(esp_ota_handle_t h,const void *p,size_t n){
 assert(h==1 && written+n<=sizeof(flash_bytes));memcpy(flash_bytes+written,p,n);written+=n;writes++;return ESP_OK;
}
static esp_err_t esp_ota_end(esp_ota_handle_t h){assert(h==1);ends++;return signature_bad?ESP_FAIL:ESP_OK;}
static esp_err_t esp_ota_abort(esp_ota_handle_t h){assert(h==1);aborts++;return ESP_OK;}
static void *heap_caps_malloc(size_t n,unsigned caps){(void)caps;return malloc(n);}
static void heap_caps_free(void *p){free(p);}
static int64_t esp_timer_get_time(void){return 40000000;}
static esp_err_t esp_timer_create(const esp_timer_create_args_t *a,esp_timer_handle_t *h){(void)a;*h=(void*)1;return ESP_OK;}
static esp_err_t esp_timer_start_once(esp_timer_handle_t h,uint64_t us){assert(h && us==1500000);timer_calls++;return ESP_OK;}
static void esp_restart(void){}
static SemaphoreHandle_t xSemaphoreCreateMutex(void){return (void*)1;}
static void xSemaphoreTake(SemaphoreHandle_t h,uint32_t t){(void)h;(void)t;}
static void xSemaphoreGive(SemaphoreHandle_t h){(void)h;}
static void mbedtls_platform_zeroize(void *p,size_t n){memset(p,0,n);}
static int psa_crypto_init(void){return PSA_SUCCESS;}
static int psa_hash_setup(psa_hash_operation_t *p,int alg){assert(alg==PSA_ALG_SHA_256);p->count=0;return PSA_SUCCESS;}
static int psa_hash_update(psa_hash_operation_t *p,const uint8_t *data,size_t n){
 assert(!memcmp(data,current_request->body+p->count,n));p->count+=n;return PSA_SUCCESS;
}
static int psa_hash_finish(psa_hash_operation_t *p,uint8_t *out,size_t n,size_t *size){
 assert(n>=32 && p->count==current_request->content_len);memset(out,0xAA,32);*size=32;return PSA_SUCCESS;
}
static int psa_hash_abort(psa_hash_operation_t *p){(void)p;return PSA_SUCCESS;}
static const char *header(httpd_req_t *r,const char *key){
 if(!strcmp(key,"X-OTA-Token"))return r->token;
 if(!strcmp(key,"X-OTA-Target"))return r->mac;
 if(!strcmp(key,"X-OTA-SHA256"))return r->sha;
 return NULL;
}
static size_t httpd_req_get_hdr_value_len(httpd_req_t *r,const char *key){const char *v=header(r,key);return v?strlen(v):0;}
static esp_err_t httpd_req_get_hdr_value_str(httpd_req_t *r,const char *key,char *out,size_t n){const char *v=header(r,key);if(!v || strlen(v)>=n)return ESP_FAIL;strcpy(out,v);return ESP_OK;}
static int httpd_req_recv(httpd_req_t *r,char *out,int max){
 if(r->fail_after>=0 && (int)r->offset>=r->fail_after)return -2;
 size_t n=r->content_len-r->offset;if(n>(size_t)max)n=max;
 if(r->fragment>0 && n>(size_t)r->fragment)n=r->fragment;
 memcpy(out,r->body+r->offset,n);r->offset+=n;return (int)n;
}
static esp_err_t httpd_resp_set_status(httpd_req_t *r,const char *text){r->status=atoi(text);return ESP_OK;}
static esp_err_t httpd_resp_set_type(httpd_req_t *r,const char *text){(void)r;(void)text;return ESP_OK;}
static esp_err_t httpd_resp_set_hdr(httpd_req_t *r,const char *key,const char *value){(void)r;(void)key;(void)value;return ESP_OK;}
static esp_err_t httpd_resp_sendstr(httpd_req_t *r,const char *text){snprintf(r->response,sizeof(r->response),"%s",text);return ESP_OK;}
static esp_err_t httpd_start(httpd_handle_t *h,const httpd_config_t *c){(void)c;*h=(void*)1;return ESP_OK;}
static esp_err_t httpd_stop(httpd_handle_t h){(void)h;return ESP_OK;}
static esp_err_t httpd_register_uri_handler(httpd_handle_t h,const httpd_uri_t *u){(void)h;(void)u;return ESP_OK;}
static cJSON *cJSON_CreateObject(void){return calloc(1,sizeof(cJSON));}
static void cJSON_AddStringToObject(cJSON *o,const char *k,const char *v){(void)o;(void)k;(void)v;}
static void cJSON_AddBoolToObject(cJSON *o,const char *k,bool v){(void)o;(void)k;(void)v;}
static void cJSON_AddNumberToObject(cJSON *o,const char *k,double v){(void)o;(void)k;(void)v;}
static char *cJSON_PrintUnformatted(cJSON *o){(void)o;char *p=malloc(3);strcpy(p,"{}");return p;}
static void cJSON_Delete(cJSON *o){free(o);}
static void cJSON_free(void *p){free(p);}
static const esp_app_desc_t *esp_app_get_description(void){static esp_app_desc_t a={.version="test"};return &a;}
static bool config_get_str(const char *key,char *out,size_t n){(void)key;(void)n;out[0]=0;return false;}
static bool config_set_str(const char *key,const char *value){(void)key;(void)value;return true;}
static void esp_read_mac(uint8_t *mac,int kind){(void)kind;memset(mac,0,6);}
static esp_netif_t *wifi_mgr_get_netif(void){return NULL;}
static esp_err_t esp_netif_get_ip_info(esp_netif_t *p,esp_netif_ip_info_t *ip){(void)p;(void)ip;return ESP_FAIL;}
static uint32_t muse_ui_frame_count(void){return frame_count;}
static uint32_t muse_ui_frame_age_ms(void){return frame_age;}
static bool waveshare_camera_quiesce(unsigned ms){assert(ms==30000);return camera_ready;}
static void waveshare_camera_resume_after_update(void){}
static bool photo_rx_camera_begin(void){return true;}
static void muse_state_set_asleep(bool value){(void)value;}
static void muse_state_set_caption(const char *text){(void)text;}
static void muse_state_set_hint(const char *text){(void)text;}
static void muse_state_poke(void){}
