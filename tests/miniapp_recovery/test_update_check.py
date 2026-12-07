"""Run the menu worker's actual version and handoff decisions with bounded fake I/O."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]

BOUNDARY = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "xz_update_probe.h"
typedef int esp_err_t;
enum { ESP_OK, ESP_ERR_NOT_SUPPORTED, XZ_UPDATING, XZ_UPDATE_RESULT, XZ_INSTALLING_UPDATE };
typedef void (*xz_status_fn)(int,const char *);
static struct { const char *version; } app={"2.1.0-xiaozhi.37"};
#define esp_app_get_description() (&app)
#define pdMS_TO_TICKS(n) (n)
static atomic_bool cancel;
static bool clock_ok=true;
enum { MALLOC_CAP_INTERNAL=1, MALLOC_CAP_8BIT=2 };
static unsigned free_heap=48*1024, largest=20*1024, silent_probes, forced_releases;
static bool workspace_busy, interrupt_silent, loan_clean=true;
static unsigned heap_caps_get_free_size(unsigned caps){assert(caps==3);return free_heap;}
static unsigned heap_caps_get_largest_free_block(unsigned caps){assert(caps==3);return largest;}
static xz_check_result_t problem=XZ_CHECK_CONNECT;
static bool associated, available, transport_ok, drop_link;
static unsigned arms, restarts, opens, closes, connection_messages, checks;
static const char *published;
static int arm_error, last_phase;
static char message[256];
static bool xz_wifi_open(bool setup,atomic_bool *c,xz_status_fn s,char *ssid,char *password){
    assert(!setup && c==&cancel && s && !ssid && !password && !associated);
    opens++; associated=available;return associated;
}
static bool xz_wifi_online(void){return associated;}
static void xz_wifi_close(void){associated=false;closes++;}
static void xz_wifi_idle_power(bool idle){assert(!idle && associated);}
static bool xz_update_time_ready(atomic_bool *c){return clock_ok&&!atomic_load(c);}
static bool tls_workspace;
static bool xz_codec_memory_loan_begin(void){assert(!tls_workspace);return tls_workspace=!workspace_busy;}
static bool xz_codec_memory_idle_loan_begin(void){return xz_codec_memory_loan_begin();}
static bool xz_codec_memory_loan_end(void){assert(tls_workspace);tls_workspace=!loan_clean;return loan_clean;}
static bool xz_codec_memory_end(void){assert(tls_workspace);tls_workspace=false;forced_releases++;return false;}
xz_check_result_t xz_update_probe(char out[32],const atomic_bool *c,bool background){
    assert(tls_workspace);
    if(background){silent_probes++;if(interrupt_silent){cancel=true;return XZ_CHECK_CANCEL;}}
    (void)c;if(drop_link){associated=false;return XZ_CHECK_CONNECT;}
    if(transport_ok)strcpy(out,published);return transport_ok?XZ_CHECK_OK:problem;
}
static int ota_arm(const char *a,const char *b,const atomic_bool *c){assert(c==&cancel&&!strcmp(a,app.version)&&!strcmp(b,published));arms++;return arm_error;}
static void vTaskDelay(int ms){assert(ms>0);}
static int64_t now_us;
static int64_t esp_timer_get_time(void){return now_us;}
static bool recovery_needed_flag, recovery_capable=true, boot_hook=true;
static unsigned recovery_installs, recovery_background_installs;
static xz_check_result_t recovery_result=XZ_CHECK_OK;
typedef void (*xz_recovery_progress_fn)(unsigned,void *);
static bool xz_recovery_needed(void){return recovery_needed_flag;}
static xz_check_result_t xz_recovery_install(const atomic_bool *c,bool background,xz_recovery_progress_fn p,void *u){
    assert(tls_workspace&&c==&cancel);recovery_installs++;
    if(background){recovery_background_installs++;assert(!p);}else{assert(p);p(50,u);assert(strstr(message,"50%"));}
    if(recovery_result==XZ_CHECK_OK){recovery_needed_flag=false;recovery_capable=true;}
    if(recovery_result==XZ_CHECK_CANCEL)cancel=true;
    return recovery_result;
}
static bool ota_recovery_capable(void){return recovery_capable;}
static bool ota_boot_hook_present(void){return boot_hook;}
typedef struct { int rssi; } wifi_ap_record_t;
static int link_rssi=-50;
static int esp_wifi_sta_get_ap_info(wifi_ap_record_t *r){r->rssi=link_rssi;return ESP_OK;}
static void esp_restart(void){restarts++;}
static void show(int phase,const char *text){
    last_phase=phase;snprintf(message,sizeof message,"%s",text);
    if(strstr(text,"正在连接"))connection_messages++;
    if(strstr(text,"正在检查官网"))checks++;
}
'''
CASES = r'''
int main(void){
  bool up=true;associated=true;transport_ok=true;published=app.version;
  // Fail each admission gate, then interrupt a real attempt before publishing.
  published="2.1.0-xiaozhi.100";
  free_heap=36*1024-1;xz_check_update_idle(&cancel);free_heap++;
  largest=12*1024-1;xz_check_update_idle(&cancel);largest++;
  workspace_busy=true;xz_check_update_idle(&cancel);workspace_busy=false;
  clock_ok=false;xz_check_update_idle(&cancel);clock_ok=true;
  cancel=true;xz_check_update_idle(&cancel);cancel=false;
  assert(!silent_probes&&!tls_workspace&&!boot_check_done);
  interrupt_silent=true;xz_check_update_idle(&cancel);cancel=false;interrupt_silent=false;
  assert(silent_probes==1&&!xz_update_available()&&!boot_check_done&&!tls_workspace);
  for(unsigned i=0;i<100;i++)xz_check_update_idle(&cancel);
  assert(silent_probes==2&&boot_check_done&&xz_update_available()&&!tls_workspace);
  assert(!checks&&!opens&&!closes&&!arms&&!restarts&&!message[0]);
  // A failed manual refresh preserves a previously verified notice. A valid
  // equal or lower release clears it without ever starting installation.
  transport_ok=false;xz_check_update(&up,&cancel,show);assert(xz_update_available());
  checks=0;transport_ok=true;published=app.version;
  for(unsigned i=0;i<20;i++)xz_check_update(&up,&cancel,show);
  assert(!xz_update_available());
  assert(up&&associated&&checks==20&&!opens&&!closes&&!connection_messages&&strstr(message,"暂无更新"));
  transport_ok=false;xz_check_update(&up,&cancel,show);
  assert(associated&&!opens&&!closes&&strstr(message,"连接超时")&&!arms);
  problem=XZ_CHECK_DNS;xz_check_update(&up,&cancel,show);assert(strstr(message,"域名"));
  problem=XZ_CHECK_CERT;xz_check_update(&up,&cancel,show);assert(strstr(message,"证书"));
  problem=XZ_CHECK_HTTP;xz_check_update(&up,&cancel,show);assert(strstr(message,"固件"));
  clock_ok=false;xz_check_update(&up,&cancel,show);assert(strstr(message,"时间"));clock_ok=true;
  drop_link=true;xz_check_update(&up,&cancel,show);assert(!associated&&strstr(message,"已断开"));
  drop_link=false;xz_check_update(&up,&cancel,show);
  assert(!up&&opens==1&&connection_messages==1&&last_phase==XZ_UPDATE_RESULT&&strstr(message,"未连上")&&!arms);
  available=true;transport_ok=true;published="other";xz_check_update(&up,&cancel,show);
  assert(up&&associated&&opens==2&&connection_messages==2&&strstr(message,"版本信息无效")&&!arms);
  published="2.1.0-xiaozhi.35";xz_check_update(&up,&cancel,show);assert(strstr(message,"暂无更新")&&!strstr(message,"USB")&&!arms);
  published=app.version;xz_check_update(&up,&cancel,show);assert(strstr(message,"暂无更新")&&!strstr(message,"USB")&&!arms);
  published="2.1.0-xiaozhi.100";arm_error=ESP_ERR_NOT_SUPPORTED;xz_check_update(&up,&cancel,show);
  assert(strstr(message,"USB")&&arms==1&&!restarts);
  arm_error=3;xz_check_update(&up,&cancel,show);assert(strstr(message,"重试")&&arms==2&&!restarts);
  arm_error=0;xz_check_update(&up,&cancel,show);assert(arms==3&&restarts==1&&last_phase==XZ_INSTALLING_UPDATE);
  cancel=true;xz_check_update(&up,&cancel,show);assert(arms==3&&restarts==1&&opens==2);
  cancel=false;unsigned silent_before=silent_probes;
  for(unsigned i=0;i<4;i++){
    boot_check_done=false;newer_available=false;
    transport_ok=i>0;loan_clean=i!=1;
    published=i==2?"invalid":"2.1.0-xiaozhi.1";
    for(unsigned tick=0;tick<10;tick++)xz_check_update_idle(&cancel);
    assert(boot_check_done&&!xz_update_available()&&!tls_workspace);
  }
  assert(silent_probes==silent_before+4&&forced_releases==1&&arms==3&&restarts==1);
  // Pre-flight: a low battery or weak Wi-Fi never arms the installer.
  published="2.1.0-xiaozhi.100";arm_error=0;
  xiaozhi_set_battery(19);xz_check_update(&up,&cancel,show);assert(strstr(message,"电量")&&arms==3);
  xiaozhi_set_battery(20);link_rssi=-81;xz_check_update(&up,&cancel,show);assert(strstr(message,"信号弱")&&arms==3);
  link_rssi=-80;
  // A card without a usable installer fetches it before arming the update.
  recovery_capable=false;recovery_needed_flag=true;recovery_result=XZ_CHECK_CONNECT;
  xz_check_update(&up,&cancel,show);
  assert(strstr(message,"更新程序下载失败")&&arms==3&&recovery_installs==1&&!tls_workspace);
  recovery_result=XZ_CHECK_OK;xz_check_update(&up,&cancel,show);
  assert(arms==4&&restarts==2&&recovery_installs==2&&!tls_workspace&&recovery_settled);
  // A bootloader without the install hook is never sent a download.
  recovery_capable=false;recovery_needed_flag=true;boot_hook=false;arm_error=ESP_ERR_NOT_SUPPORTED;
  xz_check_update(&up,&cancel,show);assert(recovery_installs==2&&strstr(message,"USB"));
  boot_hook=true;arm_error=0;recovery_capable=true;recovery_needed_flag=false;
  // Standby refresh after the boot check: a key retries later, failures back
  // off for ten minutes, success settles for this boot.
  recovery_settled=false;recovery_needed_flag=true;boot_check_done=true;
  free_heap=48*1024-1;xz_check_update_idle(&cancel);assert(!recovery_background_installs);free_heap=48*1024;
  recovery_result=XZ_CHECK_CANCEL;xz_check_update_idle(&cancel);cancel=false;
  assert(recovery_background_installs==1&&!recovery_settled&&!tls_workspace);
  recovery_result=XZ_CHECK_CONNECT;xz_check_update_idle(&cancel);assert(recovery_background_installs==2);
  xz_check_update_idle(&cancel);assert(recovery_background_installs==2);
  now_us+=10LL*60*1000000;recovery_result=XZ_CHECK_OK;xz_check_update_idle(&cancel);
  assert(recovery_background_installs==3&&recovery_settled&&!tls_workspace);
  xz_check_update_idle(&cancel);assert(recovery_background_installs==3);
  // Three failures in one boot stop the attempts.
  recovery_settled=false;recovery_failures=0;recovery_needed_flag=true;recovery_result=XZ_CHECK_HTTP;
  for(unsigned i=0;i<5;i++){now_us+=10LL*60*1000000;xz_check_update_idle(&cancel);}
  assert(recovery_background_installs==6&&recovery_settled&&!tls_workspace);
}
'''


class UpdateCheck(unittest.TestCase):
    def test_menu_checks_real_version_and_only_arms_a_newer_image(self):
        c = (ROOT/"components/platform/xiaozhi/xz_update.c").read_text()
        body = c[c.index("static bool boot_check_done;"):]
        with tempfile.TemporaryDirectory() as t:
            source, exe = Path(t)/"check.c", Path(t)/"check"
            source.write_text(BOUNDARY + body + CASES)
            shared = ROOT/"shared/update"
            subprocess.run(["cc","-std=gnu11","-Wall","-Werror","-fsanitize=undefined","-I"+str(shared),"-I"+str(ROOT/"components/platform/xiaozhi"),
                            str(source), str(shared/"ota_format.c"), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    unittest.main()
