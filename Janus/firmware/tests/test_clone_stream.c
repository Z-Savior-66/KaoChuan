#include "clone_stream.h"
#include "state.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint8_t ready=1,fail,blocked_ep,received[512],received_ep;
static uint16_t received_len;static unsigned sends;
static unsigned endpoint_sends[8];
static uint8_t endpoint_data[8][512];
static int can_send(void*c,uint8_t ep){(void)c;return ready && ep!=blocked_ep;}
static int send_packet(void*c,uint8_t ep,const uint8_t *data,uint16_t len)
{(void)c;if(fail)return 0;memcpy(received,data,len);received_len=len;received_ep=ep;
 memcpy(endpoint_data[ep],data,len);endpoint_sends[ep]++;sends++;return 1;}
static const hid_output_io_t io={0,can_send,send_packet};
static const uint8_t descriptor[]={
 0x05,1,0x09,2,0xA1,1,0x05,9,0x19,1,0x29,8,0x15,0,0x25,1,0x75,1,0x95,8,0x81,2,
 0x05,1,0x09,0x30,0x09,0x31,0x09,0x38,0x15,0x81,0x25,0x7F,0x75,8,0x95,3,0x81,6,
 0x06,0,0xFF,0x09,1,0x75,16,0x95,1,0x81,2,
 0x09,2,0x75,8,0x95,1,0x81,6,0xC0};
