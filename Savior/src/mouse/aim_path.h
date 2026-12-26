#ifndef MOUSE_AIM_PATH_H
#define MOUSE_AIM_PATH_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <random>
#include <utility>
#include <vector>

#include "neural_curve.h"

namespace boss
{

class AimPathDriver
{
public:
    enum class Mode : int
    {
        Linear = 0,
        Bezier = 1,
        Custom = 2,
        WindMouse = 3,
        Random = 5,
    };

    static constexpr int kCustomSamples = 32768;
    static constexpr int kWindSamples = 256;
    static constexpr int kWindMaxSteps = 4096;

    struct Params
    {
        Mode  mode = Mode::Linear;
        double strength = 0.25;

        double cx1 = 0.30, cy1 = 0.00;
        double cx2 = 0.70, cy2 = 0.00;
        double random_amplitude = 0.12;

        std::shared_ptr<const std::vector<float>> custom_samples;
        bool neural_enabled = false;
        std::array<float, 25> neural_weights{};

        double wind_gravity    = 5.0;
        double wind_wind       = 2.0;
        double wind_step       = 10.0;
        double wind_distance   = 8.0;
        double wind_threshold_px = 10.0;

        double reanchor_px = 40.0;
        double pixels_per_count_x = 0.91;
        double pixels_per_count_y = 0.91;
    };

    struct Result
    {
        double move_x = 0;
        double move_y = 0;
    };

    void configure(const Params& p)
    {
        const bool shape_changed =
            p.mode != p_.mode ||
            p.strength != p_.strength ||
            p.pixels_per_count_x != p_.pixels_per_count_x ||
            p.pixels_per_count_y != p_.pixels_per_count_y ||
            p.cx1 != p_.cx1 || p.cy1 != p_.cy1 ||
            p.cx2 != p_.cx2 || p.cy2 != p_.cy2 ||
            p.random_amplitude != p_.random_amplitude ||
            p.custom_samples != p_.custom_samples ||
            p.neural_enabled != p_.neural_enabled ||
            p.neural_weights != p_.neural_weights ||
            p.wind_gravity != p_.wind_gravity ||
            p.wind_wind != p_.wind_wind ||
            p.wind_step != p_.wind_step ||
            p.wind_distance != p_.wind_distance;
        if (shape_changed)
            reset();
        p_ = p;
    }

    void reset()
    {
        engaged_ = false;
        last_id_ = -1;
        progress_ = 0.0;
        reference_length_ = 1.0;
        axis_x_ = 1.0;
        axis_y_ = 0.0;
        completed_ = false;
        carry_x_ = carry_y_ = 0.0;
        wind_profile_.clear();
    }

    void applyMove(int dx, int dy)
    {
        (void)dx;
        (void)dy;
    }

