#ifndef GST_DOOM_CIRCUIT_ALU_HH
#define GST_DOOM_CIRCUIT_ALU_HH

#include <cstdint>
#include <limits>

namespace gst::circuit {

// A word is the parallel representation of 32 or 64 independent wires.
// Built-in bitwise operators evaluate AND, OR, XOR and NOT on every wire.
namespace detail {
template<class Word>
constexpr Word wire_mask(bool value) {
    return value ? std::numeric_limits<Word>::max() : Word{0};
}

template<class Word>
constexpr Word select(Word mask, Word enabled, Word disabled) {
    return (mask & enabled) | (~mask & disabled);
}

template<class Word>
struct AdderResult {
    Word value;
    bool carry;
};

template<unsigned Distance, class Word>
constexpr void prefix_stage(Word& generate, Word& propagate) {
    // The low Distance wires retain their original prefix in this stage.
    constexpr Word low = (Word{1} << Distance) - 1;
    generate |= propagate & (generate << Distance);
    propagate &= (propagate << Distance) | low;
}

template<class Word>
constexpr AdderResult<Word> prefix_add(Word a, Word b, bool carry_in = false) {
    constexpr auto width = std::numeric_limits<Word>::digits;
    const Word inputs = a ^ b;
    Word propagate = inputs;
    Word generate = a & b;
    prefix_stage<1>(generate, propagate);
    prefix_stage<2>(generate, propagate);
    prefix_stage<4>(generate, propagate);
    prefix_stage<8>(generate, propagate);
    prefix_stage<16>(generate, propagate);
    if constexpr (width == 64) {
        prefix_stage<32>(generate, propagate);
    }
    const Word carries = generate | (propagate & wire_mask<Word>(carry_in));
    return {inputs ^ ((carries << 1) | Word(carry_in)), bool(carries >> (width - 1))};
}

template<unsigned Distance, bool Left, bool Arithmetic = false>
constexpr std::uint32_t shift_stage(std::uint32_t a, std::uint32_t control) {
    std::uint32_t shifted = 0;
    if constexpr (Left) {
        shifted = a << Distance;
    } else if constexpr (Arithmetic) {
        shifted = (a >> Distance) | (wire_mask<std::uint32_t>(a >> 31) << (32 - Distance));
    } else {
        shifted = a >> Distance;
    }
    return select(wire_mask<std::uint32_t>((control & Distance) != 0), shifted, a);
}

template<bool Left, bool Arithmetic = false>
constexpr std::uint32_t shift(std::uint32_t a, std::uint32_t control) {
    a = shift_stage<1, Left, Arithmetic>(a, control);
    a = shift_stage<2, Left, Arithmetic>(a, control);
    a = shift_stage<4, Left, Arithmetic>(a, control);
    a = shift_stage<8, Left, Arithmetic>(a, control);
    return shift_stage<16, Left, Arithmetic>(a, control);
}

template<class Word>
constexpr Word carry_save_product(std::uint32_t a, std::uint32_t b) {
    Word sum = 0;
    Word carry = 0;
    for (unsigned bit = 0; bit < 32; ++bit) {
        const Word partial = (Word(a) << bit) & wire_mask<Word>(b & 1u);
        const Word differing = sum ^ partial;
        const Word next_carry = ((sum & partial) | (carry & differing)) << 1;
        sum = differing ^ carry;
        carry = next_carry;
        b >>= 1;
    }
    return prefix_add(sum, carry).value;
}

struct DivideResult {
    std::uint32_t quotient;
    std::uint32_t remainder;
};

constexpr DivideResult restoring_divide(std::uint32_t dividend, std::uint32_t divisor) {
    std::uint32_t quotient = 0;
    std::uint32_t remainder = 0;
    for (unsigned remaining = 32; remaining != 0; --remaining) {
        const unsigned bit = remaining - 1;
        const bool high = remainder >> 31;
        const auto candidate = (remainder << 1) | ((dividend >> bit) & 1u);
        const auto difference = prefix_add(candidate, ~divisor, true);
        const bool take = high | difference.carry;
        remainder = select(wire_mask<std::uint32_t>(take), difference.value, candidate);
        quotient |= std::uint32_t(take) << bit;
    }
    return {quotient, remainder};
}
}  // namespace detail

using AddResult = detail::AdderResult<std::uint32_t>;

constexpr std::uint32_t mux(std::uint32_t mask, std::uint32_t enabled, std::uint32_t disabled) {
    return detail::select(mask, enabled, disabled);
}

constexpr AddResult add_with_carry(std::uint32_t a, std::uint32_t b, bool carry_in = false) {
    return detail::prefix_add(a, b, carry_in);
}

constexpr std::uint32_t add(std::uint32_t a, std::uint32_t b) {
    return add_with_carry(a, b).value;
}

constexpr std::uint32_t sub(std::uint32_t a, std::uint32_t b) {
    return add_with_carry(a, ~b, true).value;
}

constexpr bool equal(std::uint32_t a, std::uint32_t b) {
    return (a ^ b) == 0;
}

constexpr bool ltu(std::uint32_t a, std::uint32_t b) {
    // Spread the highest differing position to all lower wires. The original
    // operand with a set bit at that position is the larger operand.
    auto differing = a ^ b;
    differing |= differing >> 1;
    differing |= differing >> 2;
    differing |= differing >> 4;
    differing |= differing >> 8;
    differing |= differing >> 16;
    return (b & differing & ~(differing >> 1)) != 0;
}

constexpr bool lts(std::uint32_t a, std::uint32_t b) {
    constexpr auto sign = std::uint32_t{1} << 31;
    return ltu(a ^ sign, b ^ sign);
}

constexpr std::uint32_t bit_and(std::uint32_t a, std::uint32_t b) { return a & b; }
constexpr std::uint32_t bit_or(std::uint32_t a, std::uint32_t b) { return a | b; }
constexpr std::uint32_t bit_xor(std::uint32_t a, std::uint32_t b) { return a ^ b; }
constexpr std::uint32_t sll(std::uint32_t a, std::uint32_t b) { return detail::shift<true>(a, b); }
constexpr std::uint32_t srl(std::uint32_t a, std::uint32_t b) { return detail::shift<false>(a, b); }
constexpr std::uint32_t sra(std::uint32_t a, std::uint32_t b) { return detail::shift<false, true>(a, b); }

constexpr std::uint32_t mul(std::uint32_t a, std::uint32_t b) {
    return detail::carry_save_product<std::uint32_t>(a, b);
}

constexpr std::uint32_t mulhu(std::uint32_t a, std::uint32_t b) {
    return std::uint32_t(detail::carry_save_product<std::uint64_t>(a, b) >> 32);
}

constexpr std::uint32_t mulhsu(std::uint32_t a, std::uint32_t b) {
    return sub(mulhu(a, b), b & detail::wire_mask<std::uint32_t>(a >> 31));
}

constexpr std::uint32_t mulh(std::uint32_t a, std::uint32_t b) {
    return sub(mulhsu(a, b), a & detail::wire_mask<std::uint32_t>(b >> 31));
}

constexpr std::uint32_t divu(std::uint32_t a, std::uint32_t b) {
    return detail::restoring_divide(a, b).quotient;
}

constexpr std::uint32_t remu(std::uint32_t a, std::uint32_t b) {
    return detail::restoring_divide(a, b).remainder;
}

constexpr std::uint32_t div(std::uint32_t a, std::uint32_t b) {
    if (equal(b, 0)) return ~std::uint32_t{0};
    const auto ua = mux(detail::wire_mask<std::uint32_t>(a >> 31), sub(0, a), a);
    const auto ub = mux(detail::wire_mask<std::uint32_t>(b >> 31), sub(0, b), b);
    const auto quotient = divu(ua, ub);
    return mux(detail::wire_mask<std::uint32_t>((a ^ b) >> 31), sub(0, quotient), quotient);
}

constexpr std::uint32_t rem(std::uint32_t a, std::uint32_t b) {
    if (equal(b, 0)) return a;
    const auto ua = mux(detail::wire_mask<std::uint32_t>(a >> 31), sub(0, a), a);
    const auto ub = mux(detail::wire_mask<std::uint32_t>(b >> 31), sub(0, b), b);
    const auto remainder = remu(ua, ub);
    return mux(detail::wire_mask<std::uint32_t>(a >> 31), sub(0, remainder), remainder);
}

}  // namespace gst::circuit

#endif
