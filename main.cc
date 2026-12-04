// SPDX-License-Identifier: GPL-2.0-or-later
#include "G4UIExecutive.hh"
#include "G4UIQt.hh"
#include "G4UIcmdWithABool.hh"
#include "G4UIcmdWithoutParameter.hh"
#include "G4UIcommand.hh"
#include "G4UIdirectory.hh"
#include "G4UImessenger.hh"
#include "G4UIparameter.hh"
#include "G4ios.hh"
#include "benchmark.hh"
#include "display-backend.hh"
#include "doom-state.h"
#include "doomgeneric.h"
#include "doomkeys.h"
#include "particle-display.hh"
#include "quit-message.hh"
#include "relative-mouse.hh"

#include <QActionGroup>
#include <QDockWidget>
#include <QCoreApplication>
#include <QCursor>
#include <QImage>
#include <QKeyEvent>
#include <QMainWindow>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QShortcut>
#include <QTabBar>
#include <QTabWidget>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <utility>

namespace {

using Clock = std::chrono::steady_clock;
const auto started = Clock::now();

struct GameKey {
    bool down;
    unsigned char code;
};

const std::map<std::string, unsigned char> gameActions = {
    {"forward", KEY_UPARROW}, {"back", KEY_DOWNARROW},
    {"strafe-left", KEY_STRAFE_L}, {"strafe-right", KEY_STRAFE_R},
    {"turn-left", KEY_LEFTARROW}, {"turn-right", KEY_RIGHTARROW},
    {"fire", KEY_FIRE}, {"use", KEY_USE},
};

class GameInput {
public:
    void keyboardKey(bool down, unsigned char code)
    {
        if (down) {
            keyboardKeys_.insert(code);
        } else {
            keyboardKeys_.erase(code);
        }
        if (code != actionKey_) {
            events_.push_back({down, code});
        }
    }

    bool enqueue(unsigned char code, int tics)
    {
        if (actions_.size() >= 256) {
            return false;
        }
        actions_.push_back({code, tics});
        return true;
    }

    void stop()
    {
        actions_.clear();
        ticsLeft_ = 0;
    }

    void moveMouse(double dx)
    {
        // Doom's X11 input scale is four units per mouse count.
        mouseUnits_ += 4.0 * dx;
    }

    int takeMouseX()
    {
        // Consume motion once per tic. Keep sub-unit precision but discard any
        // motion above the turn cap, so delayed packets cannot queue up turns.
        constexpr double maxUnitsPerTic = 320;
        const double bounded = std::clamp(mouseUnits_, -maxUnitsPerTic, maxUnitsPerTic);
        const auto units = static_cast<int>(bounded);
        mouseUnits_ = bounded - units;
        return units;
    }

    void clearMouse() { mouseUnits_ = 0; }
    bool pollOpen() const { return pollOpen_; }

    bool nextKey(GameKey& event)
    {
        // Doom drains this callback to zero once per input poll.
        if (!pollOpen_) {
            pollOpen_ = true;
            keysThisPoll_ = 0;
            if (actionKey_ && ticsLeft_ == 0) {
                setActionKey(0);
            } else if (!actionKey_ && !actions_.empty()) {
                const auto action = actions_.front();
                actions_.pop_front();
                setActionKey(action.code);
                ticsLeft_ = action.tics;
            }
            if (actionKey_) {
                --ticsLeft_;
            }
        }
        // Leave room in DoomGeneric's 64-slot event ring for mouse motion.
        if (events_.empty() || keysThisPoll_ == 48) {
            pollOpen_ = false;
            return false;
        }
        event = events_.front();
        events_.pop_front();
        ++keysThisPoll_;
        return true;
    }

private:
    void setActionKey(unsigned char code)
    {
        if (actionKey_ && !keyboardKeys_.count(actionKey_)) {
            events_.push_back({false, actionKey_});
        }
        actionKey_ = code;
        if (actionKey_ && !keyboardKeys_.count(actionKey_)) {
            events_.push_back({true, actionKey_});
        }
    }

    struct Action {
        unsigned char code;
        int tics;
    };