    Result step(double aim_x, double aim_y,
                double cur_x, double cur_y,
                double  , int target_id,
                double base_dx, double base_dy,
                double settle_radius_px = 0.0)
    {
        const Result base{base_dx, base_dy};
        if (p_.mode == Mode::Linear || !(p_.strength > 0.0)) return base;
        if (p_.mode == Mode::Custom && !p_.neural_enabled &&
            (!p_.custom_samples || p_.custom_samples->size() < 2)) return base;
        if (p_.mode == Mode::Bezier && p_.cy1 == 0.0 && p_.cy2 == 0.0) return base;

        const double screen_err_x = aim_x - cur_x;
        const double screen_err_y = aim_y - cur_y;
        const double screen_err_mag = std::hypot(screen_err_x, screen_err_y);

        if (p_.mode == Mode::WindMouse)
        {
            const double gate = std::max(0.0, p_.wind_threshold_px);
            if (std::abs(screen_err_x) <= gate && std::abs(screen_err_y) <= gate)
            {
                engaged_ = false;
                wind_profile_.clear();
                completed_ = false;
                carry_x_ = carry_y_ = 0.0;
                return base;
            }
        }

        const bool id_changed = (target_id >= 0 && target_id != last_id_);
        if (!engaged_ || id_changed)
        {
            engaged_ = true;
            last_id_ = target_id;
            progress_ = 0.0;
            reference_length_ = std::max(1.0, screen_err_mag);
            if (screen_err_mag > 1e-6)
            {
                axis_x_ = screen_err_x / screen_err_mag;
                axis_y_ = screen_err_y / screen_err_mag;
            }
            completed_ = false;
            carry_x_ = carry_y_ = 0.0;
            if (p_.mode == Mode::WindMouse)
                build_wind_profile(reference_length_, target_id);
            if (p_.mode == Mode::Random) {
                const auto unit=[this]{rng_^=rng_<<13;rng_^=rng_>>17;rng_^=rng_<<5;return double(rng_)/4294967296.;};
                const double amplitude=std::isfinite(p_.random_amplitude)?std::clamp(p_.random_amplitude,0.,.5):.12;
                const double side=unit()<.5?-1.:1.;
                randomCx1_=.15+unit()*.25;randomCx2_=.6+unit()*.25;
                randomCy1_=side*amplitude*(.25+unit()*.75);
                randomCy2_=side*amplitude*(.25+unit()*.75);
            }
        }
        last_id_ = target_id;

        const double base_mag = std::hypot(base_dx, base_dy);
        if (completed_ || base_mag < 1e-9) return base;
        if (screen_err_mag <= std::max(1.0, settle_radius_px))
        {
            completed_ = true;
            carry_x_ = carry_y_ = 0.0;
            return base;
        }

        // Work in screen pixels, then convert back to device counts. Advancing
        // by observed forward progress avoids restarting a curve during final
        // corrections and avoids speeding its phase up with unobserved sends.
        const double px = std::isfinite(p_.pixels_per_count_x)
            ? std::max(0.001, p_.pixels_per_count_x) : 0.91;
        const double py = std::isfinite(p_.pixels_per_count_y)
            ? std::max(0.001, p_.pixels_per_count_y) : 0.91;
        const double remaining = screen_err_x * axis_x_ + screen_err_y * axis_y_;
        progress_ = std::max(progress_, clamp01(1.0 - remaining / reference_length_));
        if (progress_ >= 1.0 - 1e-9) {
            completed_ = true; carry_x_ = carry_y_ = 0.0; return base;
        }
        const double forward = base_dx * px * axis_x_ + base_dy * py * axis_y_;
        if (!(forward > 0.0)) { carry_x_ = carry_y_ = 0.0; return base; }
        const double next = clamp01(progress_ + forward / reference_length_);

        // Aim for a point on the drawn curve, rather than rotating a large PID
        // step by a point derivative. The lateral envelope is set by the curve
        // and initial distance, independent of KP and the number of frames.
        const double deviation = curve_y(next) * std::clamp(p_.strength, 0.0, 1.0);
        if (!std::isfinite(deviation)) return base;
        if (std::abs(deviation) < 1e-12) { carry_x_ = carry_y_ = 0.0; return base; }
        // Retain the PID's lateral damping and filtering. A unit-gain correction
        // from raw lateral screen error would bypass those filters and jitter
        // on noisy/delayed detections. Apply only the curve's bounded offset,
        // using the PID's forward response as its gain.
        const double gain = std::clamp(forward / std::max(1.0, remaining), 0.0, 1.0);
        const double lateral = gain * reference_length_ * deviation;
        Result out{base_dx - lateral * axis_y_ / px + carry_x_,
                   base_dy + lateral * axis_x_ / py + carry_y_};
        const double magnitude = std::hypot(out.move_x, out.move_y);
        if (magnitude > base_mag) {
            out.move_x *= base_mag / magnitude;
            out.move_y *= base_mag / magnitude;
        }
        // The runtime rounds each send to integer counts. Preserve fractional
        // shaped movement so a gentle arc cannot vanish at low PID gains.
        carry_x_ = out.move_x - std::round(out.move_x);
        carry_y_ = out.move_y - std::round(out.move_y);
        return out;
    }

private:
    static double clamp01(double v) { return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v); }

