#include "meter_read.h"
#include "meter_queue.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void protocol_transactions(void)
{
    meter_read_spec_t s={.protocol=METER_PROTO_645_2007,.address={1,2,3,4,5,6},
        .di={0,0,1,0},.encoding=METER_VALUE_BCD_LE,.value_bytes=4};
    uint8_t data[]={0,0,1,0,0x78,0x56,0x34,0x12},f[267],raw[250],ex;
    size_t n,len; uint64_t value;
#define FRAME(ctrl) assert(meter_dlt645_encode(s.address,ctrl,data,sizeof(data),f,sizeof(f),&n))
#define PARSE() meter_read_parse(&s,f,n,raw,sizeof(raw),&len,&ex)
    FRAME(0x91); assert(PARSE()==METER_READ_OK && len==4);
    assert(meter_read_value(&s,raw,len,&value) && value==12345678);
    raw[0]=0xfa; assert(!meter_read_value(&s,raw,len,&value));
    f[1]^=1; assert(PARSE()==METER_READ_INVALID); f[1]^=1;
    s.address[0]++; assert(PARSE()==METER_READ_MISMATCH); s.address[0]--;
    s.di[0]++; assert(PARSE()==METER_READ_MISMATCH); s.di[0]--;
    FRAME(0x11); assert(PARSE()==METER_READ_MISMATCH); /* TX echo */
    FRAME(0xb1); assert(PARSE()==METER_READ_MORE);
    uint8_t err=2;
    assert(meter_dlt645_encode(s.address,0xd1,&err,1,f,sizeof(f),&n));
    assert(PARSE()==METER_READ_EXCEPTION && ex==2);
    s.protocol=METER_PROTO_645_1997;
    assert(meter_read_build(&s,f,sizeof(f),&n) && n==14 && f[9]==2 && f[8]==1);
    uint8_t old[]={0,0,0x34,0x12};
    assert(meter_dlt645_encode(s.address,0x81,old,sizeof(old),f,sizeof(f),&n));
    assert(PARSE()==METER_READ_OK && len==2);
    s=(meter_read_spec_t){.protocol=METER_PROTO_MODBUS,.slave=1,.function=3,.quantity=2,
        .encoding=METER_VALUE_UINT_BE,.value_bytes=4};
    assert(meter_read_build(&s,f,sizeof(f),&n) && n==8);
    uint8_t mb[]={1,3,4,0x12,0x34,0x56,0x78,0,0};
    uint16_t crc=meter_modbus_crc16(mb,7); mb[7]=(uint8_t)crc; mb[8]=(uint8_t)(crc>>8);
    memcpy(f,mb,sizeof(mb)); n=sizeof(mb);
    assert(PARSE()==METER_READ_OK);
    assert(meter_read_value(&s,raw,len,&value) && value==0x12345678);
    s.encoding=METER_VALUE_UINT_LE;
    assert(meter_read_value(&s,raw,len,&value) && value==0x78563412);
    s.quantity=1; assert(PARSE()==METER_READ_MISMATCH); s.quantity=2;
    s.slave=2; assert(PARSE()!=METER_READ_OK); s.slave=1;
    f[8]^=1; assert(PARSE()==METER_READ_INVALID);
    assert(!meter_modbus_build_read_request(0,3,0,1,f,sizeof(f),&n));
    assert(!meter_modbus_build_read_request(248,3,0,1,f,sizeof(f),&n));
    assert(!meter_modbus_build_read_request(1,3,65535,2,f,sizeof(f),&n));
#undef FRAME
#undef PARSE
}

