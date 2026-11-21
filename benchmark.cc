// SPDX-License-Identifier: GPL-2.0-or-later
#include "benchmark.hh"
#include "doom-state.h"

extern "C" {
#include "doomdef.h"
#include "d_event.h"
}

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <utility>

namespace {
int replayStart = -1;
constexpr int probeTic = 5;

void replay(int tic, signed char* forward, signed char* side, short* turn, unsigned char* buttons)
{
    const int step = tic - replayStart;
    if (replayStart < 0 || step < 0) return;

    const int phase = step % (4 * TICRATE);
    const int second = phase / TICRATE;
    const int t = phase % TICRATE;
    *forward = t >= 10 && t < 28 ? (second < 2 ? 16 : -16) : 0;
    *side = 0;
    *turn = t == probeTic ? (second % 2 ? -4096 : 4096) : 0;
    *buttons = (second % 2 && t >= 10 && t < 30) ? BT_ATTACK : 0;
}

double ticMs(int tics)
{
    return 1000.0 * tics / TICRATE;
}

double percentile(std::vector<double> samples, double fraction)
{
    if (samples.empty()) return std::numeric_limits<double>::infinity();
    std::sort(samples.begin(), samples.end());
    return samples[static_cast<std::size_t>(std::ceil(fraction * samples.size())) - 1];
}
}

Benchmark::Benchmark(std::string output)
    : output_(std::move(output)), seconds_(30)
{
    if (const auto* value = std::getenv("G4DOOM_BENCH_SECONDS")) seconds_ = std::stoi(value);
    if (seconds_ < 2 || seconds_ > 300) throw std::out_of_range("Benchmark duration must be 2–300 seconds");
    if (const auto* path = std::getenv("G4DOOM_BENCH_CAPTURE")) capture_ = path;
    frames_.reserve(seconds_ * TICRATE);
    doom_set_replay(replay);
}

void Benchmark::start()
{
    int clockMs;
    firstTic_ = doom_begin_replay(&clockMs);
    replayStart = firstTic_;
    const auto fractionalTicMs = clockMs - ticMs(clockMs * TICRATE / 1000);
    start_ = Clock::now() - std::chrono::duration_cast<Clock::duration>(
        std::chrono::duration<double, std::milli>(fractionalTicMs));
}

void Benchmark::scan(int tic, const ParticleDisplay::Raster& signal)
{
    if (!capture_.empty() && firstTic_ >= 0 && tic >= firstTic_ + 2 * TICRATE) {
        std::ofstream file(capture_, std::ios::binary);
        file.write(reinterpret_cast<const char*>(signal.data()), sizeof(signal));
        if (!file) throw std::runtime_error("Could not capture benchmark raster");
        capture_.clear();
    }
}

void Benchmark::painted(int tic)
{
    const int step = tic - firstTic_;
    if (firstTic_ < 0 || step <= 0 || step > seconds_ * TICRATE) return;
    if (!frames_.empty() && step <= frames_.back().tic) return;
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start_).count();
    frames_.push_back({step, ms});
}

int Benchmark::finish(DisplayMode mode) const
{
    const int expected = seconds_ * TICRATE;
    int onTime = 0;
    int withinRun = 0;
    double last = 0;
    QJsonArray frames;
    std::vector<double> gaps;
    for (const auto& frame : frames_) {
        onTime += frame.ms <= ticMs(frame.tic) + 50;
        if (frame.ms <= durationMs()) {
            ++withinRun;
            gaps.push_back(frame.ms - last);
            last = frame.ms;
        }
        frames.append(QJsonArray{frame.tic, frame.ms});
    }
    gaps.push_back(durationMs() - last);

    std::vector<double> latencies;
    QJsonArray probes;
    for (int scheduled = probeTic + 1; scheduled <= expected; scheduled += TICRATE) {
        const auto shown = std::lower_bound(frames_.begin(), frames_.end(), scheduled,
            [](const Frame& frame, int tic) { return frame.tic < tic; });
        const auto ms = shown == frames_.end()
            ? std::numeric_limits<double>::infinity()
            : std::max(0.0, shown->ms - ticMs(scheduled));
        latencies.push_back(ms);
        probes.append(QJsonArray{scheduled, QJsonValue(ms)});
    }
    const double latency = percentile(latencies, .95);
    const double gap = percentile(gaps, .99);
    const double score = 60.0 * onTime / expected + 25.0 * std::min(1.0, 60.0 / latency)
                       + 15.0 * std::min(1.0, 50.0 / gap);
    const auto state = doom_player_state();
    const QJsonObject result{
        {"mode", displayModeName(mode)}, {"width", ParticleDisplay::Width}, {"height", ParticleDisplay::Height},
        {"seconds", seconds_}, {"target_tics", expected}, {"painted_tics", withinRun}, {"on_time_tics", onTime},
        {"displayed_fps", static_cast<double>(withinRun) / seconds_}, {"input_p95_ms", QJsonValue(latency)},
        {"gap_p99_ms", gap}, {"raw_score", score}, {"simulation_tics", doom_game_tic() - firstTic_},
        {"episode", state.episode}, {"map", state.map}, {"x", state.x}, {"y", state.y},
        {"angle", state.angle}, {"health", state.health}, {"bullets", state.bullets},
        {"frames_tic_ms", frames}, {"probes_tic_ms", probes},
    };
    std::ofstream file(output_);
    file << QJsonDocument(result).toJson().constData();
    file.close();
    return file ? 0 : 2;
}

