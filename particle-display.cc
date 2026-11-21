// SPDX-License-Identifier: GPL-2.0-or-later
#include "particle-display.hh"

#include "G4AutoDelete.hh"
#include "G4Box.hh"
#include "G4ChordFinder.hh"
#include "G4DynamicParticle.hh"
#include "G4Electron.hh"
#include "G4Event.hh"
#include "G4EventManager.hh"
#include "G4FieldManager.hh"
#include "G4Gamma.hh"
#include "G4LogicalVolume.hh"
#include "G4NistManager.hh"
#include "G4PVPlacement.hh"
#include "G4PhysicalConstants.hh"
#include "G4Positron.hh"
#include "G4PrimaryParticle.hh"
#include "G4PrimaryVertex.hh"
#include "G4RunManager.hh"
#include "G4Step.hh"
#include "G4SystemOfUnits.hh"
#include "G4Threading.hh"
#include "G4TransportationManager.hh"
#include "G4UniformMagField.hh"
#include "G4UserSteppingAction.hh"
#include "G4VUserActionInitialization.hh"
#include "G4VUserDetectorConstruction.hh"
#include "G4VUserPhysicsList.hh"
#include "G4VUserPrimaryParticleInformation.hh"
#include "G4VUserPrimaryGeneratorAction.hh"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

#ifdef G4MULTITHREADED
#include "G4MTRunManager.hh"
#endif

namespace {

constexpr auto ScreenWidth = 160.0 * mm;
constexpr auto ScreenHeight = 120.0 * mm;
constexpr auto ScreenHalfThickness = 0.05 * mm;
constexpr auto GunZ = -100.0 * mm;
constexpr auto BeamEnergy = 18.0 * keV;
constexpr auto GammaEnergy = 511.0 * keV;
constexpr auto SteeringField = 0.5e-3 * tesla;
constexpr int StripeCount = 12;
constexpr int PixelCount = ParticleDisplay::Width * ParticleDisplay::Height;

enum Channel { Red, Green, Blue, ChannelCount };

class Tube final : public G4VUserDetectorConstruction {
public:
    explicit Tube(double axialField) : axialField_(axialField) {}

    G4VPhysicalVolume* Construct() override
    {
        auto* materials = G4NistManager::Instance();
        auto* world = new G4LogicalVolume(new G4Box("TubeVacuum", 125 * mm, 100 * mm, 125 * mm),
                                          materials->FindOrBuildMaterial("G4_Galactic"), "TubeVacuum");
        auto* worldPlacement = new G4PVPlacement(nullptr, {}, world, "TubeVacuum", nullptr, false, 0);

        auto* face = new G4LogicalVolume(
            new G4Box("Phosphor", ScreenWidth / 2, ScreenHeight / 2, ScreenHalfThickness),
            materials->FindOrBuildMaterial("G4_SILICON_DIOXIDE"), "Phosphor");
        screen = new G4PVPlacement(nullptr, {0, 0, ScreenHalfThickness}, face, "Phosphor", world, false, 0);
        return worldPlacement;
    }

    void ConstructSDandField() override
    {
        auto* field = new G4UniformMagField(G4ThreeVector(0, 0, axialField_));
        auto* manager = G4TransportationManager::GetTransportationManager()->GetFieldManager();
        manager->SetDetectorField(field);
        manager->CreateChordFinder(field);
        manager->GetChordFinder()->SetDeltaChord(0.5 * mm);
        manager->SetDeltaIntersection(0.01 * mm);
        G4AutoDelete::Register(field);
    }

