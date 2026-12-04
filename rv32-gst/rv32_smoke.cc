#include "rv32_machine.hh"
#include "gst_nand_rates.hh"

#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using Word = std::uint32_t;
constexpr Word entry = 0x1000;

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

void put(std::vector<std::uint8_t>& bytes, std::size_t offset, Word value, unsigned count = 4) {
    for (unsigned byte = 0; byte < count; ++byte) {
        bytes.at(offset + byte) = std::uint8_t(value >> (8 * byte));
    }
}

std::vector<std::uint8_t> make_elf(std::initializer_list<Word> words) {
    constexpr Word code_offset = 0x100;
    const auto length = Word(words.size() * sizeof(Word));
    std::vector<std::uint8_t> elf(code_offset + length);
    put(elf, 0, 0x464c457f);
    put(elf, 4, 0x00010101);
    put(elf, 16, 2, 2);
    put(elf, 18, 243, 2);
    put(elf, 20, 1);
    put(elf, 24, entry);
    put(elf, 28, 52);
    put(elf, 40, 52, 2);
    put(elf, 42, 32, 2);
    put(elf, 44, 1, 2);
    put(elf, 52, 1);
    put(elf, 56, code_offset);
    put(elf, 60, entry);
    put(elf, 64, entry);
    put(elf, 68, length);
    put(elf, 72, length + 16);
    put(elf, 76, 5);
    std::size_t offset = code_offset;
    for (Word word : words) {
        put(elf, offset, word);
        offset += 4;
    }
    return elf;
}

Word i(unsigned op, unsigned rd, unsigned f3, unsigned rs, int immediate) {
    return op | (rd << 7) | (f3 << 12) | (rs << 15) | ((Word(immediate) & 0xfff) << 20);
}

Word addi(unsigned rd, unsigned rs, int immediate) {
    return i(0x13, rd, 0, rs, immediate);
}

Word r(unsigned rd, unsigned f3, unsigned lhs, unsigned rhs, unsigned f7 = 0) {
    return 0x33 | (rd << 7) | (f3 << 12) | (lhs << 15) | (rhs << 20) | (f7 << 25);
}

Word s(unsigned f3, unsigned base, unsigned reg, int offset) {
    const Word imm = Word(offset) & 0xfff;
    return 0x23 | ((imm & 31) << 7) | (f3 << 12) | (base << 15) | (reg << 20) |
           ((imm >> 5) << 25);
}

Word b(unsigned f3, unsigned lhs, unsigned rhs, int offset) {
    const Word imm = Word(offset) & 0x1fff;
    return 0x63 | (((imm >> 11) & 1) << 7) | (((imm >> 1) & 15) << 8) | (f3 << 12) |
           (lhs << 15) | (rhs << 20) | (((imm >> 5) & 63) << 25) | ((imm >> 12) << 31);
}

Word jal(unsigned rd, int offset) {
    const Word imm = Word(offset) & 0x1fffff;
    return 0x6f | (rd << 7) | (((imm >> 12) & 0xff) << 12) | (((imm >> 11) & 1) << 20) |
           (((imm >> 1) & 0x3ff) << 21) | ((imm >> 20) << 31);
}

template <typename Action>
void expect_error(Action action, const std::string& phrase) {
    try {
        action();
    } catch (const std::runtime_error& error) {
        require(std::string(error.what()).find(phrase) != std::string::npos, error.what());
        return;
    }
    throw std::runtime_error("Expected error: " + phrase);
}

void test_instruction_pages() {
    // RAM begins inside the page, and the guest writes its own next instruction.
    gst::Rv32Machine machine(0x8000, 0xffb);
    machine.use_instruction_pages();
    auto elf = make_elf({s(2, 5, 6, 0), addi(7, 0, 1), addi(8, 0, 1),
                         addi(9, 0, 1), 0x00000073});
    machine.load_elf(elf);
    machine.set_reg(5, entry + 4);
    machine.set_reg(6, addi(7, 0, 19));
    machine.run(2);
    require(machine.reg(7) == 19 && machine.instruction_page_reads() == 2,
            "guest code write must invalidate the cached page");

    auto* host_bytes = machine.data(entry + 8, 4);
    const Word replacement = addi(8, 0, 23);
    for (unsigned byte = 0; byte < 4; ++byte) {
        host_bytes[byte] = static_cast<std::uint8_t>(replacement >> (8 * byte));
    }
    machine.run(1);
    require(machine.reg(8) == 23, "host code write must invalidate the cached page");

    machine.load_elf(make_elf({0x00000073, addi(9, 0, 1)}));
    require(machine.instruction_page_reads() == 0, "page count must reset when loading ELF");
    machine.on_ecall = [](gst::Rv32Machine& guest) {
        auto* target = guest.data(guest.pc(), 4);
        const auto updated = addi(9, 0, 31);
        for (unsigned byte = 0; byte < 4; ++byte) {
            target[byte] = static_cast<std::uint8_t>(updated >> (8 * byte));
        }
    };
    machine.run(2);
    require(machine.reg(9) == 31 && machine.instruction_page_reads() == 2,
            "host code write during ECALL must invalidate the cached page");
}

