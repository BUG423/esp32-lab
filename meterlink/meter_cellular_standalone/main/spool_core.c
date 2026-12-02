/* Fixed-width NOR journal. An ACK in RAM may replay after reset; erasure always
 * requires the durable checkpoint. No unacknowledged committed record is erased. */
#include "spool_core.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#define META_MAGIC 0x314d4c53u
#define DATA_MAGIC 0x31444c53u
#define COMMIT 0x51ac0ffeu
static uint32_t get32(const uint8_t *p){return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static uint64_t get64(const uint8_t *p){return (uint64_t)get32(p)|(uint64_t)get32(p+4)<<32;}
static void put32(uint8_t *p,uint32_t n){for(unsigned i=0;i<4;++i)p[i]=(uint8_t)(n>>(8*i));}
static void put64(uint8_t *p,uint64_t n){put32(p,(uint32_t)n);put32(p+4,(uint32_t)(n>>32));}
static uint16_t get16(const uint8_t *p){return (uint16_t)((unsigned)p[0]|(unsigned)p[1]<<8);}
static void put16(uint8_t *p,uint16_t n){p[0]=(uint8_t)n;p[1]=(uint8_t)(n>>8);}
static uint32_t crc(const uint8_t *p,size_t n){uint32_t c=~0u;while(n--){c^=*p++;for(unsigned j=0;j<8;++j)c=(c>>1)^(0xedb88320u&(0u-(c&1)));}return ~c;}
static bool blank(const uint8_t *p,size_t n){while(n--)if(*p++!=255)return false;return true;}
static bool valid(const uint8_t *p){return get32(p+60)==COMMIT&&get32(p+56)==crc(p,56);}
static bool read_at(sp_store_t *s,uint32_t at,void *p,size_t n){if(!s->io.read(s->io.ctx,at,p,n)){s->fault=true;return false;}return true;}
static bool seal(sp_store_t *s,uint32_t at,uint8_t p[64]){
 uint8_t check[64];put32(p+56,crc(p,56));put32(p+60,COMMIT);
 if(!s->io.write(s->io.ctx,at,p,60)||!read_at(s,at,check,60)||memcmp(check,p,60)||
    !s->io.write(s->io.ctx,at+60,p+60,4)||!read_at(s,at,check,64)||memcmp(check,p,64)){
  s->fault=true;return false;
 }return true;
}
static uint32_t sector_at(unsigned i){return (i+SP_META_SECTORS)*SP_SECTOR;}
static uint64_t key_at(const sp_sector_t *sec,unsigned slot){return sec->generation*SP_SLOTS+slot+1;}
static bool checkpoint(sp_store_t *s){
 uint8_t p[64]={0};int sec=s->meta_sector,slot=s->meta_slot+1;
 if(slot>=64){sec=(sec+1)%SP_META_SECTORS;slot=0;if(!s->io.erase(s->io.ctx,(uint32_t)sec*SP_SECTOR,SP_SECTOR)){s->fault=true;return false;}}
 put32(p,META_MAGIC);put32(p+4,1);put64(p+8,s->meta_serial+1);put64(p+16,s->volume);
 put64(p+24,s->ack);put64(p+32,s->max_generation);put64(p+40,s->dropped);put32(p+48,s->erase_intent);
 if(!seal(s,(uint32_t)sec*SP_SECTOR+(uint32_t)slot*64,p))return false;
 s->meta_sector=sec;s->meta_slot=slot;++s->meta_serial;s->durable_ack=s->ack;return true;
}
bool sp_checkpoint(sp_store_t *s){return !s->fault&&checkpoint(s);}
static void encode(uint8_t p[64],const sp_record_t *r){
 memset(p,0,64);put64(p,r->seq);put64(p+8,(uint64_t)r->mono_us);put64(p+16,(uint64_t)r->utc_offset_us);
 put32(p+24,r->energy_raw);put16(p+28,r->voltage_raw);put16(p+30,r->period_ms);put16(p+32,r->gap_ms);put16(p+34,r->mask);
 put32(p+36,r->energy_age_us);put32(p+40,r->voltage_age_us);put32(p+44,r->cycle_us);put32(p+48,r->clock_error_us);
}
static void decode(sp_record_t *r,const uint8_t p[64]){
 *r=(sp_record_t){.seq=get64(p),.mono_us=(int64_t)get64(p+8),.utc_offset_us=(int64_t)get64(p+16),
 .energy_raw=get32(p+24),.voltage_raw=get16(p+28),.period_ms=get16(p+30),.gap_ms=get16(p+32),.mask=get16(p+34),
 .energy_age_us=get32(p+36),.voltage_age_us=get32(p+40),.cycle_us=get32(p+44),.clock_error_us=get32(p+48)};
}
bool sp_mount(sp_store_t *s,sp_io_t io,uint64_t new_volume,uint32_t capacity){
 memset(s,0,sizeof(*s));s->io=io;s->current=-1;s->meta_sector=0;s->meta_slot=-1;
 if(io.size%SP_SECTOR||io.size<(SP_META_SECTORS+3)*SP_SECTOR||io.size>(SP_MAX_SECTORS+SP_META_SECTORS)*SP_SECTOR||!capacity||!io.read||!io.write||!io.erase)return false;
 s->data_sectors=io.size/SP_SECTOR-SP_META_SECTORS;s->capacity=capacity;
 if(capacity>(s->data_sectors-1)*SP_SLOTS)return false;
 uint8_t p[64];bool media_blank=true;
 for(unsigned sec=0;sec<SP_META_SECTORS;++sec)for(unsigned slot=0;slot<64;++slot){
  if(!read_at(s,sec*SP_SECTOR+slot*64,p,64))return false;
  if(!blank(p,64))media_blank=false;
  if(valid(p)&&get32(p)==META_MAGIC&&get32(p+4)==1&&get64(p+8)>s->meta_serial){
   s->meta_serial=get64(p+8);s->volume=get64(p+16);s->ack=s->durable_ack=get64(p+24);
   s->max_generation=get64(p+32);s->dropped=get64(p+40);s->erase_intent=get32(p+48);s->meta_sector=(int)sec;s->meta_slot=(int)slot;
  }
 }
 /* Skip every torn metadata slot after the latest valid checkpoint. */
 for(int slot=s->meta_slot+1;slot<64;++slot){if(!read_at(s,(uint32_t)s->meta_sector*SP_SECTOR+(uint32_t)slot*64,p,64))return false;if(!blank(p,64))s->meta_slot=slot;}
 if(s->erase_intent){
  if(!s->meta_serial||s->erase_intent>s->data_sectors)return false;
  if(!s->io.erase(s->io.ctx,sector_at(s->erase_intent-1),SP_SECTOR))return false;
  s->erase_intent=0;if(!checkpoint(s))return false;
 }
 for(unsigned i=0;i<s->data_sectors;++i){
  uint8_t block[SP_SECTOR];if(!read_at(s,sector_at(i),block,sizeof(block)))return false;
  if(blank(block,sizeof(block)))continue;
  media_blank=false;memcpy(p,block,64);
  /* A torn header without a commit owns no records. It can be reclaimed only
   * after a valid metadata volume exists. A committed corrupt header fails closed. */
  if(!valid(p)){
   if(get32(p+60)==COMMIT){s->fault=true;return false;}continue;
  }
  if(get32(p)!=DATA_MAGIC||get32(p+4)!=1||get64(p+16)!=s->volume){s->fault=true;return false;}
  sp_sector_t *d=&s->sectors[i];d->generation=get64(p+8);d->boot=get64(p+24);d->offset=(int64_t)get64(p+32);d->error=get32(p+40);
  if(!d->generation||d->generation>UINT64_MAX/SP_SLOTS-1){s->fault=true;return false;}
  for(unsigned j=0;j<i;++j)if(s->sectors[j].generation==d->generation){s->fault=true;return false;}
  if(d->generation>s->max_generation)s->max_generation=d->generation;
  if(s->current<0||d->generation>s->sectors[s->current].generation)s->current=(int)i;
  for(unsigned slot=0;slot<SP_SLOTS;++slot){
   const uint8_t *r=block+(slot+1)*64;if(blank(r,64))continue;d->occupied=(uint8_t)(slot+1);
   if(!valid(r)){if(get32(r+60)==COMMIT){s->fault=true;return false;}continue;}
   d->valid|=UINT64_C(1)<<slot;if(key_at(d,slot)>s->ack)++s->pending;
  }
 }
 if(!s->meta_serial){if(!media_blank||!new_volume)return false;s->volume=new_volume;return checkpoint(s);}
 return !s->fault;
}
static bool new_sector(sp_store_t *s,uint64_t boot,int64_t offset,uint32_t error){
 for(unsigned step=1;step<=s->data_sectors;++step){
  unsigned i=(unsigned)(s->current<0?(int)step-1:s->current+(int)step)%s->data_sectors;
  sp_sector_t *d=&s->sectors[i];bool safe=true;
  for(unsigned slot=0;slot<SP_SLOTS;++slot)if((d->valid&(UINT64_C(1)<<slot))&&key_at(d,slot)>s->durable_ack){safe=false;break;}
  if(safe&&d->offset){
   for(unsigned j=0;j<s->data_sectors;++j){sp_sector_t *u=&s->sectors[j];
    if(u->boot!=d->boot||u->offset)continue;
    for(unsigned k=0;k<u->occupied;++k)if((u->valid&(UINT64_C(1)<<k))&&key_at(u,k)>s->durable_ack){safe=false;break;}
    if(!safe)break;
   }
  }
  if(!safe)continue;
  /* Never erase the only latest generation marker while opening its successor. */
  if(s->current==(int)i)continue;
  s->erase_intent=i+1;if(!checkpoint(s))return false;
  if(!s->io.erase(s->io.ctx,sector_at(i),SP_SECTOR)){s->fault=true;return false;}
  uint8_t p[64]={0};put32(p,DATA_MAGIC);put32(p+4,1);put64(p+8,s->max_generation+1);put64(p+16,s->volume);
  put64(p+24,boot);put64(p+32,(uint64_t)offset);put32(p+40,error);
  if(!seal(s,sector_at(i),p))return false;
  *d=(sp_sector_t){.generation=++s->max_generation,.boot=boot,.offset=offset,.error=error};s->current=(int)i;
  s->erase_intent=0;if(!checkpoint(s))return false;return true;
 }
 return false;
}
bool sp_anchor(sp_store_t *s,uint64_t boot,int64_t offset,uint32_t error){
 if(s->fault||!boot||!offset)return false;
 if(s->current>=0&&s->sectors[s->current].boot==boot&&s->sectors[s->current].offset==offset)return true;
 return new_sector(s,boot,offset,error);
}
bool sp_append(sp_store_t *s,uint64_t boot,const sp_record_t *r){
 if(s->fault)return false;
 if(s->pending>=s->capacity){++s->dropped;(void)checkpoint(s);return false;}
 if(!boot||!r->seq||r->mono_us<0||r->mask<1||r->mask>3||r->energy_raw>99999999||r->voltage_raw>9999||r->period_ms>60000||r->gap_ms>2000||r->cycle_us>60000000)return false;
 sp_sector_t *d=s->current<0?NULL:&s->sectors[s->current];
 if(!d||d->occupied==SP_SLOTS||d->boot!=boot||d->offset!=r->utc_offset_us){
  if(!new_sector(s,boot,r->utc_offset_us,r->clock_error_us)){if(!s->fault){++s->dropped;(void)checkpoint(s);}return false;}d=&s->sectors[s->current];
 }
 uint8_t p[64];encode(p,r);unsigned slot=d->occupied++;
 if(!seal(s,sector_at((unsigned)s->current)+(slot+1)*64,p))return false;
 d->valid|=UINT64_C(1)<<slot;++s->pending;return true;
}
size_t sp_peek(sp_store_t *s,sp_item_t *out,size_t max){
 if(s->fault||!max)return 0;
 uint64_t after=s->ack;size_t n=0;
 while(n<max){
  uint64_t best=UINT64_MAX;int sec=-1;unsigned at=0;
  for(unsigned i=0;i<s->data_sectors;++i){sp_sector_t *d=&s->sectors[i];
   if(!d->valid||d->generation*SP_SLOTS+SP_SLOTS<=after)continue;
   for(unsigned j=0;j<d->occupied;++j)if(d->valid&(UINT64_C(1)<<j)){
    uint64_t k=key_at(d,j);if(k>after&&k<best){best=k;sec=(int)i;at=j;break;}
   }
  }
  if(sec<0)break;
  sp_sector_t *d=&s->sectors[sec];if(n&&d->boot!=out[0].boot)break;
  uint8_t p[64];if(!read_at(s,sector_at((unsigned)sec)+(at+1)*64,p,64)||!valid(p)){s->fault=true;return 0;}
  out[n].key=best;out[n].boot=d->boot;decode(&out[n].record,p);
  if(!out[n].record.utc_offset_us){
   /* Resolve only within the same boot; a different boot's clock is invalid. */
   for(unsigned i=0;i<s->data_sectors;++i)if(s->sectors[i].boot==d->boot&&s->sectors[i].offset){
    out[n].record.utc_offset_us=s->sectors[i].offset;out[n].record.clock_error_us=s->sectors[i].error;break;
   }
  }
  if(n&&out[n].record.utc_offset_us!=out[0].record.utc_offset_us)break;
  ++n;after=best;
 }
 return n;
}
bool sp_ack(sp_store_t *s,uint64_t first,uint64_t last,size_t count){
 if(s->fault||!count||count>s->pending)return false;
 /* Validate against the oldest consecutive stored records, including torn-slot gaps. */
 uint64_t after=s->ack;size_t n=0;
 while(n<count){sp_item_t item;
  uint64_t saved=s->ack;s->ack=after;size_t got=sp_peek(s,&item,1);s->ack=saved;
  if(!got||(n==0&&item.key!=first)||(n+1==count&&item.key!=last))return false;
  after=item.key;++n;
 }
 uint64_t previous=s->ack;s->ack=last;
 /* Checkpoint at sector granularity: bounded duplicate replay avoids hot-sector
  * wear from persisting every 3-second app ACK. Durable watermark controls erase. */
 if(last/SP_SLOTS!=s->durable_ack/SP_SLOTS&&!checkpoint(s)){s->ack=previous;return false;}
 s->pending-=(uint32_t)count;return true;
}
void sp_boot_string(char out[33],uint64_t volume,uint64_t boot){snprintf(out,33,"%016" PRIx64 "%016" PRIx64,volume,boot);}
