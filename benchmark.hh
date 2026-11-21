// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef G4_DOOM_BENCHMARK_HH
#define G4_DOOM_BENCHMARK_HH

#include "display-backend.hh"

#include <chrono>
#include <string>
#include <vector>

class Benchmark {
public:
    explicit Benchmark(std::string output);
    void start();
    void scan(int tic, const ParticleDisplay::Raster& signal);
    void painted(int tic);
    int finish(DisplayMode mode) const;
    int durationMs() const { return seconds_ * 1000; }

private:
    using Clock = std::chrono::steady_clock;
    struct Frame {
        int tic;
        double ms;
    };
    std::string output_;
    std::string capture_;
    int seconds_;
    int firstTic_ = -1;
    Clock::time_point start_;
    std::vector<Frame> frames_;
};

int renderCrtPresets(const std::string& capture, const std::string& directory);
int verifyDisplay(double field, const std::string& capture, double sigma, const std::string& preview);

#endif