int main(void)
{
    clone_ctx_t clone={0};hid_mouse_map_t map;unsigned before,i;
    uint8_t raw[7]={0xA1,7,(uint8_t)-3,1,0xC5,0x5C,9};
    state_init();assert(hid_parse_mouse_map(descriptor,sizeof(descriptor),&map));
    clone.valid=clone.has_mouse=1;clone.ep_count=2;
    clone.ep[0].real_addr=0x83;clone.ep[0].our_ep=3;clone.ep[0].is_in=1;clone.ep[0].usage=CLONE_USAGE_MOUSE;
    clone.ep[1].real_addr=0x84;clone.ep[1].our_ep=4;clone.ep[1].is_in=1;clone.ep[1].usage=CLONE_USAGE_AUX;
    clone_stream_configure(1,42,&clone,&map);
    assert(!clone_stream_offer(2,42,0x83,0,raw,7));assert(!clone_stream_offer(1,41,0x83,0,raw,7));
    assert(clone_stream_offer(1,42,0x83,0,raw,7));ready=0;clone_stream_tick(&io);assert(!sends);
    ready=1;fail=1;clone_stream_tick(&io);assert(!sends);fail=0;clone_stream_tick(&io);
    assert(sends==1 && received_ep==3 && received_len==7 && !memcmp(received,raw,7));
    before=sends;for(i=0;i<100;i++)clone_stream_tick(&io);assert(sends==before);
    puts("PASS: opaque bytes and extra buttons preserved; busy/failure retry and no idle replay");
    state_inj_add_move(5,0);clone_stream_tick(&io);
    assert(received[1]==5 && received[2]==0 && received[3]==0 && received[6]==0);
    assert(received[4]==0xC5 && received[5]==0x5C && received[0]==0xA1);
    state_inj_click(BTN_R,5);clone_stream_tick(&io);assert(received[0]==0xA3);
    for(i=0;i<5;i++)state_tick_1ms();before=sends;clone_stream_tick(&io);
    assert(sends==before+1 && received[0]==0xA1);
    puts("PASS: injected packets clear every relative field and timed releases reach the host");
    raw[1]=120;raw[2]=raw[3]=raw[6]=0;state_inj_add_move(20,0);
    clone_stream_offer(1,42,0x83,0,raw,7);fail=1;clone_stream_tick(&io);assert(g_inj.queue_dx==20);
    fail=0;clone_stream_tick(&io);assert(received[1]==127 && g_inj.queue_dx==13);
    clone_stream_tick(&io);assert(received[1]==13 && g_inj.queue_dx==0);
    puts("PASS: report-width overflow retains injection remainder and failed send conserves totals");
    before=sends;clone_stream_offer(1,42,0x84,0,raw,7);clone_stream_tick(&io);
    assert(sends==before+1 && received_ep==4 && !memcmp(received,raw,7));
    blocked_ep=4;clone_stream_offer(1,42,0x84,0,raw,7);before=sends;
    for(i=0;i<100;i++){
        assert(clone_stream_can_receive_endpoint(1,0x83));
        clone_stream_offer(1,42,0x83,0,raw,7);clone_stream_tick(&io);
    }
    assert(sends==before+100 && received_ep==3);blocked_ep=0;clone_stream_tick(&io);assert(received_ep==4);
    g_cfg.pass_mode=PASS_OFF;before=sends;clone_stream_tick(&io);assert(received[0]==0);
    for(i=0;i<100;i++)clone_stream_tick(&io);assert(sends==before+1);
    g_cfg.pass_mode=PASS_BOTH;
    puts("PASS: busy auxiliary endpoints do not stall mouse traffic; pass-off releases all button bits without idle replay");

    /* A ready vendor endpoint used to take the only slot on every tick.
     * Injection then waited indefinitely even with the mouse endpoint free.
     * Report an ordinary exit failure here so the archived-code repro remains
     * headless with the Windows CRT (no assertion dialog). */
    state_inj_panic();clone_stream_flush();
    for(i=0;i<100;i++){
        unsigned mouse_before=endpoint_sends[3],aux_before=endpoint_sends[4];
        state_inj_add_move(5,0);
        clone_stream_offer(1,42,0x84,0,raw,7);
        clone_stream_tick(&io);
        if(endpoint_sends[3]!=mouse_before+1 || endpoint_data[3][1]!=5 ||
           g_inj.queue_dx!=0 || endpoint_sends[4]!=aux_before+1 ||
           memcmp(endpoint_data[4],raw,7)){
            fprintf(stderr,"FAIL: ready auxiliary traffic delayed injection at tick %u\n",i);return 1;
        }
    }
    puts("PASS: 100 injected moves and ready auxiliary reports both leave on their first tick");

    state_inj_add_raw_move(9,0);clone_stream_offer(1,42,0x84,0,raw,7);
    blocked_ep=3;before=endpoint_sends[4];clone_stream_tick(&io);
    assert(g_inj.raw_dx==9 && endpoint_sends[4]==before+1);
    blocked_ep=0;fail=1;clone_stream_tick(&io);assert(g_inj.raw_dx==9);
    fail=0;before=endpoint_sends[3];clone_stream_tick(&io);
    assert(endpoint_sends[3]==before+1 && endpoint_data[3][1]==9 && !g_inj.raw_dx);
    puts("PASS: blocked mouse and failed send retain injection without stalling an independent auxiliary endpoint");

    /* Per-endpoint raw order is preserved, and successful auxiliary sends
     * cannot hide a failed/blocked mouse submission or consume its credit. */
    raw[1]=11;clone_stream_offer(1,42,0x83,0,raw,7);
    raw[1]=22;clone_stream_offer(1,42,0x83,0,raw,7);
    raw[1]=33;clone_stream_offer(1,42,0x84,0,raw,7);
    clone_stream_tick(&io);assert(endpoint_data[3][1]==11 && endpoint_data[4][1]==33);
    clone_stream_tick(&io);assert(endpoint_data[3][1]==22);
    before=sends;clone_stream_tick(&io);assert(sends==before);
    puts("PASS: mouse FIFO and opaque auxiliary bytes survive independent endpoint scheduling without idle replay");
    /* A reset must invalidate a completely full queue even when old payload
     * bytes remain in storage. Reuse every slot with a different source. */
    {
        uint8_t opaque[512];unsigned generation;
        memset(opaque,0x5c,sizeof(opaque));
        for(generation=43;generation<47;generation++){
            clone_stream_flush();state_init();
            clone_stream_configure(1,generation,&clone,&map);
            for(i=0;i<16;i++)assert(clone_stream_offer(1,generation,0x84,0,opaque,sizeof(opaque)));
            clone_stream_clear();before=sends;clone_stream_tick(&io);assert(sends==before);
            clone_stream_configure(2,generation+100,&clone,&map);
            clone_stream_tick(&io);assert(sends==before);
            assert(!clone_stream_offer(1,generation,0x84,0,opaque,sizeof(opaque)));
            for(i=0;i<16;i++)assert(clone_stream_offer(2,generation+100,0x84,0,raw,sizeof(raw)));
            for(i=0;i<16;i++){
                clone_stream_tick(&io);
                assert(sends==before+i+1 && received_ep==4 && received_len==sizeof(raw) && !memcmp(received,raw,sizeof(raw)));
            }
            clone_stream_tick(&io);assert(sends==before+16);
        }
    }
    puts("PASS: full-queue reset and source changes discard every stale packet and safely reuse all slots with shorter reports");
    clone_stream_clear();assert(!clone_stream_active());
    puts("PASS: auxiliary packets use mapped endpoints unchanged; clear stops the old source");return 0;
}
