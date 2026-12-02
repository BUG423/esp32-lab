#include "meter_queue.h"
#include <stdlib.h>
#include <string.h>

enum { SLOT_FREE, SLOT_USED, SLOT_PENDING };
#define MAGIC 0x314c514du
#define COMMIT 0x54494d43u
static uint32_t get32(const uint8_t *b)
{ return (uint32_t)b[0] | (uint32_t)b[1]<<8 | (uint32_t)b[2]<<16 | (uint32_t)b[3]<<24; }
static void put32(uint8_t *b, uint32_t v)
{ for (unsigned i=0;i<4;i++) b[i]=(uint8_t)(v>>(8*i)); }
static uint64_t get64(const uint8_t *b)
{ return get32(b) | (uint64_t)get32(b+4)<<32; }
static uint32_t crc32(const uint8_t *b, size_t n, uint32_t c)
{
    for (size_t i=0;i<n;i++) {
        c ^= b[i];
        for (unsigned j=0;j<8;j++) c = (c>>1) ^ (0xedb88320u & (0u-(c&1)));
    }
    return c;
}
static uint32_t slot_crc(const uint8_t *b, size_t n)
{ return ~crc32(b+32,n,crc32(b,16,0xffffffffu)); }
static bool is_erased(const uint8_t *b, size_t n)
{ for (size_t i=0;i<n;i++) if(b[i]!=255) return false; return true; }
static size_t oldest(const meter_queue_t *q)
{
    size_t best=q->slots;
    for(size_t i=0;i<q->slots;i++)
        if(q->states[i]==SLOT_PENDING && (best==q->slots || q->sequences[i]<q->sequences[best])) best=i;
    return best;
}
void meter_queue_close(meter_queue_t *q)
{ if(q) { free(q->sequences); free(q->states); memset(q,0,sizeof(*q)); } }
meter_queue_result_t meter_queue_open(meter_queue_t *q, const meter_flash_t *f)
{
    if(!q || !f || !f->read || !f->write || !f->erase || f->size==0 ||
       f->sector_size<METER_QUEUE_SLOT || f->size%f->sector_size ||
       f->sector_size%METER_QUEUE_SLOT) return MQ_INVALID;
    memset(q,0,sizeof(*q)); q->flash=*f; q->slots=f->size/METER_QUEUE_SLOT;
    q->sequences=calloc(q->slots,sizeof(uint64_t)); q->states=calloc(q->slots,1);
    if(!q->sequences || !q->states) { meter_queue_close(q); return MQ_IO; }
    uint8_t b[METER_QUEUE_SLOT];
    for(size_t i=0;i<q->slots;i++) {
        if(!f->read(f->context,i*METER_QUEUE_SLOT,b,sizeof(b))) { meter_queue_close(q); return MQ_IO; }
        if(is_erased(b,sizeof(b))) continue;
        q->states[i]=SLOT_USED;
        size_t n=(size_t)b[6] | (size_t)b[7]<<8;
        bool valid=get32(b)==MAGIC && b[4]==1 && b[5]==0 && n>0 && n<=METER_QUEUE_PAYLOAD;
        valid=valid && get32(b+16)==slot_crc(b,n) && get64(b+8)>0;
        if(!valid) {
            if(get32(b+24)==COMMIT && get32(b+28)!=0) { meter_queue_close(q); return MQ_CORRUPT; }
            continue; /* interrupted, uncommitted write: quarantined until sector reclamation */
        }
        uint64_t seq=get64(b+8);
        if(seq>q->highest) { q->highest=seq; q->cursor=(i+1)%q->slots; }
        if(get32(b+24)==COMMIT && get32(b+28)!=0) {
            q->states[i]=SLOT_PENDING; q->sequences[i]=seq; q->pending++;
        }
    }
    return MQ_OK;
}
meter_queue_result_t meter_queue_append(meter_queue_t *q, uint64_t seq,
                                       const void *payload, size_t n)
{
    if(!q || !q->states || !payload || !n || n>METER_QUEUE_PAYLOAD || !seq || seq<=q->highest)
        return MQ_INVALID;
    size_t per=q->flash.sector_size/METER_QUEUE_SLOT, chosen=q->slots;
    for(size_t k=0;k<q->slots;k++) {
        size_t i=(q->cursor+k)%q->slots;
        if(q->states[i]==SLOT_FREE) { chosen=i; break; }
        if(i%per==0) {
            bool pending=false;
            for(size_t j=i;j<i+per;j++) if(q->states[j]==SLOT_PENDING) pending=true;
            if(!pending) {
                if(!q->flash.erase(q->flash.context,i*METER_QUEUE_SLOT,q->flash.sector_size)) return MQ_IO;
                memset(q->states+i,SLOT_FREE,per); chosen=i; break;
            }
        }
    }
    if(chosen==q->slots) return MQ_FULL;
    uint8_t b[METER_QUEUE_SLOT]; memset(b,255,sizeof(b));
    put32(b,MAGIC); b[4]=1; b[5]=0; b[6]=(uint8_t)n; b[7]=(uint8_t)(n>>8);
    put32(b+8,(uint32_t)seq); put32(b+12,(uint32_t)(seq>>32));
    memcpy(b+32,payload,n); put32(b+16,slot_crc(b,n));
    q->states[chosen]=SLOT_USED; q->cursor=(chosen+1)%q->slots; q->highest=seq;
    size_t off=chosen*METER_QUEUE_SLOT;
    if(!q->flash.write(q->flash.context,off,b,24) ||
       !q->flash.write(q->flash.context,off+32,b+32,n)) return MQ_IO;
    put32(b+24,COMMIT);
    if(!q->flash.write(q->flash.context,off+24,b+24,4)) return MQ_IO;
    q->states[chosen]=SLOT_PENDING; q->sequences[chosen]=seq; q->pending++;
    return MQ_OK;
}
meter_queue_result_t meter_queue_peek(meter_queue_t *q, uint64_t *seq,
    void *payload, size_t cap, size_t *len)
{
    if(len) *len=0;
    if(!q || !q->states || !seq || !payload || !len) return MQ_INVALID;
    size_t i=oldest(q); if(i==q->slots) return MQ_EMPTY;
    uint8_t b[METER_QUEUE_SLOT];
    if(!q->flash.read(q->flash.context,i*METER_QUEUE_SLOT,b,sizeof(b))) return MQ_IO;
    size_t n=(size_t)b[6] | (size_t)b[7]<<8;
    if(n==0 || n>METER_QUEUE_PAYLOAD || get32(b+16)!=slot_crc(b,n)) return MQ_CORRUPT;
    if(n>cap) return MQ_INVALID;
    memcpy(payload,b+32,n); *len=n; *seq=q->sequences[i]; return MQ_OK;
}
meter_queue_result_t meter_queue_ack(meter_queue_t *q, uint64_t seq)
{
    if(!q || !q->states) return MQ_INVALID;
    size_t i=oldest(q);
    if(i==q->slots || q->sequences[i]!=seq) return MQ_INVALID;
    uint32_t zero=0;
    if(!q->flash.write(q->flash.context,i*METER_QUEUE_SLOT+28,&zero,4)) return MQ_IO;
    q->states[i]=SLOT_USED; q->pending--; return MQ_OK;
}
