#include "meter_core.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Real frames captured from this project's QY-IRA001/meter on 2026-11-23. */
static const uint8_t ADDRESS_RX[]={0x68,0x02,0x00,0x00,0x03,0x13,0x00,0x68,0x93,0x06,0x35,0x33,0x33,0x36,0x46,0x33,0xcb,0x16};
static const uint8_t ENERGY_RX[]={0x68,0x02,0x00,0x00,0x03,0x13,0x00,0x68,0x91,0x08,0x33,0x33,0x34,0x33,0x75,0x57,0x33,0x33,0x80,0x16};
static const uint8_t VOLTAGE_RX[]={0x68,0x02,0x00,0x00,0x03,0x13,0x00,0x68,0x91,0x06,0x33,0x34,0x34,0x35,0xa3,0x54,0x46,0x16};
static const uint8_t ADDRESS_TX[]={0xfe,0xfe,0xfe,0xfe,0x68,0xaa,0xaa,0xaa,0xaa,0xaa,0xaa,0x68,0x13,0x00,0xdf,0x16};
static const uint8_t ENERGY_TX[]={0xfe,0xfe,0xfe,0xfe,0x68,0x02,0x00,0x00,0x03,0x13,0x00,0x68,0x11,0x04,0x33,0x33,0x34,0x33,0xca,0x16};
static const uint8_t VOLTAGE_TX[]={0xfe,0xfe,0xfe,0xfe,0x68,0x02,0x00,0x00,0x03,0x13,0x00,0x68,0x11,0x04,0x33,0x34,0x34,0x35,0xcd,0x16};
static uint8_t address[6];

static void fix645(uint8_t *frame,size_t length)
{
    unsigned sum=0;for(size_t i=0;i<length-2;++i)sum+=frame[i];frame[length-2]=(uint8_t)sum;
}
static void fix_crc(uint8_t *frame,size_t length)
{
    uint16_t crc=qyira_crc16(frame,length-2);frame[length-2]=(uint8_t)crc;frame[length-1]=(uint8_t)(crc>>8);
}
static void requests_and_addresses(void)
{
    char text[13];uint8_t tx[64],bad[6]={0x1a};
    assert(meter645_address_parse("001303000002",address));
    assert(!memcmp(address,ADDRESS_RX+1,6));
    assert(meter645_address_format(address,text) && !strcmp(text,"001303000002"));
    assert(!meter645_address_parse("00130300000",bad));
    assert(!meter645_address_parse("00130300000G",bad));
    assert(!meter645_address_parse("0013030000020",bad));
    assert(!meter645_address_format(bad,text));
    assert(meter645_make_request(tx,sizeof(tx),METER645_ADDRESS,NULL)==sizeof(ADDRESS_TX));
    assert(!memcmp(tx,ADDRESS_TX,sizeof(ADDRESS_TX)));
    assert(meter645_make_request(tx,sizeof(tx),METER645_ENERGY,address)==sizeof(ENERGY_TX));
    assert(!memcmp(tx,ENERGY_TX,sizeof(ENERGY_TX)));
    assert(meter645_make_request(tx,sizeof(tx),METER645_VOLTAGE,address)==sizeof(VOLTAGE_TX));
    assert(!memcmp(tx,VOLTAGE_TX,sizeof(VOLTAGE_TX)));
    memset(tx,0xa5,sizeof(tx));assert(!meter645_make_request(tx,1,METER645_ENERGY,address));assert(tx[0]==0xa5);
    assert(!meter645_make_request(tx,sizeof(tx),(meter645_kind_t)99,address));
}

static void real_samples_and_fragments(void)
{
    const uint8_t *frames[]={ADDRESS_RX,ENERGY_RX,VOLTAGE_RX};
    const size_t lengths[]={sizeof(ADDRESS_RX),sizeof(ENERGY_RX),sizeof(VOLTAGE_RX)};
    const uint64_t values[]={0,2442,2170};
    const uint32_t identifiers[]={0,0x00010000u,0x02010100u};
    for(unsigned kind=0;kind<3;++kind) {
        meter645_reply_t reply;
        for(size_t count=0;count<lengths[kind];++count)
            assert(meter645_parse_response(frames[kind],count,(meter645_kind_t)kind,address,&reply)==METER_PARSE_NONE);
        assert(meter645_parse_response(frames[kind],lengths[kind],(meter645_kind_t)kind,address,&reply)==METER_PARSE_OK);
        assert(reply.offset==0 && reply.length==lengths[kind] && reply.value_raw==values[kind]);
        assert(reply.data_identifier==identifiers[kind] && !memcmp(reply.address,address,6));
        /* Any one-bit mutation of a real complete frame must be rejected. */
        for(size_t byte=0;byte<lengths[kind];++byte)for(unsigned bit=0;bit<8;++bit) {
            uint8_t altered[32];memcpy(altered,frames[kind],lengths[kind]);altered[byte]^=(uint8_t)(1u<<bit);
            assert(meter645_parse_response(altered,lengths[kind],(meter645_kind_t)kind,address,&reply)==METER_PARSE_NONE);
        }
    }
}

