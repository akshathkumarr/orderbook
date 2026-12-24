#pragma once

#include <cmath>
#include <cstdint>
#include <numbers>

namespace lob::sim {

// SplitMix64 generator plus the few distributions the simulator needs.
//
// The standard library's distributions give different sequences on libstdc++
// and libc++, so a seed would mean a different market on Linux and macOS.
//
// Each source of randomness gets its own stream. That way a strategy that
// trades more does not shift the random numbers the rest of the market sees,
// and two strategies run on one seed face the same arrivals and price path.
class Rng {
public:
    explicit Rng(std::uint64_t seed, std::uint64_t stream = 0)
        : state_(mix(seed) ^ mix(~stream)) {}

    std::uint64_t next() {
        state_ += kGamma;
        return mix(state_);
    }

    // Uniform in [0, 1).
    double uniform() { return static_cast<double>(next() >> 11) * 0x1.0p-53; }

    bool coin(double p = 0.5) { return uniform() < p; }

    // Waiting time between events that arrive `rate` times per second.
    double exponential(double rate) { return -std::log1p(-uniform()) / rate; }

    double normal() {
        const double r = std::sqrt(-2.0 * std::log1p(-uniform()));
        return r * std::cos(2.0 * std::numbers::pi * uniform());
    }

    // 0, 1, 2, ... with the given mean.
    std::uint64_t geometric(double mean) {
        const double u = uniform();
        if (mean <= 0.0) return 0;
        return static_cast<std::uint64_t>(std::log1p(-u) / std::log(mean / (1.0 + mean)));
    }

private:
    static constexpr std::uint64_t kGamma = 0x9E3779B97F4A7C15ULL;

    static std::uint64_t mix(std::uint64_t z) {
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }

    std::uint64_t state_;
};

}  // namespace lob::sim
