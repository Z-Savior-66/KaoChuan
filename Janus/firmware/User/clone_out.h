#ifndef JANUS_CLONE_OUT_H
#define JANUS_CLONE_OUT_H
#include "hid_clone.h"
typedef uint8_t (*clone_out_send_t)(uint8_t device,uint8_t real_ep,uint8_t *data,uint16_t length);
void clone_out_configure(uint8_t device,const clone_ctx_t *clone);
void clone_out_reset(void);
uint8_t clone_out_offer(uint8_t ep,const uint8_t *data,uint16_t length,uint32_t now);
uint8_t clone_out_ready(uint8_t ep);
uint8_t clone_out_failed(uint8_t ep);
void clone_out_clear_halt(uint8_t ep);
void clone_out_task(uint32_t now,clone_out_send_t send);
#endif
