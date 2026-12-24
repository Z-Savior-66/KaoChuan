#ifndef JANUS_RESET_TRACE_H
#define JANUS_RESET_TRACE_H
#include "app_cfg.h"

/* Backup registers survive an IWDG reset. No Flash writes on this path. */
void reset_trace_init(void);
void reset_trace_report(void);
uint16_t reset_trace_stage(uint16_t stage);
void reset_trace_fault(uint16_t reason);
#endif
