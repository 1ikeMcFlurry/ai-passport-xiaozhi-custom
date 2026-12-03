/* Production journal, manifest and flash writer. Only ESP services/flash are
 * replaced, using actual 8-MiB first-install and community images as inputs. */
#include "ota_http.h"
#include "self_update.h"
enum { FLASH=0x800000 };
static uint8_t *flash, *base, *image, *manifest;
static size_t bytes, json_size, cut;
static esp_partition_t parts[32];
static unsigned count, pass, fail_at_pass, writes, fail_on_write, corrupt_after, erased_sectors;
static bool bad_flash_verify, changed_in_flight;
static const char *local_version, *next_version;
struct http {const uint8_t *data; size_t n,at; bool firmware;};
static struct http stream;
static uint8_t *slurp(const char *path,size_t *n) {
    FILE *f=fopen(path,"rb");assert(f);fseek(f,0,SEEK_END);*n=ftell(f);rewind(f);
    uint8_t *p=calloc(*n+1,1);assert(p&&fread(p,1,*n,f)==*n);fclose(f);return p;
}
static uint32_t u32(const uint8_t *p){uint32_t v;memcpy(&v,p,4);return v;}
const esp_partition_t *esp_partition_find_first(int type,int sub,const char *label){
    for(unsigned i=0;i<count;i++)if(parts[i].type==type&&parts[i].sub==sub&&!strcmp(parts[i].label,label))return &parts[i];
    return NULL;
}
esp_err_t esp_flash_read(void *unused,void *dst,size_t at,size_t n){
    (void)unused; assert(at+n<=FLASH);memcpy(dst,flash+at,n);return ESP_OK;
}
esp_err_t esp_flash_write(void *unused,const void *src,size_t at,size_t n){
    (void)unused;assert(at+n<=FLASH);
    for(size_t i=0;i<n;i++){uint8_t b=((const uint8_t*)src)[i];assert((flash[at+i]&b)==b); flash[at+i]=b;}return ESP_OK;
}
esp_err_t esp_flash_erase_region(void *unused,size_t at,size_t n){
    (void)unused;assert(!(at%4096)&&!(n%4096)&&at+n<=FLASH);memset(flash+at,255,n);return ESP_OK;
}
esp_err_t esp_partition_erase_range(const esp_partition_t *p,size_t at,size_t n){assert(at+n<=p->size);erased_sectors+=n/4096;return esp_flash_erase_region(NULL,p->address+at,n);}
esp_err_t esp_partition_read(const esp_partition_t *p,size_t at,void *out,size_t n){assert(at+n<=p->size);return esp_flash_read(NULL,out,p->address+at,n);}
esp_err_t esp_partition_write(const esp_partition_t *p,size_t at,const void *src,size_t n){
    assert(at+n<=p->size);if(++writes==fail_on_write)return ESP_FAIL;
    int e=esp_flash_write(NULL,src,p->address+at,n);if(writes==corrupt_after)flash[p->address+at]^=1;return e;
}
esp_err_t esp_image_verify(int mode,const esp_partition_pos_t *pos,esp_image_metadata_t *md){
    (void)mode;(void)md;assert(pos->offset==OTA_APP_OFFSET);
    return bad_flash_verify||memcmp(flash+pos->offset,image+pos->offset,pos->size)?ESP_FAIL:ESP_OK;
}
uint32_t esp_rom_crc32_le(uint32_t seed,const uint8_t *p,size_t n){
    uint32_t c=~seed;while(n--){c^=*p++;for(unsigned i=0;i<8;i++)c=(c>>1)^((c&1)?0xedb88320:0);}return ~c;
}
static bool header_cached_body, chunked_manifest, chunked_firmware;
int64_t esp_timer_get_time(void){static int64_t clock;return ++clock;}
esp_http_client_handle_t ota_http_open_sized(const char *url,int64_t *length,int buffer_size){
    assert(buffer_size>=2048);
    bool fw=!strcmp(url,OTA_SITE OTA_DOWNLOAD_PATH);assert(fw||!strcmp(url,OTA_SITE OTA_PROJECT_PATH));
    if(fw)pass++;stream=(struct http){fw?image:manifest,fw?bytes:json_size,0,fw};
    *length=(fw?chunked_firmware:chunked_manifest)?0:stream.n;return &stream;
}
esp_http_client_handle_t ota_http_open(const char *url,int64_t *length){return ota_http_open_sized(url,length,2048);}
bool ota_http_exact(esp_http_client_handle_t c,void *data,size_t n,const atomic_bool *cancel){
    (void)cancel;if(c->at+n>c->n || (pass==fail_at_pass&&c->at+n>cut))return false;
    memcpy(data,c->data+c->at,n);
    if(changed_in_flight&&pass==1&&c->at==0x20000)((uint8_t*)data)[0]^=0x40;
    c->at+=n;return true;
}
int esp_http_client_read(esp_http_client_handle_t c,char *p,int n){
    size_t left=c->n-c->at;size_t k=(unsigned)n<left?(unsigned)n:left;if(k>301)k=301;
    memcpy(p,c->data+c->at,k);c->at+=k;return k;
}
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t c){return header_cached_body||c->at==c->n;}
void esp_http_client_cleanup(esp_http_client_handle_t c){(void)c;}
void ui_min_show(const char *s,unsigned percent){assert(s&&percent<=100);}
static void reset(void){
    memcpy(flash,base,FLASH);pass=fail_at_pass=writes=fail_on_write=corrupt_after=erased_sectors=0;cut=0;bad_flash_verify=changed_in_flight=false;
}
static bool payload(const char *s){return !strcmp(s,"factory")||!strcmp(s,"petart")||!strcmp(s,"companion")||!strcmp(s,"imgava");}
static void untouched(void){
    assert(!memcmp(flash,base,0x9000));
    for(unsigned i=0;i<count;i++)if(!payload(parts[i].label))
        assert(!memcmp(flash+parts[i].address,base+parts[i].address,parts[i].size));
}
static ota_request_t arm(void){ota_request_t r;assert(ota_arm(local_version,next_version,NULL)==ESP_OK&&ota_pending(&r));return r;}
int main(int argc,char **argv){
    assert(argc==6);size_t n=0;base=slurp(argv[1],&n);assert(n==FLASH);image=slurp(argv[2],&bytes);
    manifest=slurp(argv[3],&json_size);local_version=argv[4];next_version=argv[5];flash=malloc(FLASH);assert(flash);
    for(unsigned at=OTA_TABLE_OFFSET;base[at]==0xaa;at+=32){assert(count<32);esp_partition_t *p=&parts[count++];
        p->type=base[at+2];p->sub=base[at+3];p->address=u32(base+at+4);p->size=u32(base+at+8);memcpy(p->label,base+at+12,16);
        if(!payload(p->label)&&p->type==1)memset(base+p->address,0x61+count,p->size);}
    // Simulate an older installation with distinct payload, real resident and settings.
    for(unsigned i=0;i<count;i++)if(payload(parts[i].label)&&parts[i].type!=0)memset(base+parts[i].address,0xa7,parts[i].size);
    ota_offer_t offer;reset();assert(ota_read_offer(&offer)&&offer.size==bytes);
    header_cached_body=true;assert(ota_read_offer(&offer)&&offer.size==bytes);
    chunked_manifest=true;assert(ota_read_offer(&offer)&&offer.size==bytes);
    header_cached_body=chunked_manifest=false;
    assert(!ota_manifest("{\"ok\":true,\"play\":{\"projectId\":71}}",&offer));
    assert(ota_arm(next_version,local_version,NULL)!=ESP_OK&&!writes);
    atomic_bool cancel=true;ota_request_t orphan;assert(ota_arm(local_version,next_version,&cancel)!=ESP_OK&&!ota_pending(&orphan));
    // A website single-BIN install on a blank card creates the partition
    // entry, but there is no resident executable until USB writes the second segment.
    const esp_partition_t *resident=esp_partition_find_first(0,32,"recovery");
    assert(resident&&resident->address==0x6c0000&&resident->size==0x140000);
    memset(flash+resident->address,0xff,resident->size);
    assert(!ota_resident_present()&&!ota_recovery_capable());
    assert(ota_arm(local_version,next_version,NULL)==ESP_ERR_NOT_SUPPORTED);
    assert(u32(flash+OTA_JOURNAL)==UINT32_MAX);
    memcpy(flash+resident->address,base+resident->address,resident->size);
    assert(ota_resident_present()&&ota_recovery_capable());
    flash[0x6c0000+10000]^=1;assert(!ota_recovery_capable());
    size_t end=24;
    for (unsigned i=0; i<image[OTA_APP_OFFSET+1]; ++i)
        end+=8+u32(image+OTA_APP_OFFSET+end+4);
    const size_t digest_at=OTA_APP_OFFSET+((end+16u)&~15u);
    assert(digest_at+32<bytes);
    for(unsigned scenario=0;scenario<13;scenario++){
        reset();ota_request_t r=arm(),pending;bool dirty=false;
        assert(ota_arm(local_version,next_version,NULL)!=ESP_OK);
        uint8_t original[32];memcpy(original,offer.sha256,32);
        if(scenario==0){fail_at_pass=1;cut=0x15000;}
        if(scenario==1)offer.sha256[1]^=1;
        if(scenario==2)image[OTA_TABLE_OFFSET+10]^=1;
        if(scenario==3)image[OTA_APP_OFFSET+80]='X';
        if(scenario==4){fail_at_pass=1;cut=0x1000;}
        if(scenario==5){fail_at_pass=1;cut=0x85000;}
        if(scenario==6)fail_on_write=3;
        if(scenario==7)corrupt_after=15;
        if(scenario==8)changed_in_flight=true;
        if(scenario==9)bad_flash_verify=true;
        size_t corrupt=0;
        if(scenario==10)corrupt=OTA_APP_OFFSET+0x1110;
        if(scenario==11)corrupt=OTA_APP_OFFSET+28;
        if(scenario==12)corrupt=digest_at+31;
        if(corrupt){image[corrupt]^=1;SHA_SUM(image,bytes,offer.sha256);}
        // One download: anything rejected before the first changed block leaves
        // the card untouched; later failures keep the journal dirty for retry.
        // A bad segment body is found by the ESP checksum at the end of the app.
        bool late=scenario==1||(scenario>=5&&scenario<=10)||scenario==12;
        assert(!ota_apply(&r,&offer));assert(ota_dirty(&dirty)==ESP_OK && dirty==late);
        untouched();assert(ota_pending(&pending));
        if(!dirty)assert(!writes && !memcmp(flash+OTA_APP_OFFSET,base+OTA_APP_OFFSET,0x10000));
        if(scenario==2)image[OTA_TABLE_OFFSET+10]^=1;
        if(scenario==3)image[OTA_APP_OFFSET+80]='t';
        if(corrupt)image[corrupt]^=1;
        memcpy(offer.sha256,original,32);pass=fail_at_pass=fail_on_write=corrupt_after=0;changed_in_flight=bad_flash_verify=false;
        chunked_firmware=scenario%2==1;
        assert(ota_apply(&pending,&offer));assert(ota_finish()==ESP_OK&&!ota_pending(&r));untouched();
        chunked_firmware=false;
        for(unsigned i=0;i<count;i++)if(payload(parts[i].label)){esp_partition_t *p=&parts[i];
            size_t n=p->address+p->size>bytes?bytes-p->address:p->size;assert(!memcmp(flash+p->address,image+p->address,n));
            for(size_t k=n;k<p->size;k++)assert(flash[p->address+k]==0xff);}
    }
    // A retry or reinstall of the same image downloads once and writes nothing.
    {ota_request_t r=arm();writes=erased_sectors=0;assert(ota_apply(&r,&offer));
     bool dirty=true;assert(ota_dirty(&dirty)==ESP_OK&&!dirty&&!writes&&!erased_sectors);assert(ota_finish()==ESP_OK);untouched();}
    // A few changed sectors are rewritten alone; the rest of the card is kept.
    {const size_t spots[]={OTA_APP_OFFSET+0x23456,OTA_APP_OFFSET+0x23f00,OTA_APP_OFFSET+0x90000};
     for(unsigned i=0;i<3;i++)flash[spots[i]]^=0x5a;
     ota_request_t r=arm();writes=erased_sectors=0;assert(ota_apply(&r,&offer));
     assert(erased_sectors==2&&writes<=2);assert(ota_finish()==ESP_OK);untouched();
     assert(!memcmp(flash+OTA_APP_OFFSET,image+OTA_APP_OFFSET,bytes-OTA_APP_OFFSET));}
    int order;assert(ota_version_compare("2.1.0-xiaozhi.100","2.1.0-xiaozhi.99",&order)&&order>0);
    assert(!ota_version_compare("2.1.0-xiaozhi.4294967296",next_version,&order));
    puts("PASS: real image, 13 interruption/corruption cases, durable retry after each, single download that skips unchanged sectors, full resource readback and protected configuration.");
    free(flash);free(base);free(image);free(manifest);return 0;
}
