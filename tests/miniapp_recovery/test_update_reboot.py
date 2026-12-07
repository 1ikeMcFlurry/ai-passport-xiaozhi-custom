"""Replay power-on routing and clean/dirty errors in the actual resident worker."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
PORT = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <setjmp.h>
#include <stddef.h>
#include <string.h>
typedef int ota_offer_t, ota_request_t;
static ota_request_t request;
enum {ESP_OK,pdPASS=1,GPIO_NUM_0=0,GPIO_MODE_INPUT,OTA_JOURNAL=0x6b8000};
#define pdMS_TO_TICKS(x) (x)
static int tries, resumes, network_queries, cleared, real, launched, last_delay, scenario;
static bool pending, up, handed_over, running, result_seen;
static jmp_buf reset;
static void esp_restart(void){longjmp(reset,1);}
static void vTaskDelay(int ms){last_delay=ms;}
static void ui_min_show(const char *s,int n){(void)n;
    if(!strcmp(s,"OTA UNCHANGED")){assert(scenario==1||scenario==3);result_seen=true;}
    if(!strcmp(s,"OTA RETRY"))assert(scenario==2||scenario==4||scenario==5);
    if(!strcmp(s,"DONE"))assert(tries>0&&cleared==1);
}
static int nvs_flash_init_partition(const char *n){assert(!strcmp(n,"netcfg"));return scenario==3||scenario==4?1:0;}
#define wifi_event 0
static int wifi_install_init(int cb){(void)cb;return 0;}
enum { WIFI_PS_NONE };
static int power_saving_off;
static int esp_wifi_set_ps(int mode){assert(mode==WIFI_PS_NONE);++power_saving_off;return 0;}
static bool wait_wifi(void){++network_queries;return scenario!=1;}
static bool clock_ready(void){return true;}
static bool ota_read_offer(ota_offer_t *o){*o=1;return true;}
static bool ota_apply(const ota_request_t *r,const ota_offer_t *o){assert(r&&*o);return ++tries>1||scenario==0;}
static int ota_finish(void){++cleared;return ESP_OK;}
static int ota_dirty(bool *b){*b=scenario==2||scenario==4||scenario==5;return scenario==5;}
static bool wifi_install_connected(void){return false;}
static void reconnect(void){++resumes;}
static bool ota_pending(ota_request_t *r){(void)r;return pending;}
static void gpio_set_direction(int gpio,int mode){assert(!gpio&&mode==GPIO_MODE_INPUT);}
static int gpio_get_level(int gpio){assert(!gpio);return !up;}
static int esp_flash_write(void *d,const void *val,unsigned at,unsigned n){assert(!d&&!*(const uint32_t*)val&&at==OTA_JOURNAL+16&&n==4);handed_over=true;return 0;}
void __real_app_main(void){real++;}
static void ota_display_mode(void){running=true;}
static void ui_min_init(void){assert(running);}
static int xTaskCreate(void (*f)(void*),const char *name,int stack,void *arg,int priority,void *out){
    assert(f&&!strcmp(name,"xiaozhi_update")&&stack>=8192&&!arg&&priority&&!out);++launched;return pdPASS;
}
'''
CASES = r'''
int main(void){
  __wrap_app_main();assert(real==1&&!launched);
  pending=up=true;__wrap_app_main();assert(real==2&&handed_over&&!launched);
  up=false;__wrap_app_main();assert(real==2&&launched==1&&running);
  for(scenario=0;scenario<=5;scenario++){
    tries=resumes=network_queries=cleared=last_delay=0;result_seen=false;
    if(!setjmp(reset))update_task(NULL);
    if(scenario==0)assert(tries==1&&cleared==1&&last_delay==1800);
    if(scenario==1||scenario==3)assert(cleared==1&&!tries&&result_seen&&last_delay==5000);
    if(scenario==2||scenario==5)assert(tries==2&&resumes==1&&cleared==1&&last_delay==1800);
    if(scenario==4)assert(!tries&&!cleared&&!result_seen&&last_delay==10000);
  }
}
'''


class UpdateReboot(unittest.TestCase):
    def test_resident_handoff_wifi_retry_and_manual_rescue(self):
        module = (ROOT/"installer/main/self_update.c").read_text()
        with tempfile.TemporaryDirectory() as t:
            c, exe = Path(t)/"worker.c", Path(t)/"worker"
            c.write_text(PORT + module[module.index("static void update_task("):] + CASES)
            subprocess.run(["cc","-std=gnu11","-Wall","-Werror","-fsanitize=undefined",str(c),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=5)
