#include "batch_core.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

void cb_fifo_init(cb_fifo_t *q,cb_sample_t *storage,size_t capacity)
{ *q=(cb_fifo_t){.data=storage,.capacity=capacity}; }
bool cb_fifo_push(cb_fifo_t *q,const cb_sample_t *s)
{
    if (q->count==q->capacity) { ++q->dropped;return false; }
    q->data[(q->head+q->count)%q->capacity]=*s;++q->count;return true;
}
size_t cb_fifo_peek(const cb_fifo_t *q,cb_sample_t *out,size_t max)
{
    size_t n=q->count<max?q->count:max;
    for(size_t i=0;i<n;++i)out[i]=q->data[(q->head+i)%q->capacity];
    return n;
}
bool cb_fifo_commit(cb_fifo_t *q,uint64_t first,uint64_t last,size_t n)
{
    if (!n || n>q->count || q->data[q->head].seq!=first ||
        q->data[(q->head+n-1)%q->capacity].seq!=last)return false;
    q->head=(q->head+n)%q->capacity;q->count-=n;q->committed+=n;return true;
}
bool cb_registered(const char *text)
{
    const char *p=strstr(text,"+CEREG:");unsigned mode,state;
    return p && sscanf(p,"+CEREG: %u,%u",&mode,&state)==2 && (state==1 || state==5);
}
bool cb_puback(const char *text,unsigned session,unsigned *mid)
{
    const char *p=strstr(text,"+MQTTPUB:");unsigned s,id,length;
    if (!p || sscanf(p,"+MQTTPUB: %u,%u,%u",&s,&id,&length)!=3 || s!=session)return false;
    for(p=text;(p=strstr(p,"+MQTTURC:"));++p) {
        unsigned ack_s,ack_id,dup;
        if(sscanf(p,"+MQTTURC: \"puback\",%u,%u,%u",&ack_s,&ack_id,&dup)==3 &&
           ack_s==s && ack_id==id && dup<=1) { if(mid)*mid=id;return true; }
    }
    return false;
}
static bool leap(int y) { return !(y%4) && (y%100 || !(y%400)); }
bool cb_parse_clock(const char *p,int64_t *epoch,int *zone_quarters)
{
    int yy,m,d,h,min,s,z;char sign;
    if(sscanf(p,"%2d/%2d/%2d,%2d:%2d:%2d%c%2d",&yy,&m,&d,&h,&min,&s,&sign,&z)!=8)return false;
    int year=2000+yy;
    const int months[12]={31,28,31,30,31,30,31,31,30,31,30,31};
    if(year<2024 || year>2037 || m<1 || m>12 || d<1 ||
       d>months[m-1]+(m==2 && leap(year)) || h<0 || h>23 || min<0 || min>59 || s<0 || s>59 ||
       (sign!='+' && sign!='-') || z<0 || z>96)return false;
    int64_t days=0;
    for(int y=1970;y<year;++y)days+=365+leap(y);
    for(int month=1;month<m;++month)days+=months[month-1]+(month==2 && leap(year));
    days+=d-1;
    int quarters=sign=='-'?-z:z;
    *epoch=days*86400+h*3600+min*60+s-(int64_t)quarters*900;
    if(zone_quarters)*zone_quarters=quarters;
    return true;
}
size_t cb_make_payload(char *out,size_t capacity,const cb_sample_t *rows,size_t n,
                       const char *device,const char *boot,int64_t offset,int64_t error)
{
    if(!n || capacity<128 || rows[0].captured_us+offset<1704067200000000LL)return 0;
    if(capacity>1025)capacity=1025;
    int written=snprintf(out,capacity,
        "{\"schema\":\"meterlink.meter_batch.v1\",\"device_id\":\"%s\",\"boot_id\":\"%s\","
        "\"batch_id\":\"%s-%" PRIu64 "\",\"t0_us\":%" PRId64 ",\"mono0_us\":%" PRId64 ","
        "\"clock_error_us\":%" PRId64 ",\"clock\":\"4g_ntp\",\"sample_time\":\"cycle_complete\","
        "\"meter_address\":\"001303000002\",\"protocol\":\"DL/T645-2007\",\"source\":\"direct_ir\","
        "\"fields\":[\"seq\",\"dt_us\",\"mask\",\"period_ms\",\"gap_ms\",\"energy_raw\",\"voltage_raw\",\"energy_age_us\",\"voltage_age_us\",\"cycle_us\"],\"samples\":[",
        device,boot,boot,rows[0].seq,rows[0].captured_us+offset,rows[0].captured_us,error);
    if(written<0 || (size_t)written+3>=capacity)return 0;
    size_t used=(size_t)written,count=0;
    for(size_t i=0;i<n;++i) {
        if(i && (rows[i].seq<=rows[i-1].seq || rows[i].captured_us<=rows[i-1].captured_us))return 0;
        char item[220],energy[24]="null",voltage[24]="null",eage[24]="null",vage[24]="null";
        const cb_sample_t *s=&rows[i];
        if(s->mask<1 || s->mask>3 || !s->seq || s->captured_us<0)return 0;
        if(s->mask&1) {
            if(s->energy_us<0 || s->energy_us>s->captured_us || s->energy_raw>99999999 ||
               (uint64_t)(s->captured_us-s->energy_us)>s->cycle_us)return 0;
            snprintf(energy,sizeof(energy),"%" PRIu32,s->energy_raw);
            snprintf(eage,sizeof(eage),"%" PRId64,s->captured_us-s->energy_us);
        }
        if(s->mask&2) {
            if(s->voltage_us<0 || s->voltage_us>s->captured_us || s->voltage_raw>9999 ||
               (uint64_t)(s->captured_us-s->voltage_us)>s->cycle_us)return 0;
            snprintf(voltage,sizeof(voltage),"%" PRIu32,s->voltage_raw);
            snprintf(vage,sizeof(vage),"%" PRId64,s->captured_us-s->voltage_us);
        }
        int length=snprintf(item,sizeof(item),"%s[%" PRIu64 ",%" PRId64 ",%u,%" PRIu32 ",%" PRIu32 ",%s,%s,%s,%s,%" PRIu32 "]",
            i?",":"",s->seq,s->captured_us-rows[0].captured_us,(unsigned)s->mask,
            s->period_ms,s->gap_ms,energy,voltage,eage,vage,s->cycle_us);
        if(length<0 || (size_t)length>=sizeof(item) || used+(size_t)length+3>capacity)break;
        memcpy(out+used,item,(size_t)length);used+=(size_t)length;++count;
    }
    if(!count)return 0;
    memcpy(out+used,"]}",3);return count;
}