    G4VPhysicalVolume* screen = nullptr;

private:
    const double axialField_;
};

// The screen uses an ideal three-channel response to arriving particles.
class VacuumTransport final : public G4VUserPhysicsList {
public:
    void ConstructParticle() override
    {
        G4Electron::Definition();
        G4Positron::Definition();
        G4Gamma::Definition();
    }
    void ConstructProcess() override { AddTransportation(); }
    void SetCuts() override {}
};

G4ThreeVector chargedLaunch(double x, double y, int charge)
{
    const auto distance = -GunZ;
    const auto momentum = std::sqrt(BeamEnergy * (BeamEnergy + 2 * electron_mass_c2));
    const auto alpha = charge * eplus * c_light * SteeringField * distance / (2 * momentum);
    const auto targetSlope = std::hypot(x, y) / distance;
    auto slope = targetSlope;
    // The integrated transverse motion of a helix is scaled by sinc(alpha / cos(theta)).
    for (int iteration = 0; iteration < 4; ++iteration) {
        const auto halfTurn = alpha * std::hypot(1.0, slope);
        slope = targetSlope * (halfTurn / std::sin(halfTurn));
    }
    const auto halfTurn = alpha * std::hypot(1.0, slope);
    const auto rotation = std::cos(halfTurn);
    const auto transverse = std::sin(halfTurn);
    const auto correction = halfTurn / transverse;
    return G4ThreeVector(correction * (x * rotation - y * transverse),
                         correction * (x * transverse + y * rotation), distance).unit();
}

using Directions = std::array<std::array<G4ThreeVector, ChannelCount>, PixelCount>;

Directions launchDirections()
{
    Directions directions;
    for (int row = 0; row < ParticleDisplay::Height; ++row) {
        const auto y = ScreenHeight * (0.5 - (row + 0.5) / ParticleDisplay::Height);
        for (int column = 0; column < ParticleDisplay::Width; ++column) {
            const auto x = ScreenWidth * ((column + 0.5) / ParticleDisplay::Width - 0.5);
            directions[row * ParticleDisplay::Width + column] = {
                chargedLaunch(x, y, -1), chargedLaunch(x, y, 1), G4ThreeVector(x, y, -GunZ).unit()
            };
        }
    }
    return directions;
}

// Sample a finite Gaussian spot using the existing steering directions at
// neighbouring pixel centres. In this linear transport model, rays aimed in
// the same direction can share one primary with their combined source weight.
class BeamSpot {
public:
    explicit BeamSpot(double sigmaPixels) { setSigma(sigmaPixels); }

    void setSigma(double sigmaPixels)
    {
        if (!std::isfinite(sigmaPixels) || sigmaPixels < 0.0 || sigmaPixels > 0.65) {
            throw std::invalid_argument("Beam spot sigma must be in the range 0–0.65 pixels");
        }
        horizontalWing_ = wingWeight(sigmaPixels);
        verticalWing_ = wingWeight(sigmaPixels * 0.8);
    }

    const ParticleDisplay::Raster& distribute(const ParticleDisplay::Raster& drive)
    {
        if (!horizontalWing_ && !verticalWing_) return drive;
        const int xCentre = Scale - 2 * horizontalWing_;
        const int yCentre = Scale - 2 * verticalWing_;
        constexpr int width = ParticleDisplay::Width;
        constexpr int height = ParticleDisplay::Height;
        constexpr ParticleDisplay::Pixel offscreen{};
        for (int row = 0; row < height; ++row) {
            auto* line = horizontal_.data() + (row + 1) * width;
            for (int column = 0; column < width; ++column) {
                const int pixel = row * width + column;
                const auto& left = column > 0 ? drive[pixel - 1] : offscreen;
                const auto& right = column + 1 < width ? drive[pixel + 1] : offscreen;
                for (int channel = 0; channel < ChannelCount; ++channel) {
                    line[column][channel] = xCentre * drive[pixel][channel]
                        + horizontalWing_ * (left[channel] + right[channel]);
                }
            }
        }

        // The untouched padding rows are dark. Treat spill past the raster
        // aperture in either axis as lost light.
        for (int pixel = 0; pixel < PixelCount; ++pixel) {
            for (int channel = 0; channel < ChannelCount; ++channel) {
                const int sum = yCentre * horizontal_[pixel + width][channel]
                    + verticalWing_ * (horizontal_[pixel][channel] + horizontal_[pixel + 2 * width][channel]);
                distributed_[pixel][channel] = static_cast<std::uint8_t>((sum + Scale * Scale / 2) / (Scale * Scale));
            }
        }
        return distributed_;
    }

private:
    static constexpr int Scale = 256;

    static int wingWeight(double sigmaPixels)
    {
        if (sigmaPixels == 0.0) return 0;
        const double inverseWidth = 1.0 / (std::sqrt(2.0) * sigmaPixels);
        const double included = std::erf(1.5 * inverseWidth);
        const double wingFraction = (included - std::erf(0.5 * inverseWidth)) / (2 * included);
        return static_cast<int>(std::lround(Scale * wingFraction));
    }

