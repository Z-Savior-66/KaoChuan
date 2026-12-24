#include "janus/janus_proto.h"
#include <cassert>
#include <cstdio>
#include <cstring>
int axis(const uint8_t* p){return static_cast<int16_t>(janus::getU16(p));}
int main(){
    auto c=janus::defaultGamepad();uint8_t original[GP_RESPONSE_BYTES];gp_response_get(c.data(),0,original);
    assert(gp_required_api(c.data())==9);
    for(unsigned length:{GP_BASE_BYTES,GP_LEGACY_CONFIG_BYTES}){
        auto old=c;gp_set_parameter(old.data(),GP_GAIN_LO,733);gp_set_parameter(old.data(),GP_ADS_LO,221);old[GP_DEADZONE]=15;
        auto hex=janus::gamepadHex(old).substr(0,length*2);janus::GamepadConfig restored;
        assert(janus::gamepadFromHex(hex,restored));uint8_t a[12],b[12];gp_response_get(restored.data(),0,a);gp_response_get(restored.data(),1,b);assert(!memcmp(a,b,12));
        assert(gp_parameter(restored.data(),GP_GAIN_LO)==733);
    }
    unsigned cases=0;
    for(unsigned compensation:{0u,8u,60u,100u})for(unsigned curve=0;curve<2;curve++)for(unsigned smoothing:{0u,8u})for(unsigned flags=0;flags<4;flags++)for(unsigned ads=0;ads<2;ads++){
        c=janus::defaultGamepad();c[GP_SWAP_KEY]=0x41;
        uint8_t p[12];gp_response_get(c.data(),0,p);gp_response_set_parameter(p,GPR_GAIN,251);gp_response_set_parameter(p,GPR_ADS,71);
        gp_response_set_parameter(p,GPR_RETURN,100);p[GPR_DEADZONE]=static_cast<uint8_t>(compensation);p[GPR_CURVE]=curve;p[GPR_SMOOTH]=smoothing;p[GPR_FLAGS]=flags;
        assert(gp_response_set(c.data(),1,p));assert(gp_required_api(c.data())==10);
        auto ref=c;assert(gp_response_set(ref.data(),0,p));ref[GP_SWAP_KEY]=0;
        // Match the actual LT output, whose source changes with A/RT/X/LT.
        c[GP_KEYS+14]=6;ref[GP_KEYS+16]=6;
        gp_mapper_t switched{},normal{};gp_input_t input{};uint8_t a[20],b[20];
        input.switch_from_physical=1;input.switch_down=1;input.dx=10;input.dy=-7;if(ads)input.keys[0]=6;
        gp_map(&switched,c.data(),&input,100,a);assert(switched.swapped);
        input.switch_down=0;
        for(unsigned t=100;t<120;t++){
            if(t>100)gp_map(&switched,c.data(),&input,t,a);
            gp_map(&normal,ref.data(),&input,t,b);
            assert(axis(a+6)==axis(b+10) && axis(a+8)==axis(b+12));
            assert(!axis(a+10) && !axis(a+12));
        }
        gp_response_get(c.data(),0,p);assert(!memcmp(p,original,12));
        // No input from the previous layout is carried through the toggle.
        input={};input.switch_from_physical=1;input.switch_down=1;
        gp_map(&switched,c.data(),&input,130,a);assert(!switched.swapped);
        assert(!axis(a+6)&&!axis(a+8)&&!axis(a+10)&&!axis(a+12));
        input.switch_down=0;input.dx=10;input.dy=-7;gp_map(&switched,c.data(),&input,131,a);
        gp_mapper_t baseline{};gp_map(&baseline,c.data(),&input,131,b);assert(!memcmp(a,b,20));
        janus::GamepadConfig restored;assert(janus::gamepadFromHex(janus::gamepadHex(c),restored) && restored==c);
        cases++;
    }
    puts("Legacy response migration: 56/76-byte configurations retain original values and initialise an equal switched bank");
    uint8_t bounds[12];gp_response_get(c.data(),1,bounds);
    gp_response_set_parameter(bounds,GPR_GAIN,409600);gp_response_set_parameter(bounds,GPR_ADS,262144);gp_response_set_parameter(bounds,GPR_RETURN,2000);
    bounds[GPR_DEADZONE]=100;bounds[GPR_SMOOTH]=15;bounds[GPR_FLAGS]=3;bounds[GPR_CURVE]=1;
    assert(gp_response_valid(bounds) && gp_response_parameter(bounds,GPR_GAIN)==409600 && gp_response_parameter(bounds,GPR_ADS)==262144);
    assert(gp_response_set(c.data(),1,bounds));janus::GamepadConfig roundtrip;assert(janus::gamepadFromHex(janus::gamepadHex(c),roundtrip) && roundtrip==c);
    gp_response_set_parameter(bounds,GPR_GAIN,409601);assert(!gp_response_set(c.data(),1,bounds));
    gp_response_set_parameter(bounds,GPR_GAIN,0);assert(!gp_response_valid(bounds));
    printf("Independent response mapper: %u cases, ADS/gain/compensation/curve/smoothing/inversion/return, toggle and switch-back passed\n",cases);
}
