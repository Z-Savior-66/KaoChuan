#pragma once

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "config/config.h"

namespace runtime::ballistics {

inline std::atomic<bool> g_suspendBallisticForLiveFit{false};

struct FrameShiftSample {
    int64_t elapsedMs = 0;
    double dxPx = 0.0;
    double dyPx = 0.0;
    double response = 0.0;
    bool valid = false;
    bool anchoredDelta = false; // true when dxPx/dyPx is exact displacement since previous valid keyframe
};

struct LiveFitQuality {
    int minValidFrames = 6;
    double minValidRatio = 0.70;
    int maxConsecutiveInvalid = 4;
    double minMedianResponse = 0.12;
};

struct LiveFitSummary {
    std::vector<BallisticStep> steps;
    int totalFrames = 0;
    int validFrames = 0;
    int interpolatedFrames = 0;
    int maxConsecutiveInvalid = 0;
    double validRatio = 0.0;
    double medianResponse = 0.0;
    int durationMs = 0;
    double totalShiftX = 0.0;
    double totalShiftY = 0.0;
    double residualRmsCounts = 0.0;
    double maxStepDeltaCounts = 0.0;
    double fittedScaleX = 1.0;
    double fittedScaleY = 1.0;
    bool qualityOk = false;
    std::string rejectReason;
};

// Decide whether a new closed-loop pass regressed compared to the best previous pass.
inline bool isRefinementRegressed(double currentRms, double bestPreviousRms) {
    if (!(bestPreviousRms > 0.0) || !std::isfinite(bestPreviousRms) || !std::isfinite(currentRms))
        return false;
    return currentRms > bestPreviousRms * 1.15 + 1.5;
}

// Multi-region Sobel-edge phase-correlation tracker with keyframe anchoring.
// Designed for 60Hz–240Hz+ capture cards (including 640x640 hardware-cropped modes):
// 1. Evaluates keyframes at >= minIntervalMs (default 36ms, ~28Hz) so sub-pixel (0,0) lock
//    and intra-shot impulse-vs-recovery asymmetry at 120/240fps never invert the recoil sign.
// 2. Holds anchorEdges_ intact across transient muzzle-flash frames so the very next clean
//    frame (4–8ms later at 120/240fps) correlates against the pre-flash anchor and recovers
//    100% of the bullet-kick displacement instead of dropping the kick frame.
class MultiRegionShiftTracker {
public:
    explicit MultiRegionShiftTracker(int minIntervalMs = 36) : minIntervalMs_(std::max(0, minIntervalMs)) {}

    void setMinIntervalMs(int ms) { minIntervalMs_ = std::max(0, ms); }
    int minIntervalMs() const { return minIntervalMs_; }

    void reset() {
        prevEdges_.clear();
        hann_.clear();
        workW_ = workH_ = 0;
        invScale_ = 1.0;
        anchorMs_ = 0;
        missStreak_ = 0;
        hasPrev_ = false;
    }

    static std::array<cv::Rect, 4> makeRois(int w, int h) {
        auto mk = [&](double rx, double ry, double rw, double rh) {
            int x = std::clamp(int(std::round(rx * w)), 0, std::max(0, w - 16));
            int y = std::clamp(int(std::round(ry * h)), 0, std::max(0, h - 16));
            int cw = std::clamp(int(std::round(rw * w)), 16, w - x);
            int ch = std::clamp(int(std::round(rh * h)), 16, h - y);
            return cv::Rect(x, y, cw, ch);
        };
        // 4 peripheral background regions: avoids bottom 30% weapon model and center 24% muzzle flash.
        return {
            mk(0.04, 0.04, 0.34, 0.30),
            mk(0.62, 0.04, 0.34, 0.30),
            mk(0.04, 0.36, 0.30, 0.30),
            mk(0.66, 0.36, 0.30, 0.30),
        };
    }

    // Keyframe-strided entry point for high-FPS (60–240Hz+) live capture.
    // Returns true only when a keyframe sample (valid or sustained-blindout marker) is emitted.
    bool tryPushFrame(const cv::Mat& frame, int64_t elapsedMs, FrameShiftSample& out) {
        out = {};
        out.elapsedMs = elapsedMs;
        if (frame.empty() || frame.cols < 64 || frame.rows < 64) return false;

        if (hasPrev_ && minIntervalMs_ > 0 && (elapsedMs - anchorMs_) < minIntervalMs_) {
            return false;
        }
        return processFrameInternal(frame, elapsedMs, true, out);
    }

