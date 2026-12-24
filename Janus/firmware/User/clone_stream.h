#ifndef JANUS_CLONE_STREAM_H
#define JANUS_CLONE_STREAM_H
#include "hid_clone.h"
#include "hid_output.h"
#define CLONE_STREAM_PACKET_MAX 512u
void clone_stream_configure(uint8_t device,uint32_t generation,const clone_ctx_t *clone,const hid_mouse_map_t *map);
void clone_stream_clear(void);
void clone_stream_flush(void);
void clone_stream_flush_endpoint(uint8_t ep);
uint8_t clone_stream_can_receive(uint8_t device);
uint8_t clone_stream_can_receive_endpoint(uint8_t device,uint8_t real_ep);
uint8_t clone_stream_offer(uint8_t device,uint32_t generation,uint8_t real_ep,uint8_t keyboard,
                           const uint8_t *data,uint16_t length);
hid_output_result_t clone_stream_tick(const hid_output_io_t *io);
void clone_stream_set_boot_protocol(uint8_t is_mouse, uint8_t boot_on);
uint8_t clone_stream_get_boot_protocol(uint8_t is_mouse);
uint8_t clone_stream_has_pending_data(void);
uint32_t clone_stream_drops(void);
uint8_t clone_stream_active(void);
#endif
