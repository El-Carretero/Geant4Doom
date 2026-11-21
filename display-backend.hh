// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef G4_DOOM_DISPLAY_BACKEND_HH
#define G4_DOOM_DISPLAY_BACKEND_HH

#include "particle-display.hh"

#include <QProcess>

#include <array>
#include <functional>
#include <optional>

enum class DisplayMode { Direct, Lut, LutWorker, DirectWorker, LutPaced, Crt };

struct CrtFocusPreset {
    const char* name;
    double sigmaPixels;
};

inline constexpr std::array<CrtFocusPreset, 6> CrtFocusPresets = {{
    {"Sharp", 0.00},
    {"Very light", 0.30},
    {"Light", 0.36},
    {"Classic", ParticleDisplay::DefaultSpotSigma},
    {"Soft", 0.53},
    {"Wide", 0.65},
}};

DisplayMode displayMode();
double crtSpotSigma();
const char* displayModeName(DisplayMode mode);
int runDisplayWorker(DisplayMode mode);

class FrameDisplay {
public:
    using Presented = std::function<void(int, const ParticleDisplay::Exposure&)>;

    FrameDisplay(DisplayMode mode, Presented present);
    ~FrameDisplay();

    bool beamEnabled() const { return enabled_; }
    void setBeamEnabled(bool enabled);
    void setSpotSigma(double sigmaPixels);
    const ParticleDisplay::Exposure& lastExposure() const
    {
        return local_ ? local_->lastExposure() : latest_;
    }
    void submit(const ParticleDisplay::Raster& signal, int tic);

private:
    struct Job {
        ParticleDisplay::Raster signal;
        int tic;
        unsigned generation;
    };

    void send(const Job& job);
    void readOutput();

    Presented present_;
    std::unique_ptr<ParticleDisplay> local_;
    std::unique_ptr<QProcess> worker_;
    ParticleDisplay::Exposure latest_{};
    std::optional<Job> pending_;
    int activeTic_ = -1;
    unsigned activeGeneration_ = 0;
    unsigned generation_ = 0;
    bool enabled_ = true;
};

#endif
