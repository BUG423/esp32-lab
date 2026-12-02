#include "meter_core.h"
#include <string.h>

static bool bcd_valid(const uint8_t *data,size_t length)
{
    for(size_t i=0;i<length;++i)
        if((data[i]&15u)>9u || (data[i]>>4)>9u)return false;
    return true;
}

static uint64_t bcd_value(const uint8_t *data,size_t length)
{
    uint64_t value=0,multiplier=1;
    for(size_t i=0;i<length;++i) {
        value+=((uint64_t)(data[i]>>4)*10u+(data[i]&15u))*multiplier;
        multiplier*=100u;
    }
    return value;
}

bool meter645_address_parse(const char *text,uint8_t wire[6])
{
    if(!text || !wire || strlen(text)!=12)return false;
    for(size_t i=0;i<12;++i)if(text[i]<'0' || text[i]>'9')return false;
    for(size_t i=0;i<6;++i) {
        size_t pos=10u-2u*i;
        wire[i]=(uint8_t)(((unsigned)(text[pos]-'0')<<4)|(unsigned)(text[pos+1]-'0'));
    }
    return true;
}

bool meter645_address_format(const uint8_t wire[6],char text[13])
{
    if(!wire || !text || !bcd_valid(wire,6))return false;
    for(size_t i=0;i<6;++i) {
        uint8_t byte=wire[5u-i];
        text[2u*i]=(char)('0'+(byte>>4));text[2u*i+1u]=(char)('0'+(byte&15u));
    }
    text[12]=0;return true;
}

static bool broadcast_address(const uint8_t address[6])
{
    for(size_t i=0;i<6;++i)if(address[i]!=0xaau)return false;
    return true;
}

static bool meter_spec(meter645_kind_t kind,uint32_t *di,size_t *value_length)
{
    switch(kind) {
    case METER645_ADDRESS:*di=0;*value_length=6;return true;
    case METER645_ENERGY:*di=0x00010000u;*value_length=4;return true;
    case METER645_VOLTAGE:*di=0x02010100u;*value_length=2;return true;
    default:return false;
    }
}

static uint8_t checksum645(const uint8_t *data,size_t length)
{
    uint8_t sum=0;
    for(size_t i=0;i<length;++i)sum=(uint8_t)(sum+data[i]);
    return sum;
}

size_t meter645_make_request(uint8_t *out,size_t capacity,meter645_kind_t kind,
                            const uint8_t address[6])
{
    uint32_t di;size_t value_length;
    if(!out || !meter_spec(kind,&di,&value_length))return 0;
    (void)value_length;
    if(address && !bcd_valid(address,6) && !broadcast_address(address))return 0;
    size_t payload_length=kind==METER645_ADDRESS?0u:4u;
    size_t total=4u+12u+payload_length;
    if(capacity<total)return 0;
    memset(out,0xfe,4);uint8_t *body=out+4;
    body[0]=0x68;
    if(address)memcpy(body+1,address,6);else memset(body+1,0xaa,6);
    body[7]=0x68;body[8]=kind==METER645_ADDRESS?0x13:0x11;
    body[9]=(uint8_t)payload_length;
    for(size_t i=0;i<payload_length;++i)body[10u+i]=(uint8_t)((di>>(8u*i))+0x33u);
    body[10u+payload_length]=checksum645(body,10u+payload_length);
    body[11u+payload_length]=0x16;
    return total;
}