    void build_wind_profile(double length_px, int target_id)
    {
        wind_profile_.assign(kWindSamples, 0.0f);
        std::vector<char> filled(kWindSamples, 0);

        rng_ ^= static_cast<std::uint32_t>(target_id) * 0x9E3779B1u;
        rng_ |= 1u;

        const double L = std::max(1.0, length_px);
        const double gravity  = std::clamp(p_.wind_gravity, 0.0, 200.0);
        const double wind     = std::clamp(p_.wind_wind, 0.0, 200.0);
        const double dist0    = std::clamp(p_.wind_distance, 0.1, 200.0);
        double step_max       = std::clamp(p_.wind_step, 0.1, 200.0);

        constexpr double kSqrt3 = 1.7320508075688772;
        constexpr double kSqrt5 = 2.2360679774997896;

        auto rand01 = [this]() {
            rng_ ^= rng_ << 13;
            rng_ ^= rng_ >> 17;
            rng_ ^= rng_ << 5;
            return static_cast<double>(rng_) / 4294967296.0;
        };

        auto record = [&](double x, double y) {
            const double t = clamp01(x / L);
            int idx = static_cast<int>(std::lround(t * (kWindSamples - 1)));
            idx = std::clamp(idx, 0, kWindSamples - 1);
            wind_profile_[static_cast<size_t>(idx)] = static_cast<float>(y / L);
            filled[static_cast<size_t>(idx)] = 1;
        };

        double cx = 0.0, cy = 0.0;
        double vx = 0.0, vy = 0.0;
        double wx = 0.0, wy = 0.0;
        double dist = L;
        record(0.0, 0.0);

        for (int guard = 0; guard < kWindMaxSteps && dist >= 1.0; ++guard)
        {
            const double w_mag = std::min(wind, dist);
            if (dist >= dist0)
            {
                wx = wx / kSqrt3 + (2.0 * rand01() - 1.0) * w_mag / kSqrt5;
                wy = wy / kSqrt3 + (2.0 * rand01() - 1.0) * w_mag / kSqrt5;
            }
            else
            {
                wx /= kSqrt3;
                wy /= kSqrt3;
                if (step_max < 3.0)
                    step_max = rand01() * 3.0 + 3.0;
                else
                    step_max /= kSqrt5;
            }

            vx += wx + gravity * (L - cx) / dist;
            vy += wy + gravity * (0.0 - cy) / dist;

            const double v_mag = std::hypot(vx, vy);
            if (v_mag > step_max)
            {
                const double v_clip = step_max / 2.0 + rand01() * step_max / 2.0;
                vx = vx / v_mag * v_clip;
                vy = vy / v_mag * v_clip;
            }

            cx += vx;
            cy += vy;
            dist = std::hypot(L - cx, 0.0 - cy);
            record(cx, cy);
        }

        wind_profile_.front() = 0.0f;
        wind_profile_.back()  = 0.0f;
        filled.front() = 1;
        filled.back()  = 1;

        int prev = -1;
        for (int i = 0; i < kWindSamples; ++i)
        {
            if (!filled[static_cast<size_t>(i)])
                continue;
            if (prev >= 0 && i - prev > 1)
            {
                const double y0 = wind_profile_[static_cast<size_t>(prev)];
                const double y1 = wind_profile_[static_cast<size_t>(i)];
                for (int k = prev + 1; k < i; ++k)
                {
                    const double f = static_cast<double>(k - prev)
                                   / static_cast<double>(i - prev);
                    wind_profile_[static_cast<size_t>(k)] =
                        static_cast<float>(y0 + (y1 - y0) * f);
                }
            }
            prev = i;
        }
    }

