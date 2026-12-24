#ifndef JANUS_USB_SPLIT_H
#define JANUS_USB_SPLIT_H
#include <stdint.h>

/* USB 2.0 ch. 11: periodic SSPLIT has no handshake; CSPLIT IN has no ACK.
 * WCH CH32V407 RM 22.2.2: CONTROL and SPLIT_DATA encodings. */
#define SPLIT_PENDING 0xF0u
#define SPLIT_IO_DEFER 0xF1u
#define SPLIT_QUEUE_FULL 0xF2u
#define SPLIT_IO_ERROR 0xFEu
#define SPLIT_DISCONNECT 0x16u
#define SPLIT_TRANSFER_ERROR 0x20u
#define SPLIT_NAK 0x2Au
#define SPLIT_STALL 0x2Eu
#define SPLIT_SLOTS 8u
#define SPLIT_PACKET_SIZE 64u
#define SPLIT_FRAME_MASK 0x3FFFu
#define SPLIT_RX_NO_RES 0x800000u
#define SPLIT_TX_NO_RES 0x400000u
#define SPLIT_RX_NO_DATA 0x200000u
#define SPLIT_TX_NO_DATA 0x100000u
#define SPLIT_VALID 0x040000u

typedef struct { uint8_t hub, port, speed; } usb_split_route_t;
typedef struct {
    usb_split_route_t route;
    uint8_t address, token, type, complete;
    uint16_t toggle, microframe;
    uint32_t control, split;
} usb_split_command_t;
typedef struct {
    uint16_t (*frame)(void); /* Current HS microframe, modulo 16384. */
    uint32_t (*now_us)(void);
    /* Raw received PID, SPLIT_DISCONNECT or a SPLIT_IO_* status. */
    uint8_t (*issue)(const usb_split_command_t *, uint8_t *, uint16_t *);
    void (*idle)(void);
} usb_split_io_t;
typedef struct {
    usb_split_route_t route;
    uint8_t state, device, iface, ep, address, number, result, errors, limit;
    uint16_t toggle, start_frame, last_frame, length;
    uint32_t order, began_us, ended_us;
    uint8_t data[SPLIT_PACKET_SIZE];
} usb_split_slot_t;
typedef struct {
    usb_split_slot_t slot[SPLIT_SLOTS];
    uint32_t order;
    uint16_t last_start;
    uint8_t start_valid;
} usb_split_t;
void usb_split_reset(usb_split_t *);
void usb_split_forget(usb_split_t *, uint8_t device);
uint8_t usb_split_pending(const usb_split_t *, uint8_t device, uint8_t iface, uint8_t ep);
uint8_t usb_split_enqueue(usb_split_t *, usb_split_route_t, uint8_t device, uint8_t iface,
    uint8_t ep, uint8_t address, uint8_t number, uint16_t toggle);
uint8_t usb_split_take(usb_split_t *, uint8_t device, uint8_t iface, uint8_t ep,
    uint8_t *data, uint16_t *length, uint16_t *toggle, uint32_t *begin, uint32_t *end);
void usb_split_service(usb_split_t *, const usb_split_io_t *, uint8_t allow_start);
uint8_t usb_split_sync(usb_split_t *, const usb_split_io_t *, usb_split_route_t,
    uint8_t address, uint8_t token, uint16_t toggle, uint8_t type, uint32_t budget_us, uint8_t retry_nak,
    uint8_t *data, uint16_t *length, uint8_t *needs_clear);
usb_split_command_t usb_split_command(usb_split_route_t, uint8_t address, uint8_t token,
    uint16_t toggle, uint8_t type, uint8_t complete, uint16_t frame);
#endif