meter_parse_status_t meter645_parse_response(const uint8_t *raw,size_t length,
                            meter645_kind_t kind,const uint8_t expected_address[6],
                            meter645_reply_t *reply)
{
    uint32_t di;size_t value_length;
    if(reply)memset(reply,0,sizeof(*reply));
    if(!raw || !reply || !meter_spec(kind,&di,&value_length))return METER_PARSE_NONE;
    if(expected_address && !bcd_valid(expected_address,6))return METER_PARSE_NONE;
    uint8_t control=kind==METER645_ADDRESS?0x93u:0x91u;
    meter645_reply_t echo={0};bool echoed=false;
    for(size_t offset=0;offset<length;++offset) {
        if(length-offset<12u)break;
        const uint8_t *frame=raw+offset;
        if(frame[0]!=0x68u || frame[7]!=0x68u)continue;
        size_t data_length=frame[9],frame_length=12u+data_length;
        if(frame_length>length-offset || frame[frame_length-1u]!=0x16u ||
           checksum645(frame,frame_length-2u)!=frame[frame_length-2u])continue;

        /* Request direction is never a meter result, even when byte-for-byte
         * identical data is echoed by a transceiver or the optical head. */
        if(frame[8]==(uint8_t)(control&0x7fu) &&
           (!expected_address || !memcmp(frame+1,expected_address,6) || broadcast_address(frame+1))) {
            size_t wanted=kind==METER645_ADDRESS?0u:4u;bool matches=data_length==wanted;
            for(size_t j=0;matches && j<wanted;++j)
                matches=(uint8_t)(frame[10u+j]-0x33u)==(uint8_t)(di>>(8u*j));
            if(matches) {
                if(!echoed) {
                    echo.offset=offset;echo.length=frame_length;echo.control=frame[8];
                    memcpy(echo.address,frame+1,6);echo.data_identifier=di;
                }
                echoed=true;
                offset+=frame_length-1u;
            }
            continue;
        }
        if(!bcd_valid(frame+1,6) || (expected_address && memcmp(frame+1,expected_address,6)))continue;
        meter645_reply_t found={.offset=offset,.length=frame_length,.control=frame[8],
                               .data_identifier=di,.request_echo=echoed};
        memcpy(found.address,frame+1,6);
        if(frame[8]==(uint8_t)(control|0x40u) && data_length==1u) {
            found.error_code=(uint8_t)(frame[10]-0x33u);*reply=found;
            return METER_PARSE_EXCEPTION;
        }
        /* Exact control rejects continuation (D5), exception (D6), wrong
         * direction and other operations rather than treating a part as final. */
        if(frame[8]!=control)continue;
        if(kind==METER645_ADDRESS) {
            if(data_length!=6u)continue;
            bool matches=true;
            for(size_t j=0;j<6;++j)
                if((uint8_t)(frame[10u+j]-0x33u)!=frame[1u+j])matches=false;
            if(!matches)continue;
        } else {
            if(data_length!=4u+value_length)continue;
            uint8_t decoded[8];
            for(size_t j=0;j<data_length;++j)decoded[j]=(uint8_t)(frame[10u+j]-0x33u);
            uint32_t actual_di=0;
            for(size_t j=0;j<4;++j)actual_di|=(uint32_t)decoded[j]<<(8u*j);
            if(actual_di!=di || !bcd_valid(decoded+4,value_length))continue;
            found.value_raw=bcd_value(decoded+4,value_length);
        }
        *reply=found;return METER_PARSE_OK;
    }
    if(echoed) { echo.request_echo=true;*reply=echo;return METER_PARSE_ECHO; }
    return METER_PARSE_NONE;
}

uint16_t qyira_crc16(const uint8_t *data,size_t length)
{
    uint16_t crc=0xffffu;
    if(!data && length)return 0;
    for(size_t i=0;i<length;++i) {
        crc^=data[i];
        for(unsigned bit=0;bit<8;++bit)crc=(crc&1u)?(uint16_t)((crc>>1)^0xa001u):(uint16_t)(crc>>1);
    }
    return crc;
}

static bool contains_bytes(const uint8_t *raw,size_t length,const uint8_t *needle,size_t count,size_t *where)
{
    if(!raw || !needle || !count || count>length)return false;
    for(size_t i=0;i<=length-count;++i) {
        if(!memcmp(raw+i,needle,count)) { if(where)*where=i;return true; }
    }
    return false;
}

bool qyira_unlock_ok(const uint8_t *raw,size_t length)
{
    static const uint8_t expected[]=QYIRA_UNLOCK_RESPONSE;
    return contains_bytes(raw,length,expected,sizeof(expected)-1u,NULL);
}

static void big_endian16(uint8_t *out,uint16_t value)
{ out[0]=(uint8_t)(value>>8);out[1]=(uint8_t)value; }
static uint16_t read_big_endian16(const uint8_t *data)
{ return (uint16_t)((uint16_t)data[0]<<8)|data[1]; }
static size_t finish_crc(uint8_t *out,size_t body_length)
{
    uint16_t crc=qyira_crc16(out,body_length);
    out[body_length]=(uint8_t)crc;out[body_length+1u]=(uint8_t)(crc>>8);
    return body_length+2u;
}
static bool crc_ok(const uint8_t *frame,size_t length)
{
    return length>=2u && qyira_crc16(frame,length-2u)==
        (uint16_t)((uint16_t)frame[length-2u]|(uint16_t)frame[length-1u]<<8);
}

