#ifndef JANUS_HID_DIAG_H
#define JANUS_HID_DIAG_H
#include <stdint.h>
#include "host_limits.h"
#define HID_DIAG_DEVICES 5u
#define HID_DIAG_INTERFACES JANUS_HOST_MAX_INTERFACES
#define HID_DIAG_ENDPOINTS 4u
#define HID_DIAG_WORDS 24u
/* Schema 1, pages 4/5, twelve little-endian u32 words each. */
enum {
    HD_POLLS, HD_PACKETS, HD_BYTES, HD_NAK, HD_STALL, HD_NO_RESPONSE,
    HD_OTHER_ERRORS, HD_READ_MAX_US, HD_GAP_MAX_US, HD_LATE, HD_READ_TOTAL_US, HD_GAP_TOTAL_US,
    HD_ACCEPTED, HD_SHORT, HD_OTHER_ID, HD_UNSUPPORTED, HD_BACKPRESSURE,
    HD_QUEUE_DEPTH, HD_QUEUE_PEAK, HD_QUEUE_DROPS, HD_QUEUE_WAIT_MAX_US,
    HD_PARSE_ERROR, HD_SLOW_READS, HD_QUEUE_WAIT_TOTAL_US
};
enum { HD_PARSE_OK, HD_PARSE_SHORT, HD_PARSE_OTHER_ID, HD_PARSE_UNSUPPORTED, HD_PARSE_ERROR_RESULT };
/* Source pages: 1=device, 2=config bytes, 3=report bytes, 6=endpoint metadata.
 * Page 7 contains six u32 control/parse timing words.
 * Main-loop only: descriptor storage cannot change during a query. */
typedef uint8_t (*hid_diag_source_reader_t)(uint8_t page,uint8_t device,uint8_t iface,uint8_t ep,
    uint16_t offset,uint32_t *generation,uint8_t *data,uint8_t *length);
void hid_diag_init(hid_diag_source_reader_t reader);
void hid_diag_forget(uint8_t device);
void hid_diag_bind(uint8_t device,uint8_t iface,uint8_t ep,uint8_t address);
void hid_diag_read_result(uint8_t device,uint8_t iface,uint8_t ep,uint32_t begin_us,
    uint32_t end_us,uint32_t period_us,uint8_t result,uint16_t length);
void hid_diag_parse(uint8_t device,uint8_t iface,uint8_t ep,uint8_t result);
void hid_diag_backpressure(uint8_t device,uint8_t iface,uint8_t ep);
void hid_diag_control(uint8_t device,uint8_t iface,uint8_t ep,uint32_t elapsed_us,uint8_t result);
void hid_diag_parse_time(uint8_t device,uint8_t iface,uint8_t ep,uint32_t elapsed_us);
uint32_t hid_diag_queue_push(uint8_t device,uint8_t address,uint8_t dropped);
void hid_diag_queue_pop(uint8_t device,uint8_t address,uint32_t wait_us,uint8_t delivered,uint32_t epoch);
void hid_diag_real_pending(uint8_t keyboard);
void hid_diag_output(uint8_t keyboard,uint8_t outcome,uint8_t remaining);
void hid_diag_host_loop(uint32_t elapsed_us);
/* Request exactly 10 bytes; reply <=63 bytes, caller appends sequence echo.
 * [page,device,iface,ep,offset:u16,expected_generation:u32]. */
uint8_t hid_diag_query(const uint8_t *request,uint8_t length,uint8_t out[63]);
#endif
