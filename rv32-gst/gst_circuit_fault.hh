#ifndef GST_CIRCUIT_FAULT_HH
#define GST_CIRCUIT_FAULT_HH

#include "gst_circuit_alu.hh"

#include <array>
#include <cstdint>
#include <random>
#include <stdexcept>

namespace gst::circuit {

// Independent detector outcomes indexed by (a << 1) | b.
// Wrong and invalid are disjoint events. The residual is the noiseless NAND.
struct NandOutputRates {
    std::array<double, 4> wrong{};
    std::array<double, 4> invalid{};
};

struct FaultStats {
    uint64_t operations = 0;
    uint64_t operations_with_candidate = 0;
    uint64_t nand_gates = 0;
    uint64_t candidates = 0;
    uint64_t wrong = 0;
    uint64_t invalid = 0;
};

class InvalidNandOutput : public std::runtime_error {
public:
    InvalidNandOutput();
};

class FaultSampler {
public:
    // 32 input XOR/AND pairs, 129 prefix cells, and 32 final XORs.
    // SUB additionally inverts the B input and ORs carry-in into 31 carries.
    static constexpr uint64_t add_gate_count = 32 * 5 + 129 * 5 + 32 * 4;
    static constexpr uint64_t sub_gate_count = add_gate_count + 32 + 31 * 3;

    FaultSampler(NandOutputRates rates, uint64_t seed);

    // An invalid detector output aborts the operation and leaves stats readable.
    template<bool native_when_clean = false>
    uint32_t add(uint32_t a, uint32_t b) {
        ++stats_.operations;
        if (skip_ < add_gate_count) return evaluate_candidates(a, b, false);
        skip_ -= add_gate_count;
        stats_.nand_gates += add_gate_count;
        if constexpr (native_when_clean) return a + b;
        return gst::circuit::add(a, b);
    }

    template<bool native_when_clean = false>
    uint32_t sub(uint32_t a, uint32_t b) {
        ++stats_.operations;
        if (skip_ < sub_gate_count) return evaluate_candidates(a, b, true);
        skip_ -= sub_gate_count;
        stats_.nand_gates += sub_gate_count;
        if constexpr (native_when_clean) return a - b;
        return gst::circuit::sub(a, b);
    }

    const FaultStats& stats() const { return stats_; }

private:
    long double uniform();
    uint64_t sample_gap();
    bool nand_gate(bool a, bool b);
    bool and_gate(bool a, bool b);
    bool or_gate(bool a, bool b);
    bool xor_gate(bool a, bool b);
    bool xor_with_not_and(bool a, bool b, bool not_and);
    uint32_t evaluate_candidates(uint32_t a, uint32_t b, bool subtract);
    uint32_t evaluate_network(uint32_t a, uint32_t b, bool subtract);

    NandOutputRates rates_;
    std::mt19937_64 random_;
    long double envelope_ = 0;
    uint64_t skip_ = 0;
    FaultStats stats_;
};

} // namespace gst::circuit

#endif
