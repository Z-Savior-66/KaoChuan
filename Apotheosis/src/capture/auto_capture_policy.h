#pragma once
#include "control/types.h"
#include "runtime/frame_context.h"
#include <algorithm>
#include <atomic>
#include <deque>
#include <mutex>
#include <optional>
#include <vector>

namespace AutoCapture {
struct Policy {
    bool enabled=false, triggerOnly=false, anyDetection=false, useHigh=true, useLow=false;
    float high=.85f, low=.3f;
    bool aimOnly=false, onDetection=true;
    float minConf=0.10f, maxConf=0.50f;
    bool accepts(bool fresh, bool force, bool confirmedTrigger,
                 size_t detectionCount, const std::vector<float>& confidences, bool aimActive=false) const {
        if (!enabled) return false;
        // 强制按键采集、自动扳机采集、瞄准热键采集均不看置信度
        if (force || (triggerOnly && confirmedTrigger) || (aimOnly && aimActive)) return true;
        if (!onDetection || !fresh || detectionCount == 0) return false;
        if (anyDetection) return true;
        // 仅针对「识别到目标时采集」：按 [minConf, maxConf] 置信度区间筛选，
        // 若帧内最高置信度超过 maxConf（高置信重复图）或低于 minConf（噪点）则跳过。
        const float lo = std::min(minConf, maxConf);
        const float hi = std::max(minConf, maxConf);
        float best = -1.0f;
        for (float c : confidences) {
            if (c > best) best = c;
        }
        return best >= lo && best <= hi;
    }
};
struct TriggerSample {
    runtime::FrameContext context;
    std::vector<control::Candidate> detections;
    int firingClass = -1;
};
// This mailbox preserves the firing frame and its labels across the race between
// inference publication, the aim worker and the asynchronous image writer.
class TriggerSamples {
public:
    bool pending() const { return pending_.load(std::memory_order_acquire); }
    void push(TriggerSample sample) {
        if (!sample.context.sequence && sample.context.captured_ns <= 0) return;
        std::lock_guard lock(mutex_);
        if (samples_.size() >= 16) samples_.pop_front();
        samples_.push_back(std::move(sample)); pending_.store(true, std::memory_order_release);
    }
    std::optional<TriggerSample> pop() {
        std::lock_guard lock(mutex_);
        if (samples_.empty()) return {};
        auto result=std::move(samples_.front()); samples_.pop_front();
        pending_.store(!samples_.empty(), std::memory_order_release); return result;
    }
    void clear() {
        std::lock_guard lock(mutex_); samples_.clear(); pending_.store(false, std::memory_order_release);
    }
private:
    mutable std::mutex mutex_;
    std::deque<TriggerSample> samples_;
    std::atomic<bool> pending_{false};
};
} // namespace AutoCapture
