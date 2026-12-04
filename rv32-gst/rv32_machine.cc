#include "rv32_machine.hh"
#include "gst_circuit_alu.hh"

#include <algorithm>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <type_traits>

namespace gst {
namespace {

constexpr std::uint64_t address_space = std::uint64_t{1} << 32;
constexpr std::uint32_t sign_bit = std::uint32_t{1} << 31;

std::size_t validated_ram_size(std::size_t size, std::uint32_t base) {
    if (size < 32 || size > address_space - base) {
        throw std::invalid_argument("RV32 RAM must fit the guest address space");
    }
    return size;
}

std::uint16_t le16(const std::uint8_t* bytes) {
    return std::uint16_t(bytes[0]) | (std::uint16_t(bytes[1]) << 8);
}

std::uint32_t le32(const std::uint8_t* bytes) {
    return std::uint32_t(bytes[0]) | (std::uint32_t(bytes[1]) << 8) |
           (std::uint32_t(bytes[2]) << 16) | (std::uint32_t(bytes[3]) << 24);
}

std::uint32_t sign_extend(std::uint32_t value, unsigned bits) {
    const std::uint32_t sign = std::uint32_t{1} << (bits - 1);
    return (value ^ sign) - sign;
}

bool signed_less(std::uint32_t lhs, std::uint32_t rhs) {
    return (lhs ^ sign_bit) < (rhs ^ sign_bit);
}

std::int64_t signed_value(std::uint32_t value) {
    return std::int64_t(value) - std::int64_t(std::uint64_t(value >> 31) << 32);
}

std::uint32_t arithmetic_shift(std::uint32_t value, unsigned amount) {
    return amount == 0 ? value : (value >> amount) | ((0u - (value >> 31)) << (32 - amount));
}

std::uint32_t narrowed(std::uint32_t value, unsigned bytes) {
    return bytes == 4 ? value : value & ((std::uint32_t{1} << (8 * bytes)) - 1);
}

std::uint32_t multiply_divide(unsigned operation, std::uint32_t a, std::uint32_t b) {
    const auto high = [](std::uint64_t value) { return std::uint32_t(value >> 32); };
    switch (operation) {
    case 0: return a * b;  // MUL
    case 1: return high(std::uint64_t(signed_value(a) * signed_value(b)));
    case 2: return high(std::uint64_t(signed_value(a) * std::int64_t(b)));
    case 3: return high(std::uint64_t(a) * b);
    case 4: return b == 0 ? ~0u : std::uint32_t(signed_value(a) / signed_value(b));
    case 5: return b == 0 ? ~0u : a / b;
    case 6: return b == 0 ? a : std::uint32_t(signed_value(a) % signed_value(b));
    case 7: return b == 0 ? a : a % b;
    }
    throw std::logic_error("Invalid RV32M operation index");
}

using Word = std::uint32_t;

struct InterpreterDatapath {
    static Word add(Word a, Word b) { return a + b; }
    static Word sub(Word a, Word b) { return a - b; }
    static bool eq(Word a, Word b) { return a == b; }
    static bool lt(Word a, Word b) { return a < b; }
    static bool slt(Word a, Word b) { return signed_less(a, b); }
    static Word band(Word a, Word b) { return a & b; }
    static Word bor(Word a, Word b) { return a | b; }
    static Word bxor(Word a, Word b) { return a ^ b; }
    static Word sll(Word a, Word b) { return a << b; }
    static Word srl(Word a, Word b) { return a >> b; }
    static Word sra(Word a, Word b) { return arithmetic_shift(a, b); }
    static Word rv32m(unsigned op, Word a, Word b) { return multiply_divide(op, a, b); }
};

struct CircuitDatapath {
    static Word add(Word a, Word b) { return circuit::add(a, b); }
    static Word sub(Word a, Word b) { return circuit::sub(a, b); }
    static bool eq(Word a, Word b) { return circuit::equal(a, b); }
    static bool lt(Word a, Word b) { return circuit::ltu(a, b); }
    static bool slt(Word a, Word b) { return circuit::lts(a, b); }
    static Word band(Word a, Word b) { return circuit::bit_and(a, b); }
    static Word bor(Word a, Word b) { return circuit::bit_or(a, b); }
    static Word bxor(Word a, Word b) { return circuit::bit_xor(a, b); }
    static Word sll(Word a, Word b) { return circuit::sll(a, b); }
    static Word srl(Word a, Word b) { return circuit::srl(a, b); }
    static Word sra(Word a, Word b) { return circuit::sra(a, b); }
    static Word rv32m(unsigned op, Word a, Word b) {
        switch (op) {
        case 0: return circuit::mul(a, b);
        case 1: return circuit::mulh(a, b);
        case 2: return circuit::mulhsu(a, b);
        case 3: return circuit::mulhu(a, b);
        case 4: return circuit::div(a, b);
        case 5: return circuit::divu(a, b);
        case 6: return circuit::rem(a, b);
        case 7: return circuit::remu(a, b);
        }
        throw std::logic_error("Invalid RV32M operation index");
    }
};

std::runtime_error rv32_fault(const char* reason, std::uint32_t pc, std::uint32_t value) {
    std::ostringstream message;
    message << reason << " at PC 0x" << std::hex << pc << " (0x" << value << ")";
    return std::runtime_error(message.str());
}

struct Segment {
    std::uint32_t file_offset;
    std::uint32_t address;
    std::uint32_t file_bytes;
};

}  // namespace

Rv32Machine::Rv32Machine(std::size_t size, std::uint32_t base)
    : ram_(validated_ram_size(size, base)), ram_base_(base) {}

void Rv32Machine::use_circuit() {
    fault_sampler_.reset();
    execution_ = CpuExecution::Circuit;
}

void Rv32Machine::use_gst_circuit(circuit::NandOutputRates rates, std::uint64_t seed,
                                 bool native_when_clean) {
    fault_sampler_.emplace(rates, seed);
    execution_ = native_when_clean ? CpuExecution::GstCandidate : CpuExecution::GstCircuit;
}

void Rv32Machine::read_instruction_page(std::uint32_t address) {
    const auto start = std::max(address, ram_base_);
    const auto end = std::min(std::uint64_t(address) + instruction_page_bytes,
                              std::uint64_t(ram_base_) + ram_.size());
    std::copy_n(ram_.data() + (start - ram_base_), end - start,
                instruction_page_.data() + (start - address));
    page_address_ = address;
    ++page_reads_;
}

void Rv32Machine::invalidate_instruction_page(std::uint32_t address, std::size_t size) {
    if (page_address_ != no_page && size &&
        address < std::uint64_t(page_address_) + instruction_page_bytes &&
        page_address_ < std::uint64_t(address) + size) {
        page_address_ = no_page;
    }
}

const circuit::FaultStats* Rv32Machine::fault_stats() const {
    return fault_sampler_ ? &fault_sampler_->stats() : nullptr;
}

bool Rv32Machine::contains(std::uint32_t address, std::size_t bytes) const {
    return address >= ram_base_ && bytes <= ram_.size() && address - ram_base_ <= ram_.size() - bytes;
}

const std::uint8_t* Rv32Machine::data(std::uint32_t address, std::size_t length) const {
    if (!contains(address, length)) {
        throw rv32_fault("Guest buffer outside RAM", pc_, address);
    }
    return ram_.data() + (address - ram_base_);
}

std::uint8_t* Rv32Machine::data(std::uint32_t address, std::size_t length) {
    const auto* bytes = static_cast<const Rv32Machine&>(*this).data(address, length);
    if (paged_fetch_) invalidate_instruction_page(address, length);
    return const_cast<std::uint8_t*>(bytes);
}

void Rv32Machine::set_reg(unsigned index, std::uint32_t value) {
    if (index != 0) {
        registers_.at(index) = value;
    }
}

void Rv32Machine::load_elf(const std::string& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        throw std::runtime_error("Cannot open guest ELF: " + path);
    }
    const std::streamoff size = file.tellg();
    if (size < 0 || std::uint64_t(size) > std::numeric_limits<std::size_t>::max() ||
        std::uint64_t(size) > std::numeric_limits<std::streamsize>::max()) {
        throw std::runtime_error("Guest ELF size cannot be represented");
    }
    std::vector<std::uint8_t> image(static_cast<std::size_t>(size));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(image.data()), std::streamsize(size))) {
        throw std::runtime_error("Could not read entire guest ELF: " + path);
    }
    load_elf(image);
}

