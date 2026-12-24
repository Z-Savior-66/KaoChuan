#include "clone_host_ep0.h"
#include "clone_control.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    host_ep0_stage_t stage;
    unsigned in,toggle,capacity,reported;
    host_ep0_result_t result;
} token_case_t;
typedef struct { const token_case_t *tokens; unsigned used; } scenario_t;

static host_ep0_result_t transact(void *context,host_ep0_stage_t stage,uint8_t in,
                                  uint8_t toggle,uint8_t *data,uint16_t *length)
{
    scenario_t *s=context;
    const token_case_t *t=&s->tokens[s->used++];
    assert(stage==t->stage && in==t->in && toggle==t->toggle && *length==t->capacity);
    if(t->result!=HOST_EP0_OK)return t->result;
    if(in && t->reported<=*length && t->reported)memset(data,(int)s->used,t->reported);
    *length=(uint16_t)t->reported;
    return HOST_EP0_OK;
}

int main(void)
{
    clone_host_ep0_t state={0};uint8_t data[32]={0};
    uint8_t setup[8]={0xA1,1,0,3,0,0,25,0};uint16_t length=25;
    const token_case_t read_tokens[]={
        {HOST_EP0_SETUP,0,0,8,8,HOST_EP0_OK},
        {HOST_EP0_DATA,1,1,8,0,HOST_EP0_RETRY},
        {HOST_EP0_DATA,1,1,8,8,HOST_EP0_OK},
        {HOST_EP0_DATA,1,0,8,4,HOST_EP0_OK},
        {HOST_EP0_STATUS,0,1,0,0,HOST_EP0_OK}};
    scenario_t s={read_tokens,0};
    for(unsigned i=0;i<5;i++) {
        const int result=clone_host_ep0_step(&state,1,setup,data,&length,8,transact,&s);
        assert(s.used==i+1 && result==(i==4 ? 0 : CC_REQUEST_PENDING));
    }
    assert(length==12 && data[0]==3 && data[7]==3 && data[8]==4 && data[11]==4 && data[12]==0);

    const token_case_t write_tokens[]={
        {HOST_EP0_SETUP,0,0,8,8,HOST_EP0_OK},
        {HOST_EP0_DATA,0,1,8,8,HOST_EP0_OK},
        {HOST_EP0_DATA,0,0,1,1,HOST_EP0_OK},
        {HOST_EP0_STATUS,1,1,0,0,HOST_EP0_RETRY},
        {HOST_EP0_STATUS,1,1,0,0,HOST_EP0_OK}};
    s=(scenario_t){write_tokens,0};setup[0]=0x21;setup[6]=9;length=9;
    for(unsigned i=0;i<5;i++)assert(clone_host_ep0_step(&state,2,setup,data,&length,8,transact,&s)==(i==4 ? 0 : CC_REQUEST_PENDING));
    assert(length==9 && s.used==5);

    const token_case_t replace_tokens[]={
        {HOST_EP0_SETUP,0,0,8,8,HOST_EP0_OK},
        {HOST_EP0_SETUP,0,0,8,8,HOST_EP0_OK},
        {HOST_EP0_STATUS,1,1,0,1,HOST_EP0_OK}};
    s=(scenario_t){replace_tokens,0};
    assert(clone_host_ep0_step(&state,3,setup,data,&length,8,transact,&s)==CC_REQUEST_PENDING);
    setup[6]=0;length=0;
    assert(clone_host_ep0_step(&state,4,setup,data,&length,8,transact,&s)==CC_REQUEST_PENDING);
    assert(clone_host_ep0_step(&state,4,setup,data,&length,8,transact,&s)>0);
    assert(s.used==3);
    puts("PASS: one token per step; IN/OUT toggles, NAK retry, short read, replacement and invalid status");
    return 0;
}
