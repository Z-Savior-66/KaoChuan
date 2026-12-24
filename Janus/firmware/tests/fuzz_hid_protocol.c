/* Native randomized testing only. No serial, USB, network, or input APIs. */
#include "hid_report_map.h"
#include "hid_clone.h"
#include "proto.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

static uint32_t seed=0x1A09A56Cu;
static unsigned long long cases;
static uint32_t random_word(void){seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;return seed;}
static const uint8_t mouse[]={0x05,1,0x09,2,0xA1,1,0x15,0x81,0x25,0x7F,
    0x75,8,0x95,2,0x09,0x30,0x09,0x31,0x81,6,0xC0};

static int one_case(void)
{
    uint32_t initial_seed=seed;
    uint8_t descriptor[512],report[512],built[8192],packet[PROTO_MAX_FRAME],payload[PROTO_MAX_PAYLOAD];
    unsigned length=random_word()%(sizeof(descriptor)+1u),i,mode=random_word()%3;
    hid_mouse_map_t map;clone_ctx_t clone;
    int16_t dx,dy;int8_t wheel;uint8_t buttons;
    proto_rx_t parser;proto_frame_t parsed;
    for(i=0;i<sizeof(descriptor);i++)descriptor[i]=(uint8_t)random_word();
    for(i=0;i<sizeof(report);i++)report[i]=(uint8_t)random_word();
    if(mode!=0)
    {
        length=sizeof(mouse);memcpy(descriptor,mouse,length);
        if(mode==1)for(i=0;i<1+(initial_seed%4);i++)descriptor[random_word()%length]=(uint8_t)random_word();
    }
    if(hid_parse_mouse_map(descriptor,(uint16_t)length,&map))
    {
        const hid_field_t *fields[]={&map.x,&map.y,&map.wheel,&map.buttons};
        for(i=0;i<4;i++)if(fields[i]->found &&
            ((unsigned)fields[i]->bit_offset+fields[i]->bit_size>map.report_bits))
        {
            printf("FAIL map extent seed=%08x case=%llu field=%u bits=%u offset=%u width=%u descriptor=",
                   initial_seed,cases,i,map.report_bits,fields[i]->bit_offset,fields[i]->bit_size);
            for(i=0;i<length;i++)printf("%02x",descriptor[i]);puts("");return 0;
        }
        hid_mouse_decode(&map,report,(uint16_t)(random_word()%(sizeof(descriptor)+1u)),&dx,&dy,&wheel,&buttons);
        hid_mouse_build(&map,3,-7,1,3,built,sizeof(built));
    }
    /* The descriptor's string index is untrusted, including indices >= our pool. */
    memset(&clone,0,sizeof(clone));
    clone.dev_desc[14]=(uint8_t)random_word();clone.dev_desc[15]=(uint8_t)random_word();
    clone.dev_desc[16]=(uint8_t)random_word();clone_check_strings(&clone);
    clone_set_config_desc(&clone,descriptor,(uint16_t)length);
    clone_set_report_desc(&clone,1,descriptor,(uint16_t)length);
    clone_finalize(&clone,1,3);
    /* Fragmented valid packets must survive, with exact payload and sequence. */
    memset(&parser,0,sizeof(parser));length=random_word()%(PROTO_MAX_PAYLOAD+1);
    for(i=0;i<length;i++)payload[i]=(uint8_t)random_word();
    {
        uint8_t command=(uint8_t)random_word(),seq=(uint8_t)(random_word()&127);
        unsigned size=proto_build(packet,command,seq,0,payload,(uint8_t)length),count=0;
        for(i=0;i<size;i++)if(proto_rx_feed(&parser,packet+i,1,&parsed))count++;
        if(count!=1 || parsed.cmd!=command || parsed.seq!=seq || parsed.len!=length || memcmp(parsed.payload,payload,length))
        {printf("FAIL protocol seed=%08x case=%llu\n",initial_seed,cases);return 0;}
    }
    /* Arbitrary noisy parser input is checked by AddressSanitizer. */
    for(i=0;i<sizeof(descriptor);i++)proto_rx_feed(&parser,descriptor+i,1,&parsed);
    cases++;return 1;
}

int main(int argc,char **argv)
{
    time_t until=argc>1?(time_t)strtoull(argv[1],NULL,10):0,next_report=time(NULL);
    if(argc>2)seed=(uint32_t)strtoul(argv[2],NULL,0);
#ifdef _WIN32
    SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX);
#endif
    do
    {
        unsigned batch;for(batch=0;batch<1024;batch++)if(!one_case()){fflush(stdout);return 1;}
        if(until && time(NULL)>=next_report)
        {
            printf("{\"epoch\":%lld,\"cases\":%llu,\"seed\":%u,\"terminal\":false}\n",(long long)time(NULL),cases,seed);
            fflush(stdout);next_report=time(NULL)+30;
        }
#ifdef _WIN32
        if(until)Sleep(50);
#endif
    }while(until?time(NULL)<until:cases<4096);
    printf("{\"epoch\":%lld,\"cases\":%llu,\"seed\":%u,\"terminal\":true,\"reason\":\"%s\"}\n",
           (long long)time(NULL),cases,seed,until?"deadline":"bounded_test");
    return 0;
}
