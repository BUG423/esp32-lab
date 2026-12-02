#include "spool_wire.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
int main(void){
 const char *ack="v1,0123456789abcdef,64,65,aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
 char line[500];snprintf(line,sizeof(line),"+MQTTURC: \"publish\",5,42,\"meterlink/standalone/ml-84c7bb54b108/ack\",%u,%u,%s",(unsigned)strlen(ack),(unsigned)strlen(ack),ack);
 assert(sw_ack_line(line,5,"meterlink/standalone/ml-84c7bb54b108/ack",ack));
 assert(!sw_ack_line(line,4,"meterlink/standalone/ml-84c7bb54b108/ack",ack));
 assert(!sw_ack_line(line,5,"meterlink/standalone/ml-b81f3fc62e74/ack",ack));
 char wrong[180];snprintf(wrong,sizeof(wrong),"%sx",ack);assert(!sw_ack_line(line,5,"meterlink/standalone/ml-84c7bb54b108/ack",wrong));
 assert(sw_suback("+MQTTSUB: 5,42\r\nOK\r\n+MQTTURC: \"suback\",5,42,1\r\n",5));
 assert(!sw_suback("+MQTTSUB: 5,42\r\n+MQTTURC: \"suback\",5,43,1\r\n",5));
 sp_item_t a[20]={0};for(unsigned i=0;i<20;++i){a[i].key=64+i;a[i].boot=1;a[i].record=(sp_record_t){.seq=1+i,.mono_us=10000000+3000000*i,.utc_offset_us=1800000000000000LL,.mask=3,.period_ms=3000,.gap_ms=50,.cycle_us=2000000,.energy_raw=2442,.voltage_raw=2170,.energy_age_us=1000000,.clock_error_us=3000000};}
 char out[1025];size_t n=sw_payload(out,sizeof(out),a,20,"ml-84c7bb54b108",0x0123456789abcdef);assert(n>=2&&n<20&&strlen(out)<=1024);puts(out);
 for(unsigned i=0;i<20;++i)a[i].record.utc_offset_us=0;
 n=sw_payload(out,sizeof(out),a,20,"ml-84c7bb54b108",0x0123456789abcdef);assert(n>=2);puts(out);return 0;
}