    std::deque<GameKey> events_;
    std::deque<Action> actions_;
    std::set<unsigned char> keyboardKeys_;
    unsigned char actionKey_ = 0;
    int ticsLeft_ = 0;
    int keysThisPoll_ = 0;
    double mouseUnits_ = 0;
    bool pollOpen_ = false;
};

GameInput gameInput;
bool frameReady = false;
bool doomQuitRequested = false;

class DoomCommands final : public G4UImessenger {
public:
    explicit DoomCommands(FrameDisplay& display)
        : directory_("/doom/"), play_("/doom/play", this),
          stop_("/doom/stop", this), status_("/doom/status", this),
          displayDirectory_("/doom/display/"), beam_("/doom/display/beam", this),
          displayStatus_("/doom/display/status", this), display_(display)
    {
        directory_.SetGuidance("Play the active Doom game.");
        play_.SetGuidance("Queue a gameplay action for the specified Doom input tics.");
        auto* action = new G4UIparameter("action", 's', false);
        std::string candidates;
        for (const auto& actionEntry : gameActions) {
            candidates += actionEntry.first + ' ';
        }
        action->SetParameterCandidates(candidates.c_str());
        play_.SetParameter(action);

        auto* tics = new G4UIparameter("tics", 'i', true);
        tics->SetDefaultValue(12);
        tics->SetParameterRange("tics >= 1 && tics <= 350");
        play_.SetParameter(tics);
        stop_.SetGuidance("Release the current action and clear queued actions.");
        status_.SetGuidance("Print the active map and player state.");
        play_.SetToBeBroadcasted(false);
        stop_.SetToBeBroadcasted(false);
        status_.SetToBeBroadcasted(false);
        displayDirectory_.SetGuidance("Control the Geant4 RGB particle display.");
        beam_.SetGuidance("Switch the RGB beams on or off.");
        beam_.SetParameterName("enabled", false);
        beam_.SetToBeBroadcasted(false);
        displayStatus_.SetGuidance("Report emitted particles and screen hits for R, G and B.");
        displayStatus_.SetToBeBroadcasted(false);
    }

    void SetNewValue(G4UIcommand* command, G4String value) override
    {
        if (command == &play_) {
            std::istringstream args(value);
            std::string action;
            int tics = 0;
            args >> action >> tics;
            if (!gameInput.enqueue(gameActions.at(action), tics)) {
                G4ExceptionDescription error;
                error << "The Doom action queue is full.";
                command->CommandFailed(error);
            }
        } else if (command == &stop_) {
            gameInput.stop();
        } else if (command == &beam_) {
            display_.setBeamEnabled(beam_.GetNewBoolValue(value));
            frameReady = true;
        } else if (command == &displayStatus_) {
            const auto& frame = display_.lastExposure();
            G4cout << "RGB beams " << (display_.beamEnabled() ? "on" : "off")
                   << " | R(e-) " << frame.hits[0] << '/' << frame.emitted[0]
                   << " | G(e+) " << frame.hits[1] << '/' << frame.emitted[1]
                   << " | B(gamma) " << frame.hits[2] << '/' << frame.emitted[2]
                   << " (hits/emitted)" << G4endl;
        } else if (command == &status_) {
            const auto state = doom_player_state();
            if (!state.in_level) {
                G4cout << "Doom has no active level." << G4endl;
                return;
            }
            G4cout << "Doom E" << state.episode << "M" << state.map
                   << " x=" << state.x << " y=" << state.y
                   << " angle=" << state.angle << " health=" << state.health
                   << " bullets=" << state.bullets << " kills=" << state.kills
                   << G4endl;
        }
    }

private:
    G4UIdirectory directory_;
    G4UIcommand play_;
    G4UIcmdWithoutParameter stop_;
    G4UIcmdWithoutParameter status_;
    G4UIdirectory displayDirectory_;
    G4UIcmdWithABool beam_;
    G4UIcmdWithoutParameter displayStatus_;
    FrameDisplay& display_;
};

unsigned char doomKey(int key)
{
    switch (key) {
    case Qt::Key_W:
    case Qt::Key_Up: return KEY_UPARROW;
    case Qt::Key_S:
    case Qt::Key_Down: return KEY_DOWNARROW;
    case Qt::Key_A: return KEY_STRAFE_L;
    case Qt::Key_D: return KEY_STRAFE_R;
    case Qt::Key_Left: return KEY_LEFTARROW;
    case Qt::Key_Right: return KEY_RIGHTARROW;
    case Qt::Key_Space:
    case Qt::Key_E: return KEY_USE;
    case Qt::Key_Control: return KEY_FIRE;
    case Qt::Key_Shift: return KEY_RSHIFT;
    case Qt::Key_Alt: return KEY_RALT;
    case Qt::Key_Return:
    case Qt::Key_Enter: return KEY_ENTER;
    case Qt::Key_Escape: return KEY_ESCAPE;
    case Qt::Key_F10: return KEY_F10;
    case Qt::Key_Y: return 'y';
    case Qt::Key_N: return 'n';
    case Qt::Key_Tab: return KEY_TAB;
    case Qt::Key_Backspace: return KEY_BACKSPACE;
    case Qt::Key_Pause: return KEY_PAUSE;
    case Qt::Key_Minus: return KEY_MINUS;
    case Qt::Key_Plus:
    case Qt::Key_Equal: return KEY_EQUALS;
    default:
        if (key >= Qt::Key_0 && key <= Qt::Key_9) {
            return static_cast<unsigned char>('0' + key - Qt::Key_0);
        }
        return 0;
    }
}

class GameScreen final : public QWidget {
public:
    explicit GameScreen(QWidget* parent, Benchmark* benchmark)
        : QWidget(parent), benchmark_(benchmark),
          phosphor_(ParticleDisplay::Width, ParticleDisplay::Height, QImage::Format_RGB888)
    {
        setFocusPolicy(Qt::StrongFocus);
        setMouseTracking(true);
        setMinimumSize(320, 240);
        setAttribute(Qt::WA_OpaquePaintEvent);
        phosphor_.fill(0);
    }

