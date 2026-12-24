#include "gamepad.h"
#include <string.h>
#include "gamepad_catalog_data.h"
static uint16_t u16(const uint8_t *p){return (uint16_t)(p[0]|((uint16_t)p[1]<<8));}
static void put16(uint8_t *p,int32_t v){p[0]=(uint8_t)v;p[1]=(uint8_t)((uint32_t)v>>8);}
uint16_t gp_profile_count(void){return (uint16_t)(sizeof(profiles)/sizeof(profiles[0]));}
const gp_profile_t *gp_profile(uint16_t id){return id<gp_profile_count()?&profiles[id]:0;}
uint16_t gp_model_id(const uint8_t *c){return u16(c+1);}
int gp_second_offset(unsigned action)
{return action<4u?(int)(GP_SECOND_INPUTS+action):action==8u?(int)GP_SECOND_INPUTS+4:action==9u?(int)GP_SECOND_INPUTS+5:action==14u?(int)GP_X_SECOND:action==12u?(int)GP_SECOND_INPUTS+6:action==13u?(int)GP_SECOND_INPUTS+7:action==16u?(int)GP_SECOND_INPUTS+8:action==17u?(int)GP_SECOND_INPUTS+9:-1;}
uint32_t gp_parameter(const uint8_t *c,unsigned field)
{if(field==GP_GAIN_LO || field==GP_ADS_LO)return u16(c+field)|((uint32_t)c[field==GP_GAIN_LO?GP_GAIN_EXT:GP_ADS_EXT]<<16);
 return c[field]|((uint32_t)c[field==GP_DEADZONE?GP_DEADZONE_EXT:GP_RETURN_EXT]<<8);}
void gp_set_parameter(uint8_t *c,unsigned field,uint32_t value)
{c[field]=(uint8_t)value;if(field==GP_GAIN_LO || field==GP_ADS_LO){c[field+1]=(uint8_t)(value>>8);c[field==GP_GAIN_LO?GP_GAIN_EXT:GP_ADS_EXT]=(uint8_t)(value>>16);}
 else c[field==GP_DEADZONE?GP_DEADZONE_EXT:GP_RETURN_EXT]=(uint8_t)(value>>8);}
uint32_t gp_response_parameter(const uint8_t *p,unsigned field)
{if(field==GPR_GAIN || field==GPR_ADS)return u16(p+field)|((uint32_t)p[field+2]<<16);
 return field==GPR_RETURN?u16(p+field):p[field];}
void gp_response_set_parameter(uint8_t *p,unsigned field,uint32_t value)
{p[field]=(uint8_t)value;if(field==GPR_GAIN || field==GPR_ADS || field==GPR_RETURN)p[field+1]=(uint8_t)(value>>8);
 if(field==GPR_GAIN || field==GPR_ADS)p[field+2]=(uint8_t)(value>>16);}
uint8_t gp_response_valid(const uint8_t *p)
{return p && gp_response_parameter(p,GPR_GAIN)>0 && gp_response_parameter(p,GPR_GAIN)<=409600u &&
 gp_response_parameter(p,GPR_ADS)>0 && gp_response_parameter(p,GPR_ADS)<=409600u &&
 p[GPR_DEADZONE]<=100u && gp_response_parameter(p,GPR_RETURN)<=2000u && p[GPR_CURVE]<=1u && p[GPR_FLAGS]<=3u && p[GPR_SMOOTH]<=15u;}
void gp_response_get(const uint8_t *c,uint8_t switched,uint8_t *p)
{if(switched){memcpy(p,c+GP_SWITCHED_RESPONSE,GP_RESPONSE_BYTES);return;}
 gp_response_set_parameter(p,GPR_GAIN,gp_parameter(c,GP_GAIN_LO));gp_response_set_parameter(p,GPR_ADS,gp_parameter(c,GP_ADS_LO));
 p[GPR_DEADZONE]=(uint8_t)gp_parameter(c,GP_DEADZONE);gp_response_set_parameter(p,GPR_RETURN,gp_parameter(c,GP_RETURN_MS));
 p[GPR_CURVE]=c[GP_CURVE];p[GPR_FLAGS]=c[GP_FLAGS];p[GPR_SMOOTH]=c[GP_MOUSE_SMOOTH];}
