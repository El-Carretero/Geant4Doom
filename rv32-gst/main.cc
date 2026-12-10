#include "rv32_machine.hh"
#include "gst_nand_rates.hh"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace {
using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;
using gst::Rv32Machine;
constexpr unsigned kWidth = 320;
constexpr unsigned kHeight = 200;
constexpr std::size_t kPixels = kWidth * kHeight;
constexpr uint64_t kIdleStep = 1000000;
constexpr uint64_t kHashOffset = 14695981039346656037ULL;
constexpr uint64_t kHashPrime = 1099511628211ULL;

volatile std::sig_atomic_t interrupted = 0;
void stop_signal(int) { interrupted = 1; }

enum class HostCall : uint32_t {
    exit = 0x100,
    console,
    wad_size,
    wad_read,
    present,
    next_key,
    ticks_ms,
    sleep_ms,
    arguments,
};

struct Options {
    fs::path elf;
    fs::path wad;
    fs::path frame;
    fs::path first_frame;
    fs::path keys;
    fs::path input_script;
    fs::path report;
    fs::path metrics;
    fs::path audit;
    uint64_t frames = 0;
    uint64_t instruction_limit = 0;
    uint64_t audit_limit = 12;
    uint64_t audit_start = 1;
    uint64_t audit_stride = 100000;
    unsigned ram_mib = 32;
    std::string cpu = "interpreter";
    bool paged_fetch = false;
    unsigned gst_rays = 2048;
    uint64_t gst_seed = 73531;
    bool realtime = false;
    std::vector<std::string> guest_args;
};

const char* usage =
    "Usage: rv32-doom --elf FILE --wad IWAD [--frame FRAME.ppm] [--keys SOCKET] "
    "[--realtime] [--frames N] [--instructions N] [--first-frame FILE] "
    "[--input-script FILE] [--metrics FILE] [--audit FILE] [--audit-limit N] "
    "[--audit-start N] [--audit-stride N] [--ram-mib N] [--report FILE] "
    "[--cpu interpreter|circuit|gst|gst-candidate] [--fetch direct|page] [--gst-rays 128|512|2048] [--gst-seed N] "
    "[-- doom-options...]\n";

uint64_t number(const std::string& str) {
    std::size_t end = 0;
    if (str.empty() || str.front() == '-') {
        throw std::runtime_error("Expected a non-negative number: " + str);
    }
    const int base = str.compare(0, 2, "0x") == 0 ? 16 : 10;
    const auto value = std::stoull(str, &end, base);
    if (end != str.size()) {
        throw std::runtime_error("Invalid number: " + str);
    }
    return value;
}

