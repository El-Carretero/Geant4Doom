// SPDX-License-Identifier: GPL-2.0-or-later
#include "display-backend.hh"

#include <QCoreApplication>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <type_traits>
#include <unistd.h>

namespace {
using Exposure = ParticleDisplay::Exposure;
using Clock = std::chrono::steady_clock;
static_assert(std::is_trivially_copyable_v<Exposure>);
static_assert(sizeof(ParticleDisplay::Pixel) == 3);

bool usesLookup(DisplayMode mode)
{
    return mode == DisplayMode::Lut || mode == DisplayMode::LutWorker
        || mode == DisplayMode::LutPaced || mode == DisplayMode::Crt;
}

void prepareLookup(ParticleDisplay& display)
{
    const auto start = Clock::now();
    display.buildHitLookup();
    std::cerr << "DOOM_LUT_MS "
              << std::chrono::duration<double, std::milli>(Clock::now() - start).count() << '\n';
}
}

DisplayMode displayMode()
{
    const auto mode = qgetenv("G4DOOM_DISPLAY_MODE");
    if (mode == "direct") return DisplayMode::Direct;
    if (mode.isEmpty() || mode == "crt") return DisplayMode::Crt;
    if (mode == "lut-paced") return DisplayMode::LutPaced;
    if (mode == "lut-worker") return DisplayMode::LutWorker;
    if (mode == "direct-worker") return DisplayMode::DirectWorker;
    if (mode == "lut") return DisplayMode::Lut;
    throw std::runtime_error("Unknown G4DOOM_DISPLAY_MODE");
}

double crtSpotSigma()
{
    const auto value = qgetenv("G4DOOM_CRT_SPOT_SIGMA");
    if (value.isEmpty()) return ParticleDisplay::DefaultSpotSigma;
    bool ok = false;
    const double sigma = value.toDouble(&ok);
    if (!ok || !std::isfinite(sigma) || sigma < 0.0 || sigma > 0.65) {
        throw std::invalid_argument("G4DOOM_CRT_SPOT_SIGMA must be in the range 0–0.65 pixels");
    }
    return sigma;
}

const char* displayModeName(DisplayMode mode)
{
    switch (mode) {
    case DisplayMode::Direct: return "direct";
    case DisplayMode::Lut: return "lut";
    case DisplayMode::LutWorker: return "lut-worker";
    case DisplayMode::LutPaced: return "lut-paced";
    case DisplayMode::Crt: return "crt";
    case DisplayMode::DirectWorker: return "direct-worker";
    }
    return "unknown";
}

int runDisplayWorker(DisplayMode mode)
{
    // Reserve the original stdout for binary frames. Geant4 logs go to stderr.
    const auto replyFd = dup(STDOUT_FILENO);
    if (replyFd < 0) return 2;
    std::unique_ptr<FILE, decltype(&std::fclose)> reply(fdopen(replyFd, "wb"), std::fclose);
    if (!reply || dup2(STDERR_FILENO, STDOUT_FILENO) < 0) return 2;
    ParticleDisplay display;
    if (usesLookup(mode)) prepareLookup(display);
    if (std::fputc('R', reply.get()) == EOF || std::fflush(reply.get()) != 0) return 2;

    ParticleDisplay::Raster input;
    while (std::fread(input.data(), sizeof(input), 1, stdin) == 1) {
        const auto& output = display.expose(input);
        if (std::fwrite(&output, sizeof(output), 1, reply.get()) != 1 || std::fflush(reply.get()) != 0) return 2;
    }
    return std::ferror(stdin) ? 2 : 0;
}

FrameDisplay::FrameDisplay(DisplayMode mode, Presented present) : present_(std::move(present))
{
    if (mode != DisplayMode::DirectWorker && mode != DisplayMode::LutWorker) {
        const double sigma = mode == DisplayMode::Crt ? crtSpotSigma() : 0.0;
        local_ = std::make_unique<ParticleDisplay>(0.5, sigma);
        if (usesLookup(mode)) prepareLookup(*local_);
        return;
    }

    worker_ = std::make_unique<QProcess>();
    worker_->setProcessChannelMode(QProcess::ForwardedErrorChannel);
    worker_->start(QCoreApplication::applicationFilePath(), {"--beam-worker"});
    if (!worker_->waitForStarted(10000) || !worker_->waitForReadyRead(60000) || worker_->read(1) != "R") {
        throw std::runtime_error("Geant4 display worker could not initialize");
    }
    QObject::connect(worker_.get(), &QProcess::readyReadStandardOutput, worker_.get(), [this] { readOutput(); });
    QObject::connect(worker_.get(), qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
                     worker_.get(), [](int code, QProcess::ExitStatus status) {
        if (code || status == QProcess::CrashExit) std::cerr << "Geant4 display worker exited unexpectedly\n";
    });
}

FrameDisplay::~FrameDisplay()
{
    if (!worker_) return;
    worker_->disconnect();
    worker_->closeWriteChannel();
    if (worker_->state() != QProcess::NotRunning && !worker_->waitForFinished(2500)) {
        worker_->kill();
        worker_->waitForFinished(1000);
    }
}

void FrameDisplay::setSpotSigma(double sigmaPixels)
{
    local_->setSpotSigma(sigmaPixels);
}

void FrameDisplay::setBeamEnabled(bool enabled)
{
    enabled_ = enabled;
    if (local_) local_->setBeamEnabled(enabled);
    ++generation_;
    pending_.reset();
}

void FrameDisplay::submit(const ParticleDisplay::Raster& signal, int tic)
{
    if (local_) {
        present_(tic, local_->expose(signal));
        return;
    }
    if (!enabled_) {
        latest_ = {};
        present_(tic, latest_);
        return;
    }
    if (worker_->state() != QProcess::Running) return;
    const Job job{signal, tic, generation_};
    if (activeTic_ == -1) send(job);
    else pending_ = job;
}

void FrameDisplay::send(const Job& job)
{
    const auto wrote = worker_->write(reinterpret_cast<const char*>(job.signal.data()), sizeof(job.signal));
    if (wrote != sizeof(job.signal)) {
        std::cerr << "Could not submit a frame to the Geant4 display worker\n";
        return;
    }
    activeTic_ = job.tic;
    activeGeneration_ = job.generation;
}

void FrameDisplay::readOutput()
{
    if (activeTic_ == -1 || worker_->bytesAvailable() < sizeof(Exposure)) return;
    const auto data = worker_->read(sizeof(Exposure));
    const auto tic = activeTic_;
    activeTic_ = -1;
    if (activeGeneration_ == generation_) {
        std::memcpy(&latest_, data.constData(), sizeof(latest_));
        present_(tic, latest_);
    }
    if (pending_) {
        send(*pending_);
        pending_.reset();
    }
}