void test_candidate_execution() {
    using namespace gst::circuit;
    NandOutputRates noisy;
    noisy.wrong.fill(0.0002);
    FaultSampler full(noisy, 73531), optimized(noisy, 73531);
    for (Word word = 0; word < 1024; ++word) {
        const auto a = 0x9e3779b9u * word;
        const auto b = 0x85ebca6bu * (word + 1);
        require(full.add(a, b) == optimized.add<true>(a, b), "candidate addition diverged");
        require(full.sub(a, b) == optimized.sub<true>(a, b), "candidate subtraction diverged");
    }
    const auto& a = full.stats();
    const auto& b = optimized.stats();
    require(a.candidates > 0 && a.wrong > 0 &&
            a.operations == b.operations && a.nand_gates == b.nand_gates &&
            a.candidates == b.candidates && a.wrong == b.wrong &&
            a.operations_with_candidate == b.operations_with_candidate,
            "candidate execution must preserve fault samples and counters");

    NandOutputRates blocked;
    blocked.invalid.fill(1.0);
    gst::Rv32Machine machine(0x8000);
    machine.use_gst_circuit(blocked, 73531, true);
    machine.load_elf(make_elf({addi(3, 0, 7)}));
    expect_error([&] { machine.run(1); }, "GST NAND detector reported an invalid output");
    require(machine.instructions() == 0 && machine.pc() == entry &&
            machine.reg(3) == 0 && machine.fault_stats()->invalid == 1,
            "candidate execution must trap before committing a failed instruction");
}

}  // namespace

