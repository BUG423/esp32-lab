#include "meter_app.h"
#include "cJSON.h"
#include <math.h>
#include <string.h>

extern const char ml_profile_start[] asm("_binary_meter_profile_json_start");

static const cJSON *field(const cJSON *o, const char *key)
{ return cJSON_GetObjectItemCaseSensitive(o,key); }
static const char *str(const cJSON *o, const char *key)
{ const cJSON *v=field(o,key); return cJSON_IsString(v)?v->valuestring:NULL; }
static bool copy_str(char *out,size_t cap,const char *s)
{
    if(!s || !s[0] || strlen(s)>=cap) return false;
    strcpy(out,s); return true;
}
static bool integer(const cJSON *o,const char *k,int lo,int hi,int *v)
{
    const cJSON *n=field(o,k);
    if(!cJSON_IsNumber(n) || !isfinite(n->valuedouble) || n->valuedouble<lo ||
       n->valuedouble>hi || floor(n->valuedouble)!=n->valuedouble) return false;
    *v=(int)n->valuedouble; return true;
}
static int nibble(char c)
{
    if(c>='0' && c<='9') return c-'0';
    if(c>='a' && c<='f') return c-'a'+10;
    if(c>='A' && c<='F') return c-'A'+10;
    return -1;
}
/* Human-readable addresses and DIs are most-significant first. */
static bool hex_le(const char *text,uint8_t *out,size_t n)
{
    if(!text || strlen(text)!=2*n) return false;
    for(size_t i=0;i<n;i++) {
        int a=nibble(text[2*i]),b=nibble(text[2*i+1]);
        if(a<0 || b<0) return false;
        out[n-i-1]=(uint8_t)(a*16+b);
    }
    return true;
}
esp_err_t ml_profile_load(ml_profile_t *p)
{
    if(!p) return ESP_ERR_INVALID_ARG;
    memset(p,0,sizeof(*p));
    cJSON *root=cJSON_Parse(ml_profile_start);
    if(!root) return ESP_ERR_INVALID_ARG;
    esp_err_t err=ESP_ERR_INVALID_ARG;
    const char *iface=str(root,"interface"),*proto=str(root,"protocol");
    const cJSON *enabled=field(root,"enabled"),*uart=field(root,"uart"),*points=field(root,"points");
    meter_read_spec_t base={0};
    if(!cJSON_IsBool(enabled) || !iface || !proto ||
       !copy_str(p->id,sizeof(p->id),str(root,"meter_id")) ||
       !copy_str(p->revision,sizeof(p->revision),str(root,"revision"))) goto done;
    p->enabled=cJSON_IsTrue(enabled);
    if(strcmp(iface,"ir") && strcmp(iface,"rs485")) goto done;
    p->infrared=!strcmp(iface,"ir");
    if(!strcmp(proto,"dlt645_1997")) base.protocol=METER_PROTO_645_1997;
    else if(!strcmp(proto,"dlt645_2007")) base.protocol=METER_PROTO_645_2007;
    else if(!strcmp(proto,"modbus_rtu")) base.protocol=METER_PROTO_MODBUS;
    else goto done;
    if(base.protocol==METER_PROTO_MODBUS) {
        int slave;
        if(p->infrared || !integer(root,"slave",1,247,&slave)) goto done;
        base.slave=(uint8_t)slave;
    } else {
        const char *address=str(root,"address");
        if(!hex_le(address,base.address,6)) goto done;
        for(size_t i=0;i<12;i++) if(address[i]<'0' || address[i]>'9') goto done;
    }
    const char *parity=str(uart,"parity");
    if(!parity || strlen(parity)!=1 || !strchr("NEO",parity[0]) ||
       !integer(uart,"baud",300,115200,&p->baud) ||
       !integer(uart,"stop_bits",1,2,&p->stop_bits) ||
       !integer(root,"timeout_ms",100,10000,&p->timeout_ms) ||
       !integer(root,"retries",0,3,&p->retries)) goto done;
    p->parity=parity[0];
    int wake;
    if(!integer(root,"wake_bytes",0,4,&wake)) goto done;
    p->wake_bytes=(unsigned)wake;
    if(!cJSON_IsArray(points) || cJSON_GetArraySize(points)<1 ||
       cJSON_GetArraySize(points)>ML_MAX_POINTS) goto done;
    const cJSON *item;
    cJSON_ArrayForEach(item,points) {
        ml_point_t *pt=&p->points[p->count]; pt->spec=base;
        if(!copy_str(pt->name,sizeof(pt->name),str(item,"name")) ||
           !copy_str(pt->unit,sizeof(pt->unit),str(item,"unit")) ||
           !integer(item,"scale",-9,9,&pt->scale)) goto done;
        for(size_t i=0;i<p->count;i++) if(!strcmp(p->points[i].name,pt->name)) goto done;
        if(base.protocol==METER_PROTO_MODBUS) {
            int function,reg,quantity;
            if(!integer(item,"function",3,4,&function) ||
               !integer(item,"register",0,65535,&reg) ||
               !integer(item,"quantity",1,125,&quantity) || reg+quantity>65536) goto done;
            pt->spec.function=(uint8_t)function; pt->spec.reg=(uint16_t)reg;
            pt->spec.quantity=(uint16_t)quantity;
        } else if(!hex_le(str(item,"di"),pt->spec.di,
                          base.protocol==METER_PROTO_645_1997?2:4)) goto done;
        const char *enc=str(item,"encoding"); int offset,bytes;
        if(!enc || !integer(item,"value_offset",0,249,&offset) ||
           !integer(item,"value_bytes",0,8,&bytes)) goto done;
        if(!strcmp(enc,"raw")) pt->spec.encoding=METER_VALUE_RAW;
        else if(!strcmp(enc,"bcd_le")) pt->spec.encoding=METER_VALUE_BCD_LE;
        else if(!strcmp(enc,"uint_be")) pt->spec.encoding=METER_VALUE_UINT_BE;
        else if(!strcmp(enc,"uint_le")) pt->spec.encoding=METER_VALUE_UINT_LE;
        else goto done;
        if((pt->spec.encoding!=METER_VALUE_RAW && !bytes) || offset+bytes>250) goto done;
        pt->spec.value_offset=(uint8_t)offset; pt->spec.value_bytes=(uint8_t)bytes;
        p->count++;
    }
    err=ESP_OK;
done:
    cJSON_Delete(root); return err;
}
