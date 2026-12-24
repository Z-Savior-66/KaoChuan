#pragma once
namespace control::ballistic_detail {
struct Tuning {
    double windowBase=.12,windowHorizon=.12;
    double leadTau=.05,uncertaintyTau=0;
    double responseBudget=.1,responseCeiling=.4;
    double velocityTrend=.3;
    bool adaptiveResponse=true;
};
// The standalone bench sweeps the same implementation. Release builds have
// immutable coefficients and expose no extra user/configuration parameters.
#ifdef APOTH_BALLISTIC_BENCH
inline Tuning tuning;
#else
inline constexpr Tuning tuning;
#endif
}