void Rv32Machine::load_elf(const std::vector<std::uint8_t>& image) {
    constexpr std::size_t header_size = 52;
    if (image.size() < header_size || image[0] != 0x7f || image[1] != 'E' ||
        image[2] != 'L' || image[3] != 'F' || image[4] != 1 ||
        image[5] != 1 || image[6] != 1) {
        throw std::runtime_error("Expected little-endian ELF32 guest executable");
    }
    const auto* header = image.data();
    const auto flags = le32(header + 36);
    if (le16(header + 16) != 2 || le16(header + 18) != 243 ||
        le32(header + 20) != 1 || le16(header + 40) != header_size || (flags & 0x0f)) {
        throw std::runtime_error("Expected static RV32IM ELF without compressed or floating-point ABI");
    }

    const auto entry = le32(header + 24);
    const auto offset = le32(header + 28);
    const auto entry_size = le16(header + 42);
    const auto entries = le16(header + 44);
    if ((entry & 3) || entry_size < 32 || entries == 0 ||
        std::uint64_t(offset) + std::uint64_t(entry_size) * entries > image.size()) {
        throw std::runtime_error("Invalid guest entry or ELF program header table");
    }

    std::vector<Segment> segments;
    std::uint32_t image_end = ram_base_;
    bool entry_in_code = false;
    for (unsigned index = 0; index < entries; ++index) {
        const auto* ph = header + offset + std::size_t(index) * entry_size;
        const auto type = le32(ph);
        if (type == 2 || type == 3) {  // PT_DYNAMIC or PT_INTERP
            throw std::runtime_error("Dynamically linked guest ELF is unsupported");
        }
        if (type != 1) {
            continue;
        }
        const auto file_offset = le32(ph + 4);
        const auto address = le32(ph + 8);
        const auto file_bytes = le32(ph + 16);
        const auto memory_bytes = le32(ph + 20);
        const auto end = std::uint64_t(address) + memory_bytes;
        if (memory_bytes < file_bytes || std::uint64_t(file_offset) + file_bytes > image.size() ||
            !contains(address, memory_bytes) || end > std::numeric_limits<std::uint32_t>::max()) {
            throw std::runtime_error("ELF load segment lies outside the file or guest RAM");
        }
        image_end = std::max(image_end, std::uint32_t(end));
        entry_in_code |= (le32(ph + 24) & 1) && entry >= address && std::uint64_t(entry) + 4 <= end;
        segments.push_back({file_offset, address, file_bytes});
    }

    const auto stack = std::uint32_t((std::uint64_t(ram_base_) + ram_.size() - 16) & ~std::uint64_t{15});
    if (!entry_in_code || image_end > stack) {
        throw std::runtime_error("Guest entry must be executable and RAM must leave room for the stack");
    }

    std::fill(ram_.begin(), ram_.end(), 0);
    for (const auto& segment : segments) {
        std::copy_n(header + segment.file_offset, segment.file_bytes,
                    ram_.data() + (segment.address - ram_base_));
    }
    registers_.fill(0);
    registers_[2] = stack;
    opcode_counts_.fill(0);
    instructions_ = 0;
    page_address_ = no_page;
    page_reads_ = 0;
    image_end_ = image_end;
    entry_ = pc_ = entry;
    stopped_ = false;
}