    // Immediate per-frame entry point (processes every frame without skipping interval,
    // while still holding anchor across invalid flash frames).
    FrameShiftSample pushFrame(const cv::Mat& frame, int64_t elapsedMs) {
        FrameShiftSample out;
        processFrameInternal(frame, elapsedMs, false, out);
        return out;
    }

private:
    bool processFrameInternal(const cv::Mat& frame, int64_t elapsedMs, bool skipTransientMiss, FrameShiftSample& out) {
        out = {};
        out.elapsedMs = elapsedMs;
        if (frame.empty() || frame.cols < 64 || frame.rows < 64) return false;

        cv::Mat gray;
        if (frame.channels() == 1) gray = frame;
        else if (frame.channels() == 3) cv::cvtColor(frame, gray, cv::COLOR_BGR2GRAY);
        else if (frame.channels() == 4) cv::cvtColor(frame, gray, cv::COLOR_BGRA2GRAY);
        else return false;

        // Keep 320x320 / 640x640 hardware-cropped frames at native resolution; only downscale >640w.
        constexpr int kTargetW = 640;
        cv::Mat small;
        double invScale = 1.0;
        if (gray.cols > kTargetW) {
            const double s = double(kTargetW) / double(gray.cols);
            invScale = 1.0 / s;
            cv::resize(gray, small, cv::Size(kTargetW, std::max(64, int(std::round(gray.rows * s)))),
                       0, 0, cv::INTER_AREA);
        } else {
            small = gray;
        }

        const int w = small.cols;
        const int h = small.rows;
        if (!hasPrev_ || w != workW_ || h != workH_) {
            workW_ = w;
            workH_ = h;
            invScale_ = invScale;
            rois_ = makeRois(w, h);
            hann_.resize(rois_.size());
            prevEdges_.resize(rois_.size());
            for (size_t i = 0; i < rois_.size(); ++i) {
                cv::createHanningWindow(hann_[i], rois_[i].size(), CV_32F);
                prevEdges_[i] = computeEdge(small(rois_[i]));
            }
            hasPrev_ = true;
            anchorMs_ = elapsedMs;
            missStreak_ = 0;
            out.valid = true;
            out.anchoredDelta = true;
            out.response = 1.0;
            return true;
        }

        struct Vote { double dx, dy, resp; };
        std::vector<Vote> votes;
        votes.reserve(rois_.size());

        std::vector<cv::Mat> currEdges(rois_.size());
        for (size_t i = 0; i < rois_.size(); ++i) {
            currEdges[i] = computeEdge(small(rois_[i]));
            double resp = 0.0;
            const cv::Point2d shift = cv::phaseCorrelate(prevEdges_[i], currEdges[i], hann_[i], &resp);
            const double maxJump = std::min(rois_[i].width, rois_[i].height) * 0.35;
            if (std::isfinite(shift.x) && std::isfinite(shift.y) && std::isfinite(resp) &&
                resp >= 0.07 && std::abs(shift.x) <= maxJump && std::abs(shift.y) <= maxJump) {
                votes.push_back({shift.x * invScale_, shift.y * invScale_, resp});
            }
        }

        if (votes.size() >= 2) {
            auto medianOf = [](std::vector<double> vals) {
                std::sort(vals.begin(), vals.end());
                const size_t mid = vals.size() / 2;
                return (vals.size() % 2 == 1) ? vals[mid] : 0.5 * (vals[mid - 1] + vals[mid]);
            };
            std::vector<double> xs, ys;
            xs.reserve(votes.size());
            ys.reserve(votes.size());
            for (const auto& v : votes) { xs.push_back(v.dx); ys.push_back(v.dy); }
            const double medX = medianOf(xs);
            const double medY = medianOf(ys);
            const double medMag = std::hypot(medX, medY);
            const double agreeTol = std::max(3.5 * invScale_, 0.35 * medMag);

            double wSum = 0.0, wxSum = 0.0, wySum = 0.0, respSum = 0.0;
            int inliers = 0;
            for (const auto& v : votes) {
                if (std::hypot(v.dx - medX, v.dy - medY) <= agreeTol) {
                    const double weight = std::max(0.05, v.resp);
                    wxSum += v.dx * weight;
                    wySum += v.dy * weight;
                    wSum += weight;
                    respSum += v.resp;
                    ++inliers;
                }
            }
            if (inliers >= 2 && wSum > 0.0) {
                out.dxPx = wxSum / wSum;
                out.dyPx = wySum / wSum;
                out.response = respSum / double(inliers);
                out.valid = true;
                out.anchoredDelta = true;
                prevEdges_ = std::move(currEdges);
                anchorMs_ = elapsedMs;
                missStreak_ = 0;
                return true;
            }
        } else if (votes.size() == 1 && votes[0].resp >= 0.16) {
            out.dxPx = votes[0].dx;
            out.dyPx = votes[0].dy;
            out.response = votes[0].resp;
            out.valid = true;
            out.anchoredDelta = true;
            prevEdges_ = std::move(currEdges);
            anchorMs_ = elapsedMs;
            missStreak_ = 0;
            return true;
        }

        // Transient muzzle flash or smoke: DO NOT overwrite prevEdges_ so the next clean frame
        // correlates directly against the pre-flash anchor and recovers full kick displacement!
        ++missStreak_;
        if (!skipTransientMiss) {
            if (missStreak_ >= 8) {
                prevEdges_ = std::move(currEdges);
                anchorMs_ = elapsedMs;
                missStreak_ = 0;
            }
            out.valid = false;
            return true;
        }
        if (missStreak_ >= 8 && (elapsedMs - anchorMs_) >= 140) {
            prevEdges_ = std::move(currEdges);
            anchorMs_ = elapsedMs;
            missStreak_ = 0;
            out.valid = false;
            return true;
        }
        return false;
    }

