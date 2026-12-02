#include "batch_core.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    cb_sample_t memory[3],out[40];cb_fifo_t q;
    cb_fifo_init(&q,memory,3);
    for(unsigned i=1;i<=4;++i) {
        cb_sample_t s={.seq=i,.captured_us=(int64_t)i*51000,.r0=215,.r1=384};
        assert(cb_fifo_push(&q,&s)==(i<=3));
    }
    assert(q.dropped==1 && q.count==3);
    assert(!cb_fifo_commit(&q,2,3,2) && q.count==3);
    assert(!cb_fifo_commit(&q,1,3,2) && q.count==3);
    assert(!cb_fifo_commit(&q,1,1,0) && q.count==3);
    assert(cb_fifo_peek(&q,out,2)==2 && out[0].seq==1 && out[1].seq==2);
    assert(cb_fifo_commit(&q,1,2,2));
    for(unsigned i=4;i<=5;++i) { cb_sample_t s={.seq=i};assert(cb_fifo_push(&q,&s)); }
    assert(cb_fifo_peek(&q,out,40)==3 && out[0].seq==3 && out[1].seq==4 && out[2].seq==5);
    assert(cb_fifo_commit(&q,3,5,3) && q.count==0 && q.committed==5);
    assert(cb_registered("+CEREG: 3,1,\"abcd\",\"1234\",7"));
    assert(cb_registered("+CEREG: 0,5"));
    assert(!cb_registered("+CEREG: 3,0"));assert(!cb_registered("OK"));
    unsigned mid=0;
    assert(cb_puback("+MQTTPUB: 5,123,88\r\n+MQTTURC: \"puback\",5,123,0\r\n",5,&mid) && mid==123);
    assert(cb_puback("+MQTTPUB: 5,123,88\r\n+MQTTURC: \"puback\",5,123,1\r\n",5,&mid));
    assert(!cb_puback("+MQTTPUB: 5,123,88\r\n+MQTTURC: \"puback\",5,124,0\r\n",5,&mid));
    assert(!cb_puback("+MQTTPUB: 5,123,88\r\n+MQTTURC: \"puback\",4,123,0\r\n",5,&mid));
    assert(!cb_puback("+MQTTURC: \"puback\",5,123,0\r\n",5,&mid));
    int64_t seconds;int zone;
    assert(cb_parse_clock("26/11/16,07:54:57+00",&seconds,&zone) && seconds==1794815697 && zone==0);
    assert(cb_parse_clock("26/11/16,15:54:57+32",&seconds,&zone) && seconds==1794815697 && zone==32);
    assert(!cb_parse_clock("26/02/29,12:00:00+00",&seconds,&zone));
    assert(cb_parse_clock("24/02/29,12:00:00+00",&seconds,&zone));
    assert(!cb_parse_clock("26/11/16,07:54:57+99",&seconds,&zone));
    assert(!cb_parse_clock("00/01/01,00:00:00+00",&seconds,&zone));
    cb_sample_t samples[40];
    for(unsigned i=0;i<40;++i)samples[i]=(cb_sample_t){.seq=i+1,.captured_us=1000000+(int64_t)i*51000,.r0=215,.r1=384};
    char payload[1025];
    size_t n=cb_make_payload(payload,sizeof(payload),samples,40,"ml-b81f3fc62e74","12345678",1794815697000000LL,1050000);
    assert(n>1 && n<40 && strlen(payload)<=1024);
    assert(payload[strlen(payload)-2]==']' && payload[strlen(payload)-1]=='}');
    assert(!cb_make_payload(payload,sizeof(payload),samples,40,"d","b",0,0));
    n=cb_make_payload(payload,sizeof(payload),samples,40,"ml-b81f3fc62e74","12345678",1794815697000000LL,1050000);
    assert(n);puts(payload);
    return 0;
}
