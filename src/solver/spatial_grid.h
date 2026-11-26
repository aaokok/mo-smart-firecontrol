#pragma once

#include <cstdint>

namespace sfc {

// 8 KB L1-resident intrusive static linked-list spatial grid (64x64 buckets, 8x8 cells = 2048x2048 leptons per bucket).
// Covers full 512x512 maps without coarsening bucket granularity. Zero heap allocation, zero division (>> 11).
class SpatialGrid {
public:
    static constexpr int kGridDim     = 64;
    static constexpr int kBucketCount = kGridDim * kGridDim; // 4096
    static constexpr int kMaxItems    = 512;
    static constexpr int kCoordShift  = 11; // 2048 leptons per bucket (8x8 cells)

    void Clear() noexcept;
    void Insert(int16_t itemIdx, int32_t coordX, int32_t coordY) noexcept;

    static int ToBucketCoord(int32_t leptonCoord) noexcept {
        int b = leptonCoord >> kCoordShift;
        if (b < 0) b = 0;
        if (b >= kGridDim) b = kGridDim - 1;
        return b;
    }

    void ComputeQueryRange(
        int32_t coordX,
        int32_t coordY,
        int32_t radiusLeptons,
        int& outBx0,
        int& outBx1,
        int& outBy0,
        int& outBy1) const noexcept {
        outBx0 = ToBucketCoord(coordX - radiusLeptons);
        outBx1 = ToBucketCoord(coordX + radiusLeptons);
        outBy0 = ToBucketCoord(coordY - radiusLeptons);
        outBy1 = ToBucketCoord(coordY + radiusLeptons);
    }

    int16_t BucketHead(int bx, int by) const noexcept {
        return m_head[(by << 6) | bx];
    }

    int16_t NextItem(int16_t itemIdx) const noexcept {
        return m_next[itemIdx];
    }

private:
    int16_t m_head[kBucketCount]{};
    int16_t m_next[kMaxItems]{};
};

} // namespace sfc