uint8_t gp_response_set(uint8_t *c,uint8_t switched,const uint8_t *p)
{if(!gp_response_valid(p))return 0;if(switched){memcpy(c+GP_SWITCHED_RESPONSE,p,GP_RESPONSE_BYTES);return 1;}
 gp_set_parameter(c,GP_GAIN_LO,gp_response_parameter(p,GPR_GAIN));gp_set_parameter(c,GP_ADS_LO,gp_response_parameter(p,GPR_ADS));
 gp_set_parameter(c,GP_DEADZONE,p[GPR_DEADZONE]);gp_set_parameter(c,GP_RETURN_MS,gp_response_parameter(p,GPR_RETURN));
 c[GP_CURVE]=p[GPR_CURVE];c[GP_FLAGS]=p[GPR_FLAGS];c[GP_MOUSE_SMOOTH]=p[GPR_SMOOTH];return 1;}
void gp_defaults(uint8_t c[GP_CONFIG_BYTES])
{
    static const uint8_t keys[20]={0,0,0,0,0,0,0xE1,0xE0,0x14,0x0A,0,0,0x2C,0x06,0x08,0x1E,0,0,0,0};
    memset(c,0,GP_CONFIG_BYTES);c[0]=GP_SCHEMA;c[GP_GAIN_LO]=160;c[GP_ADS_LO]=100;
    c[GP_DEADZONE]=8;c[GP_WALK_PERCENT]=45;
    c[GP_FORWARD]=0x1A;c[GP_BACKWARD]=0x16;c[GP_LEFT]=4;c[GP_RIGHT]=7;
    memcpy(c+GP_KEYS,keys,sizeof(keys));
    memset(c+GP_MOUSE,255,7);c[GP_KEYS+16]=GP_INPUT_MOUSE_LEFT+1;c[GP_KEYS+17]=GP_INPUT_MOUSE_LEFT;
    for(unsigned i=0;i<4;i++)c[GP_RIGHT_INPUTS+i]=(uint8_t)(GP_INPUT_MOUSE_UP+i);
    c[GP_AXIS_SCHEMA]=1;
    c[GP_RANDOM_MIN]=90;c[GP_RANDOM_MAX]=100;c[GP_MOUSE_SMOOTH]=8;
    for(unsigned i=0;i<4;i++)c[44+i]=(uint8_t)(GP_CATALOG_SIGNATURE>>(8*i));
    gp_response_get(c,0,c+GP_SWITCHED_RESPONSE);
}
uint8_t gp_input_extension_valid(const uint8_t *p)
{unsigned i;if(!p || p[GP_EXTRA_SWITCH_COUNT]>2u)return 0;
 for(i=0;i<GP_EXTRA_SWITCH_COUNT;i++)if(p[i] && (p[i]<4u || p[i]>GP_INPUT_WHEEL_DOWN))return 0;
 return 1;}