size_t qyira_make_read(uint8_t *out,size_t capacity,uint16_t address,uint16_t count)
{
    if(!out || capacity<8u || !count || count>QYIRA_CONFIG_COUNT ||
       (uint32_t)address+count>65536u)return 0;
    out[0]=0xff;out[1]=3;big_endian16(out+2,address);big_endian16(out+4,count);
    return finish_crc(out,6);
}

size_t qyira_make_mode_write(uint8_t *out,size_t capacity,const uint16_t baseline[QYIRA_CONFIG_COUNT],uint16_t mode)
{
    if(!out || !baseline || capacity<23u || mode>2u)return 0;
    out[0]=0xff;out[1]=0x10;big_endian16(out+2,QYIRA_MODE_WRITE_BASE);
    big_endian16(out+4,QYIRA_MODE_WRITE_COUNT);out[6]=14;
    for(size_t i=0;i<QYIRA_MODE_WRITE_COUNT;++i)
        big_endian16(out+7u+2u*i,(i+9u==QYIRA_MODE_INDEX)?mode:baseline[i+9u]);
    return finish_crc(out,21);
}

size_t qyira_make_reboot(uint8_t *out,size_t capacity)
{
    if(!out || capacity<8u)return 0;
    out[0]=0xff;out[1]=6;big_endian16(out+2,QYIRA_REBOOT_REGISTER);big_endian16(out+4,1);
    return finish_crc(out,6);
}

meter_parse_status_t qyira_parse_response(const uint8_t *raw,size_t length,
                            const uint8_t *request,size_t request_length,qyira_reply_t *reply)
{
    if(reply)memset(reply,0,sizeof(*reply));
    if(!raw || !request || !reply || request_length<8u || request[0]!=0xffu ||
       !crc_ok(request,request_length))return METER_PARSE_NONE;
    uint8_t function=request[1];uint16_t count=0;
    if(function==3u) {
        count=read_big_endian16(request+4);
        if(request_length!=8u || !count || count>QYIRA_CONFIG_COUNT ||
           (uint32_t)read_big_endian16(request+2)+count>65536u)return METER_PARSE_NONE;
    } else if(function==0x10u) {
        if(request_length!=23u || read_big_endian16(request+2)!=QYIRA_MODE_WRITE_BASE ||
           read_big_endian16(request+4)!=QYIRA_MODE_WRITE_COUNT || request[6]!=14u)return METER_PARSE_NONE;
    } else if(function==6u) {
        if(request_length!=8u || read_big_endian16(request+2)!=QYIRA_REBOOT_REGISTER ||
           read_big_endian16(request+4)!=1u)return METER_PARSE_NONE;
    } else return METER_PARSE_NONE;

    size_t echo_offset=0;bool echoed=contains_bytes(raw,length,request,request_length,&echo_offset);
    for(size_t offset=0;offset<length;++offset) {
        if(length-offset<5u)break;
        const uint8_t *frame=raw+offset;
        if(frame[0]!=0xffu)continue;
        if(request_length<=length-offset && !memcmp(frame,request,request_length)) {
            /* Skip the whole echo: register bytes inside an FF10 write can
             * themselves contain an otherwise CRC-valid ACK-shaped sequence. */
            offset+=request_length-1u;continue;
        }
        uint8_t code=frame[1];size_t frame_length;
        if(code==(uint8_t)(function|0x80u))frame_length=5;
        else if(code==function && function==3u && frame[2]==2u*count)frame_length=5u+frame[2];
        else if(code==function && (function==6u || function==0x10u))frame_length=8;
        else continue;
        if(frame_length>length-offset || !crc_ok(frame,frame_length))continue;
        qyira_reply_t found={.offset=offset,.length=frame_length,.function=code,.request_echo=echoed};
        if(code==(uint8_t)(function|0x80u)) {
            found.error_code=frame[2];*reply=found;return METER_PARSE_EXCEPTION;
        }
        if(function==3u) {
            found.register_count=count;
            for(size_t i=0;i<count;++i)found.registers[i]=read_big_endian16(frame+3u+2u*i);
            *reply=found;return METER_PARSE_OK;
        }
        if(memcmp(frame,request,6))continue;
        if(function==6u) {
            /* An exact mirror may precede a genuine exception. Keep scanning;
             * return the ambiguous echo only if no definitive response exists. */
            continue;
        }
        *reply=found;return METER_PARSE_OK;
    }
    if(echoed) {
        reply->offset=echo_offset;reply->length=request_length;reply->function=function;reply->request_echo=true;
        reply->ambiguous_ack=function==6u;return METER_PARSE_ECHO;
    }
    return METER_PARSE_NONE;
}
