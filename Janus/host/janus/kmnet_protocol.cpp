#include "kmnet_protocol.h"
#include <cstring>
namespace janus {
static uint32_t word(std::span<const uint8_t> b,size_t p){return uint32_t(b[p])|(uint32_t(b[p+1])<<8)|(uint32_t(b[p+2])<<16)|(uint32_t(b[p+3])<<24);}
KmTranslation decodeKmNet(std::span<const uint8_t> b,uint32_t uuid){
    KmTranslation r;if(b.size()<16 || b.size()>1040 || word(b,0)!=uuid)return r;
    r.random=word(b,4);r.sequence=word(b,8);r.command=word(b,12);
    switch(r.command){
    case 0xaf3c2828u:case 0x27388020u:r.valid=b.size()==16;return r;
    case 0xaede7345u:case 0x9823AE8Du:case 0x97a3AE8Du:case 0x238d8212u:case 0xffeead38u:{
        // Some clients omit the ten unused trajectory points. The actual
        // mouse state has the same 16-byte layout in both packet variants.
        if(b.size()!=32 && b.size()!=72)return r;
        const auto buttons=word(b,16);const auto x=static_cast<int32_t>(word(b,20)),y=static_cast<int32_t>(word(b,24)),w=static_cast<int32_t>(word(b,28));
        if(buttons>31 || x< -32768 || x>32767 || y< -32768 || y>32767 || w< -127 || w>127)return r;
        std::vector<uint8_t> p{static_cast<uint8_t>(buttons)};putU16(p,static_cast<uint16_t>(x));putU16(p,static_cast<uint16_t>(y));
        p.push_back(static_cast<uint8_t>(w));p.push_back(0);p.push_back(0);r.commands.push_back({kCmdMouseRawFrame,std::move(p)});break;
    }
    case 0x123c2c2fu:{
        if((b.size()!=24 && b.size()!=28) || b[17])return r;
        std::vector<uint8_t> p(7,0);p[0]=b[16];unsigned count=0;std::bitset<256> seen;
        for(size_t n=18;n<b.size();n++)if(b[n] && !seen[b[n]]){
            if(count==6 || b[n]<4 || b[n]>=0xE0)return r;seen[b[n]]=true;p[++count]=b[n];
        }
        r.commands.push_back({kCmdKeyAbs,std::move(p)});break;
    }
    case 0x23234343u:case 0x23344343u:{
        if(b.size()!=16 || (r.random&0xFFFF0000u))return r;
        const bool mask=r.command==0x23234343u;const auto key=static_cast<uint8_t>(r.random>>8);
        for(uint8_t n=0;n<5;n++)r.commands.push_back({kCmdMaskButton,{static_cast<uint8_t>(n+1),static_cast<uint8_t>((r.random>>n)&1)}});
        for(uint8_t n=0;n<3;n++)r.commands.push_back({kCmdMaskAxis,{static_cast<uint8_t>(n==2?8:n),static_cast<uint8_t>((r.random>>(n+5))&1)}});
        if(key)r.commands.push_back({kCmdMaskKey,{key,static_cast<uint8_t>(mask)}});
        break;
    }
    default:return r;
    }
    r.valid=true;return r;
}
}