static void noise_echo_and_bad_semantics(void)
{
    uint8_t raw[128]={0},bad[32];meter645_reply_t reply;
    raw[0]=0x68;raw[7]=0x68;raw[8]=0x91;raw[9]=0xff; /* Incomplete false header. */
    memcpy(raw+17,ENERGY_TX,sizeof(ENERGY_TX));
    assert(meter645_parse_response(raw,17+sizeof(ENERGY_TX),METER645_ENERGY,address,&reply)==METER_PARSE_ECHO);
    assert(reply.request_echo && reply.offset==21 && reply.length==16);
    memcpy(raw+37,ENERGY_RX,sizeof(ENERGY_RX));
    assert(meter645_parse_response(raw,57,METER645_ENERGY,address,&reply)==METER_PARSE_OK);
    assert(reply.offset==37 && reply.length==20 && reply.request_echo && reply.value_raw==2442);
    assert(meter645_parse_response(VOLTAGE_RX,sizeof(VOLTAGE_RX),METER645_ENERGY,address,&reply)==METER_PARSE_NONE);
    const size_t positions[]={1,8,8,8,10,14};
    const uint8_t replacements[]={3,0x11,0xb1,0x90,0x34,0x4d};
    for(unsigned i=0;i<sizeof(positions)/sizeof(positions[0]);++i) {
        memcpy(bad,ENERGY_RX,sizeof(ENERGY_RX));bad[positions[i]]=replacements[i];fix645(bad,sizeof(ENERGY_RX));
        assert(meter645_parse_response(bad,sizeof(ENERGY_RX),METER645_ENERGY,address,&reply)==METER_PARSE_NONE);
    }
    memcpy(bad,ADDRESS_RX,sizeof(ADDRESS_RX));bad[10]=0x36;fix645(bad,sizeof(ADDRESS_RX));
    assert(meter645_parse_response(bad,sizeof(ADDRESS_RX),METER645_ADDRESS,address,&reply)==METER_PARSE_NONE);
    memcpy(bad,ENERGY_RX,sizeof(ENERGY_RX));memset(bad+14,0x33,4);fix645(bad,sizeof(ENERGY_RX));
    assert(meter645_parse_response(bad,sizeof(ENERGY_RX),METER645_ENERGY,address,&reply)==METER_PARSE_OK && reply.value_raw==0);
    memset(bad+14,0xcc,4);fix645(bad,sizeof(ENERGY_RX));
    assert(meter645_parse_response(bad,sizeof(ENERGY_RX),METER645_ENERGY,address,&reply)==METER_PARSE_OK && reply.value_raw==99999999u);
    memcpy(bad,ENERGY_RX,10);bad[8]=0xd1;bad[9]=1;bad[10]=0x37;bad[12]=0x16;fix645(bad,13);
    assert(meter645_parse_response(bad,13,METER645_ENERGY,address,&reply)==METER_PARSE_EXCEPTION && reply.error_code==4);
    bad[8]=0xd2;fix645(bad,13);
    assert(meter645_parse_response(bad,13,METER645_ENERGY,address,&reply)==METER_PARSE_NONE);
}

