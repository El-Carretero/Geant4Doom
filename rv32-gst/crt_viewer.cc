// SPDX-License-Identifier: GPL-2.0-or-later
#include "display-backend.hh"
#include "quit-message.hh"

#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QFocusEvent>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QTimer>
#include <QWidget>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <iostream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace {
constexpr int frameWidth = ParticleDisplay::Width;
constexpr int frameHeight = ParticleDisplay::Height;
constexpr auto ppmHeader = std::string_view{"P6\n320 200\n255\n"};
constexpr auto frameBytes = sizeof(ParticleDisplay::Raster);
static_assert(frameWidth == 320 && frameHeight == 200 && frameBytes == 192000);

struct Options {
    QString frame;
    QString keys;
    QString snapshot;
    bool once = false;
    bool doomGenericKeys = false;
    int timeoutMs = 15000;
};

Options parseOptions(int argc, char** argv)
{
    Options options;
    for (int i = 1; i < argc; ++i) {
        const auto flag = std::string_view{argv[i]};
        const auto next = [&]() {
            if (++i >= argc) throw std::runtime_error("Missing argument for " + std::string(flag));
            return QString::fromLocal8Bit(argv[i]);
        };
        if (flag == "--frame") options.frame = next();
        else if (flag == "--keys") options.keys = next();
        else if (flag == "--snapshot") options.snapshot = next();
        else if (flag == "--once") options.once = true;
        else if (flag == "--doomgeneric-keys") options.doomGenericKeys = true;
        else if (flag == "--timeout-ms") {
            bool ok = false;
            options.timeoutMs = next().toInt(&ok);
            if (!ok || options.timeoutMs <= 0) throw std::runtime_error("Invalid frame timeout");
        } else throw std::runtime_error("Unknown option " + std::string(flag));
    }
    if (options.frame.isEmpty()) throw std::runtime_error("--frame is required");
    if (!options.snapshot.isEmpty() && !options.once) {
        throw std::runtime_error("--snapshot requires --once");
    }
    return options;
}

struct FrameIdentity {
    dev_t device;
    ino_t inode;
    timespec written;

    bool operator==(const FrameIdentity& other) const
    {
        return device == other.device && inode == other.inode &&
               written.tv_sec == other.written.tv_sec && written.tv_nsec == other.written.tv_nsec;
    }
};

class Frames {
public:
    explicit Frames(QString path) : path_(std::move(path)) {}

    bool readNew(ParticleDisplay::Raster& raster)
    {
        QFile file(path_);
        if (!file.open(QIODevice::ReadOnly)) return false;
        struct stat info {};
        if (fstat(file.handle(), &info) != 0 || !S_ISREG(info.st_mode) ||
            info.st_size != static_cast<off_t>(ppmHeader.size() + frameBytes)) return false;
        const FrameIdentity id{info.st_dev, info.st_ino, info.st_mtim};
        if (last_ && *last_ == id) return false;
        const auto header = file.read(ppmHeader.size());
        if (std::string_view(header.constData(), header.size()) != ppmHeader) return false;
        if (file.read(reinterpret_cast<char*>(raster.data()), frameBytes) != frameBytes) return false;
        last_ = id;
        return true;
    }

private:
    QString path_;
    std::optional<FrameIdentity> last_;
};

class KeySocket {
public:
    explicit KeySocket(const QString& path)
    {
        if (path.isEmpty()) return;
        const auto encoded = QFile::encodeName(path);
        if (encoded.size() >= static_cast<qsizetype>(sizeof(destination_.sun_path))) {
            throw std::runtime_error("Key socket path is too long");
        }
        fd_ = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd_ < 0) throw std::runtime_error("Could not create key socket");
        destination_.sun_family = AF_UNIX;
        std::memcpy(destination_.sun_path, encoded.constData(), encoded.size() + 1);
        destinationSize_ = offsetof(sockaddr_un, sun_path) + encoded.size() + 1;
    }

    ~KeySocket() { if (fd_ >= 0) close(fd_); }
    KeySocket(const KeySocket&) = delete;
    KeySocket& operator=(const KeySocket&) = delete;

    void send(bool down, unsigned char code)
    {
        if (fd_ < 0) return;
        const std::array<unsigned char, 2> event{static_cast<unsigned char>(down), code};
        const auto sent = sendto(fd_, event.data(), event.size(), 0,
                                 reinterpret_cast<const sockaddr*>(&destination_), destinationSize_);
        if (sent != static_cast<ssize_t>(event.size()) && !failed_) {
            std::cerr << "CRT input socket: " << std::strerror(errno) << '\n';
        }
        failed_ = sent != static_cast<ssize_t>(event.size());
    }

private:
    int fd_ = -1;
    sockaddr_un destination_{};
    socklen_t destinationSize_ = 0;
    bool failed_ = false;
};

unsigned char doomKey(int key, bool doomGeneric)
{
    switch (key) {
    case Qt::Key_W:
    case Qt::Key_Up: return 0xad;
    case Qt::Key_S:
    case Qt::Key_Down: return 0xaf;
    case Qt::Key_A: return doomGeneric ? 0xa0 : ',';
    case Qt::Key_D: return doomGeneric ? 0xa1 : '.';
    case Qt::Key_Left: return 0xac;
    case Qt::Key_Right: return 0xae;
    case Qt::Key_E:
    case Qt::Key_Space: return doomGeneric ? 0xa2 : ' ';
    case Qt::Key_Control: return doomGeneric ? 0xa3 : 0x9d;
    case Qt::Key_Shift: return 0xb6;
    case Qt::Key_Alt: return 0xb8;
    case Qt::Key_Return:
    case Qt::Key_Enter: return 13;
    case Qt::Key_Escape: return 27;
    case Qt::Key_Y: return 'y';
    case Qt::Key_N: return 'n';
    case Qt::Key_Tab: return 9;
    case Qt::Key_Backspace: return 127;
    case Qt::Key_Pause: return 0xff;
    case Qt::Key_Minus: return '-';
    case Qt::Key_Plus:
    case Qt::Key_Equal: return '=';
    case Qt::Key_F12: return 0xd8;
    default:
        if (key >= Qt::Key_0 && key <= Qt::Key_9) return '0' + key - Qt::Key_0;
        if (key >= Qt::Key_F1 && key <= Qt::Key_F10) return 0xbb + key - Qt::Key_F1;
        return 0;
    }
}

