#include "offline_ares_stub.h"

#include "bridge/ares_interop.h"

#include <cstring>

namespace sfc {
namespace {

struct OfflineVersesCell {
    double  Verses = 0.0;
    uint8_t Flags  = 0u; // bit0=PA, bit1=FF, bit2=Ret, bit7=Defined
};

constexpr uint8_t kCellPA      = 1u << 0;
constexpr uint8_t kCellFF      = 1u << 1;
constexpr uint8_t kCellRet     = 1u << 2;
constexpr uint8_t kCellDefined = 1u << 7;

// 1024 x 256 x 16 bytes = 4 MB static BSS (supports full MO 3.3.6 734 x 249 Ares Verses matrix, zero heap alloc)
OfflineVersesCell g_verses[sim::kOfflineMaxWarheads][sim::kOfflineMaxArmors]{};
AresStatus g_offlineStatus{ false, false, nullptr, 0u, "OfflineSimStub" };

} // namespace

namespace sim {

void ResetOfflineVersesTable() noexcept {
    std::memset(g_verses, 0, sizeof(g_verses));
}

void SetOfflineVerses(
    uint32_t whId,
    uint32_t armorIdx,
    double verses,
    bool passiveAcquire,
    bool forceFire,
    bool retaliate) noexcept {
    if (whId == 0u || whId >= kOfflineMaxWarheads || armorIdx >= kOfflineMaxArmors) {
        return;
    }
    OfflineVersesCell& c = g_verses[whId][armorIdx];
    c.Verses = verses;
    uint8_t flags = kCellDefined;
    if (passiveAcquire) flags |= kCellPA;
    if (forceFire)      flags |= kCellFF;
    if (retaliate)      flags |= kCellRet;
    c.Flags = flags;
}

void InitDefaultMoVersesTable() noexcept {
    ResetOfflineVersesTable();

    auto setRow = [](uint32_t wh, double inf, double light, double heavy, double bld, double garr) {
        SetOfflineVerses(wh, kArmorInfantry, inf, inf > 0.001, inf > 0.001, inf > 0.001);
        SetOfflineVerses(wh, kArmorLight, light, light > 0.001, light > 0.001, light > 0.001);
        SetOfflineVerses(wh, kArmorHeavy, heavy, heavy > 0.001, heavy > 0.001, heavy > 0.001);
        SetOfflineVerses(wh, kArmorBuilding, bld, bld > 0.001, bld > 0.001, bld > 0.001);
        SetOfflineVerses(wh, kArmorGarrison, garr, garr > 0.001, garr > 0.001, garr > 0.001);
    };

    //                      Inf   Light Heavy Bld   Garrison
    setRow(kWhSA,           1.00, 0.35, 0.20, 0.25, 0.20);
    setRow(kWhShock,        0.85, 0.90, 0.95, 0.65, 0.50);
    setRow(kWhAP,           0.25, 0.85, 1.10, 0.70, 0.60);
    setRow(kWhHeavyAP,      0.40, 0.95, 1.05, 0.85, 0.75);
    setRow(kWhArtilleryHE,  0.90, 0.85, 0.85, 1.00, 0.90);
    // MO [RIOT]: primary gun has 0% vs Garrison -> triggers Ares SelectWeapon switch to secondary grenade!
    setRow(kWhRiotGun,      1.00, 0.45, 0.15, 0.20, 0.00);
    setRow(kWhRiotGrenade,  0.80, 0.55, 0.35, 0.50, 1.50);
    setRow(kWhCryoShred,    1.00, 1.00, 1.00, 0.50, 0.00);
    setRow(kWhMindControl,  1.00, 1.00, 1.00, 0.00, 0.00);
    setRow(kWhTemporal,     1.00, 1.00, 1.00, 0.80, 0.00);
    setRow(kWhSuicideBomb,  1.00, 1.00, 1.00, 1.00, 1.00);
}

} // namespace sim

// Minimal AresInterop definitions required by production src/solver/damage_matrix_cache.cpp
void AresInterop::Initialize() {}

const AresStatus& AresInterop::GetStatus() noexcept {
    return g_offlineStatus;
}

bool AresInterop::ReadVersesDirect(const WarheadTypeClass* pWH, uint32_t armorIdx, AresVersesData& out) noexcept {
    return QueryVerses(pWH, armorIdx, out);
}

double AresInterop::ReadVersesFallback(const WarheadTypeClass* pWH, uint32_t armorIdx) noexcept {
    AresVersesData vd{};
    return QueryVerses(pWH, armorIdx, vd) ? vd.Verses : 0.0;
}

bool AresInterop::QueryVerses(const WarheadTypeClass* pWH, uint32_t armorIdx, AresVersesData& out, bool* fallback) noexcept {
    if (fallback) *fallback = false;
    out = AresVersesData{};
    const uint32_t whId = sim::ExtractWarheadId(pWH);
    if (whId == 0u || whId >= sim::kOfflineMaxWarheads || armorIdx >= sim::kOfflineMaxArmors) {
        return false;
    }
    const OfflineVersesCell& c = g_verses[whId][armorIdx];
    if ((c.Flags & kCellDefined) == 0u) {
        return false;
    }
    out.Verses         = static_cast<double>(c.Verses);
    out.PassiveAcquire = (c.Flags & kCellPA) != 0u;
    out.ForceFire      = (c.Flags & kCellFF) != 0u;
    out.Retaliate      = (c.Flags & kCellRet) != 0u;
    return true;
}

AresTechnoExtInfo AresInterop::ReadTechnoExt(const TechnoClass* /*pTechno*/) noexcept {
    return AresTechnoExtInfo{};
}

AresWarheadExtInfo AresInterop::ReadWarheadExt(const WarheadTypeClass* /*pWH*/) noexcept {
    return AresWarheadExtInfo{};
}

void AresInterop::RunVersesSelfTest() {}

} // namespace sfc
