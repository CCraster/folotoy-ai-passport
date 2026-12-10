#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../firmware/main/radio_favorites.c"

static struct record { bool present; size_t size; uint8_t data[MAX_RECORD + 16]; } committed[10], pending[10];
static uint8_t committed_last=RADIO_FAVORITE_NONE,pending_last=RADIO_FAVORITE_NONE;
static esp_err_t write_error,commit_error;
static unsigned locks;
const char *esp_err_to_name(esp_err_t e) { (void)e;return "test"; }
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return &locks; }
int xSemaphoreTake(SemaphoreHandle_t s,unsigned t) { (void)s;(void)t;assert(!locks++);return 1; }
int xSemaphoreGive(SemaphoreHandle_t s) { (void)s;assert(locks--==1);return 1; }
esp_err_t nvs_open(const char *ns,int mode,nvs_handle_t *h) { assert(!strcmp(ns,"passport_v1")&&mode==NVS_READWRITE);*h=1;return ESP_OK; }
void nvs_close(nvs_handle_t h) { (void)h; }
static unsigned slot_for(const char *key) { unsigned slot=99;assert(sscanf(key,"rfav%u",&slot)==1&&slot<10);return slot; }
esp_err_t nvs_get_blob(nvs_handle_t h,const char *key,void *data,size_t *size)
{
    (void)h;struct record *r=&pending[slot_for(key)];if(!r->present)return ESP_ERR_NVS_NOT_FOUND;
    if(!data){*size=r->size;return ESP_OK;}if(*size<r->size)return ESP_ERR_INVALID_SIZE;
    memcpy(data,r->data,r->size);*size=r->size;return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t h,const char *key,const void *data,size_t size)
{
    (void)h;if(write_error)return write_error;struct record *r=&pending[slot_for(key)];
    assert(size<=sizeof r->data);memcpy(r->data,data,size);r->size=size;r->present=true;return ESP_OK;
}
esp_err_t nvs_erase_key(nvs_handle_t h,const char *key)
{
    (void)h;if(write_error)return write_error;struct record *r=&pending[slot_for(key)];
    if(!r->present)return ESP_ERR_NVS_NOT_FOUND;r->present=false;return ESP_OK;
}
esp_err_t nvs_get_u8(nvs_handle_t h,const char *key,uint8_t *value)
{ (void)h;assert(!strcmp(key,"rfav_last"));*value=pending_last;return ESP_OK; }
esp_err_t nvs_set_u8(nvs_handle_t h,const char *key,uint8_t value)
{ (void)h;assert(!strcmp(key,"rfav_last"));if(write_error)return write_error;pending_last=value;return ESP_OK; }
esp_err_t nvs_commit(nvs_handle_t h)
{ (void)h;if(commit_error)return commit_error;memcpy(committed,pending,sizeof committed);committed_last=pending_last;return ESP_OK; }
static void reboot(void)
{ memcpy(pending,committed,sizeof pending);pending_last=committed_last;assert(radio_favorites_init()==ESP_OK); }

