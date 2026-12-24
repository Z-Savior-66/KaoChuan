#include "clone_host_ep0.h"
#include "clone_control.h"

int clone_host_ep0_step(clone_host_ep0_t *state, uint32_t job, const uint8_t setup[8],
                        uint8_t *data, uint16_t *length, uint8_t packet_size,
                        host_ep0_token_t transact, void *context)
{
    uint8_t in = (setup[0] & 0x80u) != 0;
    const uint16_t requested = (uint16_t)(setup[6] | ((uint16_t)setup[7] << 8));
    uint16_t part = 0, capacity = 0;
    uint8_t data1;
    uint8_t *buffer = data;
    if (!length || requested > *length || (requested && !data) ||
        (packet_size != 8 && packet_size != 16 && packet_size != 32 && packet_size != 64)) return 1;
    if (!state->valid || state->job != job) {
        *state = (clone_host_ep0_t){.job=job,.valid=1,.stage=HOST_EP0_SETUP};
    }
    data1 = state->data1;
    switch (state->stage) {
    case HOST_EP0_SETUP: {
        uint8_t packet[8];
        for (uint8_t i=0; i<8; ++i) packet[i]=setup[i];
        part=8;
        const host_ep0_result_t result=transact(context,HOST_EP0_SETUP,0,0,packet,&part);
        if (result==HOST_EP0_RETRY) return CC_REQUEST_PENDING;
        if (result!=HOST_EP0_OK) return 1;
        state->stage=requested ? HOST_EP0_DATA : HOST_EP0_STATUS;
        state->data1=1;
        return CC_REQUEST_PENDING;
    }
    case HOST_EP0_DATA:
        capacity=(uint16_t)(requested-state->transferred);
        if (capacity>packet_size) capacity=packet_size;
        part=capacity;
        buffer+=state->transferred;
        break;
    case HOST_EP0_STATUS:
        in=(uint8_t)(!requested || !in);
        data1=1;
        break;
    }
    const host_ep0_result_t result=transact(context,state->stage,in,data1,buffer,&part);
    if (result==HOST_EP0_RETRY) return CC_REQUEST_PENDING;
    if (result!=HOST_EP0_OK || part>capacity || (!in && part!=capacity)) return 1;
    if (state->stage==HOST_EP0_STATUS) {
        *length=state->transferred;
        state->valid=0;
        return 0;
    }
    state->transferred=(uint16_t)(state->transferred+part);
    state->data1^=1u;
    if (part<packet_size || state->transferred==requested) state->stage=HOST_EP0_STATUS;
    return CC_REQUEST_PENDING;
}
