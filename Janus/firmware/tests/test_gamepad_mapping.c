#include "gamepad.h"
#include <stdio.h>
#include <string.h>
static unsigned checks,failures;
#define CHECK(c) do{checks++;if(!(c)){failures++;printf("FAIL line %u: %s\n",__LINE__,#c);}}while(0)
static int16_t axis(const uint8_t *p){return (int16_t)(p[0]|((uint16_t)p[1]<<8));}
static uint16_t buttons(const uint8_t *p){return (uint16_t)(p[2]|((uint16_t)p[3]<<8));}
static void sync_legacy_response(uint8_t *c){gp_response_get(c,0,c+GP_SWITCHED_RESPONSE);}
static void legacy_defaults(uint8_t *c){gp_defaults(c);c[GP_MOUSE_SMOOTH]=0;sync_legacy_response(c);}
/* These cases exercise the API7/8/9 single-response format. Independent banks
 * are covered by latency_pipeline/test_response.cpp and the API10 transport. */
static uint16_t encode_legacy_profile(uint8_t *c,uint8_t *wire,uint8_t extended){sync_legacy_response(c);return gp_encode(c,wire,extended);}
int main(void){
    uint8_t c[GP_CONFIG_BYTES],r[20];gp_mapper_t mapper={0};gp_input_t in={0};
    legacy_defaults(c);CHECK(gp_valid(c,sizeof(c)));CHECK(gp_required_api(c)==8);
    for(unsigned i=0;i<6;i++)CHECK(c[GP_KEYS+i]==0);CHECK(c[GP_KEYS+10]==0);CHECK(c[GP_KEYS+18]==0 && c[GP_KEYS+19]==0);
    for(unsigned i=0;i<7;i++)CHECK(c[GP_MOUSE+i]==255);
    in.keys[0]=0x1a;gp_map(&mapper,c,&in,1,r);CHECK(axis(r+6)==0 && axis(r+8)==32767);CHECK(axis(r+10)==0 && axis(r+12)==0);CHECK(buttons(r)==0);
    memset(&in,0,sizeof(in));in.dx=30;in.dy=-10;gp_map(&mapper,c,&in,2,r);CHECK(axis(r+6)==0 && axis(r+8)==0);CHECK(axis(r+10)>0 && axis(r+12)>0);
    /* A d-pad assignment never supplies the stick's keyboard directions. */
    c[GP_KEYS]=0x52;memset(&in,0,sizeof(in));in.keys[0]=0x52;gp_map(&mapper,c,&in,3,r);CHECK(buttons(r)==1);CHECK(axis(r+6)==0 && axis(r+8)==0 && axis(r+10)==0 && axis(r+12)==0);
    c[GP_KEYS]=0;in.keys[0]=0x1a;gp_map(&mapper,c,&in,4,r);CHECK(axis(r+8)==32767 && buttons(r)==0);
    /* Independent explicit sources: mouse on left, IJKL on right. */
    for(unsigned i=0;i<4;i++)c[GP_FORWARD+i]=(uint8_t)(GP_INPUT_MOUSE_UP+i);
    {const uint8_t keys[]={0x0c,0x0e,0x0d,0x0f};memcpy(c+GP_RIGHT_INPUTS,keys,4);}
    memset(&in,0,sizeof(in));in.dx=-20;in.dy=30;in.keys[0]=0x0c;gp_map(&mapper,c,&in,5,r);
    CHECK(axis(r+6)<0 && axis(r+8)<0);CHECK(axis(r+10)==0 && axis(r+12)==32767);CHECK(buttons(r)==0);
    memset(&in,0,sizeof(in));gp_map(&mapper,c,&in,6,r);for(unsigned i=2;i<20;i++)CHECK(r[i]==0);
    /* Toggle changes all three pairs once per press, preserving custom bindings. */
    c[GP_SWAP_KEY]=0x41;in.keys[0]=0x41;gp_map(&mapper,c,&in,7,r);CHECK(mapper.swapped==1);
    for(unsigned i=0;i<100;i++)gp_map(&mapper,c,&in,8+i,r);CHECK(mapper.swapped==1);CHECK(buttons(r)==0);
    in.keys[0]=0x0c;in.dx=20;gp_map(&mapper,c,&in,109,r);CHECK(axis(r+8)==32767 && axis(r+10)>0 && axis(r+12)==0);
    in.keys[0]=0x41;in.dx=0;gp_map(&mapper,c,&in,110,r);CHECK(mapper.swapped==0);
    in.keys[0]=0;gp_map(&mapper,c,&in,111,r);CHECK(buttons(r)==0 && r[4]==0 && r[5]==0);
    legacy_defaults(c);memset(&mapper,0,sizeof(mapper));memset(&in,0,sizeof(in));c[GP_SWAP_KEY]=0x41;
    for(unsigned swapped=0;swapped<2;swapped++){
        if(swapped){in.keys[0]=0x41;gp_map(&mapper,c,&in,120,r);memset(&in,0,sizeof(in));gp_map(&mapper,c,&in,121,r);}
        in.keys[0]=0x2c;gp_map(&mapper,c,&in,122,r);CHECK((buttons(r)&0x1000u)==(swapped?0:0x1000u));CHECK(r[5]==(swapped?255:0));
        in.keys[0]=0;in.mouse=1;gp_map(&mapper,c,&in,123,r);CHECK((buttons(r)&0x1000u)==(swapped?0x1000u:0));CHECK(r[5]==(swapped?0:255));
        in.mouse=0;in.keys[0]=6;gp_map(&mapper,c,&in,124,r);CHECK(buttons(r)==0x2000u);CHECK(r[4]==0 && r[5]==0);
        in.keys[0]=8;gp_map(&mapper,c,&in,125,r);CHECK(buttons(r)==(swapped?0:0x4000u));CHECK(r[4]==(swapped?255:0));
        in.keys[0]=0;in.mouse=2;gp_map(&mapper,c,&in,126,r);CHECK(buttons(r)==(swapped?0x4000u:0));CHECK(r[4]==(swapped?0:255));in.mouse=0;
    }
    /* Every button, including legacy X/Y extra sources, remains functional. */
    {const uint8_t normal[]={0,1,2,3,4,5,6,7,8,9,10,15,12,13,14,15,16,17,14,15};
     const uint8_t swapped[]={0,1,2,3,4,5,6,7,8,9,10,15,17,13,16,15,14,12,16,15};
     for(unsigned layout=0;layout<2;layout++)for(unsigned source=0;source<20;source++){
        legacy_defaults(c);memset(c+GP_KEYS,0,20);c[GP_KEYS+source]=4;memset(&mapper,0,sizeof(mapper));mapper.swapped=(uint8_t)layout;memset(&in,0,sizeof(in));in.keys[0]=4;
        gp_map(&mapper,c,&in,127,r);const unsigned output=layout?swapped[source]:normal[source];
        CHECK(buttons(r)==(output<16u?(1u<<output):0u));CHECK(r[4]==(output==16u?255:0));CHECK(r[5]==(output==17u?255:0));
        in.keys[0]=0;gp_map(&mapper,c,&in,128,r);CHECK(buttons(r)==0 && r[4]==0 && r[5]==0);
     }}
    /* B's second source remains B; X aliases from mouse/wheel follow X to LT. */
    legacy_defaults(c);memset(&mapper,0,sizeof(mapper));mapper.swapped=1;memset(&in,0,sizeof(in));c[gp_second_offset(13)]=0x09;in.keys[0]=0x09;
    gp_map(&mapper,c,&in,129,r);CHECK(buttons(r)==0x2000u && r[4]==0 && r[5]==0);
    in.keys[0]=0;c[GP_MOUSE+2]=18;in.mouse=4;gp_map(&mapper,c,&in,130,r);CHECK(buttons(r)==0 && r[4]==255 && r[5]==0);
    in.mouse=0;c[GP_WHEEL]=18;in.wheel=1;gp_map(&mapper,c,&in,131,r);CHECK(buttons(r)==0 && r[4]==255 && r[5]==0);
    /* Holding B across both layout transitions never drops or redirects it. */
    legacy_defaults(c);c[GP_SWAP_KEY]=0x41;memset(&mapper,0,sizeof(mapper));memset(&in,0,sizeof(in));in.keys[0]=6;
    {const uint8_t toggle[]={0,0x41,0x41,0,0x41,0},layout[]={0,1,1,1,0,0};for(unsigned i=0;i<6;i++){
        in.keys[1]=toggle[i];gp_map(&mapper,c,&in,132+i,r);CHECK(mapper.swapped==layout[i]);CHECK(buttons(r)==0x2000u && r[4]==0 && r[5]==0);}}
    /* Toggle source also performs its mapped game action. */
    memset(&mapper,0,sizeof(mapper));memset(&in,0,sizeof(in));c[GP_SWAP_KEY]=0;c[GP_SWAP_MOUSE]=4;c[GP_MOUSE+3]=13;in.mouse=8;
    gp_map(&mapper,c,&in,130,r);CHECK(mapper.swapped==1 && buttons(r)==0x2000u && r[4]==0);gp_map(&mapper,c,&in,131,r);CHECK(mapper.swapped==1);
    in.mouse=0;gp_map(&mapper,c,&in,132,r);in.mouse=8;gp_map(&mapper,c,&in,133,r);CHECK(mapper.swapped==0);
    c[GP_SWAP_MOUSE]=0;c[GP_SWAP_KEY]=0xe0;memset(&mapper,0,sizeof(mapper));memset(&in,0,sizeof(in));in.modifiers=1;gp_map(&mapper,c,&in,134,r);CHECK(mapper.swapped==1 && buttons(r)==0x80u);
    memset(&mapper,0,sizeof(mapper));in.switch_from_physical=1;in.switch_down=0;gp_map(&mapper,c,&in,135,r);CHECK(!mapper.swapped);in.switch_down=1;gp_map(&mapper,c,&in,136,r);CHECK(mapper.swapped==1);
    /* Mouse-motion choices also work as digital button inputs. */
    legacy_defaults(c);c[GP_KEYS+12]=GP_INPUT_MOUSE_UP;memset(&in,0,sizeof(in));memset(&mapper,0,sizeof(mapper));in.dy=-1;gp_map(&mapper,c,&in,140,r);CHECK(buttons(r)&0x1000);in.dy=0;gp_map(&mapper,c,&in,141,r);CHECK(!(buttons(r)&0x1000));
    /* Legacy upgrade preserves custom movement, model and response settings. */
    legacy_defaults(c);c[GP_AXIS_SCHEMA]=0;memset(c+GP_RIGHT_INPUTS,0,4);c[GP_FORWARD]=0x0c;c[GP_GAIN_LO]=77;
    sync_legacy_response(c);CHECK(gp_valid(c,sizeof(c)));CHECK(gp_required_api(c)==8); /* New default mouse-button codes. */
    gp_upgrade(c);CHECK(c[GP_AXIS_SCHEMA]==1 && c[GP_FORWARD]==0x0c && c[GP_GAIN_LO]==77);CHECK(c[GP_RIGHT_INPUTS]==GP_INPUT_MOUSE_UP);CHECK(gp_valid(c,sizeof(c)));
    c[GP_RIGHT_INPUTS]=0xef;CHECK(!gp_valid(c,sizeof(c)));legacy_defaults(c);c[GP_SWAP_KEY]=3;CHECK(!gp_valid(c,sizeof(c)));legacy_defaults(c);c[GP_SWAP_KEY]=4;c[GP_SWAP_MOUSE]=1;CHECK(!gp_valid(c,sizeof(c)));
    /* Every new second source uses OR, with release only after both are up. */
    {const unsigned actions[]={0,1,2,3,8,9,12,13,16,17};
     for(unsigned a=0;a<10;a++){
        const unsigned id=actions[a];const int at=gp_second_offset(id);
        legacy_defaults(c);memset(c+GP_KEYS,0,20);memset(&mapper,0,sizeof(mapper));memset(&in,0,sizeof(in));
        CHECK(at==(int)(GP_SECOND_INPUTS+a));c[GP_KEYS+id]=4;c[at]=5;CHECK(gp_valid(c,sizeof(c)));CHECK(gp_required_api(c)==9);
        for(unsigned state=0;state<5;state++){
            in.keys[0]=state==0 || state==1?4:0;in.keys[1]=state==1 || state==2?5:0;
            gp_map(&mapper,c,&in,150+state,r);
            CHECK(id==16?r[4]==(state<3?255:0):id==17?r[5]==(state<3?255:0):(buttons(r)&(1u<<id))==(state<3?(1u<<id):0));
        }
        c[at]=GP_INPUT_MOUSE_LEFT;in.mouse=1;gp_map(&mapper,c,&in,160,r);
        CHECK(id==16?r[4]==255:id==17?r[5]==255:!!(buttons(r)&(1u<<id)));
        in.mouse=0;gp_map(&mapper,c,&in,161,r);CHECK(buttons(r)==0 && r[4]==0 && r[5]==0);
        c[at]=0xef;CHECK(!gp_valid(c,sizeof(c)));c[at]=0;CHECK(gp_required_api(c)==8);
     }}
    /* Three independent Y sources stay held until the last one is released. */
    legacy_defaults(c);memset(c+GP_KEYS,0,20);c[GP_KEYS+15]=4;c[GP_KEYS+19]=5;c[GP_Y_THIRD]=6;memset(&mapper,0,sizeof(mapper));memset(&in,0,sizeof(in));
    {const unsigned states[]={1,3,7,6,4,0};for(unsigned i=0;i<6;i++){
        in.keys[0]=states[i]&1?4:0;in.keys[1]=states[i]&2?5:0;in.keys[2]=states[i]&4?6:0;gp_map(&mapper,c,&in,165+i,r);CHECK(buttons(r)==(states[i]?0x8000:0));}
     CHECK(gp_required_api(c)==9);uint8_t wire[GP_WIRE_BYTES],decoded[GP_CONFIG_BYTES];CHECK(encode_legacy_profile(c,wire,1)==GP_WIRE_BYTES);CHECK(gp_decode(wire,sizeof(wire),decoded) && !memcmp(c,decoded,sizeof(c)));}
    /* Both sources follow the action when the layout is switched. */
    legacy_defaults(c);memset(&mapper,0,sizeof(mapper));memset(&in,0,sizeof(in));mapper.swapped=1;
    c[gp_second_offset(12)]=4;in.keys[0]=4;gp_map(&mapper,c,&in,170,r);CHECK(r[5]==255 && !(buttons(r)&0x1000));
    c[gp_second_offset(16)]=5;in.keys[0]=5;gp_map(&mapper,c,&in,171,r);CHECK((buttons(r)&0x4000) && r[4]==0);
    /* Larger limits remain bounded and round-trip through the <=64-byte protocol. */
    {uint8_t wire[GP_WIRE_BYTES+2],decoded[GP_CONFIG_BYTES];
     legacy_defaults(c);CHECK(encode_legacy_profile(c,wire,0)==GP_BASE_BYTES);CHECK(gp_decode(wire,GP_BASE_BYTES,decoded));CHECK(!memcmp(c,decoded,sizeof(c)));
     gp_set_parameter(c,GP_GAIN_LO,409600);gp_set_parameter(c,GP_ADS_LO,409600);gp_set_parameter(c,GP_RETURN_MS,2000);c[GP_DEADZONE]=100;c[gp_second_offset(17)]=GP_INPUT_MOUSE_MOVE_RIGHT;
     sync_legacy_response(c);CHECK(gp_valid(c,sizeof(c)));CHECK(gp_required_api(c)==9);CHECK(!encode_legacy_profile(c,wire,0));
     CHECK(encode_legacy_profile(c,wire,1)==GP_WIRE_BYTES && GP_WIRE_BYTES+1<=64);CHECK(gp_decode(wire,GP_WIRE_BYTES,decoded));CHECK(!memcmp(c,decoded,sizeof(c)));
     CHECK(!gp_decode(wire,GP_WIRE_BYTES-1,decoded));wire[0]=3;CHECK(!gp_decode(wire,GP_WIRE_BYTES,decoded));
     memset(&mapper,0,sizeof(mapper));memset(&in,0,sizeof(in));in.dx=0x7fffffff;in.dy=(int32_t)0x80000000u;gp_map(&mapper,c,&in,200,r);CHECK(axis(r+10)>23000 && axis(r+12)>23000);
     memset(&in,0,sizeof(in));gp_map(&mapper,c,&in,2199,r);CHECK(axis(r+10)>0);gp_map(&mapper,c,&in,2200,r);CHECK(!axis(r+10));
     c[GP_DEADZONE]=101;CHECK(!gp_valid(c,sizeof(c)));
     for(unsigned i=0;i<6;i++){const unsigned values[]={4096,4097,65535,65536,262144,409600};
        legacy_defaults(c);gp_set_parameter(c,GP_GAIN_LO,values[i]);gp_set_parameter(c,GP_ADS_LO,values[5-i]);gp_set_parameter(c,GP_RETURN_MS,2000);c[GP_CURVE]=1;c[GP_FLAGS]=3;
        CHECK(gp_valid(c,sizeof(c)));CHECK(gp_parameter(c,GP_GAIN_LO)==values[i]);CHECK(encode_legacy_profile(c,wire,1)==GP_WIRE_BYTES);CHECK(gp_decode(wire,GP_WIRE_BYTES,decoded));CHECK(!memcmp(c,decoded,sizeof(c)));
     }
     gp_set_parameter(c,GP_GAIN_LO,409601);CHECK(!gp_valid(c,sizeof(c)));gp_set_parameter(c,GP_GAIN_LO,409600);gp_set_parameter(c,GP_RETURN_MS,2001);CHECK(!gp_valid(c,sizeof(c)));
    }
    /* Equal mouse velocity is continuous and equal across common report rates. */
    for(unsigned period=1;period<=8;period*=2){
        gp_defaults(c);c[GP_DEADZONE]=0;sync_legacy_response(c);CHECK(c[GP_MOUSE_SMOOTH]==8 && gp_required_api(c)==9);memset(&mapper,0,sizeof(mapper));memset(&in,0,sizeof(in));
        for(unsigned t=0;t<64;t++){in.dx=t%period==0?(int32_t)period:0;gp_map(&mapper,c,&in,t,r);if(t>=8)CHECK(axis(r+10)==160 && axis(r+12)==0);}
        in.dx=0;for(unsigned t=64;t<73;t++)gp_map(&mapper,c,&in,t,r);CHECK(axis(r+10)==0);
        in.keys[0]=0x1a;gp_map(&mapper,c,&in,74,r);CHECK(axis(r+8)==32767);
    }
    /* Optional smoothing may be disabled; no hidden extra window is imposed. */
    legacy_defaults(c);c[GP_DEADZONE]=0;memset(&mapper,0,sizeof(mapper));memset(&in,0,sizeof(in));in.dx=8;gp_map(&mapper,c,&in,1,r);CHECK(axis(r+10)==1280);in.dx=0;gp_map(&mapper,c,&in,2,r);CHECK(axis(r+10)==0);
    /* Physical stick limits remain in place when layouts swap. */
    gp_defaults(c);c[GP_LEFT_LIMIT]=50;c[GP_RIGHT_LIMIT]=25;memset(&mapper,0,sizeof(mapper));memset(&in,0,sizeof(in));in.keys[0]=0x1a;in.dx=0x7fffffff;
    gp_map(&mapper,c,&in,1,r);CHECK(axis(r+8)==16383 && axis(r+10)==8191);mapper.swapped=1;gp_map(&mapper,c,&in,2,r);CHECK(axis(r+6)==16383 && axis(r+12)==8191);
    /* A random cap is sampled once per push, stays stable, obeys fixed limits. */
    gp_defaults(c);c[GP_RANDOM_ENABLED]=1;c[GP_RANDOM_MIN]=60;c[GP_RANDOM_MAX]=80;memset(&mapper,0,sizeof(mapper));memset(&in,0,sizeof(in));
    for(unsigned push=0;push<16;push++){
        in.keys[0]=0;gp_map(&mapper,c,&in,100+push*10,r);in.keys[0]=0x1a;gp_map(&mapper,c,&in,101+push*10,r);const int16_t sample=axis(r+8);CHECK(sample>=19660 && sample<=26213);
        for(unsigned t=2;t<9;t++){gp_map(&mapper,c,&in,100+push*10+t,r);CHECK(axis(r+8)==sample);}
    }
    c[GP_LEFT_LIMIT]=40;gp_map(&mapper,c,&in,300,r);CHECK(axis(r+8)==13106);
    /* Random maximum belongs to the physical left stick, including swapped layouts. */
    for(unsigned swapped=0;swapped<2;swapped++){
        gp_defaults(c);c[GP_RANDOM_ENABLED]=1;c[GP_RANDOM_MIN]=60;c[GP_RANDOM_MAX]=80;c[GP_MOUSE_SMOOTH]=0;
        memset(&mapper,0,sizeof(mapper));memset(&in,0,sizeof(in));mapper.swapped=(uint8_t)swapped;in.keys[0]=0x1a;in.dx=0x7fffffff;
        gp_map(&mapper,c,&in,400+swapped,r);
        CHECK((swapped?axis(r+6):axis(r+8))>=19660 && (swapped?axis(r+6):axis(r+8))<=26213);
        {uint8_t reference[20],baseline[GP_CONFIG_BYTES];gp_mapper_t original={0};original.swapped=(uint8_t)swapped;memcpy(baseline,c,sizeof(c));baseline[GP_RANDOM_ENABLED]=0;
         gp_map(&original,baseline,&in,400+swapped,reference);CHECK((swapped?axis(r+12):axis(r+10))==(swapped?axis(reference+12):axis(reference+10)));}
        c[GP_RIGHT_LIMIT]=90;gp_map(&mapper,c,&in,402+swapped,r);CHECK((swapped?axis(r+12):axis(r+10))==29490);
        c[GP_RANDOM_ENABLED]=0;gp_map(&mapper,c,&in,404+swapped,r);CHECK((swapped?axis(r+12):axis(r+10))==29490);
    }
    gp_defaults(c);c[GP_RANDOM_ENABLED]=1;c[GP_RANDOM_MIN]=60;c[GP_RANDOM_MAX]=80;c[GP_LEFT_LIMIT]=40;
    {uint8_t wire[GP_WIRE_BYTES],decoded[GP_CONFIG_BYTES];
     gp_set_parameter(c,GP_GAIN_LO,409600);gp_set_parameter(c,GP_ADS_LO,65536);gp_set_parameter(c,GP_RETURN_MS,2000);c[GP_FLAGS]=3;c[GP_CURVE]=1;c[GP_RIGHT_LIMIT]=100;c[GP_MOUSE_SMOOTH]=15;c[GP_SWAP_MOUSE]=5;
     CHECK(encode_legacy_profile(c,wire,1)==GP_WIRE_BYTES && GP_WIRE_BYTES+1==64);CHECK(gp_decode(wire,sizeof(wire),decoded));CHECK(!memcmp(c,decoded,sizeof(c)));
     c[GP_RANDOM_MIN]=81;CHECK(!gp_valid(c,sizeof(c)));c[GP_RANDOM_MIN]=60;c[GP_LEFT_LIMIT]=101;CHECK(!gp_valid(c,sizeof(c)));
     for(unsigned n=0;n<128;n++){
        gp_defaults(c);c[GP_LEFT_LIMIT]=(uint8_t)(n%101);c[GP_RIGHT_LIMIT]=(uint8_t)((n*17)%101);c[GP_RANDOM_ENABLED]=n&1u;c[GP_RANDOM_MIN]=(uint8_t)(1+n%100);c[GP_RANDOM_MAX]=100;
        c[GP_MOUSE_SMOOTH]=n%16;c[GP_FLAGS]=n%4;c[GP_CURVE]=n%2;c[GP_SWAP_MOUSE]=n%8;c[GP_MOUSE_STICK]=n%2;c[GP_WALK_PERCENT]=(uint8_t)(1+n%100);c[GP_DEADZONE]=n%101;
        gp_set_parameter(c,GP_GAIN_LO,1+n*3000);gp_set_parameter(c,GP_ADS_LO,409600-n*2000);gp_set_parameter(c,GP_RETURN_MS,n*15);
        CHECK(encode_legacy_profile(c,wire,1)==GP_WIRE_BYTES);CHECK(gp_decode(wire,sizeof(wire),decoded));CHECK(!memcmp(c,decoded,sizeof(c)));
     }
    }
    printf("Independent gamepad mapping: %u checks, %u failures\n",checks,failures);return failures?1:0;
}