int main(void)
{
    reboot();assert(!radio_favorites_count()&&radio_favorites_last()==RADIO_FAVORITE_NONE);
    radio_favorite_t item={.city=4,.location="深圳",.station={.name="深圳交通广播 FM106.2",.url="http://radio.example/1062.mp3",.frequency=1062}};
    radio_favorite_t out;uint8_t slot;
    assert(radio_favorites_get(0,&out)==ESP_ERR_NOT_FOUND);
    radio_favorite_t invalid=item;invalid.city=RADIO_CITY_COUNT;
    assert(radio_favorites_add(&invalid,&slot)==ESP_ERR_INVALID_ARG);
    invalid=item;invalid.station.frequency=100;
    assert(radio_favorites_add(&invalid,&slot)==ESP_ERR_INVALID_ARG);
    invalid=item;strcpy(invalid.station.url,"file:///tmp/radio.mp3");
    assert(radio_favorites_add(&invalid,&slot)==ESP_ERR_INVALID_ARG);
    invalid=item;strcpy(invalid.station.name,"\xc0\xaf");
    assert(radio_favorites_add(&invalid,&slot)==ESP_ERR_INVALID_ARG);
    assert(radio_favorites_add(&item,&slot)==ESP_OK&&slot==0);
    assert(radio_favorites_count()==1&&radio_favorites_index(slot)==0);
    assert(radio_favorites_add(&item,&slot)==ESP_OK&&radio_favorites_count()==1);
    // 哈希只用于缩小候选范围，完整地址比较防止碰撞造成错误去重。
    index_data[0].hash=url_hash("http://radio.example/collision.mp3");
    assert(radio_favorites_find("http://radio.example/collision.mp3",&slot)==ESP_ERR_NOT_FOUND);
    index_data[0].hash=url_hash(item.station.url);
    strcpy(item.station.name,"同一地址的新台名");item.city=2;
    assert(radio_favorites_add(&item,&slot)==ESP_OK&&radio_favorites_count()==1);
    assert(radio_favorites_remember(slot)==ESP_OK);reboot();
    assert(radio_favorites_last()==slot&&radio_favorites_get(0,&out)==ESP_OK);
    assert(!strcmp(out.station.name,"深圳交通广播 FM106.2")&&out.station.frequency==1062&&out.city==4);
    for(unsigned i=1;i<10;i++){
        snprintf(item.station.name,sizeof item.station.name,"电台 %u",i);
        snprintf(item.station.url,sizeof item.station.url,"http://radio.example/%u.mp3",i);
        assert(radio_favorites_add(&item,&slot)==ESP_OK&&slot==i);
    }
    assert(radio_favorites_count()==10);
    strcpy(item.station.url,"http://radio.example/extra.mp3");
    assert(radio_favorites_add(&item,&slot)==RADIO_FAVORITES_FULL&&radio_favorites_count()==10);
    assert(radio_favorites_remember(5)==ESP_OK&&radio_favorites_remove(5)==ESP_OK);
    assert(radio_favorites_count()==9&&radio_favorites_last()==0);
    assert(radio_favorites_add(&item,&slot)==ESP_OK&&slot==5&&radio_favorites_index(5)==9);
    reboot();assert(radio_favorites_get(9,&out)==ESP_OK&&!strcmp(out.station.url,item.station.url));
    assert(radio_favorites_remove(5)==ESP_OK);
    write_error=ESP_FAIL;assert(radio_favorites_add(&item,&slot)==ESP_FAIL&&radio_favorites_count()==9);
    write_error=ESP_OK;commit_error=ESP_FAIL;assert(radio_favorites_add(&item,&slot)==ESP_FAIL&&radio_favorites_count()==9);
    commit_error=ESP_OK;reboot();assert(radio_favorites_count()==9);
    assert(radio_favorites_add(&item,&slot)==ESP_OK);write_error=ESP_FAIL;
    assert(radio_favorites_remove(slot)==ESP_FAIL&&radio_favorites_count()==10);write_error=ESP_OK;
    // 校验磁盘长度、版本、UTF-8、地址；损坏记录保留，其他收藏可继续读取。
    committed[0].data[0]=99;reboot();assert(radio_favorites_count()==9&&pending[0].present);
    assert(radio_favorites_get_slot(0,&out)==ESP_ERR_NOT_FOUND);
    committed[1].size=MAX_RECORD+1;reboot();assert(radio_favorites_count()==8);
    committed[2].data[8]=127;reboot();assert(radio_favorites_count()==7);
    committed[3].data[HEADER]=0;reboot();assert(radio_favorites_count()==6);
    assert(radio_favorites_remember(0)==ESP_ERR_NOT_FOUND);
    puts("Radio favorites passed: ten slots, URL deduplication, ordering, reboot, write failures and corrupt records.");
}
