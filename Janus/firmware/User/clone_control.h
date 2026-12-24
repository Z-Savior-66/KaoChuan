#ifndef JANUS_CLONE_CONTROL_H
#define JANUS_CLONE_CONTROL_H
#include "app_cfg.h"
#define CLONE_CONTROL_MAX 1024u
typedef enum { CC_IDLE,CC_OUT,CC_QUEUED,CC_EXEC,CC_IN,CC_IN_FLIGHT,
               CC_STATUS_OUT,CC_STATUS_IN,CC_STATUS_IN_FLIGHT,CC_ERROR } clone_control_phase_t;
#define CC_REQUEST_PENDING (-1)
typedef int (*clone_control_request_t)(uint8_t,const uint8_t[8],uint8_t *,uint16_t *,uint32_t);
void clone_control_abort(void);
void clone_control_set_packet_size(uint8_t size);
uint8_t clone_control_begin(uint8_t device,uint32_t generation,const uint8_t setup[8],uint32_t now);
void clone_control_out(const uint8_t *data,uint16_t length);
uint8_t clone_control_next_in(uint8_t *data,uint16_t *length);
void clone_control_in_done(void);
void clone_control_task(uint8_t device,uint32_t generation,uint32_t now,clone_control_request_t request);
clone_control_phase_t clone_control_phase(void);
uint32_t clone_control_failures(void);
uint8_t clone_control_is_current(uint32_t job);
uint8_t clone_control_host_busy(uint8_t device);
#endif