    void releaseMouseLook()
    {
        mouseLookRequested_ = false;
        suspendMouseLook();
    }

    void syncMouseLook()
    {
        if (!mouseLookRequested_ || !hasFocus() || !doom_accepts_mouse_look()) {
            suspendMouseLook();
            return;
        }
        if (mouseLook_) return;

        if (!absoluteMouse_ &&
            (QGuiApplication::platformName() != QStringLiteral("xcb") || !relativeMouse_.start())) {
            G4cout << "Relative mouse requires X11 with XInput 2.2. Use Shift+F8 for cursor input." << G4endl;
            mouseLookRequested_ = false;
            return;
        }

        grabMouse(QCursor(Qt::BlankCursor));
        mouseLook_ = mouseGrabber() == this;
        if (!mouseLook_) {
            mouseLookRequested_ = false;
            relativeMouse_.stop();
        } else if (absoluteMouse_) {
            lastMouseX_ = QCursor::pos().x();
        }
    }

    void sampleMouseLook()
    {
        const double dx = relativeMouse_.takeHorizontal(remoteDesktop_);
        if (!repositioningMouse_ && dx != 0) gameInput.moveMouse(dx);
    }

    void scanFrame(FrameDisplay& display)
    {
        if (!DG_ScreenBuffer) {
            return;
        }

        // DoomGeneric and the particle screen share the native raster.
        static_assert(DOOMGENERIC_RESX == ParticleDisplay::Width);
        static_assert(DOOMGENERIC_RESY == ParticleDisplay::Height);
        ParticleDisplay::Raster signal;
        if (display.beamEnabled()) {
            for (std::size_t index = 0; index < signal.size(); ++index) {
                const auto pixel = DG_ScreenBuffer[index];
                signal[index] = {static_cast<std::uint8_t>(pixel >> 16),
                                 static_cast<std::uint8_t>(pixel >> 8),
                                 static_cast<std::uint8_t>(pixel)};
            }
        } else {
            signal.fill({});
        }
        const int tic = doom_game_tic();
        if (benchmark_) benchmark_->scan(tic, signal);
        display.submit(signal, tic);
    }

