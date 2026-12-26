#include "janus/janus_proto.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

unsigned checks=0;
void check(bool ok,const char* message){++checks;if(!ok){std::fprintf(stderr,"FAIL %s\n",message);std::exit(1);}}
void source(gp_input_t& in,uint8_t code){
    in={};if(code>=0xe0&&code<=0xe7)in.modifiers=uint8_t(1u<<(code-0xe0));
    else if(code>=GP_INPUT_MOUSE_LEFT&&code<GP_INPUT_WHEEL_UP)in.mouse=uint8_t(1u<<(code-GP_INPUT_MOUSE_LEFT));
    else if(code==GP_INPUT_WHEEL_UP||code==GP_INPUT_WHEEL_DOWN)in.wheel=code==GP_INPUT_WHEEL_UP?1:-1;
    else if(code==GP_INPUT_MOUSE_DOWN)in.dy=3;else in.keys[0]=code;
}
int main(){
    for(bool swapped:{false,true})for(unsigned mask=0;mask<8;++mask){
        auto c=janus::defaultGamepad();c[GP_KEYS+14]=4;c[GP_X_SECOND]=5;c[GP_X_THIRD]=6;
        c[GP_KEYS+15]=7;c[GP_KEYS+19]=8;c[GP_Y_THIRD]=9;
        gp_mapper_t m{};m.swapped=swapped;gp_input_t in{};uint8_t r[20];unsigned n=0;
        for(unsigned i=0;i<3;i++)if(mask&(1u<<i))in.keys[n++]=uint8_t(4+i);
        in.keys[n]=7;gp_map(&m,c.data(),&in,100,r);
        check(swapped?r[4]==(mask?255:0):bool(janus::getU16(r+2)&(1u<<14))==bool(mask),"any of X's three sources triggers X or switched LT");
        check(bool(janus::getU16(r+2)&(1u<<15)),"Y input remains independent from X");
        check(swapped?!(janus::getU16(r+2)&(1u<<14)):r[4]==0,"X does not emit the other layout's action");
    }
    for(bool swapped:{false,true}){
        auto c=janus::defaultGamepad();c[GP_KEYS+14]=4;c[GP_X_SECOND]=5;c[GP_X_THIRD]=6;gp_mapper_t m{};m.swapped=swapped;uint8_t r[20];
        for(unsigned mask:{7u,6u,4u,0u}){gp_input_t in{};unsigned n=0;for(unsigned i=0;i<3;i++)if(mask&(1u<<i))in.keys[n++]=uint8_t(4+i);
            gp_map(&m,c.data(),&in,100,r);check(swapped?r[4]==(mask?255:0):bool(janus::getU16(r+2)&(1u<<14))==bool(mask),"X stays pressed until all active sources release");}
    }
    for(uint8_t code:{uint8_t(4),uint8_t(0xe1),uint8_t(GP_INPUT_MOUSE_LEFT+3),uint8_t(GP_INPUT_WHEEL_UP),uint8_t(GP_INPUT_MOUSE_DOWN)})for(unsigned at:{GP_X_SECOND,GP_X_THIRD}){
        auto c=janus::defaultGamepad();c[GP_KEYS+14]=0;c[at]=code;gp_input_t in{};source(in,code);gp_mapper_t m{};uint8_t r[20];gp_map(&m,c.data(),&in,100,r);
        check(janus::getU16(r+2)&(1u<<14),"X added sources accept keyboard/modifier/mouse/wheel/motion");}
    for(bool start:{false,true})for(unsigned destination=0;destination<2;destination++)for(bool physical:{false,true}){
        auto c=janus::defaultGamepad();c[GP_FORCE_NORMAL]=0x3a;c[GP_FORCE_SWAPPED]=0x3b;c[GP_SWAP_KEY]=0x1e;c[GP_SWAP_DELAY]=200;
        gp_mapper_t m{};m.swapped=start;m.swap_pending=1;m.swap_target=!destination;m.swap_started_ms=0;m.swap_delay_ms=5000;
        gp_input_t in{};uint8_t r[20];if(physical){in.switch_from_physical=1;in.force_down=uint8_t(1u<<destination);}else in.keys[0]=uint8_t(0x3a+destination);
        for(unsigned tick:{100u,101u,102u}){gp_map(&m,c.data(),&in,tick,r);check(m.swapped==destination&&!m.swap_pending,"forced key immediately sets layout, cancels pending toggle and never flips on repeat");}
        in={};gp_map(&m,c.data(),&in,6000,r);check(m.swapped==destination,"forced layout persists after release without old delayed request");
        in.keys[0]=uint8_t(0x3a+destination);gp_map(&m,c.data(),&in,6001,r);check(m.swapped==destination,"pressing same forced key again is idempotent");
    }
    for(uint8_t code:{uint8_t(0xe1),uint8_t(GP_INPUT_MOUSE_LEFT+3),uint8_t(GP_INPUT_WHEEL_UP)}){
        auto c=janus::defaultGamepad();c[GP_FORCE_SWAPPED]=code;gp_input_t in{};source(in,code);gp_mapper_t m{};uint8_t r[20];gp_map(&m,c.data(),&in,100,r);
        check(m.swapped,"forced layout accepts modifier/mouse/wheel inputs");}
    {auto c=janus::defaultGamepad();c[GP_FORCE_NORMAL]=0x3a;c[GP_FORCE_SWAPPED]=0x3b;c[GP_SWAP_KEY]=0x1e;
        gp_mapper_t m{};m.swapped=1;gp_input_t in{};uint8_t r[20];in.keys[0]=0x3a;in.keys[1]=0x3b;in.keys[2]=0x1e;
        gp_map(&m,c.data(),&in,100,r);check(!m.swapped&&!m.swap_pending,"both forced keys choose normal and override ordinary toggle");
        in.keys[1]=0;gp_map(&m,c.data(),&in,101,r);check(!m.swapped,"holding forced normal suppresses toggle");
        in={};gp_map(&m,c.data(),&in,102,r);in.keys[0]=0x1e;gp_map(&m,c.data(),&in,103,r);check(m.swapped,"ordinary toggle still works after forced key releases");}
    {auto c=janus::defaultGamepad();c[GP_FORCE_SWAPPED]=4;gp_mapper_t m{};gp_input_t in{};uint8_t r[20];in.keys[0]=4;in.switch_from_physical=1;
        gp_map(&m,c.data(),&in,100,r);check(!m.swapped,"injected key never masquerades as physical force key");in.force_down=2;gp_map(&m,c.data(),&in,101,r);check(m.swapped,"physical force mask controls layout independently of injected input");}
    {auto c=janus::defaultGamepad();c[GP_FORCE_SWAPPED]=4;c[GP_KEYS+14]=5;c[GP_X_SECOND]=6;c[GP_X_THIRD]=7;gp_mapper_t m{};gp_input_t in{};uint8_t r[20];in.keys[0]=4;in.keys[1]=7;
        gp_map(&m,c.data(),&in,100,r);check(m.swapped&&r[4]==255&&!(janus::getU16(r+2)&(1u<<14)),"forced layout and X-third switched output take effect in same report");}
    for(unsigned at=GP_CONTROLS;at<GP_CONFIG_BYTES;at++){auto c=janus::defaultGamepad();c[at]=4;check(gp_required_api(c.data())==14,"each new field requires API14");c[at]=1;check(!gp_valid(c.data(),c.size()),"invalid control source rejected");}
    {auto c=janus::defaultGamepad();c[GP_FORCE_NORMAL]=GP_INPUT_MOUSE_DOWN;check(!gp_valid(c.data(),c.size()),"force keys reject motion direction");}
    for(unsigned length:{GP_BASE_BYTES,GP_LEGACY_CONFIG_BYTES,GP_RESPONSE_CONFIG_BYTES,GP_INPUT_CONFIG_BYTES,GP_UNIFORM_DELAY_CONFIG_BYTES,GP_DELAY_CONFIG_BYTES}){
        auto c=janus::defaultGamepad();c[GP_X_SECOND]=0x35;janus::GamepadConfig decoded{};check(janus::gamepadFromHex(janus::gamepadHex(c).substr(0,length*2),decoded),"old config accepted");
        check(decoded[GP_X_SECOND]==0x35,"legacy X second source is preserved by every migration");
        for(unsigned at=GP_CONTROLS;at<GP_CONFIG_BYTES;at++)check(decoded[at]==0,"old configs default X additions and force keys to unbound");}
    std::printf("PASS X triple sources and forced layouts: %u checks\n",checks);
}
