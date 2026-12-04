#ifndef GST_RV32_MACHINE_HH
#define GST_RV32_MACHINE_HH

#include "gst_circuit_fault.hh"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace gst {

enum class CpuExecution { Interpreter, Circuit, GstCircuit, GstCandidate };

// One hart with flat RAM, no privilege levels, and a host-defined ECALL ABI.
class Rv32Machine {
public:
    explicit Rv32Machine(std::size_t ram_size = 64u * 1024u * 1024u,
                         std::uint32_t ram_base = 0);
    void load_elf(const std::string& path);
    void load_elf(const std::vector<std::uint8_t>& image);

    std::uint64_t run(std::uint64_t budget);
    void use_circuit();
    void use_gst_circuit(circuit::NandOutputRates rates, std::uint64_t seed,
                         bool native_when_clean = false);
    void use_instruction_pages() { paged_fetch_ = true; }
    static constexpr std::size_t instruction_page_bytes = 4096;
    std::uint64_t instruction_page_reads() const { return page_reads_; }
    const circuit::FaultStats* fault_stats() const;
    void stop() { stopped_ = true; }
    bool stopped() const { return stopped_; }
    std::uint32_t pc() const { return pc_; }
    std::uint32_t reg(unsigned index) const { return registers_.at(index); }
    void set_reg(unsigned index, std::uint32_t value);
    std::uint64_t instructions() const { return instructions_; }
    const std::array<std::uint64_t, 128>& opcode_counts() const { return opcode_counts_; }

    std::uint8_t* data(std::uint32_t address, std::size_t length);
    const std::uint8_t* data(std::uint32_t address, std::size_t length) const;
    std::uint32_t ram_base() const { return ram_base_; }
    std::size_t ram_size() const { return ram_.size(); }
    std::uint32_t image_end() const { return image_end_; }
    std::uint32_t entry() const { return entry_; }

    // The PC has advanced and the instruction is counted when ECALL is delivered.
    std::function<void(Rv32Machine&)> on_ecall;
    std::function<std::uint32_t(std::uint32_t address, unsigned bytes)> on_mmio_read;
    std::function<void(std::uint32_t address, unsigned bytes, std::uint32_t value)> on_mmio_write;
    std::function<void(std::uint32_t pc, const char* operation, std::uint32_t a, std::uint32_t b,
                       std::uint32_t result, unsigned rd)> on_add;

private:
    bool contains(std::uint32_t address, std::size_t bytes) const;
    std::uint32_t load(std::uint32_t address, unsigned bytes) const;
    void store(std::uint32_t address, unsigned bytes, std::uint32_t value);
    void read_instruction_page(std::uint32_t address);
    void invalidate_instruction_page(std::uint32_t address, std::size_t size);
    template<CpuExecution mode, bool paged> void step();
    template<CpuExecution mode, bool paged> std::uint64_t run_mode(std::uint64_t budget);
    template<bool paged> std::uint64_t run_fetch_mode(std::uint64_t budget);

    std::vector<std::uint8_t> ram_;
    std::uint32_t ram_base_;
    std::array<std::uint32_t, 32> registers_{};
    std::array<std::uint64_t, 128> opcode_counts_{};
    std::uint32_t pc_ = 0;
    std::uint32_t entry_ = 0;
    std::uint32_t image_end_ = 0;
    std::uint64_t instructions_ = 0;
    bool stopped_ = true;
    // One readout buffer for a 32 x 32 array of RV32 words.
    static constexpr std::uint32_t no_page = UINT32_MAX;
    std::array<std::uint8_t, instruction_page_bytes> instruction_page_{};
    std::uint32_t page_address_ = no_page;
    std::uint64_t page_reads_ = 0;
    bool paged_fetch_ = false;
    CpuExecution execution_ = CpuExecution::Interpreter;
    std::optional<circuit::FaultSampler> fault_sampler_;
};

}  // namespace gst

#endif