    void present(int tic, const ParticleDisplay::Exposure& exposure)
    {
        constexpr int rowBytes = ParticleDisplay::Width * sizeof(ParticleDisplay::Pixel);
        static_assert(rowBytes % 4 == 0);
        Q_ASSERT(phosphor_.bytesPerLine() == rowBytes);
        std::memcpy(phosphor_.bits(), exposure.phosphor.data(), rowBytes * ParticleDisplay::Height);
        renderedTic_ = tic;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        // Display the raster at the original game's 4:3 aspect ratio.
        const QSize viewport = QSize(4, 3).scaled(size(), Qt::KeepAspectRatio);
        const QRect target(QPoint((width() - viewport.width()) / 2,
                                  (height() - viewport.height()) / 2), viewport);
        if (target.width() < width()) {
            painter.fillRect(0, 0, target.left(), height(), Qt::black);
            painter.fillRect(target.right() + 1, 0, width() - target.right() - 1, height(), Qt::black);
        }
        if (target.height() < height()) {
            painter.fillRect(0, 0, width(), target.top(), Qt::black);
            painter.fillRect(0, target.bottom() + 1, width(), height() - target.bottom() - 1, Qt::black);
        }
        painter.drawImage(target, phosphor_);
        painter.end();
        if (benchmark_) benchmark_->painted(renderedTic_);
    }

    bool event(QEvent* event) override
    {
        if (event->type() == QEvent::UngrabMouse && mouseLook_) {
            mouseLookRequested_ = false;
            clearMouseLook();
        }
        if (event->type() == QEvent::ShortcutOverride) {
            auto* key = static_cast<QKeyEvent*>(event);
            if (doomKey(key->key()) || key->key() == Qt::Key_F8 ||
                key->key() == Qt::Key_F9 || key->key() == Qt::Key_F11) {
                event->accept();
                return true;
            }
        }
        return QWidget::event(event);
    }

    bool focusNextPrevChild(bool) override { return false; }

    void keyPressEvent(QKeyEvent* event) override
    {
        if (event->isAutoRepeat()) return;
        if (event->key() == Qt::Key_F8) {
            const bool absolute = event->modifiers().testFlag(Qt::ShiftModifier);
            if (absoluteMouse_ != absolute) suspendMouseLook();
            absoluteMouse_ = absolute;
            mouseLookRequested_ = true;
            syncMouseLook();
            return;
        }
        if (event->key() == Qt::Key_F9) {
            releaseMouseLook();
            return;
        }
        if (event->key() == Qt::Key_Escape) {
            relativeMouse_.takeHorizontal(false);
            gameInput.clearMouse();
        }
        if (event->key() == Qt::Key_F11) {
            suspendMouseLook();
            auto* host = window();
            if (host->isFullScreen()) {
                host->showNormal();
            } else {
                host->showFullScreen();
            }
        } else {
            press(event->key(), doomKey(event->key()));
        }
    }

