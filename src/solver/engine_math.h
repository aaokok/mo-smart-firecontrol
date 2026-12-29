#pragma once

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

// MSVC Win32, as required by both the DLL and sfc_sim.
namespace sfc::engine_math {

// G 4CAC40. For an integer result the table's truncated sqrt mantissa
// is equivalent to flooring sqrt after retaining the top 14 input bits.
// Direct truncation also models the preceding x87 FST (float, toward zero).
inline int BlastNorm(double square) noexcept {
    if (!(square > 0)) return 0;
    const auto bits = std::bit_cast<uint64_t>(square) & (~uint64_t{0} << 39);
    return static_cast<int>(std::min(std::sqrt(std::bit_cast<double>(bits)), double(INT32_MAX)));
}

// 0x0E7F: 53 significant bits, round toward zero. Never change MXCSR.
// Only the offline executable normally needs to switch and restore the CW.
inline unsigned short EnterArithmetic() noexcept {
    unsigned short saved;
    unsigned short game = 0x0E7F;
    __asm fnstcw saved
    if (saved != game) {
        __asm fldcw game
    }
    return saved;
}
inline void LeaveArithmetic(unsigned short saved) noexcept {
    if (saved != 0x0E7F) {
        __asm fldcw saved
    }
}

// G 4891C6..489227: B and E are float stores, E uses the original
// integer. The interpolation itself never spills a float intermediate.
inline int Falloff(int damage, int distance, int radius, float percent) noexcept {
    if (radius <= 0 || percent == 1.0f || !damage) return damage;
    const auto saved = EnterArithmetic();
    float center, edge;
    __asm {
        fild damage
        fst center
        fmul percent
        fstp edge
    }
    if (center != edge) {
        const int left = radius - distance;
        __asm {
            fld center
            fsub edge
            fimul left
            fidiv radius
            fadd edge
            fistp damage
        }
    }
    LeaveArithmetic(saved);
    return std::max(0, damage);
}

// A 10076B60 uses a binary64 multiplier, not division by integer 100.
inline double Percent(double value) noexcept {
    const auto saved = EnterArithmetic();
    double scale = 0.01;
    __asm {
        fld value
        fmul scale
        fstp value
    }
    LeaveArithmetic(saved);
    return value;
}

// A 10053C84..10053CB3. Keep each Q53 boundary. For finite game values
// P * 0 and the subsequent addition cannot change the resulting integer.
inline int WarpStart(int full, int hp, int strength, double factor) noexcept {
    if (strength <= 0 || full <= 0 || !std::isfinite(factor)) return 1;
    if (factor == 0 || hp == strength) return full;
    const auto saved = EnterArithmetic();
    int remaining;
    __asm {
        fld1
        fld1
        fild hp
        fidiv strength
        fsubp st(1), st(0)
        fmul factor
        fsubp st(1), st(0)
        fimul full
        fistp remaining
    }
    LeaveArithmetic(saved);
    return std::max(1, remaining);
}

// A 1004F3C2: indices 0 through 50 inclusive, starting at the primary.
inline constexpr int BeamLimit = 51;

} // namespace sfc::engine_math
