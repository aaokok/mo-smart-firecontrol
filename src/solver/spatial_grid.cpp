#include "solver/spatial_grid.h"

#include <cstring>

namespace sfc {

void SpatialGrid::Clear() noexcept {
    // 0xFF fills int16_t array with -1 in a single fast memset (8 KB)
    std::memset(m_head, 0xFF, sizeof(m_head));
    std::memset(m_next, 0xFF, sizeof(m_next));
}

void SpatialGrid::Insert(int16_t itemIdx, int32_t coordX, int32_t coordY) noexcept {
    if (itemIdx < 0 || itemIdx >= kMaxItems) {
        return;
    }
    const int bx = ToBucketCoord(coordX);
    const int by = ToBucketCoord(coordY);
    const int bucket = (by << 6) | bx;
    m_next[itemIdx] = m_head[bucket];
    m_head[bucket] = itemIdx;
}

} // namespace sfc
