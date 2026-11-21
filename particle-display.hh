// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef G4_DOOM_PARTICLE_DISPLAY_HH
#define G4_DOOM_PARTICLE_DISPLAY_HH

#include <array>
#include <cstdint>
#include <memory>

class ParticleDisplay {
public:
    static constexpr int Width = 320;
    static constexpr int Height = 200;
    using Pixel = std::array<std::uint8_t, 3>;
    using Raster = std::array<Pixel, Width * Height>;
    using Counts = std::array<unsigned, 3>;

    struct Exposure {
        Raster phosphor{};
        Counts emitted{};
        Counts hits{};
    };

    static constexpr double DefaultSpotSigma = 0.43;
    explicit ParticleDisplay(double axialFieldMillitesla = 0.5, double spotSigmaPixels = 0.0);
    ~ParticleDisplay();

    const Exposure& expose(const Raster& intensity);
    const Exposure& exposeDirect(const Raster& intensity);
    void buildHitLookup();
    void setSpotSigma(double sigmaPixels);
    const Exposure& lastExposure() const;
    bool beamEnabled() const { return beamEnabled_; }
    void setBeamEnabled(bool enabled) { beamEnabled_ = enabled; }

private:
    struct Simulation;
    std::unique_ptr<Simulation> simulation_;
    bool beamEnabled_ = true;
};

#endif
