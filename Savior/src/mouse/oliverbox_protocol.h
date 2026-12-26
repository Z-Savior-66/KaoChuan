#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace mouse_driver::oliverbox {

struct Frame {
    std::array<uint8_t,251> bytes{};
    size_t size=0;
};

inline Frame encode(uint8_t sequence,uint8_t command,std::span<const uint8_t> payload) {
    Frame out;
    if (payload.size()>out.bytes.size()-7) return out;
    out.bytes[0]=0xa5;
    out.bytes[1]=0x5c;
    out.bytes[2]=static_cast<uint8_t>(payload.size());
    out.bytes[3]=sequence;
    out.bytes[4]=command;
    size_t end=5;
    for (uint8_t byte : payload) out.bytes[end++]=byte;
    uint16_t crc=0xffff;
    for (size_t i=2;i<end;++i) {
        crc^=out.bytes[i];
        for (int bit=0;bit<8;++bit) crc=uint16_t((crc>>1)^((crc&1)?0xa001:0));
    }
    out.bytes[end++]=static_cast<uint8_t>(crc);
    out.bytes[end++]=static_cast<uint8_t>(crc>>8);
    out.size=end;
    return out;
}

inline Frame autoMouse(uint8_t sequence,uint8_t buttons,int16_t x,int16_t y,int16_t wheel) {
    std::array<uint8_t,8> payload{0,buttons};
    const std::array axes{static_cast<uint16_t>(x),static_cast<uint16_t>(y),static_cast<uint16_t>(wheel)};
    for (size_t i=0;i<axes.size();++i) {
        payload[2+2*i]=static_cast<uint8_t>(axes[i]);
        payload[3+2*i]=static_cast<uint8_t>(axes[i]>>8);
    }
    return encode(sequence,0x39,payload);
}

inline Frame autoKeyboard(uint8_t sequence,uint8_t modifiers,std::span<const uint8_t> keys) {
    if (keys.size()>6) return {};
    std::array<uint8_t,9> payload{1,modifiers,static_cast<uint8_t>(keys.size())};
    for (size_t i=0;i<keys.size();++i) payload[i+3]=keys[i];
    return encode(sequence,0x3a,std::span(payload).first(3+keys.size()));
}

inline Frame maskMouse(uint8_t sequence,uint8_t mask8) {
    const std::array<uint8_t,2> payload{0x00,mask8};
    return encode(sequence,0x42,payload);
}

inline Frame maskKeyboardKey(uint8_t sequence,uint8_t hidUsage,bool enable) {
    const std::array<uint8_t,3> payload{0x01,static_cast<uint8_t>(enable?0x01:0x00),hidUsage};
    return encode(sequence,0x43,payload);
}

inline Frame maskKeyboardAll(uint8_t sequence,bool enable) {
    const std::array<uint8_t,2> payload{0x01,static_cast<uint8_t>(enable?0x02:0x03)};
    return encode(sequence,0x43,payload);
}

inline Frame maskKeyboardBitmap(uint8_t sequence,std::span<const uint8_t,32> bitmap) {
    std::array<uint8_t,34> payload{0x01,0x04};
    std::copy(bitmap.begin(),bitmap.end(),payload.begin()+2);
    return encode(sequence,0x43,payload);
}

inline bool controlStatusReply(std::span<const uint8_t> data,uint8_t sequence) {
    if (data.size()!=16 || data[0]!=0xa5 || data[1]!=0x5c || data[2]!=9 || data[3]!=sequence ||
        data[4]!=0x58 || data[5]!=2 || data[6]!=0x50 || data[7]!=0 || data[8]>1) return false;
    const auto expected=encode(sequence,0x58,data.subspan(5,9));
    return std::equal(data.begin(),data.end(),expected.bytes.begin());
}

}
