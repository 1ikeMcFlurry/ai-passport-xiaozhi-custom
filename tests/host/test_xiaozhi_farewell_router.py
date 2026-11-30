"""Exercise the production outer worker: exactly one audible farewell before parking."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest
from test_xz_channel_memory import function

ROOT = Path(__file__).resolve().parents[2]
BOUNDARY = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
#include <setjmp.h>
#define ESP_LOGI(...) ((void)0)
#define pdMS_TO_TICKS(x) (x)
#define taskENTER_CRITICAL(x) ((void)0)
#define taskEXIT_CRITICAL(x) ((void)0)
enum { XZ_LISTEN, XZ_FAREWELL, XZ_STANDBY, XZ_WAKING, XZ_ERROR, XZ_RADIO, XZ_UPDATE_RESULT };
typedef struct { unsigned quiet_samples; } xz_quiet_t;
static struct {int phase;bool restart_required,reconnecting_wifi;} working;
static atomic_bool cancel, requested_resume, requested_end, requested_interrupt, worker_finished;
static atomic_bool running, idle_probe_cancel;
static unsigned idle_probes;
void xiaozhi_resume(void);
void xiaozhi_stop(void);
bool xiaozhi_switch_update(bool);
static atomic_uint avatar;
static unsigned scenario, sessions, prompts, parked, closed, awaiting, wakes, updates;
static uint64_t tick;
static bool live, link, setup_requested;
static jmp_buf exit_worker;
static atomic_int radio_step;
static unsigned streams;
static bool retained;
static void xz_check_update_idle(atomic_bool *stop){
 assert(stop==&idle_probe_cancel&&!atomic_load(stop)&&!live&&link&&working.phase==XZ_STANDBY);
 idle_probes++;
 if(scenario==20)xiaozhi_resume();
 else if(scenario==21)xiaozhi_stop();
 else if(scenario==22)assert(xiaozhi_switch_update(true));
 else if(scenario==23)xiaozhi_resume();
 else assert(false);
 assert(atomic_load(stop)); // Each foreground command cancels only the intended work.
}
static void xz_check_update(bool *wifi_up, atomic_bool *stop, void (*publish)(int,const char *)) {
 assert(stop==&cancel&&!atomic_load(stop)&&!live&&!retained&&scenario>=13);
 if(scenario==17||scenario==18){assert(!*wifi_up&&!link);*wifi_up=link=true;}
 else assert(*wifi_up&&link&&!closed);
 if(scenario==19)*wifi_up=link=false;
 updates++;publish(XZ_UPDATE_RESULT,link?"暂无更新":"Wi-Fi 已断开");
}
static void codec_arena_metric(unsigned n){assert(n==8&&retained);}
static bool xz_codec_memory_park(void){assert(retained);return true;}
static bool xz_codec_memory_end(void){retained=false;return true;}
typedef struct {const char *name;} xz_station_t;
static int config;
static void xz_radio_unqueue(void){}
static void xz_radio_forget(void){}
static void xz_weather_release_task_cache(void){}
static const xz_station_t *xz_radio_select(int step){
 static xz_station_t a={"A"},b={"B"}; return step?&b:&a;
}
static bool xz_radio_stream(void *cfg,const xz_station_t *station){
 assert(cfg==&config&&!live&&link&&working.phase==XZ_RADIO&&retained);
 if(!streams++) {assert(!strcmp(station->name,"A"));radio_step=1;}
 else {assert(!strcmp(station->name,"B"));requested_end=true;}
 return false;
}
static uint64_t ms(void){return tick;}
static const char *xz_theme_last_error(void){return "主题加载失败\n图片建议128×128以内";}
static void status(int p,const char *s){
 working.phase=p;
 if(p==XZ_FAREWELL){assert(!live&&link&&!strcmp(s,"拜拜"));}
 if(p==XZ_STANDBY){assert((link||scenario==19||scenario==23)&&!live);parked++;if(scenario==4)assert(strstr(s,"声音"));}
 if(p==XZ_STANDBY&&scenario==12)assert(!strcmp(s,xz_theme_last_error()));
 if(p==XZ_WAKING)wakes++;
}
static size_t play_farewell_prompt(void){assert(!live&&link&&working.phase==XZ_FAREWELL);prompts++;if(scenario==3)cancel=true;return scenario==4?0:11628;}
static void xz_wifi_idle_power(bool idle){assert(idle&&(link||scenario==19||scenario==23)&&!live);}
static bool xz_wifi_online(void){return link;}
static void xz_wifi_standby_reconnect(void){assert(!link&&!live);}
static void xz_wifi_close(void){assert(link||scenario==19);link=false;closed++;}
static void xz_theme_boot(void){}
static void persist_avatar(unsigned n){(void)n;}
static void finish_status(void){assert(!link&&!live);}
static void vTaskSuspend(void *p){(void)p;longjmp(exit_worker,1);}
static void vTaskDelay(unsigned ticks){
 assert((link||scenario==19||scenario==23)&&!live);tick+=ticks;
 if(scenario>=20){if(scenario==23 && tick>=8000)link=true;return;}
 if(working.phase==XZ_UPDATE_RESULT){
   if(scenario==15){assert(xiaozhi_switch_update(false));xiaozhi_stop();assert(!xiaozhi_switch_update(true));}
   else assert(xiaozhi_switch_update(scenario==13&&updates<20));
 }else if(scenario==14||scenario==19){
   assert(working.phase==XZ_STANDBY&&sessions==1);
   if(updates)xiaozhi_stop();else assert(xiaozhi_switch_update(true));
 }else {assert(working.phase==XZ_STANDBY);if(++awaiting==3)requested_resume=true;}
}
'''
CASES = r'''
static session_end_t run_session(bool *wifi_up,xz_quiet_t *clock,unsigned *missing_replies,bool *codecs_checked){
 (void)missing_replies;
 assert(*codecs_checked == (sessions != 0)); *codecs_checked=true;
 sessions++;
 if(scenario==18&&sessions==1){link=true;assert(!*wifi_up&&xiaozhi_switch_update(true));return SESSION_CLOSED;}
 if((scenario>=13 && sessions>1)||scenario==17)assert(*wifi_up&&link);
 if(!*wifi_up){*wifi_up=true;link=true;}assert(link);live=true;working.phase=XZ_LISTEN;
 if(scenario>=13){
   live=false;retained=true;
   if(scenario==14||scenario==19)return SESSION_PARK;
   if(sessions>1||scenario==17)xiaozhi_stop();
   else {assert(xiaozhi_switch_update(true));if(scenario==16)assert(xiaozhi_switch_update(false));}
   return SESSION_CLOSED;
 }
 if(parked){assert(clock->quiet_samples==0);if(scenario==9||scenario==11)assert(retained);cancel=true;live=false;return SESSION_CLOSED;}
 live=false; // Real run_session has already released its microphone, network session and codecs at return.
 if(scenario==5&&sessions==1){clock->quiet_samples=320000;tick+=5100;return SESSION_RENEW;}
 if(scenario==5)assert(clock->quiet_samples==320000);
 if(scenario==7){tick+=500;return SESSION_RENEW;}
 if(scenario==8){tick+=5000;return SESSION_AUDIO_LOST;}
 if(scenario==12)return SESSION_THEME_FAILED;
 if(scenario>=9){retained=true;if(scenario==10)cancel=true;if(scenario==11)requested_end=true;return SESSION_RADIO;}
 if(scenario==2)return SESSION_PARK;
 if(scenario==6)requested_end=true;
 if(scenario==0||scenario==5){clock->quiet_samples=480000;return SESSION_QUIET_BYE;}
 return SESSION_INTENT_BYE;
}
'''

class FarewellRouter(unittest.TestCase):
    def test_production_worker_once_before_online_standby(self):
        source=(ROOT/'components/platform/xiaozhi/xiaozhi.c').read_text()
        enum=re.search(r'typedef enum \{ SESSION_CLOSED[^;]*;',source).group()
        main=r'''
int main(void){for(scenario=0;scenario<13;scenario++){
 sessions=prompts=parked=closed=awaiting=wakes=0;cancel=requested_resume=requested_end=worker_finished=false;link=live=false;tick=0;pending_mode=WORK_VOICE;
 if(!setjmp(exit_worker))run(NULL);
 assert(worker_finished&&closed==1&&!live&&!link&&!retained);
 assert(prompts==((scenario==2||scenario==6||scenario==7||scenario==8||scenario>=9)?0:1));
 if(scenario==9)assert(streams==2&&sessions==2);
 assert(parked==((scenario==3||scenario==10)?0:1));if(scenario==5)assert(sessions==3);if(scenario==7)assert(sessions==4);if(scenario==8)assert(sessions==3&&wakes==2);
}
for(scenario=13;scenario<=19;scenario++){
 sessions=prompts=parked=closed=awaiting=wakes=updates=0;
 cancel=requested_resume=requested_end=worker_finished=false;link=live=retained=false;
 pending_mode=scenario==17?WORK_UPDATE:WORK_VOICE;
 if(!setjmp(exit_worker))run(NULL);
 assert(worker_finished&&!live&&!link&&!retained&&closed==(scenario>=18?2:1));
 assert(updates==(scenario==13?20:scenario==16?0:1));
 assert(sessions==((scenario==14||scenario==15||scenario==17||scenario==19)?1:2));
 assert(parked==((scenario==14||scenario==19)?2:0));
 assert(!xiaozhi_switch_update(true));
}
assert(!idle_probes);
for(scenario=20;scenario<=23;scenario++){
 cancel=requested_resume=false;running=true;link=scenario!=23;live=false;
 tick=0;idle_probes=wakes=0;pending_mode=WORK_IDLE;
 wait_for_talk("按对话开始聊天");
 assert(idle_probes==1&&tick>=5000&&(scenario!=23||tick>=10000));
 assert((bool)wakes==(scenario==20||scenario==23));
 assert((bool)cancel==(scenario==21||scenario==22));
}
puts("Voice, standby, twenty update retries, Back, sleep, rapid transitions and partial station cleanup PASS");}
'''
        with tempfile.TemporaryDirectory() as tmp:
            c=Path(tmp)/'worker.c';binary=Path(tmp)/'worker'
            modes=source[source.index('typedef enum { WORK_CLOSED'):source.index('static atomic_bool requested_interrupt')]
            routing='\n'.join(function(source,n) for n in ('xiaozhi_stop','xiaozhi_resume','request_worker_mode','xiaozhi_switch_update','take_mode','wait_for_talk','run_voice','run'))
            c.write_text(BOUNDARY+enum+'\n'+modes+CASES+routing+'\n'+main)
            subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined',str(c),'-o',str(binary)],check=True)
            subprocess.run([str(binary)],check=True,timeout=4)

if __name__=='__main__':unittest.main()