uint8_t gp_switch_delays_valid(const uint8_t *p)
{unsigned i;if(!p)return 0;for(i=0;i<GP_SWAP_DELAY_COUNT;i++)if(u16(p+2*i)>5000u)return 0;return 1;}
uint8_t gp_controls_valid(const uint8_t *p)
{unsigned i;if(!p)return 0;for(i=0;i<GP_CONTROLS_BYTES;i++)if(p[i] && (p[i]<4u || p[i]>(i<1?GP_INPUT_MOUSE_MOVE_RIGHT:GP_INPUT_WHEEL_DOWN) || p[i]==0xEFu))return 0;return 1;}
uint8_t gp_valid(const uint8_t *c,uint16_t n)
{
    unsigned i;const gp_profile_t *p;
    if(!c || n!=GP_CONFIG_BYTES || c[0]!=GP_SCHEMA)return 0;
    p=gp_profile(gp_model_id(c));if(!p || p->protocol!=1u)return 0;
    if(c[GP_CURVE]>1u || c[GP_FLAGS]>3u || gp_parameter(c,GP_DEADZONE)>100u || gp_parameter(c,GP_RETURN_MS)>2000u ||
       c[GP_WALK_PERCENT]<1u || c[GP_WALK_PERCENT]>100u)return 0;
    if(!gp_parameter(c,GP_GAIN_LO) || gp_parameter(c,GP_GAIN_LO)>409600u || !gp_parameter(c,GP_ADS_LO) || gp_parameter(c,GP_ADS_LO)>409600u)return 0;
    for(i=GP_MOUSE;i<GP_WHEEL+2u;i++)if(c[i]!=255u && c[i]>19u)return 0;
    for(i=12;i<GP_MOUSE;i++)if(c[i] && (c[i]<4u || c[i]>GP_INPUT_MOUSE_MOVE_RIGHT || c[i]==0xEFu))return 0;
    for(i=0;i<4;i++)if(c[44+i]!=(uint8_t)(GP_CATALOG_SIGNATURE>>(8*i)))return 0;
    if((c[GP_SWAP_KEY] && (c[GP_SWAP_KEY]<4u || c[GP_SWAP_KEY]>0xE7u)) ||
       c[GP_SWAP_MOUSE]>7u || c[GP_MOUSE_STICK]>1u || (c[GP_SWAP_KEY] && c[GP_SWAP_MOUSE]))return 0;
    if(c[GP_AXIS_SCHEMA]>1u)return 0;
    for(i=GP_RIGHT_INPUTS;i<GP_AXIS_SCHEMA;i++){
        if(!c[GP_AXIS_SCHEMA]){if(c[i])return 0;}
        else if(c[i] && (c[i]<4u || c[i]>GP_INPUT_MOUSE_MOVE_RIGHT || c[i]==0xEFu))return 0;
    }
    for(i=GP_SECOND_INPUTS;i<GP_GAIN_EXT;i++)if(c[i] && (c[i]<4u || c[i]>GP_INPUT_MOUSE_MOVE_RIGHT || c[i]==0xEFu))return 0;
    if(c[GP_LEFT_LIMIT]>100u || c[GP_RIGHT_LIMIT]>100u || c[GP_RANDOM_ENABLED]>1u || c[GP_RANDOM_MIN]>100u || c[GP_RANDOM_MAX]>100u || c[GP_MOUSE_SMOOTH]>15u)return 0;
    if(c[GP_RANDOM_ENABLED] && (!c[GP_RANDOM_MIN] || c[GP_RANDOM_MIN]>c[GP_RANDOM_MAX]))return 0;
    return gp_controls_valid(c+GP_CONTROLS) && gp_switch_delays_valid(c+GP_SWAP_DELAY) && gp_response_valid(c+GP_SWITCHED_RESPONSE) && gp_input_extension_valid(c+GP_SWITCH_INPUTS);
}
uint8_t gp_required_api(const uint8_t *c)
{unsigned i;uint8_t normal[GP_RESPONSE_BYTES];
 for(i=GP_CONTROLS;i<GP_CONFIG_BYTES;i++)if(c[i])return 14;
 for(i=1;i<GP_SWAP_DELAY_COUNT;i++)if(u16(c+GP_SWAP_DELAY+2*i)!=u16(c+GP_SWAP_DELAY))return 13;
 if(u16(c+GP_SWAP_DELAY))return 12;
 for(i=GP_SWITCH_INPUTS;i<GP_INPUT_CONFIG_BYTES;i++)if(c[i])return 11;
 gp_response_get(c,0,normal);
 if(memcmp(normal,c+GP_SWITCHED_RESPONSE,GP_RESPONSE_BYTES))return 10;
 if(c[GP_Y_THIRD])return 9;for(i=GP_SECOND_INPUTS;i<GP_RANDOM_MIN;i++)if(c[i])return 9;
 if(c[GP_RANDOM_ENABLED] || c[GP_MOUSE_SMOOTH] || c[GP_RANDOM_MIN]!=90u || c[GP_RANDOM_MAX]!=100u)return 9;
 if(gp_parameter(c,GP_DEADZONE)>35u || gp_parameter(c,GP_RETURN_MS)>20u || gp_parameter(c,GP_GAIN_LO)>4096u || gp_parameter(c,GP_ADS_LO)>4096u)return 9;
 if(c[GP_AXIS_SCHEMA] || c[GP_SWAP_KEY] || c[GP_SWAP_MOUSE] || c[GP_MOUSE_STICK] || (c[GP_FLAGS]&2u))return 8;
 for(i=12;i<GP_MOUSE;i++)if(c[i]>0xE7u)return 8;return 7;}
