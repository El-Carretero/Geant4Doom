#include "gst_circuit_fault.hh"

#include <algorithm>
#include <cmath>
#include <limits>

namespace gst::circuit {

InvalidNandOutput::InvalidNandOutput()
    : std::runtime_error("GST NAND detector reported an invalid output") {}

FaultSampler::FaultSampler(NandOutputRates rates, uint64_t seed)
    : rates_(rates), random_(seed) {
    for (std::size_t index = 0; index < 4; ++index) {
        const double wrong = rates_.wrong[index];
        const double invalid = rates_.invalid[index];
        const auto total = static_cast<long double>(wrong) + invalid;
        if (!std::isfinite(wrong) || !std::isfinite(invalid) ||
            wrong < 0 || invalid < 0 || total > 1) {
            throw std::invalid_argument("NAND detector probabilities must be nonnegative and sum to at most one");
        }
        envelope_ = std::max(envelope_, total);
    }
    skip_ = sample_gap();
}

long double FaultSampler::uniform() {
    // Midpoints avoid 0 and 1. Preserve a spare bit for the half-unit.
    constexpr int bits = std::min(63, std::numeric_limits<long double>::digits - 1);
    return std::ldexp(static_cast<long double>(random_() >> (64 - bits)) + 0.5L, -bits);
}

uint64_t FaultSampler::sample_gap() {
    constexpr auto limit = std::numeric_limits<uint64_t>::max();
    if (envelope_ == 0) return limit;
    if (envelope_ == 1) return 0;
    // Inverse CDF of the number of ordinary gates before the next candidate.
    const auto gap = std::log1p(-uniform()) / std::log1p(-envelope_);
    if (gap >= static_cast<long double>(limit)) return limit;
    return static_cast<uint64_t>(gap);
}

bool FaultSampler::nand_gate(bool a, bool b) {
    ++stats_.nand_gates;
    const bool deterministic = !(a && b);
    if (skip_ != 0) {
        --skip_;
        return deterministic;
    }

    ++stats_.candidates;
    const auto index = (static_cast<unsigned>(a) << 1) | static_cast<unsigned>(b);
    // The gap chooses candidates independently of input. The live input
    // selects the conditional wrong/invalid intervals inside the envelope.
    const long double draw = uniform() * envelope_;
    skip_ = sample_gap();
    const long double invalid = rates_.invalid[index];
    if (draw < invalid) {
        ++stats_.invalid;
        throw InvalidNandOutput();
    }
    if (draw < invalid + rates_.wrong[index]) {
        ++stats_.wrong;
        return !deterministic;
    }
    return deterministic;
}

bool FaultSampler::and_gate(bool a, bool b) {
    const bool inverted = nand_gate(a, b);
    return nand_gate(inverted, inverted);
}

bool FaultSampler::or_gate(bool a, bool b) {
    const bool inverted_a = nand_gate(a, a);
    const bool inverted_b = nand_gate(b, b);
    return nand_gate(inverted_a, inverted_b);
}

bool FaultSampler::xor_with_not_and(bool a, bool b, bool not_and) {
    const bool left = nand_gate(a, not_and);
    const bool right = nand_gate(b, not_and);
    return nand_gate(left, right);
}

bool FaultSampler::xor_gate(bool a, bool b) {
    const bool inverted_and = nand_gate(a, b);
    return xor_with_not_and(a, b, inverted_and);
}

uint32_t FaultSampler::evaluate_candidates(uint32_t a, uint32_t b, bool subtract) {
    ++stats_.operations_with_candidate;
    return evaluate_network(a, b, subtract);
}

uint32_t FaultSampler::evaluate_network(uint32_t a, uint32_t b, bool subtract) {
    constexpr unsigned width = 32;
    std::array<bool, width> original_p{}, p{}, g{};
    for (unsigned i = 0; i < width; ++i) {
        const bool left = ((a >> i) & 1U) != 0;
        bool right = ((b >> i) & 1U) != 0;
        if (subtract) right = nand_gate(right, right);

        const bool not_generate = nand_gate(left, right);
        original_p[i] = p[i] = xor_with_not_and(left, right, not_generate);
        g[i] = nand_gate(not_generate, not_generate);
    }

    // Descending lanes retain the previous stage on the lower input of each cell.
    for (unsigned distance = 1; distance < width; distance <<= 1) {
        for (unsigned i = width; i > distance;) {
            --i;
            const unsigned previous = i - distance;
            const bool not_current_generate = nand_gate(g[i], g[i]);
            const bool not_lower_generate = nand_gate(p[i], g[previous]);
            g[i] = nand_gate(not_current_generate, not_lower_generate);
            p[i] = and_gate(p[i], p[previous]);
        }
    }

    uint32_t result = 0;
    bool carry = subtract;
    for (unsigned i = 0; i < width; ++i) {
        result |= static_cast<uint32_t>(xor_gate(original_p[i], carry)) << i;
        if (i + 1 < width) carry = subtract ? or_gate(g[i], p[i]) : g[i];
    }
    return result;
}

} // namespace gst::circuit
