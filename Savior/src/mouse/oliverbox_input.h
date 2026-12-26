#pragma once
#include "oliverbox_protocol.h"
#include <algorithm>

namespace mouse_driver::oliverbox {

class PhysicalInput {
public:
    bool requestDue(unsigned target,int64_t now) const {
        return target<2 && (!pending_[target] || now<requested_[target] || now-requested_[target]>200);
    }
    void expect(uint8_t target,uint8_t sequence,int64_t now) {
        if (target>1) return;
        expected_[target]=sequence;
        requested_[target]=now;
        pending_[target]=true;
    }

    void feed(std::span<const uint8_t> data,int64_t now) {
        for (uint8_t byte : data) {
            if (size_==0 && byte!=0xa5) continue;
            if (size_==1 && byte!=0x5c) {
                size_=byte==0xa5?1:0;
                continue;
            }
            frame_[size_++]=byte;
            if (size_==3 && frame_[2]>244) { size_=0; continue; }
            if (size_<3 || size_!=size_t(frame_[2])+7) continue;
            const auto expected=encode(frame_[3],frame_[4],std::span(frame_).subspan(5,frame_[2]));
            if (std::equal(frame_.begin(),frame_.begin()+size_,expected.bytes.begin())) accept(now);
            size_=0;
        }
    }

    bool replied(unsigned target,int64_t now) const {
        return target<2 && replied_[target] && now>=repliedAt_[target] && now-repliedAt_[target]<=200;
    }
    bool available(unsigned target,int64_t now) const {
        return target<2 && received_[target] && now>=seen_[target] && now-seen_[target]<=200;
    }
    int mouse(int button,int64_t now) const {
        if (button<1 || button>5 || !available(0,now) || !(flags_[0]&1)) return -1;
        return (buttons_>>(button-1))&1;
    }
    int key(int usage,int64_t now) const {
        if (usage<4 || usage>=256 || !available(1,now) || !(flags_[1]&2)) return -1;
        return (keys_[usage/8]>>(usage%8))&1;
    }

private:
    void accept(int64_t now) {
        if (frame_[4]!=0x34 || frame_[2]!=37 || frame_[5]>1) return;
        const auto target=frame_[5];
        if (!pending_[target] || frame_[3]!=expected_[target] ||
            now<requested_[target] || now-requested_[target]>200) return;
        pending_[target]=false;
        replied_[target]=true;
        repliedAt_[target]=now;
        if (frame_[6]!=1) return;
        received_[target]=true;
        seen_[target]=now;
        flags_[target]=frame_[7];
        if (target==0) buttons_=frame_[8];
        else std::copy_n(frame_.begin()+10,32,keys_.begin());
    }
    std::array<uint8_t,251> frame_{};
    size_t size_=0;
    std::array<uint8_t,2> expected_{},flags_{};
    std::array<int64_t,2> requested_{},seen_{},repliedAt_{};
    std::array<bool,2> pending_{},received_{},replied_{};
    uint8_t buttons_=0;
    std::array<uint8_t,32> keys_{};
};

}