std::uint32_t Rv32Machine::load(std::uint32_t address, unsigned bytes) const {
    if (contains(address, bytes)) {
        const auto* source = ram_.data() + (address - ram_base_);
        switch (bytes) {
        case 1: return *source;
        case 2: return le16(source);
        case 4: return le32(source);
        }
    }
    if (on_mmio_read && !contains(address, 1) && std::uint64_t(address) + bytes <= address_space) {
        return narrowed(on_mmio_read(address, bytes), bytes);
    }
    throw rv32_fault("Load outside RAM", pc_, address);
}

void Rv32Machine::store(std::uint32_t address, unsigned bytes, std::uint32_t value) {
    if (contains(address, bytes)) {
        auto* dest = ram_.data() + (address - ram_base_);
        for (unsigned index = 0; index < bytes; ++index) {
            dest[index] = std::uint8_t(value >> (8 * index));
        }
        return;
    }
    if (on_mmio_write && !contains(address, 1) && std::uint64_t(address) + bytes <= address_space) {
        on_mmio_write(address, bytes, narrowed(value, bytes));
        return;
    }
    throw rv32_fault("Store outside RAM", pc_, address);
}

template<CpuExecution mode, bool paged>
void Rv32Machine::step() {
    if (!contains(pc_, 4) || (pc_ & 3)) {
        throw rv32_fault("Invalid instruction fetch", pc_, pc_);
    }
    const std::uint8_t* instruction = ram_.data() + (pc_ - ram_base_);
    if constexpr (paged) {
        constexpr auto mask = static_cast<Word>(instruction_page_bytes - 1);
        const auto page = pc_ & ~mask;
        if (page != page_address_) read_instruction_page(page);
        instruction = instruction_page_.data() + (pc_ & mask);
    }
    const auto code = le32(instruction);
    using Datapath = std::conditional_t<mode == CpuExecution::Interpreter,
                                       InterpreterDatapath, CircuitDatapath>;
    const auto add = [this](Word lhs, Word rhs) {
        if constexpr (mode == CpuExecution::GstCandidate) return fault_sampler_->add<true>(lhs, rhs);
        else if constexpr (mode == CpuExecution::GstCircuit) return fault_sampler_->add(lhs, rhs);
        else return Datapath::add(lhs, rhs);
    };
    const auto sub = [this](Word lhs, Word rhs) {
        if constexpr (mode == CpuExecution::GstCandidate) return fault_sampler_->sub<true>(lhs, rhs);
        else if constexpr (mode == CpuExecution::GstCircuit) return fault_sampler_->sub(lhs, rhs);
        else return Datapath::sub(lhs, rhs);
    };
    const unsigned opcode = code & 0x7f;
    const unsigned rd = (code >> 7) & 31;
    const unsigned f3 = (code >> 12) & 7;
    const unsigned rs1 = (code >> 15) & 31;
    const unsigned rs2 = (code >> 20) & 31;
    const unsigned f7 = code >> 25;
    const std::uint32_t a = registers_[rs1];
    const std::uint32_t b = registers_[rs2];
    std::uint32_t next_pc = add(pc_, 4);
    std::uint32_t result = 0;
    Word store_address = 0;
    unsigned store_width = 0;
    bool write_register = true;
    const auto illegal = [&] { return rv32_fault("Illegal RV32 instruction", pc_, code); };

    switch (opcode) {
    case 0x37: result = code & 0xfffff000u; break;           // LUI
    case 0x17: result = add(pc_, code & 0xfffff000u); break; // AUIPC
    case 0x6f: {                                           // JAL
        const auto immediate = ((code >> 31) << 20) | (((code >> 12) & 0xff) << 12) |
                               (((code >> 20) & 1) << 11) | (((code >> 21) & 0x3ff) << 1);
        result = next_pc;
        next_pc = add(pc_, sign_extend(immediate, 21));
        break;
    }
    case 0x67: {                                           // JALR
        if (f3 != 0) throw illegal();
        result = next_pc;
        next_pc = Datapath::band(add(a, sign_extend(code >> 20, 12)), ~1u);
        break;
    }
    case 0x63: {                                           // Conditional branches
        write_register = false;
        bool taken = false;
        switch (f3) {
        case 0: taken = Datapath::eq(a, b); break;
        case 1: taken = !Datapath::eq(a, b); break;
        case 4: taken = Datapath::slt(a, b); break;
        case 5: taken = !Datapath::slt(a, b); break;
        case 6: taken = Datapath::lt(a, b); break;
        case 7: taken = !Datapath::lt(a, b); break;
        default: throw illegal();
        }
        const auto immediate = ((code >> 31) << 12) | (((code >> 7) & 1) << 11) |
                               (((code >> 25) & 0x3f) << 5) | (((code >> 8) & 15) << 1);
        if constexpr (mode == CpuExecution::Interpreter) {
            if (taken) next_pc = add(pc_, sign_extend(immediate, 13));
        } else {
            const auto target = add(pc_, sign_extend(immediate, 13));
            next_pc = circuit::mux(taken ? ~0u : 0u, target, next_pc);
        }
        break;
    }
    case 0x03: {                                           // Loads
        const auto addr = add(a, sign_extend(code >> 20, 12));
        switch (f3) {
        case 0: result = sign_extend(load(addr, 1), 8); break;
        case 1: result = sign_extend(load(addr, 2), 16); break;
        case 2: result = load(addr, 4); break;
        case 4: result = load(addr, 1); break;
        case 5: result = load(addr, 2); break;
        default: throw illegal();
        }
        break;
    }
    case 0x23: {                                           // Stores
        write_register = false;
        if (f3 > 2) throw illegal();
        const auto immediate = ((code >> 25) << 5) | ((code >> 7) & 31);
        store_address = add(a, sign_extend(immediate, 12));
        store_width = 1u << f3;
        break;
    }
    case 0x13: {                                           // ALU immediate
        const auto immediate = sign_extend(code >> 20, 12);
        switch (f3) {
        case 0:
            result = add(a, immediate);
            if (on_add) on_add(pc_, "addi", a, immediate, result, rd);
            break;
        case 1:
            if (f7 != 0) throw illegal();
            result = Datapath::sll(a, rs2);
            break;
        case 2: result = Datapath::slt(a, immediate); break;
        case 3: result = Datapath::lt(a, immediate); break;
        case 4: result = Datapath::bxor(a, immediate); break;
        case 5:
            if (f7 != 0 && f7 != 0x20) throw illegal();
            result = f7 == 0x20 ? Datapath::sra(a, rs2) : Datapath::srl(a, rs2);
            break;
        case 6: result = Datapath::bor(a, immediate); break;
        case 7: result = Datapath::band(a, immediate); break;
        }
        break;
    }
    case 0x33: {                                           // Register ALU and RV32M
        if (f7 == 1) {
            result = Datapath::rv32m(f3, a, b);
            break;
        }
        if (f7 != 0 && !(f7 == 0x20 && (f3 == 0 || f3 == 5))) throw illegal();
        const auto shift = b & 31;
        switch (f3) {
        case 0:
            result = f7 == 0x20 ? sub(a, b) : add(a, b);
            if (f7 == 0 && on_add) on_add(pc_, "add", a, b, result, rd);
            break;
        case 1: result = Datapath::sll(a, shift); break;
        case 2: result = Datapath::slt(a, b); break;
        case 3: result = Datapath::lt(a, b); break;
        case 4: result = Datapath::bxor(a, b); break;
        case 5: result = f7 == 0x20 ? Datapath::sra(a, shift) : Datapath::srl(a, shift); break;
        case 6: result = Datapath::bor(a, b); break;
        case 7: result = Datapath::band(a, b); break;
        }
        break;
    }
    case 0x0f:                                             // FENCE and FENCE.I
        if (f3 > 1) throw illegal();
        write_register = false;
        break;
    case 0x73:
        if (code == 0x00100073) throw rv32_fault("Guest EBREAK", pc_, code);
        if (code != 0x00000073) throw illegal();
        write_register = false;
        break;
    default: throw illegal();
    }

    if (next_pc & 3) {
        throw rv32_fault("Misaligned jump target", pc_, next_pc);
    }
    if (store_width) {
        store(store_address, store_width, b);
        if constexpr (paged) invalidate_instruction_page(store_address, store_width);
    }
    if (write_register && rd != 0) {
        registers_[rd] = result;
    }
    pc_ = next_pc;
    ++instructions_;
    ++opcode_counts_[opcode];
    if (opcode == 0x73) {
        if (!on_ecall) throw rv32_fault("Unhandled ECALL", pc_ - 4, registers_[17]);
        on_ecall(*this);
    }
}

template<CpuExecution mode, bool paged>
std::uint64_t Rv32Machine::run_mode(std::uint64_t budget) {
    const auto before = instructions_;
    while (!stopped_ && instructions_ - before < budget) {
        step<mode, paged>();
    }
    return instructions_ - before;
}

template<bool paged>
std::uint64_t Rv32Machine::run_fetch_mode(std::uint64_t budget) {
    switch (execution_) {
    case CpuExecution::Interpreter: return run_mode<CpuExecution::Interpreter, paged>(budget);
    case CpuExecution::Circuit: return run_mode<CpuExecution::Circuit, paged>(budget);
    case CpuExecution::GstCircuit: return run_mode<CpuExecution::GstCircuit, paged>(budget);
    case CpuExecution::GstCandidate: return run_mode<CpuExecution::GstCandidate, paged>(budget);
    }
    throw std::logic_error("Unknown CPU execution mode");
}

std::uint64_t Rv32Machine::run(std::uint64_t budget) {
    if (!paged_fetch_) return run_fetch_mode<false>(budget);
    // The host may have changed RAM through a borrowed pointer between batches.
    page_address_ = no_page;
    return run_fetch_mode<true>(budget);
}

}  // namespace gst
