#ifndef JANUS_CLONE_USB_HOST_H
#define JANUS_CLONE_USB_HOST_H
#include <stdint.h>
int clone_usb_step(uint8_t device, const uint8_t setup[8], uint8_t *data, uint16_t *length, uint32_t job);
void clone_usb_reset_toggle(uint8_t device, uint8_t address);
#endif