int main(int argc, char* argv[]) {
    try {
        const auto elf = make_elf({
            0x800000b7,  // LUI x1, 0x80000
            addi(3, 0, -1), addi(4, 0, 3),
            r(5, 1, 1, 4, 1), r(6, 2, 1, 3, 1), r(7, 3, 1, 3, 1),
            r(8, 4, 1, 3, 1), r(9, 6, 1, 3, 1), r(10, 5, 4, 0, 1), r(11, 6, 1, 0, 1),
            r(12, 0, 3, 4), r(13, 0, 3, 4, 0x20),
            i(0x13, 14, 5, 1, 0x41f), i(0x13, 15, 5, 1, 31),
            addi(16, 0, 2), addi(16, 16, -1), b(1, 16, 0, -4),
            b(4, 1, 4, 8), addi(16, 0, 45),
            b(1, 1, 1, 2),  // An unaligned untaken target does not trap.
            0x00002937,     // LUI x18, 2
            s(0, 18, 3, 1), i(0x03, 19, 0, 18, 1), i(0x03, 20, 4, 18, 1),
            s(1, 18, 13, 3), i(0x03, 21, 1, 18, 3), i(0x03, 22, 5, 18, 3),
            s(2, 18, 1, 5), i(0x03, 23, 2, 18, 5),
            0xf0000d37,     // LUI x26, 0xf0000
            s(0, 26, 3, 0), i(0x03, 27, 5, 26, 2),
            jal(28, 8), addi(16, 0, 46), 0x00000e97,  // AUIPC x29, 0
            i(0x67, 30, 0, 29, 9),
            addi(0, 0, 123), addi(17, 0, 0x107), 0x00000073,
        });
        gst::Rv32Machine machine(0x8000);
        const std::string mode = argc == 2 ? argv[1] : "interpreter";
        require(argc <= 2 && (mode == "interpreter" || mode == "circuit" || mode == "gst"),
                "unknown test CPU mode");
        if (mode == "circuit") machine.use_circuit();
        if (mode == "gst") machine.use_gst_circuit(gst::circuit::calibrated_nand_rates(2048), 73531);
        unsigned ecall_count = 0;
        unsigned trace_count = 0;
        unsigned mmio_count = 0;
        bool observed_write_x0 = false;
        machine.on_add = [&](Word, const char* op, Word a, Word operand, Word result, unsigned rd) {
            require(result == a + operand, "add trace result mismatch");
            require(std::string(op) == "add" || std::string(op) == "addi", "invalid trace name");
            observed_write_x0 |= rd == 0 && result == 123;
            ++trace_count;
        };
        machine.on_mmio_write = [&](Word address, unsigned bytes, Word value) {
            require(address == 0xf0000000u && bytes == 1 && value == 255, "invalid MMIO store");
            ++mmio_count;
        };
        machine.on_mmio_read = [&](Word address, unsigned bytes) {
            require(address == 0xf0000002u && bytes == 2, "invalid MMIO load");
            ++mmio_count;
            return 0x12345678u;
        };
        machine.on_ecall = [&](gst::Rv32Machine& guest) {
            require(guest.reg(17) == 0x107 && guest.opcode_counts()[0x73] == 1, "invalid ECALL");
            require(guest.pc() > guest.entry(), "ECALL PC must already advance");
            guest.set_reg(17, 42);
            ++ecall_count;
            guest.stop();
        };

        machine.load_elf(elf);
        require(machine.entry() == entry && machine.pc() == entry, "invalid entry address");
        require(machine.reg(2) == 0x7ff0, "invalid initial stack");
        require(*machine.data(machine.image_end() - 1, 1) == 0, "guest BSS must start clear");
        require(machine.run(1) == 1 && !machine.stopped(), "one-instruction budget failed");
        require(machine.run(1000) < 1000 && machine.stopped(), "ECALL should stop the guest");
        require(machine.run(3) == 0 && ecall_count == 1, "guest ran after stop");
        require(trace_count >= 7 && observed_write_x0 && mmio_count == 2, "host observations failed");
        require(machine.reg(0) == 0 && machine.reg(17) == 42, "register response failed");
        const auto& counts = machine.opcode_counts();
        require(std::accumulate(counts.begin(), counts.end(), std::uint64_t{0}) == machine.instructions(),
                "instruction counters disagree");
        const auto reg = [&](unsigned index, Word expected) {
            require(machine.reg(index) == expected, "wrong value in x" + std::to_string(index));
        };
        reg(5, 0xfffffffe);
        reg(6, 0x80000000);
        reg(7, 0x7fffffff);
        reg(8, 0x80000000);
        reg(9, 0);
        reg(10, 0xffffffff);
        reg(11, 0x80000000);
        reg(12, 2);
        reg(13, 0xfffffffc);
        reg(14, 0xffffffff);
        reg(15, 1);
        reg(16, 0);
        reg(19, 0xffffffff);
        reg(20, 0xff);
        reg(21, 0xfffffffc);
        reg(22, 0xfffc);
        reg(23, 0x80000000);
        reg(27, 0x5678);
        reg(28, machine.reg(29) - 4);
        reg(30, machine.reg(29) + 8);

        auto invalid = elf;
        put(invalid, 36, 1);  // EF_RISCV_RVC
        expect_error([&] { machine.load_elf(invalid); }, "compressed");
        auto truncated = elf;
        truncated.pop_back();
        expect_error([&] { machine.load_elf(truncated); }, "segment");
        expect_error([&] { machine.data(0x7fff, 2); }, "outside RAM");
        machine.load_elf(make_elf({jal(1, 2)}));
        expect_error([&] { machine.run(1); }, "Misaligned jump target");
        require(machine.reg(1) == 0 && machine.pc() == entry, "misaligned jump modified state");
        machine.load_elf(make_elf({0x00100073}));
        expect_error([&] { machine.run(1); }, "EBREAK");
        machine.load_elf(make_elf({0xffffffff}));
        expect_error([&] { machine.run(1); }, "Illegal RV32 instruction");

        if (mode == "gst") {
            gst::circuit::NandOutputRates blocked;
            blocked.invalid.fill(1);
            machine.use_gst_circuit(blocked, 73531);
            machine.load_elf(make_elf({addi(3, 0, 7)}));
            expect_error([&] { machine.run(1); }, "GST NAND detector reported an invalid output");
            require(machine.pc() == entry && machine.reg(3) == 0 && machine.instructions() == 0,
                    "an invalid detector result committed guest state");
            require(machine.fault_stats()->invalid == 1, "invalid readout was not counted");
        }

        if (mode == "interpreter") test_instruction_pages();
        if (mode == "gst") test_candidate_execution();

        std::cout << "RV32IM ELF, arithmetic, control flow, memory, MMIO and ECALL passed in "
                  << mode << " mode\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
