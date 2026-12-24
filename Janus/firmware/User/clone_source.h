#ifndef JANUS_CLONE_SOURCE_H
#define JANUS_CLONE_SOURCE_H
#include "hid_clone.h"
#define CLONE_SOURCE_MAX 5u
typedef struct {
    clone_ctx_t data;
    uint32_t generation;
    uint8_t ready, speed, has_mouse, has_keyboard;
} clone_source_t;
void clone_source_reset(void);
void clone_source_begin(uint8_t device,uint8_t speed);
void clone_source_finish(uint8_t device,uint8_t online);
void clone_source_remove(uint8_t device);
clone_source_t *clone_source_edit(uint8_t device);
const clone_source_t *clone_source_selected(uint8_t *device);
void clone_source_config(uint8_t device,const uint8_t *data,uint16_t len);
void clone_source_report(uint8_t device,uint8_t iface,uint8_t kind,const uint8_t *data,uint16_t len);
uint8_t clone_source_iface_number(uint8_t device,uint8_t ordinal);
#endif
