#include "batch_core.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
int main(void)
{
 cb_sample_t rows[20];
 for(unsigned i=0;i<20;++i)rows[i]=(cb_sample_t){.seq=i+1,.captured_us=10000000+(int64_t)i*3000000,
  .energy_us=9000000+(int64_t)i*3000000,.voltage_us=9980000+(int64_t)i*3000000,
  .energy_raw=2442,.voltage_raw=2170,.cycle_us=2200000,.period_ms=3000,.gap_ms=50,.mask=3};
 rows[1].mask=1;rows[2].mask=2;
 char payload[1025];
 size_t n=cb_make_payload(payload,sizeof(payload),rows,20,"ml-84c7bb54b108","abcdef01",1795390000000000LL,2620000);
 assert(n>=3 && n<20 && strlen(payload)<=1024);
 assert(strstr(payload,"meterlink.meter_batch.v1") && strstr(payload,"cycle_complete"));
 assert(strstr(payload,"null") && payload[strlen(payload)-1]=='}');
 puts(payload);
 cb_sample_t invalid=rows[0];invalid.energy_us=invalid.captured_us-invalid.cycle_us-1;
 assert(cb_make_payload(payload,sizeof(payload),&invalid,1,"ml-84c7bb54b108","abcdef01",1795390000000000LL,1)==0);
 cb_sample_t memory[2],out[2];cb_fifo_t q;cb_fifo_init(&q,memory,2);
 assert(cb_fifo_push(&q,&rows[0]) && cb_fifo_push(&q,&rows[1]));
 assert(!cb_fifo_push(&q,&rows[2]) && q.dropped==1);
 assert(cb_fifo_peek(&q,out,2)==2 && out[0].energy_raw==2442 && out[1].mask==1);
 assert(!cb_fifo_commit(&q,2,2,2));assert(cb_fifo_commit(&q,1,2,2));
 assert(cb_fifo_push(&q,&rows[2]) && cb_fifo_peek(&q,out,2)==1 && out[0].mask==2);
 return 0;
}