    int horizontalWing_ = 0;
    int verticalWing_ = 0;
    std::array<std::array<std::uint16_t, ChannelCount>, PixelCount + 2 * ParticleDisplay::Width> horizontal_{};
    ParticleDisplay::Raster distributed_{};
};

struct ScreenHit {
    int pixel;
    Channel channel;
    unsigned intensity;
};

struct Stripe {
    ParticleDisplay::Counts emitted{};
    std::vector<ScreenHit> arrivals;
};

using HitLookup = std::array<std::array<int, ChannelCount>, PixelCount>;

class LaunchPixel final : public G4VUserPrimaryParticleInformation {
public:
    explicit LaunchPixel(int source) : pixel(source) {}
    void Print() const override {}
    const int pixel;
};

struct Scan {
    const ParticleDisplay::Raster* drive = nullptr;
    HitLookup* calibration = nullptr;
    ParticleDisplay::Exposure exposure;
    const Directions directions = launchDirections();
    std::array<Stripe, StripeCount> stripes;
};

class BeamGun final : public G4VUserPrimaryGeneratorAction {
public:
    explicit BeamGun(Scan& scan) : scan_(scan) {}

    void GeneratePrimaries(G4Event* event) override
    {
        const auto stripeIndex = event->GetEventID();
        if (!scan_.drive || stripeIndex >= StripeCount) {
            return;
        }

        auto& stripe = scan_.stripes[stripeIndex];
        auto* vertex = new G4PrimaryVertex(0, 0, GunZ, 0);
        const std::array<G4ParticleDefinition*, ChannelCount> beams = {
            G4Electron::Definition(), G4Positron::Definition(), G4Gamma::Definition()
        };
        const auto first = PixelCount * stripeIndex / StripeCount;
        const auto last = PixelCount * (stripeIndex + 1) / StripeCount;
        for (auto i = first; i < last; ++i) {
            for (int channel = 0; channel < ChannelCount; ++channel) {
                const auto intensity = (*scan_.drive)[i][channel];
                if (intensity == 0) {
                    continue;
                }
                auto* beamlet = new G4PrimaryParticle(beams[channel]);
                beamlet->SetKineticEnergy(channel == Blue ? GammaEnergy : BeamEnergy);
                beamlet->SetMomentumDirection(scan_.directions[i][channel]);
                beamlet->SetWeight(intensity / 255.0);
                if (scan_.calibration) beamlet->SetUserInformation(new LaunchPixel(i));
                vertex->SetPrimary(beamlet);
                ++stripe.emitted[channel];
            }
        }
        event->AddPrimaryVertex(vertex);
    }

private:
    Scan& scan_;
};

class ScreenReadout final : public G4UserSteppingAction {
public:
    ScreenReadout(const Tube& tube, Scan& scan) : tube_(tube), scan_(scan) {}

    void UserSteppingAction(const G4Step* step) override
    {
        const auto* arrival = step->GetPostStepPoint();
        if (arrival->GetStepStatus() != fGeomBoundary || arrival->GetPhysicalVolume() != tube_.screen) {
            return;
        }

        // The transported particle's intersection determines the address of the pixel.
        const auto& hit = arrival->GetPosition();
        const auto column = static_cast<int>(std::floor((hit.x() / ScreenWidth + 0.5) * ParticleDisplay::Width));
        const auto row = static_cast<int>(std::floor((0.5 - hit.y() / ScreenHeight) * ParticleDisplay::Height));
        if (column >= 0 && column < ParticleDisplay::Width && row >= 0 && row < ParticleDisplay::Height) {
            const auto* track = step->GetTrack();
            const auto pdg = track->GetDefinition()->GetPDGEncoding();
            const auto channel = pdg == 11 ? Red : pdg == -11 ? Green : Blue;
            const auto destination = row * ParticleDisplay::Width + column;
            if (scan_.calibration) {
                const auto* primary = track->GetDynamicParticle()->GetPrimaryParticle();
                const auto* source = static_cast<const LaunchPixel*>(primary->GetUserInformation());
                (*scan_.calibration)[source->pixel][channel] = destination;
            } else {
                const auto intensity = static_cast<unsigned>(std::lround(255.0 * track->GetWeight()));
                const auto* event = G4EventManager::GetEventManager()->GetConstCurrentEvent();
                scan_.stripes[event->GetEventID()].arrivals.push_back({destination, channel, intensity});
            }
        }
        step->GetTrack()->SetTrackStatus(fStopAndKill);
    }

private:
    const Tube& tube_;
    Scan& scan_;
};

class BeamActions final : public G4VUserActionInitialization {
public:
    BeamActions(const Tube& tube, Scan& scan) : tube_(tube), scan_(scan) {}

    void Build() const override
    {
        SetUserAction(new BeamGun(scan_));
        SetUserAction(new ScreenReadout(tube_, scan_));
    }

private:
    const Tube& tube_;
    Scan& scan_;
};

std::unique_ptr<G4RunManager> runManager()
{
#ifdef G4MULTITHREADED
    auto manager = std::make_unique<G4MTRunManager>();
    manager->SetNumberOfThreads(std::clamp(G4Threading::G4GetNumberOfCores(), 1, 6));
    manager->SetEventModulo(1);
    return manager;
#else
    return std::make_unique<G4RunManager>();
#endif
}

}  // namespace

