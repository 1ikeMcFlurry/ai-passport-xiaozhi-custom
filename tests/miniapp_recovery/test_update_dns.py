"""Replay the TCP/IP-thread DNS callback after waiting, cancellation and foreground retry."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[2]
SDK=r'''
#pragma once
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int esp_err_t;
typedef int err_t;
typedef struct {uint32_t addr;} ip4_addr_t;
typedef struct {ip4_addr_t v4; bool is_v4;} ip_addr_t;
enum {ESP_OK,ERR_INPROGRESS=-1,ERR_OK=0,LWIP_DNS_ADDRTYPE_IPV4=1};
#define IP_IS_V4(p) ((p)->is_v4)
#define ip_2_ip4(p) (&(p)->v4)
#define ip4_addr_get_u32(p) ((p)->addr)
#define pdMS_TO_TICKS(n) (n)
typedef void (*dns_cb)(const char *,const ip_addr_t *,void *);
int tcpip_try_callback(void (*)(void *),void *);
int esp_netif_tcpip_exec(int (*)(void *),void *);
int dns_gethostbyname_addrtype(const char *,ip_addr_t *,dns_cb,void *,int);
char *ip4addr_ntoa_r(const ip4_addr_t *,char *,int);
int64_t esp_timer_get_time(void);
void vTaskDelay(int);
'''
CASES=r'''
#include "sdk.h"
#include "xz_update_probe.h"
static void (*background)(void *);
static dns_cb completed;
static ip_addr_t sample={{123},true};
static atomic_bool cancel;
static int calls,rc=ERR_INPROGRESS;static int64_t now,deliver_at;
int tcpip_try_callback(void (*f)(void*),void *p){assert(!p);background=f;return 0;}
int esp_netif_tcpip_exec(int (*f)(void*),void *p){return f(p);}
int dns_gethostbyname_addrtype(const char *host,ip_addr_t *ip,dns_cb fn,void *arg,int family){
    assert(!strcmp(host,OTA_HOST)&&!arg&&family==LWIP_DNS_ADDRTYPE_IPV4);calls++;completed=fn;*ip=sample;return rc;
}
char *ip4addr_ntoa_r(const ip4_addr_t *ip,char *s,int n){
    assert(ip->addr==123 && n==16);strcpy(s,"192.0.2.9");return s;
}
int64_t esp_timer_get_time(void){return now;}
void vTaskDelay(int ms){
    now+=ms*1000;
    if(deliver_at&&now>=deliver_at){completed(OTA_HOST,&sample,NULL);deliver_at=0;}
}
int main(void){
    char s[16];
    xz_update_dns_warm();assert(!calls&&background);background(NULL);assert(calls==1);
    assert(!xz_update_address(s,&cancel,90000)&&calls==1&&now==90000);
    cancel=true;assert(!xz_update_address(s,&cancel,140000)&&calls==1);
    cancel=false;deliver_at=120000;assert(xz_update_address(s,&cancel,180000)&&calls==1&&!strcmp(s,"192.0.2.9"));
    rc=ERR_OK;assert(xz_update_address(s,&cancel,200000)&&calls==2);
    rc=-4;assert(!xz_update_address(s,&cancel,200000)&&calls==3); // No stale address after DNS cache expiry.
    rc=ERR_INPROGRESS;assert(!xz_update_address(s,&cancel,180000));
    completed(OTA_HOST,NULL,NULL);rc=ERR_OK;assert(xz_update_address(s,&cancel,250000));
}
'''


class UpdateDns(unittest.TestCase):
    def test_async_prefetch_and_late_callback(self):
        root=ROOT/"components/platform/xiaozhi"
        with tempfile.TemporaryDirectory() as d:
            tmp=Path(d)
            (tmp/"sdk.h").write_text(SDK)
            for name in ("esp_netif.h","esp_timer.h","freertos/FreeRTOS.h","freertos/task.h",
                         "lwip/dns.h","lwip/ip4_addr.h","lwip/tcpip.h"):
                h=tmp/name
                h.parent.mkdir(exist_ok=True)
                h.write_text('#include "sdk.h"\n')
            (tmp/"test.c").write_text(CASES)
            exe=tmp/"dns"
            subprocess.run(["cc","-std=c11","-Wall","-Werror","-fsanitize=address,undefined",
                            "-I"+str(tmp),"-I"+str(root),"-I"+str(ROOT/"shared/update"),
                            str(tmp/"test.c"),str(root/"xz_update_dns.c"),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=3)