uint16_t gp_encode(const uint8_t *c,uint8_t *wire,uint8_t extended)
{
    if(!gp_valid(c,GP_CONFIG_BYTES))return 0;
    if(!extended){if(gp_required_api(c)>8)return 0;memcpy(wire,c,GP_BASE_BYTES);return GP_BASE_BYTES;}
    memcpy(wire,c,44);memcpy(wire+44,c+48,GP_GAIN_EXT-48);wire[0]=2;
    wire[GP_CURVE]=(uint8_t)(c[GP_CURVE]|(c[GP_GAIN_EXT]<<1)|(c[GP_ADS_EXT]<<4)|((c[GP_RETURN_EXT]&1u)<<7));
    wire[GP_FLAGS]=(uint8_t)(c[GP_FLAGS]|((c[GP_RETURN_EXT]>>1)<<6));
    {uint32_t limits=c[GP_LEFT_LIMIT]|((uint32_t)c[GP_RIGHT_LIMIT]<<7)|((uint32_t)c[GP_RANDOM_ENABLED]<<14)|((uint32_t)c[GP_RANDOM_MIN]<<15)|((uint32_t)c[GP_RANDOM_MAX]<<22);
     wire[GP_FLAGS]|=(uint8_t)((limits&15u)<<2);wire[GP_DEADZONE]|=(uint8_t)(((limits>>4)&1u)<<7);
     wire[GP_WALK_PERCENT]|=(uint8_t)(((limits>>5)&1u)<<7);wire[GP_SWAP_MOUSE-4]|=(uint8_t)(((limits>>6)&31u)<<3);
     wire[GP_MOUSE_STICK-4]|=(uint8_t)(((limits>>11)&127u)<<1);wire[GP_AXIS_SCHEMA-4]|=(uint8_t)(((limits>>18)&127u)<<1);
     wire[GP_WIRE_BYTES-1]=(uint8_t)((limits>>25)|((uint32_t)c[GP_MOUSE_SMOOTH]<<4));}
    return GP_WIRE_BYTES;
}
uint8_t gp_decode(const uint8_t *data,uint16_t length,uint8_t *c)
{
    uint8_t decoded[GP_CONFIG_BYTES]={0};unsigned i;decoded[GP_RANDOM_MIN]=90;decoded[GP_RANDOM_MAX]=100;
    if(!data)return 0;
    if(length==GP_BASE_BYTES || length==GP_LEGACY_CONFIG_BYTES || length==GP_RESPONSE_CONFIG_BYTES || length==GP_INPUT_CONFIG_BYTES || length==GP_UNIFORM_DELAY_CONFIG_BYTES || length==GP_DELAY_CONFIG_BYTES || length==GP_CONFIG_BYTES)memcpy(decoded,data,length);
    else if(length==GP_WIRE_BYTES && data[0]==2){
        memcpy(decoded,data,44);memcpy(decoded+48,data+44,GP_GAIN_EXT-48);decoded[0]=GP_SCHEMA;
        decoded[GP_GAIN_EXT]=(data[GP_CURVE]>>1)&7u;decoded[GP_ADS_EXT]=(data[GP_CURVE]>>4)&7u;
        decoded[GP_RETURN_EXT]=(data[GP_CURVE]>>7)|((data[GP_FLAGS]>>6)<<1);
        decoded[GP_CURVE]&=1u;decoded[GP_FLAGS]&=3u;
        {uint32_t limits=((data[GP_FLAGS]>>2)&15u)|((uint32_t)(data[GP_DEADZONE]>>7)<<4)|((uint32_t)(data[GP_WALK_PERCENT]>>7)<<5)|
            ((uint32_t)(data[GP_SWAP_MOUSE-4]>>3)<<6)|((uint32_t)(data[GP_MOUSE_STICK-4]>>1)<<11)|((uint32_t)(data[GP_AXIS_SCHEMA-4]>>1)<<18)|((uint32_t)(data[GP_WIRE_BYTES-1]&15u)<<25);
         decoded[GP_LEFT_LIMIT]=limits&127u;decoded[GP_RIGHT_LIMIT]=(limits>>7)&127u;decoded[GP_RANDOM_ENABLED]=(limits>>14)&1u;
         decoded[GP_RANDOM_MIN]=(limits>>15)&127u;decoded[GP_RANDOM_MAX]=(limits>>22)&127u;decoded[GP_MOUSE_SMOOTH]=data[GP_WIRE_BYTES-1]>>4;
         decoded[GP_DEADZONE]&=127u;decoded[GP_WALK_PERCENT]&=127u;decoded[GP_SWAP_MOUSE]&=7u;decoded[GP_MOUSE_STICK]&=1u;decoded[GP_AXIS_SCHEMA]&=1u;}
        for(i=0;i<4;i++)decoded[44+i]=(uint8_t)(GP_CATALOG_SIGNATURE>>(8*i));
    }else return 0;
    if(length<GP_RESPONSE_CONFIG_BYTES)gp_response_get(decoded,0,decoded+GP_SWITCHED_RESPONSE);
    if(length==GP_UNIFORM_DELAY_CONFIG_BYTES)for(i=1;i<GP_SWAP_DELAY_COUNT;i++)memcpy(decoded+GP_SWAP_DELAY+2*i,decoded+GP_SWAP_DELAY,2);
    if(!gp_valid(decoded,sizeof(decoded)))return 0;
    if(length==GP_BASE_BYTES && gp_required_api(decoded)>8)return 0;
    memcpy(c,decoded,sizeof(decoded));return 1;
}
void gp_upgrade(uint8_t *c)
{
    static const uint8_t legacy_keys[20]={0x52,0x51,0x50,0x4F,0x28,0x2B,0xE1,0xE0,0x14,0x0A,0,0,0x2C,0x06,0x08,0x1E,0,0,0x15,0x1F};
    static const uint8_t legacy_mouse[7]={17,16,9,8,13,15,15};
    unsigned i;uint8_t defaults[GP_CONFIG_BYTES];if(c[GP_AXIS_SCHEMA])return;
    if(!memcmp(c+GP_KEYS,legacy_keys,20) && !memcmp(c+GP_MOUSE,legacy_mouse,7)){
        gp_defaults(defaults);memcpy(c+GP_KEYS,defaults+GP_KEYS,20);memcpy(c+GP_MOUSE,defaults+GP_MOUSE,7);
        if(c[GP_WALK_KEY]==0xE2)c[GP_WALK_KEY]=0;
    }
    for(i=0;i<4;i++)c[GP_RIGHT_INPUTS+i]=(uint8_t)(GP_INPUT_MOUSE_UP+i);
    if(c[GP_MOUSE_STICK])for(i=0;i<4;i++){uint8_t v=c[GP_FORWARD+i];c[GP_FORWARD+i]=c[GP_RIGHT_INPUTS+i];c[GP_RIGHT_INPUTS+i]=v;}
    c[GP_MOUSE_STICK]=0;c[GP_AXIS_SCHEMA]=1;
}
static uint8_t held(const gp_input_t *s,uint8_t key)
{
    unsigned i;if(!key)return 0;if(key>=0xE0u && key<=0xE7u)return (s->modifiers>>(key-0xE0u))&1u;
    if(key>=GP_INPUT_MOUSE_LEFT && key<GP_INPUT_WHEEL_UP)return (s->mouse>>(key-GP_INPUT_MOUSE_LEFT))&1u;
    if(key==GP_INPUT_WHEEL_UP)return s->wheel>0;if(key==GP_INPUT_WHEEL_DOWN)return s->wheel<0;
    if(key==GP_INPUT_MOUSE_UP)return s->dy<0;if(key==GP_INPUT_MOUSE_DOWN)return s->dy>0;
    if(key==GP_INPUT_MOUSE_MOVE_LEFT)return s->dx<0;if(key==GP_INPUT_MOUSE_MOVE_RIGHT)return s->dx>0;
    for(i=0;i<6;i++)if(s->keys[i]==key)return 1;return 0;
}
static uint32_t root(uint32_t x)
{uint32_t r=0,b=1u<<30;while(b>x)b>>=2;while(b){if(x>=r+b){x-=r+b;r=(r>>1)+b;}else r>>=1;b>>=2;}return r;}
uint8_t gp_switch_mask(const uint8_t *c,const gp_input_t *s)
{
    uint8_t source=c[GP_SWAP_MOUSE],mask=held(s,c[GP_SWAP_KEY])?1u:0u;
    unsigned i;
    if(source && (source<=5u?((s->mouse>>(source-1u))&1u):source==6u?(s->wheel>0):(s->wheel<0)))mask|=1u;
    for(i=0;i<GP_EXTRA_SWITCH_COUNT;i++)if(held(s,c[GP_SWITCH_INPUTS+i]))mask|=(uint8_t)(1u<<(i+1));
    return mask;
}
uint8_t gp_switch_pressed(const uint8_t *c,const gp_input_t *s)
{return gp_switch_mask(c,s)!=0;}
uint8_t gp_force_layout_mask(const uint8_t *c,const gp_input_t *s)
{return (uint8_t)((held(s,c[GP_FORCE_NORMAL])?1u:0u)|(held(s,c[GP_FORCE_SWAPPED])?2u:0u));}
static int32_t clamp(int64_t x){return x>32767?32767:x< -32767?-32767:(int32_t)x;}
static void action(uint8_t a,uint16_t *buttons,uint8_t *lt,uint8_t *rt)
{if(a==16u)*lt=255;else if(a==17u)*rt=255;else if(a==18u)*buttons|=1u<<14;else if(a==19u)*buttons|=1u<<15;else if(a<16u && a!=11u)*buttons|=(uint16_t)(1u<<a);}
static uint8_t swapped_action(uint8_t a,uint8_t swap)
{if(a==18u)a=14u;else if(a==19u)a=15u;
 if(!swap)return a;return a==12u?17u:a==17u?12u:a==14u?16u:a==16u?14u:a;}
