#include "clone_source.h"
#include <string.h>
static clone_source_t sources[CLONE_SOURCE_MAX];
static uint32_t generation;
uint8_t clone_source_iface_number(uint8_t device,uint8_t ordinal)
{
    clone_source_t *s=clone_source_edit(device);uint16_t pos=0;uint8_t n=0;
    if(!s)return 255;
    while(pos+2u<=s->data.cfg_len){
        uint8_t length=s->data.cfg_desc[pos];
        if(length<2 || pos+length>s->data.cfg_len)break;
        if(s->data.cfg_desc[pos+1]==4 && length>=9 && s->data.cfg_desc[pos+3]==0){
            if(n++==ordinal)return s->data.cfg_desc[pos+2];
        }
        pos=(uint16_t)(pos+length);
    }
    return ordinal;
}
void clone_source_reset(void){memset(sources,0,sizeof(sources));generation=0;}
clone_source_t *clone_source_edit(uint8_t device){return device<CLONE_SOURCE_MAX?&sources[device]:0;}
void clone_source_begin(uint8_t device,uint8_t speed)
{
    clone_source_t *s=clone_source_edit(device);if(!s)return;
    memset(s,0,sizeof(*s));s->speed=speed;s->data.source_speed=speed;s->generation=++generation;
}
void clone_source_finish(uint8_t device,uint8_t online)
{
    clone_source_t *s=clone_source_edit(device);if(!s)return;
    s->ready=(uint8_t)(online && s->data.dev_desc[0]==18u && s->data.cfg_len>=9u);
    s->data.valid=s->ready;s->data.report_roles_captured=s->ready;
}
void clone_source_remove(uint8_t device){clone_source_begin(device,1u);}
/* Prefer a dedicated boot-mouse interface to a mouse collection embedded in
 * a keyboard interface. ROG 0B05:1ACE lists its keyboard collection first;
 * interface order alone would tie it with the other keyboard receiver.
 * Retain the mouse-first preference among otherwise equivalent devices. */
static uint8_t source_rank(const clone_source_t *source)
{
    uint16_t offset=0;uint8_t ordinal=0,mouse=255,keyboard=255,dedicated_mouse=0;
    const clone_ctx_t *data=&source->data;
    if(!source->ready)return 0;
    if(!source->has_mouse)return source->has_keyboard?50:0;
    while(offset+2u<=data->cfg_len){
        uint8_t n=data->cfg_desc[offset],type=data->cfg_desc[offset+1];
        if(n<2 || (uint32_t)offset+n>data->cfg_len)break;
        if(type==4 && n>=9 && !data->cfg_desc[offset+3]){
            uint8_t iface=data->cfg_desc[offset+2],hid=(uint8_t)(data->cfg_desc[offset+5]==3);
            if(mouse==255 && ((data->mouse_iface_known && iface==data->mouse_iface) ||
               (!data->mouse_iface_known && hid && data->cfg_desc[offset+7]==2))){
                mouse=ordinal;
                dedicated_mouse=(uint8_t)(hid && data->cfg_desc[offset+6]==1 && data->cfg_desc[offset+7]==2);
            }
            if(keyboard==255 && ((data->kbd_iface_known && iface==data->kbd_iface) ||
               (!data->kbd_iface_known && hid && data->cfg_desc[offset+7]==1)))keyboard=ordinal;
            ordinal++;
        }
        offset=(uint16_t)(offset+n);
    }
    if(dedicated_mouse)return (keyboard==255 || mouse<keyboard)?250:225;
    if(keyboard==255)return 200;
    return mouse<keyboard?150:100;
}
const clone_source_t *clone_source_selected(uint8_t *device)
{
    unsigned i;const clone_source_t *selected=0;uint8_t rank=0;
    if(device)*device=255;
    for(i=0;i<CLONE_SOURCE_MAX;i++){
        uint8_t candidate=source_rank(&sources[i]);
        if(candidate>rank){rank=candidate;selected=&sources[i];if(device)*device=(uint8_t)i;}
    }
    return selected;
}
void clone_source_config(uint8_t device,const uint8_t *data,uint16_t len)
{
    clone_source_t *s=clone_source_edit(device);uint16_t offset=0;
    if(!s || !data || !clone_set_config_desc(&s->data,data,len))return;
    while(offset+2u<=s->data.cfg_len){
        uint8_t n=data[offset],type=data[offset+1u];
        if(n<2u || (uint32_t)offset+n>s->data.cfg_len){s->data.cfg_len=0;return;}
        if(type==4u && n>=9u && data[offset+5u]==3u){
            if(data[offset+7u]==2u)s->has_mouse=1;
            if(data[offset+7u]==1u)s->has_keyboard=1;
        }
        offset=(uint16_t)(offset+n);
    }
}
void clone_source_report(uint8_t device,uint8_t iface,uint8_t kind,const uint8_t *data,uint16_t len)
{
    clone_source_t *s=clone_source_edit(device);if(!s || !data)return;
    if(kind==1u && s->data.mouse_iface_known && s->data.mouse_iface!=iface)kind=0;
    if(kind==2u && s->data.kbd_iface_known && s->data.kbd_iface!=iface)kind=0;
    if(kind==1u){s->data.mouse_iface=iface;s->data.mouse_iface_known=1;s->has_mouse=1;(void)clone_set_report_desc(&s->data,1u,data,len);}
    else if(kind==2u){s->data.kbd_iface=iface;s->data.kbd_iface_known=1;s->has_keyboard=1;(void)clone_set_report_desc(&s->data,2u,data,len);}
    else (void)clone_set_aux_report_desc(&s->data,iface,data,len);
}
