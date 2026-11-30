"""Exercise menu admission, including an installed resident that temporarily cannot be read."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class InstallerProbe(unittest.TestCase):
    def test_only_accept_supported_valid_resident(self):
        app = (ROOT/'components/app/src/app.c').read_text()
        start = app.index('static xz_installer_status_t plays_installer_status(')
        probe = app[start:app.index('\n}', start)+2]
        sdk = r'''
#include "xz_installer_status.h"
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
typedef int esp_err_t;
enum {ESP_OK, ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_TEST, ESP_PARTITION_SUBTYPE_APP_FACTORY,
      ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, ESP_IMAGE_VERIFY_SILENT,
      ESP_ERR_NOT_FOUND, ESP_ERR_IMAGE_INVALID, ESP_ERR_NO_MEM};
#define ESP_IMAGE_HEADER_MAGIC 0xe9
#define ESP_LOGW(...) ((void)0)
typedef struct {uint32_t address, size;} esp_partition_t;
typedef struct {uint32_t offset, size;} esp_partition_pos_t;
typedef struct {char project_name[32];} esp_app_desc_t;
typedef int esp_image_metadata_t;
static esp_partition_t rec={0x6c0000,0x140000}, net={0x6bc000,0x4000}, app={0x10000,0x2ce000};
static bool has_net=true, has_rec=true;
static int checks,desc_error,verify_error,read_error;
static uint32_t header=0x04e9;
static const char *project="AI-Passport-Recovery";
static esp_partition_t *esp_partition_find_first(int type,int subtype,const char *name) {
    if(!strcmp(name,"netcfg")) {assert(type==ESP_PARTITION_TYPE_DATA&&subtype==ESP_PARTITION_SUBTYPE_DATA_NVS);return has_net?&net:NULL;}
    if(!strcmp(name,"factory")) {assert(type==ESP_PARTITION_TYPE_APP&&subtype==ESP_PARTITION_SUBTYPE_APP_FACTORY);return &app;}
    assert(!strcmp(name,"recovery")&&type==ESP_PARTITION_TYPE_APP&&subtype==ESP_PARTITION_SUBTYPE_APP_TEST);
    return has_rec?&rec:NULL;
}
static int esp_partition_read(const esp_partition_t *p,size_t off,void *data,size_t size){
    assert(p==&rec&&!off&&size==sizeof header);memcpy(data,&header,size);return read_error;
}
static int esp_ota_get_partition_description(const esp_partition_t *p,esp_app_desc_t *d){
    assert(p==&rec);strncpy(d->project_name,project,sizeof d->project_name);return desc_error;
}
static int esp_image_verify(int mode,const esp_partition_pos_t *pos,esp_image_metadata_t *meta){
    assert(meta&&mode==ESP_IMAGE_VERIFY_SILENT&&pos->offset==rec.address&&pos->size==rec.size);
    ++checks;return verify_error;
}
'''
        cases = r'''
#define EXPECT(state) assert(plays_installer_status(NULL)==XZ_INSTALLER_##state)
int main(void){
    has_rec=false;EXPECT(RETRY);app.size=0x300000;EXPECT(LEGACY);has_rec=true;app.size=0x2ce000;
    has_net=false;EXPECT(RETRY);has_net=true;
    rec.address-=4096;EXPECT(RETRY);rec.address+=4096;
    net.size+=4096;EXPECT(RETRY);net.size-=4096;
    read_error=-1;EXPECT(RETRY);read_error=0;
    header=UINT32_MAX;EXPECT(EMPTY);header=0x43;EXPECT(INVALID);header=0x04e9;
    desc_error=ESP_ERR_NOT_FOUND;EXPECT(INVALID);desc_error=ESP_ERR_NO_MEM;EXPECT(RETRY);desc_error=0;
    project="AI-Passport-Recovery-other";EXPECT(INVALID);assert(!checks);
    project="AI-Passport-Recovery";verify_error=ESP_ERR_IMAGE_INVALID;EXPECT(INVALID);
    verify_error=ESP_ERR_NO_MEM;EXPECT(RETRY);verify_error=-1;EXPECT(RETRY);
    verify_error=0;EXPECT(READY);assert(checks==4);
}
'''
        with tempfile.TemporaryDirectory() as temp:
            src, exe = Path(temp)/'probe.c', Path(temp)/'probe'
            src.write_text(sdk+probe+cases)
            subprocess.run(['cc','-std=c11','-Wall','-Werror','-I',str(ROOT/'components/platform/xiaozhi/include'),
                            str(src),'-o',str(exe)],check=True)
            subprocess.run([str(exe)],check=True)
