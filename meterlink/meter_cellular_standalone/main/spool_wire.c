#include "spool_wire.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
size_t sw_payload(char *out,size_t cap,const sp_item_t *a,size_t n,const char *device,uint64_t volume){
 if(!n||cap<128)return 0;
 if(cap>1025)cap=1025;
 char boot[33],rows[1025]="",keys[400]="",candidate[1600],base[32]="null",error[32]="null";sp_boot_string(boot,volume,a[0].boot);
 bool timed=a[0].record.utc_offset_us!=0;
 if(timed){snprintf(base,sizeof(base),"%" PRId64,a[0].record.mono_us+a[0].record.utc_offset_us);snprintf(error,sizeof(error),"%" PRIu32,a[0].record.clock_error_us);}
 size_t used=0,accepted=0;
 for(size_t i=0;i<n;++i){const sp_record_t *r=&a[i].record;
  if(a[i].boot!=a[0].boot||r->utc_offset_us!=a[0].record.utc_offset_us||(i&&(r->seq<=a[i-1].record.seq||r->mono_us<=a[i-1].record.mono_us)))break;
  char e[24]="null",v[24]="null",ea[24]="null",va[24]="null",item[200];
  if(r->mask&1){snprintf(e,sizeof(e),"%" PRIu32,r->energy_raw);snprintf(ea,sizeof(ea),"%" PRIu32,r->energy_age_us);}
  if(r->mask&2){snprintf(v,sizeof(v),"%u",r->voltage_raw);snprintf(va,sizeof(va),"%" PRIu32,r->voltage_age_us);}
  int len=snprintf(item,sizeof(item),"%s[%" PRIu64 ",%" PRId64 ",%u,%u,%u,%s,%s,%s,%s,%" PRIu32 "]",i?",":"",r->seq,r->mono_us-a[0].record.mono_us,r->mask,r->period_ms,r->gap_ms,e,v,ea,va,r->cycle_us);
  if(len<=0||(size_t)len>=sizeof(item)||used+(size_t)len>=sizeof(rows))break;
  memcpy(rows+used,item,(size_t)len+1);used+=(size_t)len;
  size_t ku=strlen(keys);snprintf(keys+ku,sizeof(keys)-ku,"%s%" PRIu64,i?",":"",a[i].key);
  len=snprintf(candidate,sizeof(candidate),"{\"schema\":\"meterlink.%s.v1\",\"device_id\":\"%s\",\"boot_id\":\"%s\",\"batch_id\":\"%s-%" PRIu64 "\",\"t0_us\":%s,\"mono0_us\":%" PRId64 ",\"clock_error_us\":%s,\"clock\":\"%s\",\"sample_time\":\"cycle_complete\",\"meter_address\":\"001303000002\",\"protocol\":\"DL/T645-2007\",\"source\":\"direct_ir\",\"app_ack\":1,\"spool_id\":\"%016" PRIx64 "\",\"first_key\":%" PRIu64 ",\"last_key\":%" PRIu64 ",\"storage_keys\":[%s],\"fields\":[\"seq\",\"dt_us\",\"mask\",\"period_ms\",\"gap_ms\",\"energy_raw\",\"voltage_raw\",\"energy_age_us\",\"voltage_age_us\",\"cycle_us\"],\"samples\":[%s]}",timed?"meter_batch":"meter_untimed",device,boot,boot,a[0].record.seq,base,a[0].record.mono_us,error,timed?"4g_ntp":"unsynced",volume,a[0].key,a[i].key,keys,rows);
  if(len<0||(size_t)len>=cap)break;
  memcpy(out,candidate,(size_t)len+1);accepted=i+1;
 }return accepted;
}
bool sw_ack_line(const char *line,unsigned session,const char *topic,const char *body){
 unsigned s,id,total,len;char t[128];int at=0;
 if(sscanf(line,"+MQTTURC: \"publish\",%u,%u,\"%127[^\"]\",%u,%u,%n",&s,&id,t,&total,&len,&at)!=5||!at)return false;
 (void)id;return s==session&&!strcmp(t,topic)&&total==len&&len==strlen(body)&&strlen(line+at)==len&&!memcmp(line+at,body,len);
}
bool sw_suback(const char *reply,unsigned session){
 unsigned s,id,ss,si,code;const char *p=strstr(reply,"+MQTTSUB:");if(!p||sscanf(p,"+MQTTSUB: %u,%u",&s,&id)!=2||s!=session)return false;
 for(p=reply;(p=strstr(p,"+MQTTURC:"));++p)if(sscanf(p,"+MQTTURC: \"suback\",%u,%u,%u",&ss,&si,&code)==3&&ss==s&&si==id&&code==1)return true;
 return false;
}
