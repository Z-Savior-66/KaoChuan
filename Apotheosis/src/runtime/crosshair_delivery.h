#pragma once
#include "frame_crosshair.h"
#include <deque>

namespace runtime {
// A completed-result mailbox. The caller holds only its short metadata mutex;
// readers never join a search job or wait for a detector/CUDA workspace.
class CrosshairDelivery {
public:
    struct Entry { FrameCrosshair point; double computeMs=0; };
    void clear() { entries_.clear(); }
    void publish(FrameCrosshair point,double ms) {
        entries_.push_back({point,ms});
        while(entries_.size()>256)entries_.pop_front();
    }
    Entry read(FrameContext frame,int hotkey,bool strict,int cacheFrames) const {
        const Entry* newest=nullptr;
        for(const auto& entry:entries_) {
            const auto& p=entry.point;
            if(p.hotkey!=hotkey||p.frame.width!=frame.width||p.frame.height!=frame.height)continue;
            if(strict&&!p.sameFrame(frame))continue;
            if(!newest||p.frame.captured_ns>newest->point.frame.captured_ns||
                (p.frame.captured_ns==newest->point.frame.captured_ns&&p.frame.sequence>newest->point.frame.sequence))newest=&entry;
        }
        if(!newest)return {};
        if(strict||newest->point.valid||cacheFrames<=0)return *newest;
        const Entry* valid=nullptr;
        for(const auto& entry:entries_) {
            const auto& p=entry.point;const auto& last=newest->point.frame;
            if(!p.valid||p.hotkey!=hotkey||p.frame.width!=frame.width||p.frame.height!=frame.height||
               !p.frame.sequence||p.frame.sequence>last.sequence||
               last.sequence-p.frame.sequence>uint64_t(cacheFrames)||p.frame.captured_ns>last.captured_ns)continue;
            if(!valid||p.frame.sequence>valid->point.frame.sequence)valid=&entry;
        }
        return valid?*valid:*newest;
    }
private:
    std::deque<Entry> entries_;
};

inline std::optional<FrameCrosshair> mapAsyncCrosshair(const FrameCrosshair& point,
    FrameContext detection,int hotkey,int width,int height,bool optimized,int64_t nowNs,int maxAgeMs=20)
{
    if(!point.valid||point.hotkey!=hotkey||hotkey<0||point.optimized!=optimized||
       point.frame.width<=0||point.frame.height<=0||point.frame.width!=detection.width||
       point.frame.height!=detection.height||width<=0||height<=0||
       !std::isfinite(point.x)||!std::isfinite(point.y)||point.x<0||point.y<0||
       point.x>=point.frame.width||point.y>=point.frame.height||point.frame.captured_ns<=0||
       nowNs<point.frame.captured_ns||nowNs-point.frame.captured_ns>int64_t(maxAgeMs)*1000000)return {};
    auto mapped=point;
    mapped.x*=double(width)/point.frame.width;
    mapped.y*=double(height)/point.frame.height;
    return mapped;
}
} // namespace runtime
