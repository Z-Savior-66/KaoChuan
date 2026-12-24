#pragma once
#include "frame_crosshair.h"
#include <future>
#include <memory>
#include <vector>

namespace runtime {
// Registry operations require the caller's short metadata lock. Completion and
// waiting happen outside that lock; another image never blocks this image.
class CrosshairJobs {
public:
    struct Job {
        FrameContext frame;
        int hotkey;
        uint64_t generation;
        std::promise<FrameCrosshair> completion;
        std::shared_future<FrameCrosshair> result=completion.get_future().share();
        double computeMs=0;
    };
    std::shared_ptr<Job> find(const FrameContext& frame,int hotkey) const {
        if(!frame.sequence&&!frame.captured_ns)return {};
        for(const auto& job:jobs_)
            if(job->generation==generation_&&job->hotkey==hotkey&&
               FrameCrosshair{job->frame}.sameFrame(frame))return job;
        return {};
    }
    std::shared_ptr<Job> create(FrameContext frame,int hotkey) {
        auto job=std::make_shared<Job>();job->frame=frame;job->hotkey=hotkey;job->generation=generation_;
        jobs_.push_back(job);return job;
    }
    bool current(const Job& job) const {return job.generation==generation_;}
    void erase(const std::shared_ptr<Job>& job) {std::erase(jobs_,job);}
    void reset() {++generation_;jobs_.clear();}
private:
    uint64_t generation_=0;
    std::vector<std::shared_ptr<Job>> jobs_;
};
}