    void keyReleaseEvent(QKeyEvent* event) override
    {
        if (!event->isAutoRepeat()) {
            release(event->key());
        }
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        setFocus();
        if (event->button() == Qt::LeftButton) {
            press(MouseFire, KEY_FIRE);
        } else if (event->button() == Qt::RightButton && mouseLook_) {
            repositioningMouse_ = true;
            relativeMouse_.takeHorizontal(false);
            lastMouseX_.reset();
            gameInput.clearMouse();
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton) {
            release(MouseFire);
        } else if (event->button() == Qt::RightButton && mouseLook_) {
            relativeMouse_.takeHorizontal(false);
            repositioningMouse_ = false;
            if (absoluteMouse_) lastMouseX_ = event->globalPosition().toPoint().x();
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (!mouseLook_) return;
        if (!doom_accepts_mouse_look()) {
            suspendMouseLook();
            return;
        }
        if (!absoluteMouse_ || repositioningMouse_) return;

        const int globalX = event->globalPosition().toPoint().x();
        const auto previousX = std::exchange(lastMouseX_, globalX);
        const int dx = previousX ? globalX - *previousX : 0;
        // A remote cursor can jump when returning to the browser window.
        if (std::abs(dx) <= std::max(160, width() / 5)) gameInput.moveMouse(dx);
    }

    void focusOutEvent(QFocusEvent* event) override
    {
        releaseMouseLook();
        while (!active_.empty()) {
            release(active_.begin()->first);
        }
        QWidget::focusOutEvent(event);
    }

private:
    void suspendMouseLook()
    {
        if (!mouseLook_) return;
        clearMouseLook();
        if (mouseGrabber() == this) releaseMouse();
    }

    void clearMouseLook()
    {
        mouseLook_ = false;
        repositioningMouse_ = false;
        relativeMouse_.stop();
        lastMouseX_.reset();
        gameInput.clearMouse();
        release(MouseFire);
    }

    bool activeCode(unsigned char code) const
    {
        return std::any_of(active_.begin(), active_.end(),
                           [code](const auto& key) { return key.second == code; });
    }

    void press(int input, unsigned char code)
    {
        if (!code || active_.count(input)) {
            return;
        }
        if (!activeCode(code)) {
            gameInput.keyboardKey(true, code);
        }
        active_.emplace(input, code);
    }

    void release(int input)
    {
        const auto key = active_.find(input);
        if (key == active_.end()) {
            return;
        }
        const auto code = key->second;
        active_.erase(key);
        if (!activeCode(code)) {
            gameInput.keyboardKey(false, code);
        }
    }

    static constexpr int MouseFire = -1;
    const bool remoteDesktop_ = qEnvironmentVariableIsSet("CHROME_REMOTE_DESKTOP_SESSION");
    RelativeMouse relativeMouse_;
    bool mouseLookRequested_ = false;
    bool mouseLook_ = false;
    bool absoluteMouse_ = false;
    bool repositioningMouse_ = false;
    std::optional<int> lastMouseX_;
    std::map<int, unsigned char> active_;
    Benchmark* benchmark_;
    QImage phosphor_;
    int renderedTic_ = -1;
};

void addCrtFocusMenu(GameScreen& screen, FrameDisplay& display)
{
    auto* menu = new QMenu(&screen);
    menu->addSection(QStringLiteral("CRT beam focus"));
    auto* group = new QActionGroup(menu);
    const double initialSigma = crtSpotSigma();
    for (std::size_t index = 0; index < CrtFocusPresets.size(); ++index) {
        const auto& preset = CrtFocusPresets[index];
        const auto label = QStringLiteral("&%1  %2  (%3 px)")
            .arg(index + 1).arg(preset.name).arg(preset.sigmaPixels, 0, 'f', 2);
        auto* action = menu->addAction(label);
        group->addAction(action);
        action->setCheckable(true);
        action->setChecked(initialSigma == preset.sigmaPixels);
        QObject::connect(action, &QAction::triggered, &screen, [&screen, &display, sigma = preset.sigmaPixels] {
            display.setSpotSigma(sigma);
            screen.scanFrame(display);
        });
    }

    auto* shortcut = new QShortcut(QKeySequence(Qt::Key_F7), &screen);
    shortcut->setContext(Qt::WidgetShortcut);
    shortcut->setAutoRepeat(false);
    QObject::connect(shortcut, &QShortcut::activated, &screen, [&screen, menu, group] {
        screen.releaseMouseLook();
        menu->popup(screen.mapToGlobal(QPoint(18, 18)));
        if (auto* selected = group->checkedAction()) {
            menu->setActiveAction(selected);
        }
    });
    QObject::connect(menu, &QMenu::aboutToHide, &screen, [&screen] {
        QTimer::singleShot(0, &screen, [&screen] { screen.setFocus(); });
    });
}

}  // namespace

extern "C" {

void __real_I_Quit();

void __wrap_I_Quit()
{
    // The engine's exit hooks can call exit(0). Run them after Qt unwinds.
    doomQuitRequested = true;
    QCoreApplication::quit();
}

void DG_Init() {}
void DG_SetWindowTitle(const char*) {}

void DG_DrawFrame()
{
    frameReady = true;
}

void DG_SleepMs(uint32_t ms) { QThread::msleep(ms); }

uint32_t DG_GetTicksMs()
{
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        Clock::now() - started);
    return static_cast<uint32_t>(elapsed.count());
}

int doom_key_poll_open() { return gameInput.pollOpen(); }
int doom_take_mouse_x() { return gameInput.takeMouseX(); }

int DG_GetKey(int* pressed, unsigned char* key)
{
    GameKey event;
    if (!gameInput.nextKey(event)) {
        return 0;
    }
    *pressed = event.down;
    *key = event.code;
    return 1;
}

}  // extern "C"