static void head_configuration(void)
{
    const uint8_t standard[]={1,3,0,0,0,2};assert(qyira_crc16(standard,sizeof(standard))==0x0bc4);
    const uint8_t expected_read[]={0xff,3,0x9c,0x40,0,0x1b,0x3f,0x9b};
    const uint8_t expected_version[]={0xff,3,0xa0,0x25,0,1,0xa2,0x1f};
    const uint8_t expected_reboot[]={0xff,6,0xa0,0x27,0,1,0xcf,0xdf};
    uint8_t request[64],response[64],raw[256],ack[8];uint16_t baseline[27];qyira_reply_t reply;
    for(unsigned i=0;i<27;++i)baseline[i]=(uint16_t)(0x100u+i);
    baseline[8]=3;baseline[10]=2;
    assert(qyira_make_read(request,sizeof(request),40000,27)==8 && !memcmp(request,expected_read,8));
    assert(!qyira_make_read(request,7,40000,27));assert(!qyira_make_read(request,sizeof(request),65535,2));
    assert(!qyira_make_read(request,sizeof(request),40000,28));
    response[0]=0xff;response[1]=3;response[2]=54;
    for(unsigned i=0;i<27;++i) { response[3+2*i]=(uint8_t)(baseline[i]>>8);response[4+2*i]=(uint8_t)baseline[i]; }
    fix_crc(response,59);
    for(size_t i=0;i<59;++i)assert(qyira_parse_response(response,i,request,8,&reply)==METER_PARSE_NONE);
    assert(qyira_parse_response(response,59,request,8,&reply)==METER_PARSE_OK);
    assert(reply.register_count==27 && reply.offset==0 && reply.length==59 && !memcmp(reply.registers,baseline,sizeof(baseline)));
    assert(qyira_parse_response(request,8,request,8,&reply)==METER_PARSE_ECHO && reply.request_echo);
    memset(raw,0x77,7);memcpy(raw+7,request,8);memcpy(raw+15,response,59);
    assert(qyira_parse_response(raw,74,request,8,&reply)==METER_PARSE_OK && reply.offset==15 && reply.length==59 && reply.request_echo);
    response[58]^=1;assert(qyira_parse_response(response,59,request,8,&reply)==METER_PARSE_NONE);response[58]^=1;
    request[7]^=1;assert(qyira_parse_response(response,59,request,8,&reply)==METER_PARSE_NONE);request[7]^=1;
    response[0]=0xfe;fix_crc(response,59);assert(qyira_parse_response(response,59,request,8,&reply)==METER_PARSE_NONE);
    response[0]=0xff;response[2]=52;fix_crc(response,57);assert(qyira_parse_response(response,57,request,8,&reply)==METER_PARSE_NONE);
    assert(qyira_make_read(request,sizeof(request),40997,1)==8 && !memcmp(request,expected_version,8));
    const uint8_t version[]={0xff,3,2,0,11,0,0};memcpy(response,version,7);fix_crc(response,7);
    assert(qyira_parse_response(response,7,request,8,&reply)==METER_PARSE_OK && reply.register_count==1 && reply.registers[0]==11);
    response[0]=0xff;response[1]=0x83;response[2]=2;fix_crc(response,5);
    assert(qyira_parse_response(response,5,request,8,&reply)==METER_PARSE_EXCEPTION && reply.error_code==2);
    assert(qyira_make_mode_write(request,sizeof(request),baseline,0)==23);
    assert(request[0]==0xff && request[1]==0x10 && request[2]==0x9c && request[3]==0x49 && request[4]==0 && request[5]==7 && request[6]==14);
    for(unsigned i=0;i<7;++i) {
        uint16_t got=(uint16_t)((uint16_t)request[7+2*i]<<8)|request[8+2*i];
        assert(got==(i==1?0:baseline[9+i]));
    }
    assert(baseline[10]==2);assert(!qyira_make_mode_write(raw,sizeof(raw),baseline,3));
    memcpy(ack,request,6);fix_crc(ack,8);
    assert(qyira_parse_response(request,23,request,23,&reply)==METER_PARSE_ECHO);
    /* An ACK-shaped sequence in echoed configuration values is still an echo. */
    baseline[11]=0xff10;baseline[12]=0x9c49;baseline[13]=7;
    baseline[14]=(uint16_t)((uint16_t)ack[6]<<8)|ack[7];
    assert(qyira_make_mode_write(request,sizeof(request),baseline,0)==23);
    assert(!memcmp(request+11,ack,8));
    assert(qyira_parse_response(request,23,request,23,&reply)==METER_PARSE_ECHO);
    memcpy(raw,request,23);memcpy(raw+23,ack,8);
    assert(qyira_parse_response(raw,31,request,23,&reply)==METER_PARSE_OK && reply.offset==23 && reply.length==8 && reply.request_echo);
    ack[3]^=1;fix_crc(ack,8);assert(qyira_parse_response(ack,8,request,23,&reply)==METER_PARSE_NONE);
    assert(qyira_make_reboot(request,sizeof(request))==8 && !memcmp(request,expected_reboot,8));
    assert(qyira_parse_response(request,8,request,8,&reply)==METER_PARSE_ECHO && reply.ambiguous_ack);
    memcpy(raw,request,8);raw[8]=0xff;raw[9]=0x86;raw[10]=3;fix_crc(raw+8,5);
    assert(qyira_parse_response(raw,13,request,8,&reply)==METER_PARSE_EXCEPTION && reply.error_code==3 && reply.offset==8);
    const uint8_t unlocked[]="noise\r\nQCMD_FACTORY_OK\r\n";
    assert(qyira_unlock_ok(unlocked,sizeof(unlocked)-1));
    assert(!qyira_unlock_ok((const uint8_t *)"QCMD_FACTORY_O",14));
}

static void noisy_streams(void)
{
    uint32_t rng=0x345645u;uint8_t bytes[600];meter645_reply_t reply;
    for(unsigned trial=0;trial<500;++trial) {
        size_t prefix=trial%500u;
        for(size_t i=0;i<prefix;++i) { rng=rng*1664525u+1013904223u;bytes[i]=(uint8_t)(rng>>24); }
        memcpy(bytes+prefix,ENERGY_RX,sizeof(ENERGY_RX));
        assert(meter645_parse_response(bytes,prefix+sizeof(ENERGY_RX),METER645_ENERGY,address,&reply)==METER_PARSE_OK);
        assert(reply.offset==prefix && reply.length==sizeof(ENERGY_RX) && reply.value_raw==2442);
    }
}

int main(void)
{
    requests_and_addresses();real_samples_and_fragments();noise_echo_and_bad_semantics();head_configuration();noisy_streams();
    puts("PASS real DL645 address/energy2442/voltage2170, requests, fragments, noise, echoes, semantic guards, exceptions, QY CRC/config preservation/06 ambiguity");
    return 0;
}
