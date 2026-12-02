#include "meter_app.h"
#include "driver/i2c.h"
#include "esp_netif_sntp.h"
#include "esp_log.h"
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "sdkconfig.h"
#include <stdlib.h>
#include <time.h>
#include <sys/time.h>

static RTC_DATA_ATTR uint8_t s_quality;
#if CONFIG_METERLINK_RTC_DS3231
static bool s_rtc;
static int bcd(uint8_t b) { return (b&15)>9 || (b>>4)>9?-1:(b>>4)*10+(b&15); }
static uint8_t encode(unsigned n) { return (uint8_t)((n/10)*16+n%10); }
static esp_err_t read_rtc(uint8_t reg,void *buf,size_t n)
{ return i2c_master_write_read_device(I2C_NUM_0,0x68,&reg,1,buf,n,pdMS_TO_TICKS(100)); }
static esp_err_t write_rtc(uint8_t reg,const uint8_t *buf,size_t n)
{
    uint8_t bytes[8]; if(n>7) return ESP_ERR_INVALID_SIZE;
    bytes[0]=reg; for(size_t i=0;i<n;i++) bytes[i+1]=buf[i];
    return i2c_master_write_to_device(I2C_NUM_0,0x68,bytes,n+1,pdMS_TO_TICKS(100));
}
#endif
esp_err_t ml_time_init(void)
{
    setenv("TZ","UTC0",1); tzset();
    s_quality=time(NULL)>=1704067200?1:0; /* retained system clock is holdover */
#if CONFIG_METERLINK_RTC_DS3231
    i2c_config_t cfg={.mode=I2C_MODE_MASTER,.sda_io_num=CONFIG_METERLINK_RTC_SDA,.scl_io_num=CONFIG_METERLINK_RTC_SCL,
        .sda_pullup_en=GPIO_PULLUP_DISABLE,.scl_pullup_en=GPIO_PULLUP_DISABLE,
        .master.clk_speed=100000};
    esp_err_t e=i2c_param_config(I2C_NUM_0,&cfg);
    if(e==ESP_OK) e=i2c_driver_install(I2C_NUM_0,I2C_MODE_MASTER,0,0,0);
    if(e!=ESP_OK) return e;
    s_rtc=true; uint8_t b[7],status;
    if(read_rtc(0x0f,&status,1)!=ESP_OK || status&0x80 || read_rtc(0,b,7)!=ESP_OK)
        return ESP_ERR_INVALID_STATE;
    if(b[2]&0x40 || b[5]&0x80) return ESP_ERR_NOT_SUPPORTED; /* 24 h, 2000–2099 */
    int sec=bcd(b[0]),min=bcd(b[1]),hour=bcd(b[2]),day=bcd(b[4]),mon=bcd(b[5]),year=bcd(b[6]);
    if(sec<0 || sec>59 || min<0 || min>59 || hour<0 || hour>23 ||
       day<1 || day>31 || mon<1 || mon>12 || year<24 || year>99) return ESP_ERR_INVALID_RESPONSE;
    struct tm tm={.tm_year=year+100,.tm_mon=mon-1,.tm_mday=day,.tm_hour=hour,.tm_min=min,.tm_sec=sec};
    time_t now=mktime(&tm);
    if(tm.tm_mon!=mon-1 || tm.tm_mday!=day) return ESP_ERR_INVALID_RESPONSE;
    struct timeval tv={.tv_sec=now}; settimeofday(&tv,NULL); s_quality=1;
#endif
    return ESP_OK;
}
int64_t ml_time_now(uint8_t *quality)
{
    time_t now=time(NULL);
    if(now<1704067200) { *quality=0; return 0; }
    *quality=s_quality?s_quality:1;
    return now;
}
void ml_time_sync(void)
{
    esp_sntp_config_t cfg=ESP_NETIF_SNTP_DEFAULT_CONFIG(CONFIG_METERLINK_SNTP_SERVER);
    if(esp_netif_sntp_init(&cfg)!=ESP_OK) return;
    bool synced=esp_netif_sntp_sync_wait(pdMS_TO_TICKS(5000))==ESP_OK;
    esp_netif_sntp_deinit();
    if(!synced) return;
    s_quality=2;
#if CONFIG_METERLINK_RTC_DS3231
    if(s_rtc) {
        time_t now=time(NULL); struct tm tm; gmtime_r(&now,&tm);
        if(tm.tm_year<100 || tm.tm_year>199) return;
        uint8_t b[7]={encode(tm.tm_sec),encode(tm.tm_min),encode(tm.tm_hour),
            encode(tm.tm_wday+1),encode(tm.tm_mday),encode(tm.tm_mon+1),encode(tm.tm_year-100)};
        if(write_rtc(0,b,7)==ESP_OK) {
            uint8_t status;
            if(read_rtc(0x0f,&status,1)==ESP_OK) { status&=~0x80; (void)write_rtc(0x0f,&status,1); }
        }
    }
#endif
    ESP_LOGI("meter_time","SNTP synchronized");
}