#define FLASH_SIZE 8192
static uint8_t flash[FLASH_SIZE];
static long budget=-1;
static bool rd(void *c,size_t off,void *out,size_t n)
{ (void)c; assert(off+n<=FLASH_SIZE); memcpy(out,flash+off,n); return true; }
static bool wr(void *c,size_t off,const void *in,size_t n)
{
    (void)c; assert(off+n<=FLASH_SIZE); const uint8_t *p=in;
    for(size_t i=0;i<n;i++) {
        if(budget==0) return false;
        assert((flash[off+i]&p[i])==p[i]); flash[off+i]&=p[i];
        if(budget>0) budget--;
    }
    return true;
}
static bool er(void *c,size_t off,size_t n)
{
    (void)c; assert(off%4096==0 && n==4096 && off+n<=FLASH_SIZE);
    for(size_t i=0;i<n;i++) {
        if(budget==0) return false;
        flash[off+i]=255; if(budget>0) budget--;
    }
    return true;
}
static const meter_flash_t io={.size=FLASH_SIZE,.sector_size=4096,.read=rd,.write=wr,.erase=er};
static const uint8_t payload[]={1,2,3,4,5,6,7};
static void reset(void) { memset(flash,255,sizeof(flash)); budget=-1; }
static void check_peek(meter_queue_t *q,uint64_t expected)
{
    uint64_t seq; size_t len; uint8_t out[480];
    assert(meter_queue_peek(q,&seq,out,sizeof(out),&len)==MQ_OK);
    assert(seq==expected && len==sizeof(payload) && !memcmp(out,payload,len));
}
static void queue_lifecycle(void)
{
    reset(); meter_queue_t q; assert(meter_queue_open(&q,&io)==MQ_OK);
    uint64_t seq; size_t len; uint8_t out[480];
    assert(meter_queue_peek(&q,&seq,out,sizeof(out),&len)==MQ_EMPTY);
    for(unsigned i=1;i<=16;i++) assert(meter_queue_append(&q,i,payload,sizeof(payload))==MQ_OK);
    assert(meter_queue_append(&q,17,payload,sizeof(payload))==MQ_FULL);
    assert(meter_queue_ack(&q,2)==MQ_INVALID);
    for(unsigned i=1;i<=8;i++) { check_peek(&q,i); assert(meter_queue_ack(&q,i)==MQ_OK); }
    assert(meter_queue_append(&q,17,payload,sizeof(payload))==MQ_OK);
    assert(meter_queue_append(&q,17,payload,sizeof(payload))==MQ_INVALID);
    meter_queue_close(&q); assert(meter_queue_open(&q,&io)==MQ_OK);
    assert(q.pending==9); check_peek(&q,9);
    for(unsigned i=9;i<=17;i++) assert(meter_queue_ack(&q,i)==MQ_OK);
    assert(q.pending==0);
    for(unsigned i=18;i<250;i++) {
        assert(meter_queue_append(&q,i,payload,sizeof(payload))==MQ_OK);
        assert(meter_queue_ack(&q,i)==MQ_OK);
    }
    meter_queue_close(&q);
    reset(); assert(meter_queue_open(&q,&io)==MQ_OK);
    assert(meter_queue_append(&q,1,payload,sizeof(payload))==MQ_OK);
    meter_queue_close(&q); flash[32]^=1;
    assert(meter_queue_open(&q,&io)==MQ_CORRUPT); /* pending corruption never formats */
}
static void append_power_cuts(void)
{
    uint8_t full[480]; memset(full,0xa5,sizeof(full));
    /* Interrupt at EVERY programmed byte in header, payload and commit marker. */
    for(long cut=0;cut<=508;cut++) {
        reset(); meter_queue_t q; assert(meter_queue_open(&q,&io)==MQ_OK);
        assert(meter_queue_append(&q,1,payload,sizeof(payload))==MQ_OK);
        budget=cut;
        meter_queue_result_t r=meter_queue_append(&q,2,full,sizeof(full));
        assert(r==(cut==508?MQ_OK:MQ_IO));
        meter_queue_close(&q); budget=-1;
        assert(meter_queue_open(&q,&io)==MQ_OK); check_peek(&q,1);
        assert(q.pending==(cut==508?2u:1u));
        assert(meter_queue_append(&q,3,payload,sizeof(payload))==MQ_OK);
        assert(meter_queue_ack(&q,1)==MQ_OK);
        if(cut==508) assert(meter_queue_ack(&q,2)==MQ_OK);
        check_peek(&q,3); meter_queue_close(&q);
    }
}
static void ack_and_erase_power_cuts(void)
{
    for(long cut=0;cut<=4;cut++) {
        reset(); meter_queue_t q; assert(meter_queue_open(&q,&io)==MQ_OK);
        assert(meter_queue_append(&q,1,payload,sizeof(payload))==MQ_OK);
        budget=cut; meter_queue_result_t r=meter_queue_ack(&q,1);
        assert(r==(cut==4?MQ_OK:MQ_IO));
        meter_queue_close(&q); budget=-1;
        assert(meter_queue_open(&q,&io)==MQ_OK);
        assert(q.pending==(cut==4?0u:1u)); /* interrupted ACK replays safely */
        meter_queue_close(&q);
    }
    for(long cut=0;cut<=4096;cut++) {
        reset(); meter_queue_t q; assert(meter_queue_open(&q,&io)==MQ_OK);
        for(unsigned i=1;i<=16;i++) assert(meter_queue_append(&q,i,payload,sizeof(payload))==MQ_OK);
        for(unsigned i=1;i<=8;i++) assert(meter_queue_ack(&q,i)==MQ_OK);
        budget=cut; assert(meter_queue_append(&q,17,payload,sizeof(payload))==MQ_IO);
        meter_queue_close(&q); budget=-1;
        assert(meter_queue_open(&q,&io)==MQ_OK); assert(q.pending==8); check_peek(&q,9);
        assert(meter_queue_append(&q,18,payload,sizeof(payload))==MQ_OK);
        meter_queue_close(&q);
    }
}
int main(void)
{
    protocol_transactions(); queue_lifecycle(); append_power_cuts(); ack_and_erase_power_cuts();
    puts("core tests passed: transactions, recovery, 509 append / 5 ACK / 4097 erase cuts");
    return 0;
}
