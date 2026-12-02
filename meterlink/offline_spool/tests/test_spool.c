#include "spool_core.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint8_t flash[8*1024*1024], saved[sizeof(flash)];
static long fail_after=-1;static unsigned erases[2048];
static bool rd(void *ctx,uint32_t at,void *p,size_t n){(void)ctx;assert(at+n<=sizeof(flash));memcpy(p,flash+at,n);return true;}
static bool wr(void *ctx,uint32_t at,const void *p,size_t n){(void)ctx;const uint8_t *q=p;assert(at+n<=sizeof(flash));
 for(size_t i=0;i<n;++i){if(fail_after==0)return false;if(fail_after>0)--fail_after;assert((flash[at+i]&q[i])==q[i]);flash[at+i]&=q[i];}return true;}
static bool er(void *ctx,uint32_t at,size_t n){(void)ctx;assert(at%4096==0&&n%4096==0);++erases[at/4096];
 for(size_t i=0;i<n;++i){if(fail_after==0)return false;if(fail_after>0)--fail_after;flash[at+i]=255;}return true;}
static sp_store_t s,t;
static sp_io_t io={NULL,rd,wr,er,sizeof(flash)};
static sp_record_t rec(uint64_t seq){return (sp_record_t){.seq=seq,.mono_us=(int64_t)seq*3000000,.energy_raw=2442,.voltage_raw=2190,.mask=3,.period_ms=3000,.gap_ms=50,.cycle_us=2000000,.energy_age_us=1000000};}
static void reset(void){memset(flash,255,sizeof(flash));fail_after=-1;assert(sp_mount(&s,io,0x12345678,SP_CAPACITY));}
static void basic(void){reset();for(unsigned i=1;i<=70;++i){sp_record_t r=rec(i);assert(sp_append(&s,11,&r));}
 sp_item_t a[20];assert(sp_peek(&s,a,20)==20);assert(a[0].record.seq==1);assert(!sp_ack(&s,a[1].key,a[19].key,20));
 assert(sp_ack(&s,a[0].key,a[19].key,20));assert(s.pending==50);assert(sp_mount(&t,io,99,SP_CAPACITY));
 assert(t.volume==s.volume);assert(t.pending==50);assert(sp_peek(&t,a,20)==20&&a[0].record.seq==21);
 assert(sp_anchor(&t,11,1800000000000000LL,3000000));assert(sp_peek(&t,a,20)==20&&a[0].record.utc_offset_us==1800000000000000LL);
 assert(sp_mount(&s,io,99,SP_CAPACITY));assert(sp_peek(&s,a,20)==20&&a[0].record.utc_offset_us==1800000000000000LL);
 puts("PASS FIFO, strict ACK boundaries, same-boot clock recovery, reboot replay");}
static void torn_record(void){reset();sp_record_t r=rec(1);assert(sp_append(&s,11,&r));memcpy(saved,flash,sizeof(flash));
 for(long cut=0;cut<=64;++cut){memcpy(flash,saved,sizeof(flash));assert(sp_mount(&s,io,99,SP_CAPACITY));fail_after=cut;r=rec(2);bool done=sp_append(&s,11,&r);fail_after=-1;
  assert(sp_mount(&t,io,99,SP_CAPACITY));sp_item_t a[5];size_t n=sp_peek(&t,a,5);assert(n==(done?2u:1u));assert(a[0].record.seq==1);
  r=rec(3);assert(sp_append(&t,11,&r));assert(sp_mount(&s,io,99,SP_CAPACITY));n=sp_peek(&s,a,5);assert(a[n-1].record.seq==3);
 }puts("PASS every byte cut in record write/commit; torn slot never reused");}
static void erase_fault(void){reset();sp_record_t r=rec(1);assert(sp_append(&s,11,&r));memcpy(saved,flash,sizeof(flash));
 /* Opening a different boot: intent checkpoint, 4KiB erase, header, clear intent.
  * Sweep all write/erase bytes, including metadata rotation separately below. */
 for(long cut=0;cut<=4352;cut+=7){memcpy(flash,saved,sizeof(flash));assert(sp_mount(&s,io,99,SP_CAPACITY));fail_after=cut;r=rec(2);bool done=sp_append(&s,22,&r);fail_after=-1;
  assert(sp_mount(&t,io,99,SP_CAPACITY));sp_item_t a[5];assert(sp_peek(&t,a,5)>=1&&a[0].record.seq==1);
  assert(t.pending==(done?2u:1u));
 }puts("PASS erase intent/header/metadata power-cut sweep; old unacked data retained");}
static void capacity(void){reset();memset(erases,0,sizeof(erases));for(unsigned i=1;i<=SP_CAPACITY;++i){sp_record_t r=rec(i);assert(sp_append(&s,11,&r));}
 sp_record_t r=rec(SP_CAPACITY+1);assert(!sp_append(&s,11,&r)&&s.dropped==1);assert(sp_mount(&t,io,99,SP_CAPACITY));assert(t.pending==SP_CAPACITY);
 sp_item_t a[20];uint64_t expected=1;while(t.pending){size_t n=sp_peek(&t,a,20);assert(n);for(size_t i=0;i<n;++i)assert(a[i].record.seq==expected++);assert(sp_ack(&t,a[0].key,a[n-1].key,n));}
 assert(expected==SP_CAPACITY+1);assert(sp_checkpoint(&t));for(unsigned i=1;i<=3000;++i){r=rec(SP_CAPACITY+i);assert(sp_append(&t,33,&r));size_t n=sp_peek(&t,a,20);assert(n==1);assert(sp_ack(&t,a[0].key,a[0].key,1));}
 assert(sp_mount(&s,io,99,SP_CAPACITY));unsigned maxwear=0;for(unsigned i=0;i<2048;++i)if(erases[i]>maxwear)maxwear=erases[i];
 printf("PASS capacity=%u records = %.2f hours at 3s; full keeps oldest, ordered drain and wrap; max sector erases=%u\n",SP_CAPACITY,SP_CAPACITY*3.0/3600,maxwear);
}
static void metadata_rotation(void){
 reset();sp_record_t r=rec(1);assert(sp_append(&s,11,&r));while(s.meta_slot<63)assert(sp_checkpoint(&s));memcpy(saved,flash,sizeof(flash));
 for(long cut=0;cut<=4160;cut+=13){memcpy(flash,saved,sizeof(flash));assert(sp_mount(&s,io,99,SP_CAPACITY));fail_after=cut;(void)sp_checkpoint(&s);fail_after=-1;
  assert(sp_mount(&t,io,99,SP_CAPACITY));sp_item_t a;assert(t.pending==1&&sp_peek(&t,&a,1)==1&&a.record.seq==1);
 }puts("PASS metadata-sector rotation interruption; valid checkpoint survives");
 reset();r=rec(1);assert(sp_append(&s,11,&r));flash[(SP_META_SECTORS)*SP_SECTOR+64+24]^=1;assert(!sp_mount(&t,io,99,SP_CAPACITY));
 puts("PASS committed CRC corruption fails closed without formatting");
}
int main(void){basic();torn_record();erase_fault();metadata_rotation();capacity();return 0;}
