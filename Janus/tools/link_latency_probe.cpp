// Read-only host-library timing. Sends queries, never input or configuration.
#include "janus/janus_connection.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

using Clock = std::chrono::steady_clock;
static double micros(Clock::duration elapsed)
{
    return std::chrono::duration<double, std::micro>(elapsed).count();
}
static void metric(const char* name, std::vector<double> samples)
{
    std::sort(samples.begin(), samples.end());
    auto q = [&](double fraction) {
        return samples[static_cast<size_t>(std::ceil(fraction * samples.size())) - 1];
    };
    std::printf("\"%s\":{\"count\":%zu,\"p50\":%.3f,\"p95\":%.3f,\"p99\":%.3f,\"max\":%.3f,\"samples\":[",
                name, samples.size(), q(.5), q(.95), q(.99), samples.back());
    for (size_t i = 0; i < samples.size(); ++i)
        std::printf("%s%.3f", i ? "," : "", samples[i]);
    std::printf("]}");
}
int main(int argc, char** argv)
{
    const unsigned count = argc > 2 ? static_cast<unsigned>(std::strtoul(argv[2], nullptr, 10)) : 200;
    if (count < 10 || count > 2000) return 2;
    std::string error;
    auto connection = janus::JanusConnection::openSerial(argc > 1 ? argv[1] : "COM13", 6000000, error);
    if (!connection) { std::fprintf(stderr, "%s\n", error.c_str()); return 1; }
    janus::VersionInfo version;
    if (!connection->queryVersion(version)) return 1;
    const auto frame = janus::buildFrame(0x4c, 127, false, {});
    std::vector<double> sends, roundTrips;
    unsigned sendErrors = 0, queryErrors = 0;
    for (unsigned i = 0; i < count; ++i) {
        // Leave the receive thread waiting before each small send.
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const auto began = Clock::now();
        const bool sent = connection->sendFrame(frame);
        sends.push_back(micros(Clock::now() - began));
        if (!sent) ++sendErrors;
    }
    for (unsigned i = 0; i < count; ++i) {
        const auto began = Clock::now();
        const bool replied = connection->queryVersion(version);
        roundTrips.push_back(micros(Clock::now() - began));
        if (!replied) ++queryErrors;
    }
    janus::Stats stats;
    const bool statsOk = connection->queryStats(stats);
    const auto diagnostics = connection->diag();
    const bool passed = !sendErrors && !queryErrors && statsOk && stats.usbEnum &&
                        !diagnostics.crcErrors;
    std::printf("{\"passed\":%s,\"fw\":%u,\"send_errors\":%u,\"query_errors\":%u,\"unit\":\"us\",",
                passed ? "true" : "false", version.fwVer, sendErrors, queryErrors);
    metric("send_frame", sends); std::printf(","); metric("query_round_trip", roundTrips);
    std::printf(",\"crc_errors\":%llu,\"usb_enum\":%u}\n",
                static_cast<unsigned long long>(diagnostics.crcErrors), stats.usbEnum);
    return passed ? 0 : 1;
}