namespace {
bool readRaster(const std::string& path, ParticleDisplay::Raster& raster)
{
    std::ifstream file(path, std::ios::binary);
    return file.read(reinterpret_cast<char*>(raster.data()), sizeof(raster)) &&
           file.peek() == std::char_traits<char>::eof();
}

bool writePreview(const std::filesystem::path& path, const ParticleDisplay::Raster& raster)
{
    std::ofstream file(path, std::ios::binary);
    file << "P6\n" << ParticleDisplay::Width << ' ' << ParticleDisplay::Height << "\n255\n";
    file.write(reinterpret_cast<const char*>(raster.data()), sizeof(raster));
    file.close();
    return static_cast<bool>(file);
}
}

int renderCrtPresets(const std::string& capture, const std::string& directory)
{
    ParticleDisplay::Raster signal{};
    if (!readRaster(capture, signal)) {
        std::cerr << "Invalid captured RGB raster\n";
        return 2;
    }

    ParticleDisplay display;
    display.buildHitLookup();
    ParticleDisplay::Raster impulse{};
    constexpr int centre = 100 * ParticleDisplay::Width + 160;
    impulse[centre] = {255, 0, 0};

    for (std::size_t index = 0; index < CrtFocusPresets.size(); ++index) {
        const auto& preset = CrtFocusPresets[index];
        display.setSpotSigma(preset.sigmaPixels);
        const auto direct = display.exposeDirect(signal).phosphor;
        const auto& cached = display.expose(signal).phosphor;
        if (direct != cached) {
            std::cerr << "CRT preset " << index + 1 << " differs from direct transport\n";
            return 1;
        }
        const auto output = std::filesystem::path(directory) / ("preset-" + std::to_string(index + 1) + ".ppm");
        if (!writePreview(output, cached)) return 2;
        const auto& spot = display.expose(impulse).phosphor;
        std::cout << "DOOM_PRESET " << QJsonDocument(QJsonObject{
            {"level", static_cast<int>(index + 1)}, {"name", preset.name}, {"sigma_pixels", preset.sigmaPixels},
            {"centre_red", spot[centre][0]}, {"side_red", spot[centre+1][0]},
        }).toJson(QJsonDocument::Compact).constData() << '\n';
    }
    return 0;
}

int verifyDisplay(double field, const std::string& capture, double sigma, const std::string& preview)
{
    ParticleDisplay display(field, sigma);
    const auto start = std::chrono::steady_clock::now();
    display.buildHitLookup();
    const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    const auto verify = [&display, field, ms, sigma](const char* name, const ParticleDisplay::Raster& raster) {
        const auto direct = display.exposeDirect(raster);
        const auto& lookup = display.expose(raster);
        const bool exact = direct.phosphor == lookup.phosphor
            && direct.emitted == lookup.emitted && direct.hits == lookup.hits;
        const bool shifted = direct.phosphor != raster;
        std::cout << "DOOM_VERIFY " << QJsonDocument(QJsonObject{
            {"name", name}, {"field_mT", field}, {"exact", exact}, {"changed_from_input", shifted},
            {"spot_sigma_pixels", sigma}, {"calibration_ms", ms}, {"rgb_bytes", static_cast<int>(sizeof(raster))},
            {"emitted", QJsonArray{int(direct.emitted[0]), int(direct.emitted[1]), int(direct.emitted[2])}},
            {"hits", QJsonArray{int(direct.hits[0]), int(direct.hits[1]), int(direct.hits[2])}},
        }).toJson(QJsonDocument::Compact).constData() << '\n';
        return exact;
    };

    ParticleDisplay::Raster raster{};
    bool exact = verify("black", raster);
    for (int channel = 0; channel < 3; ++channel) {
        raster = {};
        for (auto& pixel : raster) pixel[channel] = 255;
        exact = verify(channel == 0 ? "red" : channel == 1 ? "green" : "blue", raster) && exact;
    }
    for (std::size_t pixel = 0; pixel < raster.size(); ++pixel) {
        raster[pixel] = {static_cast<std::uint8_t>((pixel * 19) % 256),
                         static_cast<std::uint8_t>((pixel * 53) % 256),
                         static_cast<std::uint8_t>((pixel * 107) % 256)};
    }
    exact = verify("rgb-pattern", raster) && exact;
    if (!capture.empty()) {
        if (!readRaster(capture, raster)) {
            std::cerr << "Invalid captured RGB raster\n";
            return 2;
        }
        exact = verify("doom-e1m1", raster) && exact;
        if (!preview.empty()) {
            const auto& output = display.expose(raster).phosphor;
            if (!writePreview(preview, output)) return 2;
        }
    }
    if (sigma >= 0.30 && field == 0.5) {
        raster = {};
        constexpr int centre = 100 * ParticleDisplay::Width + 160;
        raster[centre] = {255, 0, 0};
        exact = verify("single-red-pixel", raster) && exact;
        const auto& output = display.expose(raster).phosphor;
        QJsonArray response;
        int energy = 0;
        bool pureRed = true;
        for (const auto& pixel : output) {
            energy += pixel[0];
            pureRed = pureRed && pixel[1] == 0 && pixel[2] == 0;
        }
        for (int y = -1; y <= 1; ++y) {
            QJsonArray row;
            for (int x = -1; x <= 1; ++x) row.append(output[centre + y * ParticleDisplay::Width + x][0]);
            response.append(row);
        }
        exact = pureRed && output[centre - 1][0] > 0 && output[centre + 1][0] > 0
            && output[centre][0] < 255 && std::abs(energy - 255) <= 5 && exact;
        std::cout << "DOOM_SPOT " << QJsonDocument(QJsonObject{
            {"centre", output[centre][0]}, {"total_red", energy}, {"red_3x3", response},
        }).toJson(QJsonDocument::Compact).constData() << '\n';
    }
    return exact ? 0 : 1;
}
