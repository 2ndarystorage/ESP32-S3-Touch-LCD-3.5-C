"""Run the real C HTTP upload transaction against simulated flash and sockets."""
from pathlib import Path
import subprocess,tempfile,unittest
ROOT=Path(__file__).resolve().parents[1]

class OtaServerTests(unittest.TestCase):
 def test_failures_preserve_boot_target_and_only_gadget_slots_are_written(self):
  fake_headers=['sdkconfig.h','cJSON.h','config_store.h','esp_app_desc.h','esp_heap_caps.h','esp_http_server.h','esp_log.h','esp_mac.h','esp_netif.h','esp_ota_ops.h','esp_system.h','esp_timer.h','freertos/FreeRTOS.h','freertos/semphr.h','freertos/task.h','mbedtls/platform_util.h','psa/crypto.h','muse_state.h','muse_ui.h','muse_ui_health.h','wifi_mgr.h','stack_monitor.h']
  with tempfile.TemporaryDirectory() as directory:
   folder=Path(directory)
   for name in fake_headers:
    p=folder/name;p.parent.mkdir(parents=True,exist_ok=True);p.write_text('')
   main=folder/'transaction.c'
   main.write_text('#include "'+str(ROOT/'tests/ota_fakes/platform.h')+'"\n#include "'+str(ROOT/'main/waveshare_ota.c')+'"\n'+r'''
const unsigned char ota_page_start[]="page";
const unsigned char ota_js_start[]="script";
static uint8_t body[1024];
static char good_token[65],good_sha[65];
static httpd_req_t reset_case(void){
 memset(body,0,sizeof(body));body[0]=0xE9;body[1]=1;body[12]=9;
 body[32]=0x32;body[33]=0x54;body[34]=0xCD;body[35]=0xAB;
 memcpy(body+80,"muse-gadget",12);memcpy(body+400,WS35_OTA_MARKER,sizeof(WS35_OTA_MARKER));
 memset(good_token,'1',64);good_token[64]=0;memset(good_sha,'a',64);good_sha[64]=0;
 strcpy(s_token,good_token);strcpy(s_mac,"AA:BB:CC:DD:EE:FF");s_token_lock=(void*)1;s_reboot_timer=(void*)1;
 atomic_store(&s_busy,false);atomic_store(&s_ui_ready,true);atomic_store(&s_server_ready,true);
 s_ui_ready_at=0;s_ui_start_frame=0;running_slot=0;has_slot2=1;frame_count=1000;frame_age=0;camera_ready=1;
 current_state=ESP_OTA_IMG_VALID;begins=writes=ends=aborts=boot_count=timer_calls=signature_bad=select_bad=mark_bad=0;written=0;
 return (httpd_req_t){.content_len=sizeof(body),.body=body,.token=good_token,.mac=s_mac,.sha=good_sha,.fragment=7,.fail_after=-1,.status=200};
}
static void invoke(httpd_req_t *request){current_request=request;upload_post(request);}
int main(void){
 httpd_req_t req=reset_case();req.token=NULL;invoke(&req);assert(req.status==401 && begins==0 && boot_count==0);
 req=reset_case();req.mac="11:22:33:44:55:66";invoke(&req);assert(req.status==409 && begins==0 && boot_count==0);
 req=reset_case();atomic_store(&s_busy,true);invoke(&req);assert(req.status==409 && begins==0 && waveshare_ota_busy());
 req=reset_case();req.content_len=WS35_OTA_SLOT_SIZE+1;invoke(&req);assert(req.status==413 && begins==0);
 req=reset_case();has_slot2=0;invoke(&req);assert(req.status==409 && begins==0);
 req=reset_case();running_slot=1;invoke(&req);assert(req.status==409 && begins==0 && boot_count==0);
 req=reset_case();frame_count=0;invoke(&req);assert(req.status==409 && begins==0);
 req=reset_case();frame_age=2000;invoke(&req);assert(req.status==409 && begins==0);
 req=reset_case();body[80]='X';invoke(&req);assert(req.status==400 && begins==0);
 req=reset_case();camera_ready=0;invoke(&req);assert(req.status==400 && begins==0 && !waveshare_ota_busy());
 req=reset_case();req.fail_after=500;invoke(&req);assert(req.status==400 && begins==1 && aborts==1 && ends==0 && boot_count==0);
 req=reset_case();memset(good_sha,'b',64);invoke(&req);assert(req.status==400 && aborts==1 && ends==0 && boot_count==0);
 req=reset_case();memset(body+400,0,sizeof(WS35_OTA_MARKER));invoke(&req);assert(req.status==400 && aborts==1 && boot_count==0);
 req=reset_case();signature_bad=1;invoke(&req);assert(req.status==400 && ends==1 && aborts==0 && boot_count==0);
 req=reset_case();select_bad=1;invoke(&req);assert(req.status==400 && ends==1 && boot_count==0 && timer_calls==0);
 req=reset_case();current_state=ESP_OTA_IMG_UNDEFINED;mark_bad=1;invoke(&req);assert(req.status==400 && begins==0);
 req=reset_case();invoke(&req);assert(req.status==200 && begins==1 && ends==1 && aborts==0 && timer_calls==1);
 assert(boot_count==1 && boot_slots[0]==2 && written==sizeof(body) && !memcmp(body,flash_bytes,sizeof(body)));
 req=reset_case();running_slot=2;invoke(&req);assert(req.status==200 && boot_count==1 && boot_slots[0]==0);
 req=reset_case();current_state=ESP_OTA_IMG_UNDEFINED;invoke(&req);
 assert(req.status==200 && boot_count==2 && boot_slots[0]==0 && boot_slots[1]==2);
 req=reset_case();current_state=ESP_OTA_IMG_PENDING_VERIFY;invoke(&req);assert(req.status==400 && begins==0 && boot_count==0);
 req=reset_case();current_state=ESP_OTA_IMG_UNDEFINED;assert(waveshare_ota_confirm_running());
 assert(boot_count==1 && boot_slots[0]==0 && current_state==ESP_OTA_IMG_VALID);
 req=reset_case();current_state=ESP_OTA_IMG_PENDING_VERIFY;assert(waveshare_ota_confirm_running());assert(boot_count==0);
 req=reset_case();frame_age=2000;assert(!waveshare_ota_confirm_running());assert(boot_count==0);
 puts("PASS: auth, target, layout, size, health, disconnect, SHA, board, signature, both slots, rollback entry");
}
''')
   binary=folder/'transaction'
   subprocess.run(['cc','-std=gnu11','-Wall','-Wextra','-Werror','-Wno-unused-variable','-I',str(folder),str(main),'-o',str(binary)],check=True)
   subprocess.run([str(binary)],check=True)

if __name__=='__main__':unittest.main()