Options parse_args(int argc, char** argv) {
    Options opts;
    for (int i = 1; i < argc; ++i) {
        const std::string key = argv[i];
        if (key == "--") {
            for (++i; i < argc; ++i) {
                opts.guest_args.push_back(argv[i]);
            }
            break;
        }
        if (key == "--realtime") {
            opts.realtime = true;
            continue;
        }
        if (++i == argc) {
            throw std::runtime_error("Missing value for " + key);
        }
        const std::string value = argv[i];
        if (key == "--elf") opts.elf = value;
        else if (key == "--wad") opts.wad = value;
        else if (key == "--frame") opts.frame = value;
        else if (key == "--first-frame") opts.first_frame = value;
        else if (key == "--keys") opts.keys = value;
        else if (key == "--input-script") opts.input_script = value;
        else if (key == "--report") opts.report = value;
        else if (key == "--metrics") opts.metrics = value;
        else if (key == "--audit") opts.audit = value;
        else if (key == "--audit-limit") opts.audit_limit = number(value);
        else if (key == "--audit-start") opts.audit_start = number(value);
        else if (key == "--audit-stride") opts.audit_stride = number(value);
        else if (key == "--frames") opts.frames = number(value);
        else if (key == "--instructions") opts.instruction_limit = number(value);
        else if (key == "--cpu") {
            if (value != "interpreter" && value != "circuit" && value != "gst" && value != "gst-candidate") {
                throw std::runtime_error("CPU must be interpreter, circuit, gst, or gst-candidate");
            }
            opts.cpu = value;
        } else if (key == "--fetch") {
            if (value != "direct" && value != "page") {
                throw std::runtime_error("Instruction fetch must be direct or page");
            }
            opts.paged_fetch = value == "page";
        } else if (key == "--gst-rays") {
            const auto rays = number(value);
            if (rays != 128 && rays != 512 && rays != 2048) {
                throw std::runtime_error("Calibrated GST ray counts are 128, 512, and 2048");
            }
            opts.gst_rays = static_cast<unsigned>(rays);
        } else if (key == "--gst-seed") opts.gst_seed = number(value);
        else if (key == "--ram-mib") {
            const auto size = number(value);
            if (size < 4 || size > 1024) {
                throw std::runtime_error("Guest RAM must be between 4 and 1024 MiB");
            }
            opts.ram_mib = static_cast<unsigned>(size);
        } else {
            throw std::runtime_error("Unknown option: " + key);
        }
    }
    if (opts.elf.empty() || opts.wad.empty()) {
        throw std::runtime_error("An ELF and an IWAD are required");
    }
    return opts;
}

std::vector<uint8_t> read_wad(const fs::path& file) {
    const auto size = fs::file_size(file);
    if (size < 12 || size > std::numeric_limits<int32_t>::max()) {
        throw std::runtime_error("IWAD size is out of range");
    }
    std::vector<uint8_t> wad(static_cast<std::size_t>(size));
    std::ifstream input(file, std::ios::binary);
    input.read(reinterpret_cast<char*>(wad.data()), static_cast<std::streamsize>(wad.size()));
    if (!input || std::memcmp(wad.data(), "IWAD", 4) != 0) {
        throw std::runtime_error("Unable to read the guest IWAD: " + file.string());
    }
    return wad;
}

class KeyboardSocket {
public:
    explicit KeyboardSocket(const fs::path& path) : path_(path) {
        if (path.empty()) return;
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        const auto name = path.string();
        if (name.size() >= sizeof address.sun_path) {
            throw std::runtime_error("Keyboard socket path is too long");
        }
        std::memcpy(address.sun_path, name.c_str(), name.size() + 1);
        descriptor_ = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (descriptor_ < 0) {
            throw std::runtime_error("Keyboard socket: " + std::string(std::strerror(errno)));
        }
        if (bind(descriptor_, reinterpret_cast<sockaddr*>(&address), sizeof address) != 0) {
            const auto error = std::string(std::strerror(errno));
            close(descriptor_);
            descriptor_ = -1;
            throw std::runtime_error("Keyboard bind: " + error);
        }
        if (chmod(path_.c_str(), 0600) != 0) {
            const auto error = std::string(std::strerror(errno));
            close(descriptor_);
            unlink(path_.c_str());
            descriptor_ = -1;
            throw std::runtime_error("Keyboard chmod: " + error);
        }
    }
    KeyboardSocket(const KeyboardSocket&) = delete;
    KeyboardSocket& operator=(const KeyboardSocket&) = delete;
    ~KeyboardSocket() {
        if (descriptor_ >= 0) {
            close(descriptor_);
            unlink(path_.c_str());
        }
    }
    uint32_t next() const {
        if (descriptor_ < 0) return 0;
        uint8_t packet[3];
        const auto received = recv(descriptor_, packet, sizeof packet, 0);
        if (received != 2 || packet[0] > 1 || !packet[1]) return 0;
        return (packet[0] ? 0x100U : 0x200U) | packet[1];
    }

private:
    fs::path path_;
    int descriptor_ = -1;
};

struct KeyEvent {
    uint64_t frame;
    uint32_t packed;
};