static int32_t strength(const gp_input_t *s,uint8_t code,int32_t x,int32_t y,uint8_t walk)
{
    if(code>=GP_INPUT_MOUSE_UP && code<=GP_INPUT_MOUSE_MOVE_RIGHT){
        int32_t v=code==GP_INPUT_MOUSE_UP?y:code==GP_INPUT_MOUSE_DOWN?-y:code==GP_INPUT_MOUSE_MOVE_LEFT?-x:x;
        return v>0?v:0;
    }
    return held(s,code)?32767*(int32_t)walk/100:0;
}
static void map_stick(const gp_input_t *s,const uint8_t *bindings,int32_t x,int32_t y,uint8_t walk,int32_t *out_x,int32_t *out_y)
{
    uint32_t radius;
    *out_x=strength(s,bindings[3],x,y,walk)-strength(s,bindings[2],x,y,walk);
    *out_y=strength(s,bindings[0],x,y,walk)-strength(s,bindings[1],x,y,walk);
    if((*out_x==32767 || *out_x==-32767) && (*out_y==32767 || *out_y==-32767)){
        *out_x=*out_x>0?23170:-23170;*out_y=*out_y>0?23170:-23170;return;
    }
    radius=root((uint32_t)((int64_t)(*out_x)*(*out_x)+(int64_t)(*out_y)*(*out_y)));
    if(radius>32767u){*out_x=(int32_t)((int64_t)*out_x*32767/radius);*out_y=(int32_t)((int64_t)*out_y*32767/radius);}
}
void gp_neutral(uint8_t r[GP_REPORT_BYTES]){memset(r,0,GP_REPORT_BYTES);r[1]=GP_REPORT_BYTES;}
/* Displacement reports are averaged in milliseconds, not output calls, so
 * empty output slots no longer alternate between a burst and the center. */