static int run(int argc, char* argv[])
{
    if (argc == 1) {
        std::cerr << "Launch with run.sh or pass -iwad /path/to/game.wad.\n";
        return 2;
    }
    const auto mode = displayMode();
    if (std::strcmp(argv[1], "--beam-worker") == 0) return runDisplayWorker(mode);
    if (std::strcmp(argv[1], "--verify-display") == 0) {
        return verifyDisplay(argc > 2 ? std::stod(argv[2]) : 0.5, argc > 3 ? argv[3] : "",
                             argc > 4 ? std::stod(argv[4]) : 0.0, argc > 5 ? argv[5] : "");
    }
    if (std::strcmp(argv[1], "--render-crt-presets") == 0) {
        if (argc == 4) return renderCrtPresets(argv[2], argv[3]);
        std::cerr << "Usage: --render-crt-presets capture.rgb output-directory\n";
        return 2;
    }
    std::unique_ptr<Benchmark> benchmark;
    if (const auto* output = std::getenv("G4DOOM_BENCH_FILE")) benchmark = std::make_unique<Benchmark>(output);

    // Geant4 and Doom both parse argv. Give Qt only the executable name.
    char* uiArgv[] = {argv[0], nullptr};
    G4UIExecutive session(1, uiArgv, "Qt");
    auto* ui = dynamic_cast<G4UIQt*>(session.GetSession());
    if (!ui) {
        std::cerr << "This application requires the Geant4 Qt session.\n";
        return 1;
    }
    ui->DefaultIcons(false);

    auto* tab = new QWidget;
    auto* layout = new QVBoxLayout(tab);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto* screen = new GameScreen(tab, benchmark.get());
    layout->addWidget(screen, 1);
    if (!ui->AddTabWidget(tab, "Doom")) {
        delete tab;
        return 1;
    }

    auto* window = ui->GetMainWindow();
    window->setWindowTitle(QStringLiteral("Geant4 RGB \u2014 Doom"));
    if (benchmark) {
        window->resize(960, 720);
    } else {
        window->resize(1200, 860);
        window->setWindowState(Qt::WindowMaximized);
    }

    QDockWidget* console = nullptr;
    for (auto* dock : window->findChildren<QDockWidget*>(QString(), Qt::FindDirectChildrenOnly)) {
        if (window->dockWidgetArea(dock) == Qt::BottomDockWidgetArea) {
            console = dock;
        }
        dock->hide();
    }
    if (auto* menu = window->menuWidget()) {
        menu->hide();
    }
    auto* tabs = ui->GetViewerTabWidget();
    tabs->tabBar()->hide();
    tabs->setCurrentWidget(tab);

    FrameDisplay display(mode, [screen](int tic, const auto& exposure) { screen->present(tic, exposure); });
    doomgeneric_Create(argc, argv);
    DoomCommands commands(display);
    if (mode == DisplayMode::Crt) addCrtFocusMenu(*screen, display);
    if (console) {
        auto* shortcut = new QShortcut(QKeySequence(Qt::Key_F2), window);
        QObject::connect(shortcut, &QShortcut::activated, tab, [console, screen] {
            if (!console->isVisible()) screen->releaseMouseLook();
            console->setVisible(!console->isVisible());
            if (!console->isVisible()) {
                screen->setFocus();
            }
        });
    }
    const bool paced = mode == DisplayMode::LutPaced || mode == DisplayMode::Crt;
    QTimer frameTimer;
    frameTimer.setSingleShot(paced);
    frameTimer.setTimerType(Qt::PreciseTimer);
    QObject::connect(&frameTimer, &QTimer::timeout, tab, [&display, &frameTimer, screen, paced] {
        screen->sampleMouseLook();
        doomgeneric_Tick();
        screen->syncMouseLook();
        if (frameReady) {
            frameReady = false;
            screen->scanFrame(display);
        }
        if (paced) frameTimer.start(doom_ms_until_next_tic());
    });
    int exitCode = 0;
    QTimer::singleShot(0, tab, [&] {
        screen->setFocus();
        if (benchmark) {
            benchmark->start();
            QTimer::singleShot(benchmark->durationMs() + 50, Qt::PreciseTimer, tab, [&] {
                frameTimer.stop();
                exitCode = benchmark->finish(mode);
                QCoreApplication::exit(exitCode);
            });
        }
        frameTimer.start(paced ? doom_ms_until_next_tic() : 16);
    });
    session.SessionStart();
    frameTimer.stop();
    if (!benchmark) showDoomQuitMessage();
    return exitCode;
}

int main(int argc, char* argv[])
{
    const int status = run(argc, argv);
    if (doomQuitRequested) __real_I_Quit();
    return status;
}