std::vector<KeyEvent> read_keys(const fs::path& path) {
    std::vector<KeyEvent> items;
    if (path.empty()) return items;
    std::ifstream file(path);
    if (!file) throw std::runtime_error("Cannot open input script: " + path.string());
    std::string line;
    uint64_t previous = 0;
    while (std::getline(file, line)) {
        const auto comment = line.find('#');
        if (comment != std::string::npos) line.erase(comment);
        std::istringstream row(line);
        std::string frame, action, key, extra;
        if (!(row >> frame)) continue;
        if (!(row >> action >> key) || row >> extra) {
            throw std::runtime_error("Expected frame, down or up, key in input script");
        }
        const auto index = number(frame);
        const auto code = number(key);
        if (index < previous || (action != "down" && action != "up") || code < 1 || code > 255) {
            throw std::runtime_error("Invalid or unsorted input script event");
        }
        items.push_back({index, static_cast<uint32_t>(code) | (action == "down" ? 0x100U : 0x200U)});
        previous = index;
    }
    return items;
}

void open_output(std::ofstream& stream, const fs::path& path, const char* heading) {
    if (path.empty()) return;
    stream.open(path);
    if (!stream) throw std::runtime_error("Cannot open output: " + path.string());
    stream << heading;
}

void write_frame(const fs::path& path, const std::vector<uint8_t>& rgb) {
    if (path.empty()) return;
    std::string staged = path.string() + ".tmp.XXXXXX";
    const int fd = mkstemp(staged.data());
    if (fd < 0) throw std::runtime_error("Unable to create temporary frame: " + path.string());
    try {
        std::unique_ptr<FILE, decltype(&std::fclose)> file(fdopen(fd, "wb"), &std::fclose);
        if (!file) {
            close(fd);
            throw std::runtime_error("Unable to open frame stream: " + path.string());
        }
        if (std::fputs("P6\n320 200\n255\n", file.get()) == EOF ||
            std::fwrite(rgb.data(), 1, rgb.size(), file.get()) != rgb.size() ||
            std::fclose(file.release()) != 0) {
            throw std::runtime_error("Unable to write frame: " + path.string());
        }
        fs::rename(staged, path);
    } catch (...) {
        std::error_code ignored;
        fs::remove(staged, ignored);
        throw;
    }
}

std::string json_string(const std::string& input) {
    std::ostringstream out;
    out << '"';
    for (unsigned char c : input) {
        if (c == '"' || c == '\\') out << '\\' << char(c);
        else if (c < 32) out << "\\u" << std::hex << std::setfill('0') << std::setw(4) << unsigned(c);
        else out << char(c);
    }
    out << '"';
    return out.str();
}

class Host {
public:
    explicit Host(const Options& opts)
        : opts_(opts), wad_(read_wad(opts.wad)), keyboard_(opts.keys),
          scripted_keys_(read_keys(opts.input_script)), rgb_(kPixels * 3) {
        open_output(metrics_, opts_.metrics, "frame,gametic,instructions,virtual_ms,wall_seconds,fnv64,keys\n");
        open_output(audit_, opts_.audit, "pc,op,a,b,result,rd,frame\n");
    }