    double curve_y(double t) const
    {
        if (p_.mode == Mode::Bezier || p_.mode == Mode::Random)
        {
            const bool random=p_.mode==Mode::Random;
            const double cx1=random?randomCx1_:p_.cx1,cx2=random?randomCx2_:p_.cx2;
            const double cy1=random?randomCy1_:p_.cy1,cy2=random?randomCy2_:p_.cy2;
            double u = t;
            for (int i = 0; i < 6; ++i)
            {
                const double x  = bezier_axis(u, 0.0, cx1, cx2, 1.0);
                const double dx = bezier_deriv(u, 0.0, cx1, cx2, 1.0);
                if (std::abs(dx) < 1e-6) break;
                u -= (x - t) / dx;
                u  = clamp01(u);
            }
            return bezier_axis(u, 0.0, cy1, cy2, 0.0);
        }
        if (p_.mode == Mode::Custom)
        {
            if (p_.neural_enabled)
                return evaluateNeuralCurve(p_.neural_weights, t);
            if (!p_.custom_samples) return 0.0;
            const auto& samples = *p_.custom_samples;
            const int N = static_cast<int>(samples.size());
            if (N < 2) return 0.0;
            const double pos = t * (N - 1);
            int i0 = static_cast<int>(std::floor(pos));
            int i1 = i0 + 1;
            if (i0 < 0)      { i0 = 0;     i1 = 1; }
            if (i1 > N - 1)  { i1 = N - 1; i0 = i1 - 1; }
            const double f = pos - i0;
            const double y0 = static_cast<double>(samples[i0]);
            const double y1 = static_cast<double>(samples[i1]);
            // Hand-drawn endpoints may miss the centre line. Remove their
            // straight baseline so the path always starts and ends at zero.
            const double baseline = samples.front() * (1.0 - t) + samples.back() * t;
            return std::clamp(y0 + (y1 - y0) * f - baseline, -1.0, 1.0);
        }
        if (p_.mode == Mode::WindMouse)
        {
            return sample_profile(wind_profile_, t);
        }
        return 0.0;
    }

    static double sample_profile(const std::vector<float>& profile, double t)
    {
        const int n = static_cast<int>(profile.size());
        if (n < 2)
            return 0.0;
        const double pos = clamp01(t) * (n - 1);
        int i0 = static_cast<int>(std::floor(pos));
        int i1 = i0 + 1;
        if (i0 < 0)     { i0 = 0;     i1 = 1; }
        if (i1 > n - 1) { i1 = n - 1; i0 = i1 - 1; }
        const double f = pos - i0;
        return static_cast<double>(profile[static_cast<size_t>(i0)]) * (1.0 - f)
             + static_cast<double>(profile[static_cast<size_t>(i1)]) * f;
    }

    static double bezier_axis(double u, double a, double b, double c, double d)
    {
        const double m = 1.0 - u;
        return m*m*m*a + 3.0*m*m*u*b + 3.0*m*u*u*c + u*u*u*d;
    }
    static double bezier_deriv(double u, double a, double b, double c, double d)
    {
        const double m = 1.0 - u;
        return 3.0*m*m*(b - a) + 6.0*m*u*(c - b) + 3.0*u*u*(d - c);
    }

    Params p_{};
    bool engaged_ = false;
    int  last_id_ = -1;
    double progress_ = 0.0;
    double reference_length_ = 1.0;
    double axis_x_ = 1.0, axis_y_ = 0.0;
    bool completed_ = false;
    double carry_x_ = 0.0, carry_y_ = 0.0;
    std::vector<float> wind_profile_;
    std::uint32_t rng_ = std::random_device{}() | 1u;
    double randomCx1_=.3,randomCx2_=.7,randomCy1_=0,randomCy2_=0;
};

}

#endif // MOUSE_AIM_PATH_H