static void mouse_sample(gp_mapper_t *m,const gp_input_t *s,uint32_t now,unsigned window,int64_t *x,int64_t *y)
{
    unsigned i;uint32_t elapsed=now-m->mouse_tick;
    if(!window){*x=s->dx;*y=s->dy;m->mouse_started=0;return;}
    if(!m->mouse_started || elapsed>=window){memset(m->mouse_dx,0,sizeof(m->mouse_dx));memset(m->mouse_dy,0,sizeof(m->mouse_dy));m->mouse_index=0;}
    else for(i=1;i<=elapsed;i++){m->mouse_index=(uint8_t)((m->mouse_index+1u)%window);m->mouse_dx[m->mouse_index]=m->mouse_dy[m->mouse_index]=0;}
    m->mouse_tick=now;m->mouse_started=1;
    {unsigned at=m->mouse_index;int64_t a=(int64_t)m->mouse_dx[at]+s->dx,b=(int64_t)m->mouse_dy[at]+s->dy;
     m->mouse_dx[at]=a>INT32_MAX?INT32_MAX:a<INT32_MIN?INT32_MIN:(int32_t)a;
     m->mouse_dy[at]=b>INT32_MAX?INT32_MAX:b<INT32_MIN?INT32_MIN:(int32_t)b;}
    *x=*y=0;for(i=0;i<window;i++){*x+=m->mouse_dx[i];*y+=m->mouse_dy[i];}
}
static void limit_stick(gp_mapper_t *m,const uint8_t *c,unsigned stick,uint32_t now,int32_t *x,int32_t *y)
{
    unsigned percent=c[stick?GP_RIGHT_LIMIT:GP_LEFT_LIMIT];uint32_t radius=root((uint32_t)((int64_t)(*x)*(*x)+(int64_t)(*y)*(*y))),limit;
    if(!radius){m->limit_active[stick]=0;return;}
    if(!percent)percent=100;
    if(stick==0u && c[GP_RANDOM_ENABLED]){
        if(!m->limit_active[stick]){
            uint32_t v=m->random;if(!v)v=now*1664525u+1013904223u;v^=v<<13;v^=v>>17;v^=v<<5;m->random=v;
            m->random_limit[stick]=(uint8_t)(c[GP_RANDOM_MIN]+v%(c[GP_RANDOM_MAX]-c[GP_RANDOM_MIN]+1u));m->limit_active[stick]=1;
        }
        if(m->random_limit[stick]<percent)percent=m->random_limit[stick];
    }
    limit=32767u*percent/100u;if(radius>limit){*x=(int32_t)((int64_t)*x*limit/radius);*y=(int32_t)((int64_t)*y*limit/radius);}
}
void gp_map(gp_mapper_t *m,const uint8_t *c,const gp_input_t *s,uint32_t now,uint8_t r[GP_REPORT_BYTES])
{
    uint16_t buttons=0;uint8_t lt=0,rt=0,toggle,walk,forced,layoutChanged=0;unsigned i;int32_t lx,ly,rx,ry,x,y;uint32_t radius,gain,return_ms;
    int64_t mouse_x,mouse_y;unsigned window;uint8_t response[GP_RESPONSE_BYTES];
    gp_input_t filtered=*s;
    toggle=s->switch_from_physical?s->switch_down:gp_switch_mask(c,s);
    forced=s->switch_from_physical?s->force_down:gp_force_layout_mask(c,s);
    if(forced){uint8_t target=(forced&1u)?0u:1u;m->swap_pending=0;layoutChanged=(uint8_t)(m->swapped!=target);m->swapped=target;}
    else {uint8_t edges=(uint8_t)(toggle & (uint8_t)~m->swap_held);
     if(edges){unsigned source=0;while(!(edges&(1u<<source)))++source;
        if(m->swap_pending && m->swap_source==source)m->swap_pending=0;
        else {m->swap_target=(uint8_t)(m->swapped^1u);m->swap_source=(uint8_t)source;
            m->swap_started_ms=now;m->swap_delay_ms=u16(c+GP_SWAP_DELAY+2*source);m->swap_pending=1;}
     }}
    if(!forced && m->swap_pending && (uint32_t)(now-m->swap_started_ms)>=m->swap_delay_ms){
        m->swapped=m->swap_target;m->swap_pending=0;layoutChanged=1;
    }
    if(layoutChanged){m->rx=m->ry=0;m->mouse_started=0;m->limit_active[0]=m->limit_active[1]=0;}
    m->swap_held=toggle;
    s=&filtered;
    gp_neutral(r);
    for(i=0;i<20;i++)if(held(s,c[GP_KEYS+i]))action(swapped_action((uint8_t)(i==11u?15u:i),m->swapped),&buttons,&lt,&rt);
    for(i=0;i<18;i++){int at=gp_second_offset(i);if(i!=14u && at>=0 && held(s,c[at]))action(swapped_action((uint8_t)i,m->swapped),&buttons,&lt,&rt);}
    if(held(s,c[GP_X_THIRD]))action(swapped_action(14u,m->swapped),&buttons,&lt,&rt);
    for(i=0;i<5;i++)if(s->mouse&(1u<<i))action(swapped_action(c[GP_MOUSE+i],m->swapped),&buttons,&lt,&rt);
    if(s->wheel)action(swapped_action(c[GP_WHEEL+(s->wheel<0)],m->swapped),&buttons,&lt,&rt);
    walk=held(s,c[GP_WALK_KEY])?c[GP_WALK_PERCENT]:100;
    gp_response_get(c,m->swapped,response);window=response[GPR_SMOOTH];
    gain=gp_response_parameter(response,lt?GPR_ADS:GPR_GAIN);return_ms=gp_response_parameter(response,GPR_RETURN);
    mouse_sample(m,s,now,window,&mouse_x,&mouse_y);
    x=clamp(mouse_x*gain*((response[GPR_FLAGS]&2u)?-1:1)/(window?window:1));y=clamp(mouse_y*gain*((response[GPR_FLAGS]&1u)?1:-1)/(window?window:1));
    radius=root((uint32_t)((int64_t)x*x+(int64_t)y*y));
    if(radius){
        uint32_t target=radius>32767u?32767u:radius;
        if(response[GPR_CURVE])target=target*target/32767u;
        target=(uint32_t)response[GPR_DEADZONE]*32767u/100u+(100u-response[GPR_DEADZONE])*target/100u;
        x=(int32_t)((int64_t)x*target/radius);y=(int32_t)((int64_t)y*target/radius);
        m->rx=(int16_t)x;m->ry=(int16_t)y;m->moved_ms=now;
    }else if(return_ms && (uint32_t)(now-m->moved_ms)<return_ms){
        uint32_t remain=return_ms-(now-m->moved_ms);
        x=m->rx*(int32_t)remain/(int32_t)return_ms;y=m->ry*(int32_t)remain/(int32_t)return_ms;
    }else {m->rx=m->ry=0;}
    put16(r+2,buttons);r[4]=lt;r[5]=rt;
    map_stick(s,c+GP_FORWARD,x,y,walk,&lx,&ly);
    if(c[GP_AXIS_SCHEMA])map_stick(s,c+GP_RIGHT_INPUTS,x,y,walk,&rx,&ry);else {rx=x;ry=y;}
    if((!c[GP_AXIS_SCHEMA] && c[GP_MOUSE_STICK])^m->swapped){int32_t v=lx;lx=rx;rx=v;v=ly;ly=ry;ry=v;}
    if(s->real_gamepad){
        put16(r+6,lx);put16(r+8,ly);put16(r+10,rx);put16(r+12,ry);gp_merge_real(r,s->real_gamepad,c[GP_REAL_INPUT_POLICY]);
        lx=(int16_t)u16(r+6);ly=(int16_t)u16(r+8);rx=(int16_t)u16(r+10);ry=(int16_t)u16(r+12);
    }
    limit_stick(m,c,0,now,&lx,&ly);limit_stick(m,c,1,now,&rx,&ry);
    put16(r+6,lx);put16(r+8,ly);put16(r+10,rx);put16(r+12,ry);
}
void gp_merge_real(uint8_t *report,const uint8_t *physical,uint8_t policy)
{
    unsigned i;if(policy==2u)return;
    report[2]|=physical[2];report[3]|=physical[3];
    if(physical[4]>report[4])report[4]=physical[4];if(physical[5]>report[5])report[5]=physical[5];
    for(i=6;i<14;i+=2){int32_t value=(int16_t)u16(report+i)+(int32_t)(int16_t)u16(physical+i);put16(report+i,clamp(value));}
}
void gp_descriptors(uint16_t id,uint8_t d[18],uint8_t c[49])
{
    static const uint8_t device[]={18,1,0,2,0xFF,0xFF,0xFF,64,0,0,0,0,0,1,1,2,3,1};
    static const uint8_t config[]={9,2,49,0,1,1,0,0x80,50,9,4,0,0,2,0xFF,0x5D,1,0,
        17,0x21,0,1,1,0x25,0x81,20,0,0,0,0,0x13,2,8,0,0,
        7,5,0x81,3,32,0,1,7,5,2,3,32,0,8};
    const gp_profile_t *p=gp_profile(id);memcpy(d,device,18);memcpy(c,config,49);
    if(p){put16(d+8,p->vid);put16(d+10,p->pid);}
}
uint16_t gp_control(const uint8_t s[8],uint8_t *d,uint16_t cap)
{
    static const uint8_t compatible[]={40,0,0,0,0,1,4,0,1,0,0,0,0,0,0,0,
        0,1,'X','U','S','B','1','0',0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0};
    const uint8_t *p=0;uint16_t n=0;
    if((s[0]==0xC0u || s[0]==0xC1u) && s[1]==0x20u && u16(s+4)==4u){p=compatible;n=sizeof(compatible);}
    /* Hosts may read only the 16-byte header before requesting the full
     * descriptor. wLength limits the reply; it is not a buffer error. */
    if(n>u16(s+6))n=u16(s+6);
    if(!p || n>cap)return 0;memcpy(d,p,n);return n;
}
