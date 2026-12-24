#pragma once

#include "control/recovered_pid.h"
#include "mouse/aim_path.h"
#include "motion_feedback_window.h"
#include <array>

namespace runtime {

// All mutable feedback cursors and path histories are owned per algorithm.
// Every branch receives its own copy of successful-send facts. A switch keeps
// those facts for pending motion, but clears sampling clocks and curve state.
class PidRuntimeState {
    struct Branch {
        MotionFeedbackWindow feedback;
        boss::AimPathDriver path;
        bool maskX=false, maskY=false, pathEnabled=false;
        void resetComputed() {
            feedback.resetSampling(); path.reset();
            maskX=maskY=pathEnabled=false;
        }
    };
public:
    bool selectAlgorithm(int algorithm) {
        const int next=control::cleanPidAlgorithm(algorithm);
        if(next==algorithm_)return false;
        for(auto& branch:branches_)branch.resetComputed();
        algorithm_=next;
        return true;
    }
    void addMovement(MotionFeedbackWindow::Event event) {
        for(auto& branch:branches_)branch.feedback.add(event);
    }
    MotionFeedbackWindow& feedback() { return branches_[algorithm_].feedback; }
    boss::AimPathDriver& path() { return branches_[algorithm_].path; }
    bool& pathMaskX() { return branches_[algorithm_].maskX; }
    bool& pathMaskY() { return branches_[algorithm_].maskY; }
    bool& pathEnabled() { return branches_[algorithm_].pathEnabled; }
    void resetFeedback() {
        for(auto& branch:branches_)branch.feedback.reset();
    }
private:
    std::array<Branch,control::kPidAlgorithmCount> branches_;
    int algorithm_=int(control::PidAlgorithm::Classic);
};

} // namespace runtime