class Screen final : public QWidget {
public:
    Screen(KeySocket& keys, bool doomGenericKeys)
        : keys_(keys), doomGenericKeys_(doomGenericKeys),
          phosphor_(frameWidth, frameHeight, QImage::Format_RGB888)
    {
        setWindowTitle(QStringLiteral("Doom / RV32IM / Geant4"));
        setFocusPolicy(Qt::StrongFocus);
        setMinimumSize(320, 240);
        resize(960, 720);
        phosphor_.fill(0);
    }

    ~Screen() override { releaseAll(); }

    void present(const ParticleDisplay::Exposure& exposure)
    {
        for (int y = 0; y < frameHeight; ++y) {
            std::memcpy(phosphor_.scanLine(y), exposure.phosphor.data() + y * frameWidth, frameWidth * 3);
        }
        update();
    }

    bool save(const QString& path) const { return phosphor_.save(path); }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), Qt::black);
        QSize size(4, 3);
        size.scale(this->size(), Qt::KeepAspectRatio);
        QRect fitted(QPoint(0, 0), size);
        fitted.moveCenter(rect().center());
        painter.drawImage(fitted, phosphor_);
    }

    void keyPressEvent(QKeyEvent* event) override
    {
        if (event->isAutoRepeat()) return;
        if (event->key() == Qt::Key_F11) {
            if (isFullScreen()) showNormal();
            else showFullScreen();
            return;
        }
        const auto code = doomKey(event->key(), doomGenericKeys_);
        if (code) press(event->key(), code);
        else QWidget::keyPressEvent(event);
    }

    void keyReleaseEvent(QKeyEvent* event) override
    {
        if (!event->isAutoRepeat()) release(event->key());
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        setFocus(Qt::MouseFocusReason);
        if (event->button() == Qt::LeftButton) press(mouseInput, doomKey(Qt::Key_Control, doomGenericKeys_));
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton) release(mouseInput);
    }

    void focusOutEvent(QFocusEvent* event) override
    {
        releaseAll();
        QWidget::focusOutEvent(event);
    }

private:
    void press(int input, unsigned char code)
    {
        if (pressed_.emplace(input, code).second && uses_[code]++ == 0) keys_.send(true, code);
    }

    void release(int input)
    {
        const auto position = pressed_.find(input);
        if (position == pressed_.end()) return;
        const auto code = position->second;
        pressed_.erase(position);
        if (--uses_[code] == 0) keys_.send(false, code);
    }

    void releaseAll()
    {
        while (!pressed_.empty()) release(pressed_.begin()->first);
    }

    static constexpr int mouseInput = 0x40000000;
    KeySocket& keys_;
    bool doomGenericKeys_;
    QImage phosphor_;
    std::array<unsigned, 256> uses_{};
    std::map<int, unsigned char> pressed_;
};
} // namespace

int main(int argc, char** argv)
{
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--farewell") {
            QApplication app(argc, argv);
            showDoomQuitMessage();
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--beam-worker") {
            QCoreApplication worker(argc, argv);
            return runDisplayWorker(displayMode());
        }
        if (argc == 2 && std::string_view(argv[1]) == "--help") {
            std::cout << "Usage: rv32-doom-crt --frame latest.ppm [--keys input.sock]"
                         " [--doomgeneric-keys] [--once [--snapshot screenshot.png]]"
                         " [--timeout-ms milliseconds]\n"
                         "       rv32-doom-crt --farewell\n";
            return 0;
        }
        const auto options = parseOptions(argc, argv);
        QApplication app(argc, argv);
        KeySocket keys(options.keys);
        Screen screen(keys, options.doomGenericKeys);
        Frames frames(options.frame);
        auto firstPaint = true;
        FrameDisplay display(displayMode(), [&](int frame, const auto& exposure) {
            screen.present(exposure);
            if (firstPaint) {
                firstPaint = false;
                std::cout << "CRT_FRAME " << frame << " emitted " << exposure.emitted[0] << ' '
                          << exposure.emitted[1] << ' ' << exposure.emitted[2] << " hits "
                          << exposure.hits[0] << ' ' << exposure.hits[1] << ' ' << exposure.hits[2]
                          << std::endl;
            }
            if (!options.once) return;
            if (!options.snapshot.isEmpty() && !screen.save(options.snapshot)) {
                std::cerr << "Could not save CRT snapshot\n";
                app.exit(2);
            } else app.quit();
        });
        if (!options.once) screen.show();
        QTimer poll;
        poll.setTimerType(Qt::PreciseTimer);
        int nextFrame = 0;
        QObject::connect(&poll, &QTimer::timeout, [&] {
            ParticleDisplay::Raster raster;
            if (!frames.readNew(raster)) return;
            if (options.once) poll.stop();
            display.submit(raster, nextFrame++);
        });
        if (options.once) QTimer::singleShot(options.timeoutMs, &app, [&] {
            std::cerr << "Timed out waiting for a complete CRT exposure\n";
            app.exit(2);
        });
        poll.start(10);
        return app.exec();
    } catch (const std::exception& error) {
        std::cerr << "CRT viewer: " << error.what() << '\n';
        return 2;
    }
}