    int run() {
        Rv32Machine machine(std::size_t{opts_.ram_mib} * 1024 * 1024);
        machine.load_elf(opts_.elf.string());
        if (opts_.cpu == "circuit") machine.use_circuit();
        else if (opts_.cpu == "gst" || opts_.cpu == "gst-candidate") {
            machine.use_gst_circuit(gst::circuit::calibrated_nand_rates(opts_.gst_rays),
                                    opts_.gst_seed, opts_.cpu == "gst-candidate");
        }
        if (opts_.paged_fetch) machine.use_instruction_pages();
        machine.on_ecall = [this](Rv32Machine& cpu) { ecall(cpu); };
        if (audit_.is_open()) {
            machine.on_add = [this, &machine](uint32_t pc, const char* op, uint32_t a, uint32_t b,
                                             uint32_t result, unsigned rd) {
                if (frames_ < opts_.audit_start || audit_count_ >= opts_.audit_limit ||
                    machine.instructions() < next_audit_) return;
                audit_ << "0x" << std::hex << pc << ',' << op << ",0x" << a << ",0x" << b
                       << ",0x" << result << std::dec << ',' << rd << ',' << frames_ << '\n';
                ++audit_count_;
                next_audit_ = machine.instructions() + opts_.audit_stride;
            };
        }
        started_ = Clock::now();
        while (!machine.stopped() && !interrupted) {
            auto batch = kIdleStep;
            if (opts_.instruction_limit) {
                if (machine.instructions() >= opts_.instruction_limit) {
                    reason_ = "instruction_limit";
                    break;
                }
                batch = std::min(batch, opts_.instruction_limit - machine.instructions());
            }
            try {
                machine.run(batch);
            } catch (const std::runtime_error& error) {
                const auto* stats = machine.fault_stats();
                if (!stats || (!stats->wrong && !stats->invalid)) throw;
                cpu_error_ = error.what();
                reason_ = "cpu_fault";
                status_ = 4;
                break;
            }
        }
        if (interrupted && reason_.empty()) reason_ = "signal";
        if (reason_.empty()) reason_ = "guest_exit";
        write_report(machine);
        if (reason_ == "instruction_limit") return 3;
        return status_;
    }

private:
    uint64_t elapsed_ms() const {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started_).count());
    }

    void ecall(Rv32Machine& cpu) {
        const auto call = static_cast<HostCall>(cpu.reg(17));
        const uint32_t a = cpu.reg(10), b = cpu.reg(11), c = cpu.reg(12);
        switch (call) {
            case HostCall::exit:
                status_ = static_cast<int>(a & 255);
                reason_ = "guest_exit";
                cpu.stop();
                break;
            case HostCall::console:
                if (b) std::cout.write(reinterpret_cast<const char*>(cpu.data(a, b)), b).flush();
                cpu.set_reg(10, b);
                break;
            case HostCall::wad_size:
                cpu.set_reg(10, static_cast<uint32_t>(wad_.size()));
                break;
            case HostCall::wad_read: {
                const auto length = b >= wad_.size() ? 0 : std::min<std::size_t>(c, wad_.size() - b);
                if (length) std::memcpy(cpu.data(a, length), wad_.data() + b, length);
                cpu.set_reg(10, static_cast<uint32_t>(length));
                break;
            }
            case HostCall::present:
                if (b != kWidth || c != kHeight) throw std::runtime_error("Expected 320x200 guest frame");
                present(cpu, a);
                cpu.set_reg(10, 0);
                break;
            case HostCall::next_key: {
                uint32_t key = keyboard_.next();
                if (!key && next_scripted_ != scripted_keys_.size() &&
                    scripted_keys_[next_scripted_].frame <= frames_) {
                    key = scripted_keys_[next_scripted_++].packed;
                }
                if (key) ++key_events_;
                cpu.set_reg(10, key);
                break;
            }
            case HostCall::ticks_ms:
                cpu.set_reg(10, static_cast<uint32_t>(opts_.realtime ? elapsed_ms() : virtual_ms_++));
                break;
            case HostCall::sleep_ms:
                if (opts_.realtime) std::this_thread::sleep_for(std::chrono::milliseconds(a));
                else virtual_ms_ += a;
                cpu.set_reg(10, 0);
                break;
            case HostCall::arguments: {
                uint64_t size = 0;
                for (const auto& arg : opts_.guest_args) size += arg.size() + 1;
                if (size > b) {
                    cpu.set_reg(10, UINT32_MAX);
                    break;
                }
                if (!size) {
                    cpu.set_reg(10, 0);
                    break;
                }
                auto* out = cpu.data(a, static_cast<std::size_t>(size));
                for (const auto& arg : opts_.guest_args) {
                    std::memcpy(out, arg.c_str(), arg.size() + 1);
                    out += arg.size() + 1;
                }
                cpu.set_reg(10, static_cast<uint32_t>(opts_.guest_args.size()));
                break;
            }
            default: {
                std::ostringstream error;
                error << "Unsupported guest call 0x" << std::hex << cpu.reg(17)
                      << " at 0x" << cpu.pc() - 4;
                throw std::runtime_error(error.str());
            }
        }
    }

    void present(Rv32Machine& cpu, uint32_t address) {
        const auto* pixels = cpu.data(address, kPixels * 4);
        std::array<uint32_t, 8> colors{};
        unsigned seen = 0;
        for (std::size_t p = 0; p < kPixels; ++p) {
            const uint32_t red = pixels[p * 4 + 2];
            const uint32_t green = pixels[p * 4 + 1];
            const uint32_t blue = pixels[p * 4];
            rgb_[p * 3] = static_cast<uint8_t>(red);
            rgb_[p * 3 + 1] = static_cast<uint8_t>(green);
            rgb_[p * 3 + 2] = static_cast<uint8_t>(blue);
            if (!first_rendered_frame_ && seen < colors.size()) {
                const auto color = (red << 16) | (green << 8) | blue;
                if (std::find(colors.begin(), colors.begin() + seen, color) == colors.begin() + seen) {
                    colors[seen++] = color;
                }
            }
        }
        uint64_t hash = kHashOffset;
        for (uint8_t byte : rgb_) hash = (hash ^ byte) * kHashPrime;
        composite_hash_ = (composite_hash_ ^ hash) * kHashPrime;
        if (frames_ == 0 || hash != last_hash_) ++frame_changes_;
        last_hash_ = hash;
        gametic_ = cpu.reg(13);
        ++frames_;
        if (frames_ == 1) {
            first_frame_instructions_ = cpu.instructions();
            first_frame_seconds_ = seconds();
            first_gametic_ = gametic_;
        }
        if (!first_rendered_frame_ && seen == colors.size()) {
            first_rendered_frame_ = frames_;
            first_rendered_instructions_ = cpu.instructions();
            first_rendered_seconds_ = seconds();
            write_frame(opts_.first_frame, rgb_);
        }
        write_frame(opts_.frame, rgb_);
        if (metrics_.is_open()) {
            metrics_ << frames_ << ',' << gametic_ << ',' << cpu.instructions() << ','
                     << (opts_.realtime ? elapsed_ms() : virtual_ms_) << ',' << seconds() << ",0x"
                     << std::hex << last_hash_ << std::dec << ',' << key_events_ << '\n';
            metrics_.flush();
        }
        if (opts_.frames && frames_ >= opts_.frames) {
            reason_ = "frame_limit";
            cpu.stop();
        }
    }

    double seconds() const {
        return std::chrono::duration<double>(Clock::now() - started_).count();
    }

    void write_report(const Rv32Machine& machine) {
        const double wall = seconds();
        const double play = std::max(0.0, wall - first_frame_seconds_);
        std::ostringstream out;
        const auto* fault = machine.fault_stats();
        out << std::setprecision(10)
            << "{\n  \"reason\": \"" << reason_ << "\",\n  \"guest_status\": " << status_
            << ",\n  \"clock\": \"" << (opts_.realtime ? "realtime" : "virtual") << "\""
            << ",\n  \"cpu\": \"" << opts_.cpu << "\""
            << ",\n  \"instruction_fetch\": \"" << (opts_.paged_fetch ? "page" : "direct") << "\""
            << ",\n  \"instruction_page_bytes\": " << (opts_.paged_fetch ? machine.instruction_page_bytes : 0)
            << ",\n  \"instruction_page_reads\": " << machine.instruction_page_reads()
            << ",\n  \"gst_rays\": " << (fault ? opts_.gst_rays : 0)
            << ",\n  \"gst_seed\": " << (fault ? opts_.gst_seed : 0)
            << ",\n  \"gst_add_sub_operations\": " << (fault ? fault->operations : 0)
            << ",\n  \"gst_nand_evaluations\": " << (fault ? fault->nand_gates : 0)
            << ",\n  \"gst_candidates\": " << (fault ? fault->candidates : 0)
            << ",\n  \"gst_expanded_operations\": " << (fault ? fault->operations_with_candidate : 0)
            << ",\n  \"gst_flipped\": " << (fault ? fault->wrong : 0)
            << ",\n  \"gst_invalid\": " << (fault ? fault->invalid : 0)
            << ",\n  \"cpu_error\": " << json_string(cpu_error_)
            << ",\n  \"frames\": " << frames_
            << ",\n  \"frame_changes\": " << frame_changes_
            << ",\n  \"instructions\": " << machine.instructions()
            << ",\n  \"key_events\": " << key_events_
            << ",\n  \"audited_add_samples\": " << audit_count_
            << ",\n  \"wall_seconds\": " << wall
            << ",\n  \"first_frame_seconds\": " << first_frame_seconds_
            << ",\n  \"first_frame_instructions\": " << first_frame_instructions_
            << ",\n  \"first_rendered_frame\": " << first_rendered_frame_
            << ",\n  \"first_rendered_seconds\": " << first_rendered_seconds_
            << ",\n  \"first_rendered_instructions\": " << first_rendered_instructions_
            << ",\n  \"first_gametic\": " << first_gametic_
            << ",\n  \"last_gametic\": " << gametic_
            << ",\n  \"frames_per_second_after_first\": "
            << (frames_ > 1 && play > 0 ? (frames_ - 1) / play : 0)
            << ",\n  \"tics_per_second_after_first\": "
            << (gametic_ >= first_gametic_ && play > 0 ? (gametic_ - first_gametic_) / play : 0)
            << ",\n  \"final_frame_fnv64\": \"0x" << std::hex << last_hash_
            << "\",\n  \"frame_sequence_fnv64\": \"0x" << composite_hash_
            << "\"\n}\n";
        if (!opts_.report.empty()) {
            std::ofstream report(opts_.report);
            report << out.str();
            report.close();
            if (!report) throw std::runtime_error("Could not write runtime report");
        } else {
            std::cerr << out.str();
        }
    }

    const Options& opts_;
    std::vector<uint8_t> wad_;
    KeyboardSocket keyboard_;
    std::vector<KeyEvent> scripted_keys_;
    std::vector<uint8_t> rgb_;
    std::ofstream metrics_, audit_;
    Clock::time_point started_;
    std::size_t next_scripted_ = 0;
    uint64_t frames_ = 0, frame_changes_ = 0, virtual_ms_ = 0, key_events_ = 0;
    uint64_t audit_count_ = 0, next_audit_ = 0, last_hash_ = 0, composite_hash_ = kHashOffset;
    uint32_t first_gametic_ = 0, gametic_ = 0;
    uint64_t first_frame_instructions_ = 0;
    double first_frame_seconds_ = 0.0;
    uint64_t first_rendered_frame_ = 0, first_rendered_instructions_ = 0;
    double first_rendered_seconds_ = 0.0;
    int status_ = 0;
    std::string reason_;
    std::string cpu_error_;
};
} // namespace

int main(int argc, char** argv) {
    if (argc == 1 || (argc == 2 && std::string(argv[1]) == "--help")) {
        std::cout << usage;
        return argc == 1 ? 2 : 0;
    }
    std::signal(SIGINT, stop_signal);
    std::signal(SIGTERM, stop_signal);
    try {
        const auto options = parse_args(argc, argv);
        Host host(options);
        return host.run();
    } catch (const std::exception& error) {
        std::cerr << "rv32-doom: " << error.what() << '\n';
        return 2;
    }
}
