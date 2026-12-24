#include "kmnet_protocol.h"
#include <cassert>
#include <cstdio>
using namespace janus;
static std::vector<uint8_t> packet(uint32_t cmd,uint32_t random=0){
    std::vector<uint8_t> p;putU32(p,0x1A2B3C4D);putU32(p,random);putU32(p,42);putU32(p,cmd);return p;
}
int main(){
    constexpr uint32_t id=0x1A2B3C4D;
    auto p=packet(0xAF3C2828);auto d=decodeKmNet(p,id);
    assert(d.valid && d.sequence==42 && d.commands.empty());
    assert(!decodeKmNet(p,id+1).valid);p.resize(15);assert(!decodeKmNet(p,id).valid);
    p=packet(0xAEDE7345);putU32(p,3);putU32(p,uint32_t(-123));putU32(p,456);putU32(p,uint32_t(-2));p.resize(72);
    d=decodeKmNet(p,id);assert(d.valid && d.commands.size()==1);
    assert(d.commands[0].command==kCmdMouseRawFrame);
    const auto& m=d.commands[0].payload;assert(m.size()==8 && m[0]==3 && int16_t(getU16(m.data()+1))==-123 && int16_t(getU16(m.data()+3))==456 && int8_t(m[5])==-2);
    p[16]=32;assert(!decodeKmNet(p,id).valid);p[16]=0;p[27]=0x80;assert(!decodeKmNet(p,id).valid);
    p=packet(0x123C2C2F);p.resize(28);p[16]=2;p[18]=4;p[19]=4;p[20]=5;
    d=decodeKmNet(p,id);assert(d.valid && d.commands[0].payload==std::vector<uint8_t>({2,4,5,0,0,0,0}));
    for(unsigned n=18;n<25;n++)p[n]=static_cast<uint8_t>(n-14);assert(!decodeKmNet(p,id).valid);
    p.resize(29);assert(!decodeKmNet(p,id).valid);
    p=packet(0x23234343,0x0481);d=decodeKmNet(p,id);assert(d.valid && d.commands.size()==9);
    assert(d.commands[0].payload==std::vector<uint8_t>({1,1}));
    assert(d.commands[7].command==kCmdMaskAxis && d.commands[7].payload==std::vector<uint8_t>({8,1}));
    assert(d.commands[8].payload==std::vector<uint8_t>({4,1}));
    p=packet(0x23344343,0x0400);d=decodeKmNet(p,id);assert(d.valid && d.commands[8].payload==std::vector<uint8_t>({4,0}));
    assert(decodeKmNet(packet(0x27388020,0xAA552710),id).valid);
    assert(!decodeKmNet(packet(0xDEADBEEF),id).valid);
    assert(!decodeKmNet(packet(0x23234343,0x10000),id).valid);
    p=packet(0xAEDE7345);p.resize(1041);assert(!decodeKmNet(p,id).valid);
    puts("PASS: KMBOX NET headers, mouse/keyboard translation, six-key bounds, masks including wheel axis, monitor, UUID and malformed packets");
}
