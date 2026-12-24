#include "host_hid.h"
#include "clone_source.h"
#include "hid_diag.h"
#include <string.h>
static uint8_t current_device=255;
/* Implemented at the USB hardware boundary; called only by the main loop. */
uint8_t clone_usb_request(uint8_t device,const uint8_t setup[8],uint8_t *data,uint16_t *length);
void host_hid_capture_begin(uint8_t device,uint8_t speed)
{current_device=device;hid_diag_forget(device);clone_source_begin(device,speed);}
uint8_t host_hid_source_speed(void)
{const clone_source_t *s=clone_source_selected(0);return s?s->speed:2u;}
uint8_t host_hid_source_device(void)
{uint8_t id=255;clone_source_selected(&id);return id;}
uint32_t host_hid_source_generation(void)
{const clone_source_t*s=clone_source_selected(0);return s?s->generation:0;}
void host_hid_on_device_desc(const uint8_t *data,uint16_t len)
{clone_source_t*s=clone_source_edit(current_device);if(s)clone_set_device_desc(&s->data,data,len);}
void host_hid_on_config_desc(const uint8_t *data,uint16_t len)
{clone_source_config(current_device,data,len);}
void host_hid_on_string_desc(uint8_t index,const uint8_t *data,uint16_t len)
{clone_source_t*s=clone_source_edit(current_device);if(s)clone_set_string(&s->data,index,data,len);}
const uint8_t *host_hid_get_device_desc(uint16_t *len)
{const clone_source_t*s=clone_source_selected(0);if(len)*len=s?18:0;return s?s->data.dev_desc:0;}
const uint8_t *host_hid_get_config_desc(uint16_t *len)
{const clone_source_t*s=clone_source_selected(0);if(len)*len=s?s->data.cfg_len:0;return s?s->data.cfg_desc:0;}
const uint8_t *host_hid_get_report_desc(uint8_t kind,uint16_t *len)
{
 const clone_source_t*s=clone_source_selected(0);uint16_t n=0;const uint8_t*p=0;
 if(s){n=kind==2?s->data.rpt_kbd_len:s->data.rpt_mouse_len;p=kind==2?s->data.rpt_kbd:s->data.rpt_mouse;}
 if(len)*len=n;return n?p:0;
}
const uint8_t *host_hid_get_string(uint8_t index,uint16_t *len)
{const clone_source_t*s=clone_source_selected(0);if(len)*len=0;return s?clone_get_string(&s->data,index,len):0;}
uint8_t host_hid_aux_report_count(void)
{const clone_source_t*s=clone_source_selected(0);return s?s->data.aux_rpt_count:0;}
const uint8_t *host_hid_get_aux_report(uint8_t n,uint8_t *iface,uint16_t *len)
{
 const clone_source_t*s=clone_source_selected(0);if(len)*len=0;
 if(!s || n>=s->data.aux_rpt_count)return 0;
 if((uint32_t)s->data.aux_rpt[n].offset+s->data.aux_rpt[n].len>CLONE_AUX_POOL_MAX)return 0;
 if(iface)*iface=s->data.aux_rpt[n].iface;if(len)*len=s->data.aux_rpt[n].len;
 return s->data.aux_pool+s->data.aux_rpt[n].offset;
}
void host_hid_on_report_desc_iface(uint8_t iface,const uint8_t *data,uint16_t len)
{clone_source_report(current_device,iface,0,data,len);}
const uint8_t *host_hid_get_os_string(uint16_t *len)
{const clone_source_t*s=clone_source_selected(0);if(len)*len=s?s->data.os_str_len:0;return s&&s->data.os_str_present?s->data.os_str:0;}
const uint8_t *host_hid_get_os_compat(uint16_t *len)
{const clone_source_t*s=clone_source_selected(0);if(len)*len=s?s->data.os_compat_len:0;return s&&s->data.os_compat_present?s->data.os_compat:0;}
static uint8_t fetch(uint8_t device,uint8_t type,uint8_t code,uint16_t value,uint16_t index,uint8_t *data,uint16_t *length)
{
 uint8_t setup[8]={type,code,(uint8_t)value,(uint8_t)(value>>8),(uint8_t)index,(uint8_t)(index>>8),(uint8_t)*length,(uint8_t)(*length>>8)};
 return clone_usb_request(device,setup,data,length);
}
static uint8_t capture_string(uint8_t device, clone_ctx_t *snapshot, uint8_t index,
                              uint16_t language, uint8_t *data)
{
    uint16_t len = CLONE_STR_MAX_LEN;
    const uint16_t value = 0x0300u | index;
    if (!fetch(device, 0x80, 6, value, language, data, &len) &&
        clone_set_string(snapshot, index, data, len)) return 1;

    /* Some receivers require a header read followed by exactly bLength bytes. */
    len = 2;
    if (fetch(device, 0x80, 6, value, language, data, &len) || len != 2 ||
        data[1] != 3 || data[0] < (index ? 2u : 4u) || (data[0] & 1u)) return 0;
    uint16_t expected = data[0];
    len = expected;
    return !fetch(device, 0x80, 6, value, language, data, &len) &&
           len == expected && data[0] == expected && clone_set_string(snapshot, index, data, len);
}

void host_hid_capture_strings(uint8_t device,uint8_t ep0_size)
{
 clone_source_t*s=clone_source_edit(device);uint8_t data[CLONE_OS_COMPAT_MAX];uint16_t len;
 (void)ep0_size;if(!s)return;
 current_device=device;
 if (capture_string(device, &s->data, 0, 0, data)) {
    const uint16_t lang = (uint16_t)(data[2] | ((uint16_t)data[3] << 8));
    uint8_t visited[32] = {0};
    uint16_t offset = 0;
    /* Fetch device strings first, then each referenced configuration, interface
     * and function name once. Other languages are read live from this receiver. */
    for (unsigned i = 0; i < 3 || offset < s->data.cfg_len; ++i) {
        uint8_t index;
        if (i < 3) {
            index = s->data.dev_desc[14u + i];
        } else {
            const uint8_t *desc = s->data.cfg_desc + offset;
            if (desc[0] < 2 || offset + desc[0] > s->data.cfg_len) break;
            index = clone_config_string_index(desc);
            offset += desc[0];
        }
        const uint8_t bit = (uint8_t)(1u << (index & 7u));
        if (!index || index == 0xEEu || (visited[index >> 3] & bit)) continue;
        visited[index >> 3] |= bit;
        capture_string(device, &s->data, index, lang, data);
    }
 }
 len=CLONE_OS_STR_MAX;
 if(fetch(device,0x80,6,0x03EE,0,data,&len)==0 && clone_set_os_string(&s->data,data,len)){
  uint8_t code=clone_get_os_vendor_code(&s->data);len=CLONE_OS_COMPAT_MAX;
  if(code && fetch(device,0xC0,code,0,4,data,&len)==0)clone_set_os_compat(&s->data,data,len);
 }
}
void host_hid_on_done_strings(uint8_t ep0_size){host_hid_capture_strings(current_device,ep0_size);}
