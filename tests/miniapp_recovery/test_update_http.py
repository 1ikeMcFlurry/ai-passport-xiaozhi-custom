"""Run the production interactive version probe against bounded HTTP/TLS fixtures."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SDK = r'''
#pragma once
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int esp_err_t;
typedef void *esp_http_client_handle_t;
typedef struct {int event_id; const char *header_key, *header_value; void *user_data;} esp_http_client_event_t;
typedef struct {
    const char *host,*path,*common_name;
    int port,transport_type,addr_type,timeout_ms,buffer_size;
    void *crt_bundle_attach,*user_data;
    bool disable_auto_redirect,is_async;
    int (*event_handler)(esp_http_client_event_t *);
} esp_http_client_config_t;
enum {ESP_OK, ESP_ERR_HTTP_EAGAIN=3, HTTP_EVENT_ON_HEADER, HTTP_TRANSPORT_OVER_SSL, HTTP_ADDR_TYPE_INET};
#define MBEDTLS_ERR_X509_CERT_VERIFY_FAILED (-0x2700)
#define esp_crt_bundle_attach ((void*)1)
#define ESP_LOGI(...) ((void)0)
#define pdMS_TO_TICKS(x) (x)
int64_t esp_timer_get_time(void);
void vTaskDelay(int);
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *);
int esp_http_client_set_header(void *,const char *,const char *);
int esp_http_client_open(void *,int);
int esp_http_client_get_and_clear_last_tls_error(void *,int *,int *);
int esp_http_client_set_timeout_ms(void *,int);
int64_t esp_http_client_fetch_headers(void *);
int esp_http_client_get_status_code(void *);
int esp_http_client_read(void *,char *,int);
void esp_http_client_cleanup(void *);
'''
CASES = r'''
#include "sdk.h"
#include "xz_update_probe.h"
static int64_t now,body_length;
static int http,tries,closes,failed_opens,checks,flags,tls;
static size_t size,at,limit,read_bytes;
static bool dns,chunked,stall,cancel_on_read,host_set,range_set;
static unsigned open_wait, header_wait, cancel_at;
static atomic_bool cancel;
static const char *range,*file_version;
static esp_http_client_config_t conf;
static uint8_t *image;
static char actual[32],received[32];
int64_t esp_timer_get_time(void){return now;}
void vTaskDelay(int ms){now+=ms*1000;}
bool xz_update_address(char address[16],const atomic_bool *stop,int64_t until){
    assert(stop==&cancel&&until>=now);checks++;strcpy(address,"192.0.2.9");return dns;
}
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *c){
    assert(!strcmp(c->host,"192.0.2.9")&&!strcmp(c->common_name,OTA_HOST)&&!strcmp(c->path,OTA_DOWNLOAD_PATH));
    assert(c->port==443&&c->transport_type==HTTP_TRANSPORT_OVER_SSL&&c->addr_type==HTTP_ADDR_TYPE_INET);
    assert(c->crt_bundle_attach && c->disable_auto_redirect && c->timeout_ms<=2700);
    conf=*c;host_set=range_set=false;tries++;return &conf;
}
int esp_http_client_set_header(void *c,const char *k,const char *v){
    assert(c==&conf);
    if(!strcmp(k,"Host")){assert(!strcmp(v,OTA_HOST));host_set=true;}
    else{assert(!strcmp(k,"Range")&&!strcmp(v,"bytes=65536-65647"));range_set=true;}
    return 0;
}
int esp_http_client_open(void *c,int n){
    assert(c==&conf&&n==0&&host_set&&range_set);at=http==206?OTA_APP_OFFSET:0;now+=70000;
    if(conf.is_async){assert(conf.timeout_ms<=150);if(cancel_at==1)cancel=true;
        if(open_wait){open_wait--;return ESP_ERR_HTTP_EAGAIN;}}
    if(failed_opens>0){failed_opens--;return -1;}return ESP_OK;
}
int esp_http_client_get_and_clear_last_tls_error(void *c,int *code,int *v){assert(c==&conf);*code=tls;*v=flags;return 0;}
int esp_http_client_set_timeout_ms(void *c,int m){assert(c==&conf&&m>0&&m<=(conf.is_async?150:1800));return 0;}
static void send_header(const char *name,const char *value){
    esp_http_client_event_t e={HTTP_EVENT_ON_HEADER,name,value,conf.user_data};assert(!conf.event_handler(&e));
}
int64_t esp_http_client_fetch_headers(void *c){
    assert(c==&conf);
    if(conf.is_async){if(cancel_at==2)cancel=true;
        if(header_wait){header_wait--;now+=150000;return -ESP_ERR_HTTP_EAGAIN;}}
    if(range)send_header("cOntent-rAnge",range);
    if(file_version){
        char s[170];snprintf(s,sizeof s,"attachment; filename=\"AI-PASSPORT-Xiaozhi-%s-miniapp.bin\"",file_version);
        send_header("Content-Disposition",s);
    }
    return chunked?0:body_length;
}
int esp_http_client_get_status_code(void *c){assert(c==&conf);return http;}
int esp_http_client_read(void *c,char *out,int n){
    assert(c==&conf&&n>0&&n<=2048);now+=2000;
    if(stall){now+=100000;return -ESP_ERR_HTTP_EAGAIN;}
    if(cancel_on_read)atomic_store(&cancel,true);
    if(at>=limit)return 0;
    size_t copied=n<431?n:431;
    if(copied>limit-at)copied=limit-at;
    memcpy(out,image+at,copied);at+=copied;read_bytes+=copied;return (int)copied;
}
void esp_http_client_cleanup(void *c){assert(c==&conf);closes++;}
static void reset(void){
    now+=31000000;dns=true;cancel=false;http=200;body_length=size;
    range=file_version=NULL;limit=size;chunked=stall=cancel_on_read=false;
    failed_opens=checks=tries=closes=flags=tls=0;read_bytes=0;open_wait=header_wait=cancel_at=0;
}
static void expect(xz_check_result_t res,int opens){
    assert(xz_update_probe(received,&cancel,false)==res&&tries==opens&&closes==opens);
    if(res==XZ_CHECK_OK)assert(!strcmp(actual,received));
}
int main(int argc,char **argv){
    if(argc==3){FILE *f=fopen(argv[1],"rb");assert(f);fseek(f,0,SEEK_END);size=ftell(f);rewind(f);
        image=malloc(size);assert(image&&fread(image,1,size,f)==size);fclose(f);strcpy(actual,argv[2]);}
    else {size=5687560;image=calloc(1,size);assert(image);uint8_t *h=image+OTA_APP_OFFSET;
        h[0]=0xe9;h[1]=5;h[12]=5;h[23]=1;memcpy(h+32,"\x32\x54\xcd\xab",4);
        strcpy(actual,"2.1.0-xiaozhi.37");strcpy((char*)h+48,actual);strcpy((char*)h+80,"trae_card");}
    reset();file_version=actual;expect(XZ_CHECK_OK,1);assert(read_bytes==OTA_APP_OFFSET+OTA_HEADER_BYTES);
    read_bytes=0;expect(XZ_CHECK_OK,2);assert(read_bytes==0); // New HTTP headers required even for a cache hit.
    now+=31000000;expect(XZ_CHECK_OK,3);assert(read_bytes==OTA_APP_OFFSET+OTA_HEADER_BYTES);
    reset();file_version="2.1.0-xiaozhi.999";expect(XZ_CHECK_OK,1);assert(read_bytes==OTA_APP_OFFSET+OTA_HEADER_BYTES);
    reset();chunked=true;expect(XZ_CHECK_OK,1);
    reset();http=206;range="bytes 65536-65647/5687560";body_length=112;expect(XZ_CHECK_OK,1);assert(read_bytes==112);
    reset();http=206;range="bytes 65536-65647/5687560";chunked=true;expect(XZ_CHECK_OK,1);assert(read_bytes==112);
    reset();http=206;range="bytes 0-111/5687560";body_length=112;expect(XZ_CHECK_IMAGE,1);assert(!read_bytes);
    reset();http=206;range="bytes 65536-65647/8000000";body_length=112;expect(XZ_CHECK_IMAGE,1);
    reset();http=206;body_length=112;expect(XZ_CHECK_IMAGE,1);
    reset();http=206;range="bytes 65536-65647/5687560";body_length=111;expect(XZ_CHECK_IMAGE,1);
    reset();body_length=OTA_MAX_BYTES+1;expect(XZ_CHECK_IMAGE,1);
    reset();http=302;expect(XZ_CHECK_HTTP,1);assert(!read_bytes);
    reset();http=503;expect(XZ_CHECK_CONNECT,2);
    reset();failed_opens=1;expect(XZ_CHECK_OK,2);
    reset();failed_opens=2;flags=8;expect(XZ_CHECK_CERT,1);
    reset();failed_opens=2;tls=MBEDTLS_ERR_X509_CERT_VERIFY_FAILED;expect(XZ_CHECK_CERT,1);
    reset();dns=false;expect(XZ_CHECK_DNS,0);assert(checks==2);
    reset();limit=OTA_APP_OFFSET-1;expect(XZ_CHECK_CONNECT,2);
    reset();stall=true;int64_t start=now;assert(xz_update_probe(received,&cancel,false)==XZ_CHECK_CONNECT);
    assert(now-start<5800000&&closes==tries);
    reset();cancel_on_read=true;expect(XZ_CHECK_CANCEL,1);
    reset();cancel=true;expect(XZ_CHECK_CANCEL,0);
    reset();http=206;body_length=112;range="bytes 65536-65647/5687560";open_wait=header_wait=3;
    assert(xz_update_probe(received,&cancel,true)==XZ_CHECK_OK && !strcmp(received,actual));
    assert(tries==1&&closes==1&&read_bytes==112);
    reset();open_wait=header_wait=2;
    assert(xz_update_probe(received,&cancel,true)==XZ_CHECK_OK&&read_bytes==65536+112);
    for(unsigned stage=1;stage<=3;stage++){
        reset();cancel_at=stage;open_wait=header_wait=1;cancel_on_read=stage==3;
        assert(xz_update_probe(received,&cancel,true)==XZ_CHECK_CANCEL&&tries==1&&closes==1);
    }
    reset();open_wait=999;start=now;
    assert(xz_update_probe(received,&cancel,true)==XZ_CHECK_CONNECT&&closes==1&&now-start<5700000);
    reset();failed_opens=2;flags=8;
    assert(xz_update_probe(received,&cancel,true)==XZ_CHECK_CERT&&tries==1&&closes==1);
    reset();image[OTA_APP_OFFSET+12]=6;expect(XZ_CHECK_IMAGE,1);
    free(image);return 0;
}
'''


class UpdateTransport(unittest.TestCase):
    def test_authenticated_range_fallback_and_retry(self):
        shared = ROOT/"shared/update"
        platform = ROOT/"components/platform/xiaozhi"
        with tempfile.TemporaryDirectory() as folder:
            tmp = Path(folder)
            (tmp/"sdk.h").write_text(SDK)
            for name in ("esp_http_client.h","esp_crt_bundle.h","esp_timer.h","esp_log.h",
                         "mbedtls/x509.h","freertos/FreeRTOS.h","freertos/task.h"):
                target = tmp/name
                target.parent.mkdir(exist_ok=True)
                target.write_text('#include "sdk.h"\n')
            source, exe = tmp/"test.c", tmp/"probe"
            source.write_text(CASES)
            subprocess.run(["cc","-Wall","-Werror","-std=gnu11","-fsanitize=address,undefined",
                            "-I"+str(tmp),"-I"+str(shared),"-I"+str(platform),str(source),
                            str(shared/"ota_format.c"),str(platform/"xz_update_probe.c"),"-o",str(exe)],check=True)
            subprocess.run([str(exe)],check=True,timeout=4)
            live = os.environ.get("PASSPORT_PUBLIC_72_BIN")
            if live:
                subprocess.run([str(exe),live,os.environ["PASSPORT_PUBLIC_72_VERSION"]],check=True,timeout=4)


if __name__ == "__main__":
    unittest.main()
