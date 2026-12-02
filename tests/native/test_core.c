#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "calendar.h"
#include "fft.h"
#include "lab_button.h"
#include "pal_state.h"
#include "csi_processor.h"
#include "esp_timer.h"
#include "los_queue.h"
#include "los_mux.h"
#include "los_sem.h"

int main(void)
{
    /* Bounce both edges, retain a single stable press and release. */
    lab_button_t button={0};
    assert(lab_button_update(&button,true,10,40)==0);
    assert(lab_button_update(&button,false,20,40)==0);
    assert(lab_button_update(&button,true,30,40)==0);
    assert(lab_button_update(&button,true,70,40)==1);
    assert(lab_button_update(&button,false,80,40)==0);
    assert(lab_button_update(&button,true,90,40)==0);
    assert(lab_button_update(&button,false,100,40)==0);
    assert(lab_button_update(&button,false,140,40)==-1);
    assert(pal_state_next(PAL_OFFLINE,PAL_PRESS)==PAL_OFFLINE);
    pal_state_t state=pal_state_next(PAL_OFFLINE,PAL_CONNECTED);
    state=pal_state_next(state,PAL_PRESS); assert(state==PAL_RECORDING);
    assert(pal_state_next(state,PAL_REPLY)==PAL_RECORDING);
    state=pal_state_next(state,PAL_RELEASE); assert(state==PAL_WAITING);
    state=pal_state_next(state,PAL_REPLY); assert(state==PAL_PLAYING);
    assert(pal_state_next(state,PAL_PRESS)==PAL_RECORDING);
    assert(pal_state_next(state,PAL_DISCONNECTED)==PAL_OFFLINE);

    struct tm date;
    uint8_t rtc[]={0x59,0x58,0x71,0x05,0x29,0x02,0x24}; /* 2024 leap day, 11 PM */
    assert(calendar_decode_rtc(rtc,&date) && date.tm_hour==23);
    assert(calendar_utc_epoch(&date)==1709251139);
    rtc[2]=0x52; assert(calendar_decode_rtc(rtc,&date) && date.tm_hour==0); /* 12 AM */
    rtc[6]=0x23; assert(!calendar_decode_rtc(rtc,&date));
    rtc[6]=0x24; rtc[0]=0x6a; assert(!calendar_decode_rtc(rtc,&date));
    rtc[0]=0; rtc[5]=0x82; assert(!calendar_decode_rtc(rtc,&date));

    float samples[128],magnitudes[64],bands[16];
    for(int i=0;i<128;++i) samples[i]=sinf(2*M_PI*8*i/128);
    fft_init(128); fft_compute(samples,magnitudes);
    int peak=0;
    for(int i=0;i<64;++i) if(magnitudes[i]>magnitudes[peak]) peak=i;
    assert(peak==8);
    fft_log_bins(magnitudes,64,8000,bands,16,20,20000);
    for(int i=0;i<16;++i) assert(isfinite(bands[i]) && bands[i]>=0);
    fft_log_bins(magnitudes,64,8000,bands,16,20000,30000);
    for(int i=0;i<16;++i) assert(isfinite(bands[i]));

    assert(csi_processor_init()==ESP_OK);
    int8_t iq[128]; for(int i=0;i<128;++i) iq[i]=10;
    csi_frame_t frame;
    for(int i=0;i<64;++i) { fake_time=(i+1)*100000; csi_processor_feed(iq,sizeof(iq),-40,fake_time); }
    csi_processor_get_frame(&frame);
    assert(!frame.calibrating && !frame.stale && !frame.present && frame.motion_energy<0.001);
    for(int i=0;i<64;++i) { memset(iq,i%2 ? 60:10,sizeof(iq)); fake_time+=100000; csi_processor_feed(iq,sizeof(iq),-40,fake_time); }
    csi_processor_get_frame(&frame); assert(frame.present);
    int count=frame.sample_count; csi_processor_feed(iq,sizeof(iq),-40,fake_time-1);
    csi_processor_get_frame(&frame); assert(frame.sample_count==count);
    fake_time+=2100000; csi_processor_get_frame(&frame); assert(frame.stale && !frame.present && frame.breath_bpm==0);
    csi_processor_recalibrate(); csi_processor_get_frame(&frame); assert(frame.calibrating && frame.stale);

    UINT32 queue, size=32; unsigned char out[32];
    assert(LOS_QueueCreate("short",2,&queue,0,32)==LOS_OK);
    unsigned char *one=malloc(1); *one=0x42;
    assert(LOS_QueueWriteCopy(queue,one,1,0)==LOS_OK); free(one); /* ASan catches old fixed-size over-read. */
    assert(LOS_QueueReadCopy(queue,out,&size,0)==LOS_OK && size==1 && out[0]==0x42);
    assert(LOS_QueueDelete(queue)==LOS_OK);
    UINT32 newer; assert(LOS_QueueCreate("new",2,&newer,0,32)==LOS_OK && newer!=queue);
    assert(LOS_QueueDelete(queue)!=LOS_OK && LOS_QueueDelete(newer)==LOS_OK);
    UINT32 sem; assert(LOS_BinarySemCreate(2,&sem)!=LOS_OK);
    assert(LOS_BinarySemCreate(1,&sem)==LOS_OK);
    assert(LOS_SemPend(sem,0)==LOS_OK && LOS_SemPend(sem,0)!=LOS_OK);
    assert(LOS_SemPost(sem)==LOS_OK && LOS_SemPost(sem)!=LOS_OK && LOS_SemDelete(sem)==LOS_OK);
    UINT32 mutex; assert(LOS_MuxCreate(&mutex)==LOS_OK);
    assert(LOS_MuxPend(mutex,0)==LOS_OK && LOS_MuxDelete(mutex)!=LOS_OK);
    assert(LOS_MuxPost(mutex)==LOS_OK && LOS_MuxDelete(mutex)==LOS_OK);
    puts("native hardware-independent invariants passed");
}