struct ParticleDisplay::Simulation {
    Simulation(double axialField, double spotSigmaPixels) : beamSpot(spotSigmaPixels)
    {
        manager->SetVerboseLevel(0);
        manager->SetRandomNumberStore(false);
        auto* tube = new Tube(axialField);
        manager->SetUserInitialization(tube);
        manager->SetUserInitialization(new VacuumTransport);
        manager->SetUserInitialization(new BeamActions(*tube, scan));
        for (auto& stripe : scan.stripes) {
            stripe.arrivals.reserve(ChannelCount * (PixelCount / StripeCount + 1));
        }
        manager->Initialize();
    }

    Scan scan;
    BeamSpot beamSpot;
    std::unique_ptr<G4RunManager> manager = runManager();
    std::unique_ptr<HitLookup> lookup;
    bool identityLookup = false;
};

ParticleDisplay::ParticleDisplay(double axialFieldMillitesla, double spotSigmaPixels)
    : simulation_(std::make_unique<Simulation>(axialFieldMillitesla * 1e-3 * tesla, spotSigmaPixels)) {}
ParticleDisplay::~ParticleDisplay() = default;

void ParticleDisplay::setSpotSigma(double sigmaPixels)
{
    simulation_->beamSpot.setSigma(sigmaPixels);
}

const ParticleDisplay::Exposure& ParticleDisplay::exposeDirect(const Raster& intensity)
{
    auto& scan = simulation_->scan;
    scan.exposure = {};
    if (beamEnabled_) {
        for (auto& stripe : scan.stripes) {
            stripe.emitted = {};
            stripe.arrivals.clear();
        }
        scan.drive = &simulation_->beamSpot.distribute(intensity);
        simulation_->manager->BeamOn(StripeCount);
        scan.drive = nullptr;
        // Each event records its own hits. Merge after all transports have finished.
        for (const auto& stripe : scan.stripes) {
            for (int channel = 0; channel < ChannelCount; ++channel) {
                scan.exposure.emitted[channel] += stripe.emitted[channel];
            }
            for (const auto& hit : stripe.arrivals) {
                auto& pixel = scan.exposure.phosphor[hit.pixel][hit.channel];
                pixel = static_cast<std::uint8_t>(std::min(255u, pixel + hit.intensity));
                ++scan.exposure.hits[hit.channel];
            }
        }
    }
    return scan.exposure;
}

void ParticleDisplay::buildHitLookup()
{
    auto& state = *simulation_;
    auto table = std::make_unique<HitLookup>();
    table->fill({-1, -1, -1});
    Raster uniform;
    uniform.fill({255, 255, 255});
    state.scan.drive = &uniform;
    state.scan.calibration = table.get();
    state.manager->BeamOn(StripeCount);
    state.scan.calibration = nullptr;
    state.scan.drive = nullptr;

    state.identityLookup = true;
    for (int i = 0; i < PixelCount; ++i) {
        if ((*table)[i] != std::array<int, ChannelCount>{i, i, i}) {
            state.identityLookup = false;
            break;
        }
    }
    state.lookup = std::move(table);
}

const ParticleDisplay::Exposure& ParticleDisplay::expose(const Raster& intensity)
{
    auto& state = *simulation_;
    if (!state.lookup) return exposeDirect(intensity);
    auto& result = state.scan.exposure;
    result = {};
    if (!beamEnabled_) return result;

    const auto& drive = state.beamSpot.distribute(intensity);
    if (state.identityLookup) {
        result.phosphor = drive;
        for (const auto& pixel : drive) {
            for (int channel = 0; channel < ChannelCount; ++channel) {
                result.emitted[channel] += pixel[channel] != 0;
            }
        }
        result.hits = result.emitted;
        return result;
    }

    for (int pixel = 0; pixel < PixelCount; ++pixel) {
        for (int channel = 0; channel < ChannelCount; ++channel) {
            const auto brightness = drive[pixel][channel];
            const auto destination = (*state.lookup)[pixel][channel];
            if (brightness == 0) continue;
            ++result.emitted[channel];
            if (destination < 0) continue;
            ++result.hits[channel];
            auto& output = result.phosphor[destination][channel];
            output = static_cast<std::uint8_t>(std::min(255, output + brightness));
        }
    }
    return result;
}

const ParticleDisplay::Exposure& ParticleDisplay::lastExposure() const
{
    return simulation_->scan.exposure;
}