    static cv::Mat computeEdge(const cv::Mat& roiGray) {
        cv::Mat gx, gy, mag;
        cv::Sobel(roiGray, gx, CV_32F, 1, 0, 3);
        cv::Sobel(roiGray, gy, CV_32F, 0, 1, 3);
        mag = cv::abs(gx) + cv::abs(gy);
        cv::Scalar meanVal = cv::mean(mag);
        mag -= meanVal[0];
        return mag;
    }

    int minIntervalMs_ = 36;
    std::array<cv::Rect, 4> rois_{};
    std::vector<cv::Mat> hann_;
    std::vector<cv::Mat> prevEdges_;
    int workW_ = 0, workH_ = 0;
    double invScale_ = 1.0;
    int64_t anchorMs_ = 0;
    int missStreak_ = 0;
    bool hasPrev_ = false;
};

namespace detail {

// Zero-phase symmetric Gaussian low-pass filter on a uniform cumulative grid.
// Preserves endpoints (t=0 stays 0, t=end keeps total cumulative shift) so
// smoothing never introduces phase lag or shrinks total recoil compensation.
inline void zeroPhaseSmoothCumulative(std::vector<double>& c, int stepMs, double sigmaMs) {
    if (c.size() < 4 || sigmaMs <= 0.5) return;
    const double sigmaSteps = std::max(0.5, sigmaMs / double(std::max(1, stepMs)));
    const int radius = std::clamp(int(std::ceil(sigmaSteps * 2.5)), 1, 48);
    std::vector<double> kernel(size_t(radius * 2 + 1), 0.0);
    double kSum = 0.0;
    for (int k = -radius; k <= radius; ++k) {
        const double w = std::exp(-0.5 * double(k * k) / (sigmaSteps * sigmaSteps));
        kernel[size_t(k + radius)] = w;
        kSum += w;
    }
    for (double& w : kernel) w /= kSum;

    const int n = int(c.size()) - 1;
    std::vector<double> out(c.size(), 0.0);
    out[0] = c[0];
    out[size_t(n)] = c[size_t(n)];
    for (int i = 1; i < n; ++i) {
        double acc = 0.0;
        for (int k = -radius; k <= radius; ++k) {
            const int j = i + k;
            double v = 0.0;
            if (j < 0) {
                // Odd reflection around origin preserves initial slope without boundary lag.
                const int m = std::min(n, -j);
                v = 2.0 * c[0] - c[size_t(m)];
            } else if (j > n) {
                // Odd reflection around end preserves terminal slope and total displacement.
                const int m = std::max(0, 2 * n - j);
                v = 2.0 * c[size_t(n)] - c[size_t(m)];
            } else {
                v = c[size_t(j)];
            }
            acc += kernel[size_t(k + radius)] * v;
        }
        out[size_t(i)] = acc;
    }
    c.swap(out);
}

// Hampel median filter on per-frame velocity (counts/ms) to reject isolated
// muzzle-flash or phase-correlation spikes before cumulative integration.
inline void despikeVelocity(std::vector<double>& v) {
    if (v.size() < 5) return;
    std::vector<double> out = v;
    std::array<double, 5> win{};
    for (size_t i = 1; i < v.size(); ++i) {
        size_t count = 0;
        const size_t lo = (i > 2) ? i - 2 : 1;
        const size_t hi = std::min(v.size() - 1, i + 2);
        for (size_t j = lo; j <= hi; ++j) win[count++] = v[j];
        std::sort(win.begin(), win.begin() + ptrdiff_t(count));
        const double med = win[count / 2];
        std::array<double, 5> dev{};
        for (size_t j = 0; j < count; ++j) dev[j] = std::abs(win[j] - med);
        std::sort(dev.begin(), dev.begin() + ptrdiff_t(count));
        const double mad = dev[count / 2];
        // Threshold 1.40 counts/ms (~1400 counts/s) preserves real per-bullet recoil kicks
        // while rejecting impossible phase-correlation wraparound glitches (>40px single-frame jumps).
        const double limit = std::max(1.40, 4.5 * 1.4826 * mad);
        if (std::abs(v[i] - med) > limit) {
            out[i] = med;
        }
    }
    v.swap(out);
}

// Soft deadzone on residual velocity (counts/ms): ignores tiny random bullet
// spread jitter while smoothly preserving real systematic drift.
inline double softDeadzone(double v, double threshold) {
    if (std::abs(v) <= threshold) return 0.0;
    return (v > 0.0) ? (v - threshold) : (v + threshold);
}

// Emit quantized BallisticStep sequence from a smooth cumulative trajectory
// using cumulative error diffusion (exact total displacement, no +/-1 jitter).
inline std::vector<BallisticStep> quantizeCumulative(
    const std::vector<double>& sx, const std::vector<double>& sy,
    int stepMs, double* maxStepDeltaOut = nullptr) {
    std::vector<BallisticStep> steps;
    const int nSteps = int(sx.size()) - 1;
    if (nSteps < 1) return steps;
    int emittedX = 0, emittedY = 0;
    int pendingWait = 0;
    double maxDelta = 0.0;
    for (int i = 1; i <= nSteps; ++i) {
        const int targetX = int(std::round(sx[size_t(i)]));
        const int targetY = int(std::round(sy[size_t(i)]));
        const int ix = std::clamp(targetX - emittedX, -2048, 2048);
        const int iy = std::clamp(targetY - emittedY, -2048, 2048);
        emittedX += ix;
        emittedY += iy;
        pendingWait += stepMs;
        maxDelta = std::max(maxDelta, std::hypot(double(ix), double(iy)));
        if (ix != 0 || iy != 0 || i == nSteps) {
            steps.push_back(BallisticStep{pendingWait, ix, iy});
            pendingWait = 0;
        }
    }
    if (maxStepDeltaOut) *maxStepDeltaOut = maxDelta;
    return steps;
}

inline void buildCumulativeFromSteps(
    const std::vector<BallisticStep>& steps,
    std::vector<int>& ts, std::vector<double>& cx, std::vector<double>& cy) {
    ts.clear(); cx.clear(); cy.clear();
    ts.push_back(0); cx.push_back(0.0); cy.push_back(0.0);
    int t = 0;
    double x = 0.0, y = 0.0;
    for (const auto& s : steps) {
        t += std::max(1, s.waitMs);
        x += s.dx;
        y += s.dy;
        ts.push_back(t); cx.push_back(x); cy.push_back(y);
    }
}

inline void evalCumulative(
    const std::vector<int>& ts, const std::vector<double>& cx,
    const std::vector<double>& cy, double tMs, double& xo, double& yo) {
    if (ts.empty()) { xo = yo = 0.0; return; }
    if (tMs <= double(ts.front())) { xo = cx.front(); yo = cy.front(); return; }
    if (tMs >= double(ts.back())) { xo = cx.back(); yo = cy.back(); return; }
    auto it = std::lower_bound(ts.begin(), ts.end(), int(std::ceil(tMs)));
    if (it == ts.begin()) { xo = cx.front(); yo = cy.front(); return; }
    if (it == ts.end()) { xo = cx.back(); yo = cy.back(); return; }
    const size_t hi = size_t(it - ts.begin());
    const size_t lo = hi - 1;
    const double span = std::max(1.0, double(ts[hi] - ts[lo]));
    const double u = std::clamp((tMs - double(ts[lo])) / span, 0.0, 1.0);
    xo = cx[lo] + (cx[hi] - cx[lo]) * u;
    yo = cy[lo] + (cy[hi] - cy[lo]) * u;
}

// Convert raw recorded frame samples into a despiked, tail-trimmed cumulative
// trajectory on a uniform stepMs grid, enforcing explicit sampling quality gates.
inline bool sampleGridFromFrames(
    const std::vector<FrameShiftSample>& samples,
    double ffPxPerCountX, double ffPxPerCountY,
    int stepMs, double smoothSigmaMs,
    std::vector<double>& gxOut, std::vector<double>& gyOut,
    LiveFitSummary& metaOut,
    const LiveFitQuality& quality = {}) {
    metaOut.totalFrames = int(samples.size());
    metaOut.validFrames = 0;
    metaOut.interpolatedFrames = 0;
    metaOut.maxConsecutiveInvalid = 0;
    metaOut.validRatio = 0.0;
    metaOut.medianResponse = 0.0;
    metaOut.durationMs = 0;
    metaOut.totalShiftX = 0.0;
    metaOut.totalShiftY = 0.0;
    metaOut.qualityOk = false;
    metaOut.rejectReason.clear();
    if (samples.size() < 2) {
        metaOut.rejectReason = u8"有效采集帧数不足（请确认采集画面运行正常）";
        return false;
    }

    ffPxPerCountX = std::clamp(ffPxPerCountX, 0.02, 20.0);
    ffPxPerCountY = std::clamp(ffPxPerCountY, 0.02, 20.0);
    stepMs = std::clamp(stepMs, 1, 100);

    // Trim the last ~24ms when total duration > 240ms to drop release-key rebound frames.
    size_t useCount = samples.size();
    const int64_t t0 = samples.front().elapsedMs;
    const int64_t rawDur = std::max<int64_t>(0, samples.back().elapsedMs - t0);
    if (rawDur > 240) {
        const int64_t cutoff = samples.back().elapsedMs - 24;
        while (useCount > 4 && samples[useCount - 1].elapsedMs > cutoff) --useCount;
    }

    std::vector<int64_t> ts(useCount, 0);
    std::vector<double> dx(useCount, 0.0), dy(useCount, 0.0);
    std::vector<double> validResponses;
    validResponses.reserve(useCount);
    int curInvalidStreak = 0;
    for (size_t i = 1; i < useCount; ++i) {
        ts[i] = std::max(ts[i - 1], samples[i].elapsedMs - t0);
        if (samples[i].valid) {
            dx[i] = samples[i].dxPx;
            dy[i] = samples[i].dyPx;
            validResponses.push_back(samples[i].response);
            ++metaOut.validFrames;
            curInvalidStreak = 0;
        } else {
            ++metaOut.interpolatedFrames;
            ++curInvalidStreak;
            metaOut.maxConsecutiveInvalid = std::max(metaOut.maxConsecutiveInvalid, curInvalidStreak);
        }
    }

    const int measuredPairs = int(useCount) - 1;
    metaOut.validRatio = measuredPairs > 0 ? double(metaOut.validFrames) / double(measuredPairs) : 0.0;
    if (!validResponses.empty()) {
        std::sort(validResponses.begin(), validResponses.end());
        const size_t mid = validResponses.size() / 2;
        metaOut.medianResponse = (validResponses.size() % 2 == 1)
            ? validResponses[mid]
            : 0.5 * (validResponses[mid - 1] + validResponses[mid]);
    }

    // Hard quality gates: reject poor recordings instead of extrapolating noise.
    if (metaOut.validFrames < quality.minValidFrames) {
        metaOut.rejectReason = u8"有效帧数不足（至少需要 " + std::to_string(quality.minValidFrames) + u8" 帧有效位移）";
        return false;
    }
    if (metaOut.validRatio < quality.minValidRatio) {
        metaOut.rejectReason = u8"有效帧占比过低（" + std::to_string(int(std::round(metaOut.validRatio * 100.0))) +
            u8"% < " + std::to_string(int(std::round(quality.minValidRatio * 100.0))) + u8"%），请对准静止且有纹理的背景";
        return false;
    }
    if (metaOut.maxConsecutiveInvalid > quality.maxConsecutiveInvalid) {
        metaOut.rejectReason = u8"存在连续 " + std::to_string(metaOut.maxConsecutiveInvalid) +
            u8" 帧无效/遮挡（上限 " + std::to_string(quality.maxConsecutiveInvalid) + u8" 帧），已拒收避免插补失真";
        return false;
    }
    if (metaOut.medianResponse < quality.minMedianResponse) {
        metaOut.rejectReason = u8"背景相关度过低，请对准有清晰纹理/边框的静止墙面后重试";
        return false;
    }

    // Handle interior invalid gaps:
    // - If the next valid sample is an anchoredDelta (tracker held prevEdges_ across the gap),
    //   its dxPx/dyPx already equals the exact total shift across the entire gap -> split across
    //   the gap proportional to dt so zero displacement is lost or double-counted.
    // - Otherwise (unanchored synthetic samples), linearly interpolate between flanking valid frames.
    for (size_t i = 1; i < useCount; ) {
        if (samples[i].valid) { ++i; continue; }
        size_t gapStart = i;
        while (i < useCount && !samples[i].valid) ++i;
        const size_t gapEnd = i; // first valid after gap, or useCount
        const bool hasP = gapStart > 1 && samples[gapStart - 1].valid;
        const bool hasN = gapEnd < useCount && samples[gapEnd].valid;
        if (hasN && samples[gapEnd].anchoredDelta) {
            const int64_t tStart = (gapStart > 0) ? ts[gapStart - 1] : 0;
            const double spanMs = std::max(1.0, double(ts[gapEnd] - tStart));
            const double totDx = samples[gapEnd].dxPx;
            const double totDy = samples[gapEnd].dyPx;
            for (size_t k = gapStart; k <= gapEnd; ++k) {
                const double dt = std::max(0.0, double(ts[k] - ts[k - 1]));
                dx[k] = totDx * (dt / spanMs);
                dy[k] = totDy * (dt / spanMs);
            }
        } else if (hasP && hasN) {
            const size_t prev = gapStart - 1;
            const size_t next = gapEnd;
            for (size_t k = gapStart; k < gapEnd; ++k) {
                const double alpha = double(k - prev) / double(next - prev);
                dx[k] = dx[prev] + (dx[next] - dx[prev]) * alpha;
                dy[k] = dy[prev] + (dy[next] - dy[prev]) * alpha;
            }
        } else {
            for (size_t k = gapStart; k < gapEnd; ++k) {
                dx[k] = 0.0;
                dy[k] = 0.0;
            }
        }
    }

    // Despike frame velocities (counts/ms) before integrating to cumulative displacement.
    std::vector<double> vx(useCount, 0.0), vy(useCount, 0.0);
    for (size_t i = 1; i < useCount; ++i) {
        const double dt = std::max(1.0, double(ts[i] - ts[i - 1]));
        vx[i] = (dx[i] / ffPxPerCountX) / dt;
        vy[i] = (dy[i] / ffPxPerCountY) / dt;
    }
    despikeVelocity(vx);
    despikeVelocity(vy);

    std::vector<double> cumX(useCount, 0.0), cumY(useCount, 0.0);
    for (size_t i = 1; i < useCount; ++i) {
        const double dt = std::max(1.0, double(ts[i] - ts[i - 1]));
        cumX[i] = cumX[i - 1] + vx[i] * dt;
        cumY[i] = cumY[i - 1] + vy[i] * dt;
    }

    const int totalMs = int(ts.back());
    metaOut.durationMs = totalMs;
    metaOut.totalShiftX = cumX.back();
    metaOut.totalShiftY = cumY.back();
    if (totalMs < stepMs) {
        metaOut.rejectReason = u8"有效时长过短，请持续按住开火键更长时间";
        return false;
    }

    auto sampleAt = [&](double tMs, double& xOut, double& yOut) {
        auto it = std::lower_bound(ts.begin(), ts.end(), int64_t(std::ceil(tMs)));
        if (it == ts.begin()) { xOut = cumX.front(); yOut = cumY.front(); return; }
        if (it == ts.end()) { xOut = cumX.back(); yOut = cumY.back(); return; }
        const size_t hi = size_t(it - ts.begin());
        const size_t lo = hi - 1;
        const double span = std::max(1.0, double(ts[hi] - ts[lo]));
        const double u = std::clamp((tMs - double(ts[lo])) / span, 0.0, 1.0);
        xOut = cumX[lo] + (cumX[hi] - cumX[lo]) * u;
        yOut = cumY[lo] + (cumY[hi] - cumY[lo]) * u;
    };

    const int nSteps = std::max(1, totalMs / stepMs);
    gxOut.assign(size_t(nSteps + 1), 0.0);
    gyOut.assign(size_t(nSteps + 1), 0.0);
    for (int i = 1; i <= nSteps; ++i) sampleAt(double(i * stepMs), gxOut[size_t(i)], gyOut[size_t(i)]);

    zeroPhaseSmoothCumulative(gxOut, stepMs, smoothSigmaMs);
    zeroPhaseSmoothCumulative(gyOut, stepMs, smoothSigmaMs);
    metaOut.qualityOk = true;
    return true;
}

}  // namespace detail

// Build uniform-step BallisticStep sequence from recorded open-loop frame shifts.
// Uses consensus tracking, Hampel velocity despiking, release-tail trimming,
// and zero-phase Gaussian smoothing (~22ms sigma) for jitter-free output.
inline LiveFitSummary buildOpenLoopSteps(
    const std::vector<FrameShiftSample>& samples,
    double ffPxPerCountX, double ffPxPerCountY,
    int stepMs = 20) {
    LiveFitSummary out;
    stepMs = std::clamp(stepMs, 1, 100);
    std::vector<double> sx, sy;
    const double smoothSigmaMs = std::max(22.0, double(stepMs) * 2.2);
    if (!detail::sampleGridFromFrames(samples, ffPxPerCountX, ffPxPerCountY, stepMs, smoothSigmaMs, sx, sy, out))
        return out;

    // Auto-trim post-magazine auto-recovery drop: if the user kept holding fire after the
    // magazine ran empty, vertical recoil plunges back toward 0. Trim at the peak if the
    // tail drops by more than 25% of peak vertical recoil (matches Five Box solver).
    if (sy.size() >= 8) {
        size_t peakIdx = 0;
        double peakY = 0.0;
        for (size_t i = 1; i < sy.size(); ++i) {
            if (sy[i] > peakY) { peakY = sy[i]; peakIdx = i; }
        }
        if (peakY >= 30.0 && peakIdx >= 4 && peakIdx + 2 < sy.size()) {
            const double endY = sy.back();
            if (peakY - endY > peakY * 0.25) {
                sx.resize(peakIdx + 1);
                sy.resize(peakIdx + 1);
                out.durationMs = int(peakIdx) * stepMs;
                out.totalShiftX = sx.back();
                out.totalShiftY = sy.back();
            }
        }
    }

    out.steps = detail::quantizeCumulative(sx, sy, stepMs, &out.maxStepDeltaCounts);
    return out;
}

// Stable Iterative Learning Control (ILC) closed-loop refiner:
// 1. Compensates loop latency (lagMs, default 24ms) so residual error aligns in phase
//    with the control command that caused it (prevents phase-lag oscillation blowup).
// 2. Applies a wide zero-phase Q-filter (~34ms sigma) to the residual so random
//    shot spread and muzzle shake are never chased across passes.
// 3. Applies velocity soft-deadzone + trust-region step clamp to prevent wild jumps.
// 4. Applies a final zero-phase Q-filter (~18ms sigma) to the combined trajectory
//    so repeated passes monotonically converge instead of accumulating ripple.
inline LiveFitSummary refineClosedLoopSteps(
    const std::vector<BallisticStep>& baseSteps,
    const std::vector<FrameShiftSample>& residualSamples,
    double ffPxPerCountX, double ffPxPerCountY,
    double damping = 0.50, int stepMs = 20, int lagMs = 24) {
    if (baseSteps.empty()) {
        return buildOpenLoopSteps(residualSamples, ffPxPerCountX, ffPxPerCountY, stepMs);
    }
    LiveFitSummary out;
    stepMs = std::clamp(stepMs, 1, 100);
    damping = std::clamp(damping, 0.10, 0.85);
    lagMs = std::clamp(lagMs, 0, 80);

    // Smooth the residual trajectory strongly (Q-filter on residual error).
    std::vector<double> rGridX, rGridY;
    const double residualSigmaMs = std::max(34.0, double(stepMs) * 3.0);
    if (!detail::sampleGridFromFrames(residualSamples, ffPxPerCountX, ffPxPerCountY,
                                      stepMs, residualSigmaMs, rGridX, rGridY, out)) {
        return out;
    }

    // Build residual timestamp grid and apply soft deadzone + trust-region clamp
    // on residual velocity so tiny random spread and sudden hand jerks cannot destabilize ILC.
    const int rSteps = int(rGridX.size()) - 1;
    std::vector<int> rTs(size_t(rSteps + 1), 0);
    std::vector<double> rCleanX(size_t(rSteps + 1), 0.0), rCleanY(size_t(rSteps + 1), 0.0);
    constexpr double kDeadzoneCountsPerMs = 0.035;   // ~0.28 counts per 8ms step
    constexpr double kMaxResidualCountsPerMs = 2.50; // trust-region velocity clamp
    double rmsSqSum = 0.0;
    for (int i = 1; i <= rSteps; ++i) {
        rTs[size_t(i)] = i * stepMs;
        const double rawVx = (rGridX[size_t(i)] - rGridX[size_t(i - 1)]) / double(stepMs);
        const double rawVy = (rGridY[size_t(i)] - rGridY[size_t(i - 1)]) / double(stepMs);
        rmsSqSum += (rGridX[size_t(i)] * rGridX[size_t(i)] + rGridY[size_t(i)] * rGridY[size_t(i)]);
        const double cleanVx = std::clamp(detail::softDeadzone(rawVx, kDeadzoneCountsPerMs),
                                          -kMaxResidualCountsPerMs, kMaxResidualCountsPerMs);
        const double cleanVy = std::clamp(detail::softDeadzone(rawVy, kDeadzoneCountsPerMs),
                                          -kMaxResidualCountsPerMs, kMaxResidualCountsPerMs);
        rCleanX[size_t(i)] = rCleanX[size_t(i - 1)] + cleanVx * double(stepMs);
        rCleanY[size_t(i)] = rCleanY[size_t(i - 1)] + cleanVy * double(stepMs);
    }
    if (rSteps > 0) out.residualRmsCounts = std::sqrt(rmsSqSum / double(rSteps));

    std::vector<int> bTs;
    std::vector<double> bCx, bCy;
    detail::buildCumulativeFromSteps(baseSteps, bTs, bCx, bCy);

    // Keep base trajectory duration bounded: don't let an accidental long hold
    // during refinement append an unstable tail beyond base duration.
    const int baseDurationMs = bTs.back();
    const int residualDurationMs = rTs.back();
    const int totalMs = baseDurationMs > 0 ? baseDurationMs : residualDurationMs;
    const int nSteps = std::max(1, totalMs / stepMs);

    std::vector<double> combX(size_t(nSteps + 1), 0.0), combY(size_t(nSteps + 1), 0.0);
    // Align residual ahead by lagMs: error observed at (t + lagMs) was caused by command at t.
    double rLag0X = 0.0, rLag0Y = 0.0;
    detail::evalCumulative(rTs, rCleanX, rCleanY, double(lagMs), rLag0X, rLag0Y);

    for (int i = 1; i <= nSteps; ++i) {
        const double tMs = double(i * stepMs);
        double bx = 0.0, by = 0.0, rx = 0.0, ry = 0.0;
        detail::evalCumulative(bTs, bCx, bCy, tMs, bx, by);
        const double sampleT = std::min(double(residualDurationMs), tMs + double(lagMs));
        detail::evalCumulative(rTs, rCleanX, rCleanY, sampleT, rx, ry);
        // Subtract initial offset at t=lagMs so correction starts smoothly from 0 at t=0.
        const double corrX = rx - rLag0X;
        const double corrY = ry - rLag0Y;
        // Gently taper correction if the refinement burst ended earlier than baseDurationMs.
        double weight = 1.0;
        if (tMs > double(residualDurationMs)) {
            weight = 1.0; // constant offset hold (zero extra slope beyond measured burst)
        }
        combX[size_t(i)] = bx + damping * weight * corrX;
        combY[size_t(i)] = by + damping * weight * corrY;
    }

    // Final ILC Q-filter on combined trajectory: suppresses any high-frequency ripple
    // that could otherwise grow over repeated passes.
    const double finalSigmaMs = std::max(18.0, double(stepMs) * 1.8);
    detail::zeroPhaseSmoothCumulative(combX, stepMs, finalSigmaMs);
    detail::zeroPhaseSmoothCumulative(combY, stepMs, finalSigmaMs);

    out.durationMs = nSteps * stepMs;
    out.steps = detail::quantizeCumulative(combX, combY, stepMs, &out.maxStepDeltaCounts);
    return out;
}

// One-burst quick adaptation for a new optic magnification, sensitivity, or
// gunsmith build (改枪码) starting from an existing base curve (e.g. 1x):
// 1. Fits regularized least-squares global axis scales (scaleX, scaleY) from
//    the lag-aligned residual measured while firing with baseSteps active.
// 2. Applies damped ILC local refinement only to the post-scale shape residual.
// 3. Applies a final zero-phase Q-filter so a single burst adapts cleanly.
inline LiveFitSummary quickAdaptSteps(
    const std::vector<BallisticStep>& baseSteps,
    const std::vector<FrameShiftSample>& residualSamples,
    double ffPxPerCountX, double ffPxPerCountY,
    double localDamping = 0.45, int stepMs = 10, int lagMs = 24) {
    if (baseSteps.empty()) {
        return buildOpenLoopSteps(residualSamples, ffPxPerCountX, ffPxPerCountY, stepMs);
    }
    LiveFitSummary out;
    stepMs = std::clamp(stepMs, 1, 100);
    localDamping = std::clamp(localDamping, 0.10, 0.80);
    lagMs = std::clamp(lagMs, 0, 80);

    std::vector<double> rGridX, rGridY;
    const double residualSigmaMs = std::max(34.0, double(stepMs) * 3.0);
    if (!detail::sampleGridFromFrames(residualSamples, ffPxPerCountX, ffPxPerCountY,
                                      stepMs, residualSigmaMs, rGridX, rGridY, out)) {
        return out;
    }

    const int rSteps = int(rGridX.size()) - 1;
    std::vector<int> rTs(size_t(rSteps + 1), 0);
    double rawRmsSq = 0.0;
    for (int i = 1; i <= rSteps; ++i) {
        rTs[size_t(i)] = i * stepMs;
        rawRmsSq += (rGridX[size_t(i)] * rGridX[size_t(i)] + rGridY[size_t(i)] * rGridY[size_t(i)]);
    }
    if (rSteps > 0) out.residualRmsCounts = std::sqrt(rawRmsSq / double(rSteps));

    std::vector<int> bTs;
    std::vector<double> bCx, bCy;
    detail::buildCumulativeFromSteps(baseSteps, bTs, bCx, bCy);

    const int baseDurationMs = bTs.back();
    const int residualDurationMs = rTs.back();
    const int totalMs = baseDurationMs > 0 ? baseDurationMs : residualDurationMs;
    const int nSteps = std::max(1, totalMs / stepMs);
    const int measureSteps = std::max(1, std::min(nSteps, residualDurationMs / stepMs));

    double rLag0X = 0.0, rLag0Y = 0.0;
    detail::evalCumulative(rTs, rGridX, rGridY, double(lagMs), rLag0X, rLag0Y);

    // Stage 1: Regularized least-squares global scale (Sx, Sy) on smoothed (un-deadzoned) residual.
    double sumBBx = 0.0, sumBRx = 0.0, sumBBy = 0.0, sumBRy = 0.0;
    for (int i = 1; i <= measureSteps; ++i) {
        const double tMs = double(i * stepMs);
        double bx = 0.0, by = 0.0, rx = 0.0, ry = 0.0;
        detail::evalCumulative(bTs, bCx, bCy, tMs, bx, by);
        const double sampleT = std::min(double(residualDurationMs), tMs + double(lagMs));
        detail::evalCumulative(rTs, rGridX, rGridY, sampleT, rx, ry);
        const double corrX = rx - rLag0X;
        const double corrY = ry - rLag0Y;
        sumBBx += bx * bx;
        sumBRx += bx * corrX;
        sumBBy += by * by;
        sumBRy += by * corrY;
    }
    // Regularization (~10 counts RMS prior) prevents noise blowup when an axis has near-zero base recoil.
    const double reg = 100.0 * double(measureSteps);
    const double scaleX = std::clamp(1.0 + sumBRx / (sumBBx + reg), 0.25, 3.50);
    const double scaleY = std::clamp(1.0 + sumBRy / (sumBBy + reg), 0.25, 3.50);
    out.fittedScaleX = scaleX;
    out.fittedScaleY = scaleY;

    // Stage 2: Apply soft-deadzone + trust-region clamp only to the post-scale local shape residual.
    constexpr double kDeadzoneCountsPerMs = 0.035;
    constexpr double kMaxLocalCountsPerMs = 2.50;
    std::vector<double> combX(size_t(nSteps + 1), 0.0), combY(size_t(nSteps + 1), 0.0);
    double prevRawLocalX = 0.0, prevRawLocalY = 0.0;
    double cleanLocalX = 0.0, cleanLocalY = 0.0;
    for (int i = 1; i <= nSteps; ++i) {
        const double tMs = double(i * stepMs);
        double bx = 0.0, by = 0.0;
        detail::evalCumulative(bTs, bCx, bCy, tMs, bx, by);
        if (i <= measureSteps) {
            double rx = 0.0, ry = 0.0;
            const double sampleT = std::min(double(residualDurationMs), tMs + double(lagMs));
            detail::evalCumulative(rTs, rGridX, rGridY, sampleT, rx, ry);
            const double rawLocalX = (rx - rLag0X) - (scaleX - 1.0) * bx;
            const double rawLocalY = (ry - rLag0Y) - (scaleY - 1.0) * by;
            const double vx = (rawLocalX - prevRawLocalX) / double(stepMs);
            const double vy = (rawLocalY - prevRawLocalY) / double(stepMs);
            prevRawLocalX = rawLocalX;
            prevRawLocalY = rawLocalY;
            cleanLocalX += std::clamp(detail::softDeadzone(vx, kDeadzoneCountsPerMs),
                                      -kMaxLocalCountsPerMs, kMaxLocalCountsPerMs) * double(stepMs);
            cleanLocalY += std::clamp(detail::softDeadzone(vy, kDeadzoneCountsPerMs),
                                      -kMaxLocalCountsPerMs, kMaxLocalCountsPerMs) * double(stepMs);
        }
        combX[size_t(i)] = scaleX * bx + localDamping * cleanLocalX;
        combY[size_t(i)] = scaleY * by + localDamping * cleanLocalY;
    }

    const double finalSigmaMs = std::max(18.0, double(stepMs) * 1.8);
    detail::zeroPhaseSmoothCumulative(combX, stepMs, finalSigmaMs);
    detail::zeroPhaseSmoothCumulative(combY, stepMs, finalSigmaMs);

    out.durationMs = nSteps * stepMs;
    out.steps = detail::quantizeCumulative(combX, combY, stepMs, &out.maxStepDeltaCounts);
    return out;
}

}  // namespace runtime::ballistics
