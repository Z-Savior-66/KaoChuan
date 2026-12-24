#ifndef JANUS_CLONE_HOST_EP0_H
#define JANUS_CLONE_HOST_EP0_H
#include <stdint.h>

typedef enum { HOST_EP0_SETUP, HOST_EP0_DATA, HOST_EP0_STATUS } host_ep0_stage_t;
typedef enum { HOST_EP0_OK, HOST_EP0_RETRY, HOST_EP0_ERROR } host_ep0_result_t;
typedef host_ep0_result_t (*host_ep0_token_t)(void *, host_ep0_stage_t, uint8_t in,
                                             uint8_t data1, uint8_t *, uint16_t *);
typedef struct {
    uint32_t job;
    uint16_t transferred;
    uint8_t valid, data1;
    host_ep0_stage_t stage;
} clone_host_ep0_t;

/* Returns CC_REQUEST_PENDING until a complete transfer has been acknowledged. */
int clone_host_ep0_step(clone_host_ep0_t *state, uint32_t job, const uint8_t setup[8],
                        uint8_t *data, uint16_t *length, uint8_t packet_size,
                        host_ep0_token_t transact, void *context);
#endif
