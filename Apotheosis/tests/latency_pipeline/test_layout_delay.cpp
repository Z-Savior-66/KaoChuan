#include "janus/janus_proto.h"
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
unsigned checks=0;
void check(bool ok,const char* message){++checks;if(!ok){std::fprintf(stderr,"FAIL %s\n",message);std::exit(1);}}
void delay(janus::GamepadConfig& c,unsigned slot,unsigned value){c[GP_SWAP_DELAY+2*slot]=uint8_t(value);c[GP_SWAP_DELAY+2*slot+1]=uint8_t(value>>8);}
void press(gp_input_t& in,unsigned slot,bool physical){in={};if(physical){in.switch_from_physical=1;in.switch_down=uint8_t(1u<<slot);}else if(slot==0)in.keys[0]=0x1e;else if(slot<5)in.keys[0]=uint8_t(4+slot);else if(slot==5)in.mouse=8;else in.wheel=slot==6?1:-1;}
void release(gp_input_t& in,bool physical){in={};in.switch_from_physical=physical;}
int main(){
    auto c=janus::defaultGamepad();c[GP_SWAP_KEY]=0x1e;
    for(unsigned i=0;i<4;i++)c[GP_SWITCH_INPUTS+i]=uint8_t(5+i);
    c[GP_SWITCH_INPUTS+4]=GP_INPUT_MOUSE_LEFT+3;c[GP_SWITCH_INPUTS+5]=GP_INPUT_WHEEL_UP;c[GP_SWITCH_INPUTS+6]=GP_INPUT_WHEEL_DOWN;
    for(unsigned slot=0;slot<8;slot++)for(unsigned wait:{0u,1u,100u,5000u})for(uint32_t start:{100u,UINT32_MAX-40u})for(bool physical:{false,true}){
        auto config=c;for(unsigned i=0;i<8;i++)delay(config,i,(i+1)*77);delay(config,slot,wait);
        check(gp_valid(config.data(),config.size()),"all per-key values valid");check(gp_required_api(config.data())==13,"different values require API13");
        gp_mapper_t m{};gp_input_t in{};uint8_t report[GP_REPORT_BYTES];press(in,slot,physical);
        if(!physical)check(gp_switch_mask(config.data(),&in)==(1u<<slot),"keyboard/mouse/wheel identifies exact slot");
        gp_map(&m,config.data(),&in,start,report);check(m.swapped==(wait==0),"selected slot uses own delay");
        if(wait){gp_map(&m,config.data(),&in,start+wait-1,report);check(!m.swapped,"no early switch or held-key restart");}
        release(in,physical);gp_map(&m,config.data(),&in,start+wait,report);check(m.swapped&&!m.swap_pending,"release and clock wrap retain requested switch");
        press(in,slot,physical);gp_map(&m,config.data(),&in,start+wait+10,report);release(in,physical);
        gp_map(&m,config.data(),&in,start+wait+10+wait,report);check(!m.swapped,"same key switches back using own delay");
    }
    for(unsigned first=0;first<8;first++)for(unsigned second=0;second<8;second++)if(first!=second){
        auto config=c;delay(config,first,400);delay(config,second,100);
        gp_mapper_t m{};gp_input_t in{};uint8_t report[GP_REPORT_BYTES];in.switch_from_physical=1;in.switch_down=uint8_t(1u<<first);
        gp_map(&m,config.data(),&in,100,report);in.switch_down|=uint8_t(1u<<second);gp_map(&m,config.data(),&in,120,report);
        check(m.swap_source==second&&m.swap_pending&&m.swap_delay_ms==100,"another edge selects own delay while first held");
        in.switch_down=0;gp_map(&m,config.data(),&in,219,report);check(!m.swapped,"replacement cannot fire early");
        gp_map(&m,config.data(),&in,220,report);check(m.swapped,"replacement fires on second-key deadline");
        gp_map(&m,config.data(),&in,500,report);check(m.swapped,"replaced request cannot fire later");
    }
    for(unsigned slot=0;slot<8;slot++){
        auto config=c;delay(config,slot,100);gp_mapper_t m{};gp_input_t in{};uint8_t report[GP_REPORT_BYTES];
        press(in,slot,true);gp_map(&m,config.data(),&in,100,report);release(in,true);gp_map(&m,config.data(),&in,120,report);
        press(in,slot,true);gp_map(&m,config.data(),&in,140,report);check(!m.swap_pending,"same-key repress cancels own request");
        release(in,true);gp_map(&m,config.data(),&in,500,report);check(!m.swapped,"cancelled key never changes layout");
    }
    {auto config=c;delay(config,0,100);delay(config,1,200);gp_mapper_t m{};gp_input_t in{};uint8_t r[20];
        in.switch_from_physical=1;in.switch_down=3;gp_map(&m,config.data(),&in,100,r);check(m.swap_source==0,"simultaneous switches use list priority");}
    {auto config=c;config[GP_SWITCH_INPUTS]=config[GP_SWAP_KEY];gp_input_t in{};in.keys[0]=0x1e;gp_mapper_t m{};uint8_t r[20];
        gp_map(&m,config.data(),&in,100,r);check(m.swapped,"duplicate binding toggles once");gp_map(&m,config.data(),&in,101,r);check(m.swapped,"duplicate held binding never repeats");}
    {auto config=c;delay(config,0,100);gp_mapper_t m{};gp_input_t in{};uint8_t before[20],actual[20],expected[20];
        in.mouse=1;gp_mapper_t original{};auto reference=config;reference[GP_SWAP_KEY]=0;for(unsigned i=0;i<7;i++)reference[GP_SWITCH_INPUTS+i]=0;
        gp_map(&original,reference.data(),&in,100,before);in.switch_from_physical=1;in.switch_down=1;gp_map(&m,config.data(),&in,100,actual);
        check(!std::memcmp(before,actual,20),"original output remains before deadline");in.switch_down=0;gp_map(&m,config.data(),&in,200,actual);
        gp_mapper_t swapped{};swapped.swapped=1;in.switch_from_physical=0;gp_map(&swapped,reference.data(),&in,200,expected);
        check(!std::memcmp(actual,expected,20)&&std::memcmp(actual,before,20),"HID mapping changes exactly at deadline");}
    for(unsigned length:{GP_BASE_BYTES,GP_LEGACY_CONFIG_BYTES,GP_RESPONSE_CONFIG_BYTES,GP_INPUT_CONFIG_BYTES,GP_UNIFORM_DELAY_CONFIG_BYTES}){
        auto old=c;delay(old,0,length==GP_UNIFORM_DELAY_CONFIG_BYTES?321:0);janus::GamepadConfig migrated{};
        check(janus::gamepadFromHex(janus::gamepadHex(old).substr(0,length*2),migrated),"old hex migration");
        for(unsigned i=0;i<8;i++)check(janus::getU16(migrated.data()+GP_SWAP_DELAY+2*i)==(length==GP_UNIFORM_DELAY_CONFIG_BYTES?321:0),"uniform delay migrates to all slots, older settings stay zero");
    }
    for(unsigned slot=0;slot<8;slot++){auto bad=c;delay(bad,slot,5001);check(!gp_valid(bad.data(),bad.size()),"every delay validates upper bound");}
    std::printf("PASS per-key layout delay: %u checks across 8 switches, independent edges, HID timing and migration\n",checks);
}
