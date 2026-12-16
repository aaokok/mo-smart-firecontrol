#include "bridge/mp_b3_transport.h"

#include "bridge/ares_interop.h"
#include "bridge/config.h"
#include "bridge/core_rules_signature.h"
#include "bridge/logger.h"
#include "control/order_dispatcher.h"
#include "solver/solver_pipeline.h"

#include <BulletTypeClass.h>
#include <CaptureManagerClass.h>
#include <CCINIClass.h>
#include <CellClass.h>
#include <Drawing.h>
#include <EventClass.h>
#include <FootClass.h>
#include <HouseClass.h>
#include <HouseTypeClass.h>
#include <MessageListClass.h>
#include <ObjectClass.h>
#include <RulesClass.h>
#include <ScenarioClass.h>
#include <SessionClass.h>
#include <Surface.h>
#include <TargetClass.h>
#include <TechnoClass.h>
#include <TechnoTypeClass.h>
#include <TemporalClass.h>
#include <Unsorted.h>
#include <WarheadTypeClass.h>
#include <WeaponTypeClass.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <windows.h>

#ifndef SFC_AUTO_EDITION
#define SFC_AUTO_EDITION 0
#endif

namespace sfc {
namespace {

constexpr uint32_t kMagicPrefix         = 0x53460000u; // 'SF' in high 16 bits
constexpr uint8_t  kPingCheckByte       = 0xA5u;
constexpr uint8_t  kRetargetMagicHi      = 0xA0u;
constexpr uint8_t  kRetargetFlagMove     = 0x01u;
constexpr uint8_t  kRetargetFlagSpecial  = 0x02u;
constexpr uint8_t  kRetargetReservedMask = 0x0Cu; // Reserved bits 2..3 must be zero
constexpr uint8_t  kCeaseCheckByte       = 0xA3u;
constexpr uint8_t  kStatusCheckByte      = 0xA4u;

constexpr double   kInvulnArmorThresh    = 5.0;
constexpr int      kMaxTrackedHouses     = 24; // Matches CellClass::SensorsOfHouses[0x18]
constexpr uint8_t  kMaxStatusRetries     = 16u;
constexpr uint32_t kPendingTableSize     = 1024u;
constexpr uint32_t kPendingTableMask    = kPendingTableSize - 1u;
constexpr uint32_t kPendingProbeLimit   = 32u;

enum class PendingKind : uint8_t {
    None      = 0,
    Retarget  = 1,
    CeaseFire = 2
};

struct PendingOrderEntry {
    uint32_t    UnitUid     = 0;
    uint32_t    TargetUid   = 0;
    int32_t     SentFrame   = -999;
    int32_t     ExpireFrame = -999;
    PendingKind Kind        = PendingKind::None;
    uint8_t     Reason      = 0;
};

// Local bindings detect reloads or invalidated storage. Pointers never enter the shared signature.
struct CoreRuleBindings {
    const void* Scenario;
    const void* Rules;
    const void* Technos;
    const void* Weapons;
    const void* Warheads;
    int TechnoCount;
    int WeaponCount;
    int WarheadCount;
    uint32_t MapToken;
    uint32_t IniHash;
    uint32_t AresVersion;
    bool operator==(const CoreRuleBindings&) const = default;
};

struct MpB3RuntimeState {
    bool InitLogged              = false;
    bool PrevShiftF12Down        = false;
    bool PendingPing             = false;
    bool PrevObsF7Down           = false;

    LanAdmission Admission{};
    CoreRulesCache<CoreRuleBindings> RuleCache{};
    bool CapabilityQueued = false;
    bool PendingStatusBroadcast  = false;
    FireControlMode PendingStatusMode = FireControlMode::Off;
    uint8_t StatusBroadcastRetries = 0u;

    uint16_t TxSeq               = 0;
    int32_t  CurrentFrame    = -1;
    int32_t  LastNetLogFrame = -999;

    int RetargetsThisFrame   = 0;
    int TotalPacketsThisFrame = 0;

    MpB3Stats Stats{};
    PendingOrderEntry Pending[kPendingTableSize]{};
};

MpB3RuntimeState g_mp{};

LanRoster ReadRoster() noexcept {
    LanRoster roster{};
    const auto& houses = HouseClass::Array;
    if (!ScenarioClass::Instance || !houses.Items || houses.Count <= 0 ||
        houses.Count > kMaxTrackedHouses) return {};
    for (int i = 0; i < houses.Count; ++i) {
        auto* house = houses.Items[i];
        if (!house || house->ArrayIndex != i) return {};
        if (house->IsHumanPlayer && !roster.Add(i, house->IsInitiallyObserver())) return {};
    }
    return roster;
}

uint32_t ComputeCoreRulesSignature(std::string_view map, uint32_t legacyHash) noexcept {
    CoreRulesHasher h;
    h.Name(map);
    h.Number(legacyHash);
    const auto* rules = RulesClass::Instance;
    if (!rules) return 0;
    h.Number(rules->MinDamage);
    h.Number(rules->MaxDamage);
    h.Number(rules->Gravity);
    h.Number(rules->BallisticScatter);
    auto optionalName = [](CoreRulesHasher& out, const auto* type) {
        out.Byte(type ? 1 : 0);
        if (type) out.Name(BoundedRuleName(type->ID));
    };
    if (!AddCoreTable(h, TechnoTypeClass::Array, [&](auto& out, const TechnoTypeClass& type) {
        out.Name(BoundedRuleName(type.ID));
        out.Number(type.Strength);
        out.Number(type.Cost);
        out.Number(static_cast<uint32_t>(type.Armor));
        out.Number(type.Speed);
        out.Number(type.Ammo);
        out.Number(type.InitialAmmo);
        for (const auto& slot : type.Weapon) optionalName(out, slot.WeaponType);
        for (const auto& slot : type.EliteWeapon) optionalName(out, slot.WeaponType);
        return true;
    })) return 0;

    if (!AddCoreTable(h, WeaponTypeClass::Array, [&](auto& out, const WeaponTypeClass& type) {
        out.Name(BoundedRuleName(type.ID));
        out.Number(type.Damage);
        out.Number(type.AmbientDamage);
        out.Number(type.ROF);
        out.Number(type.Range);
        out.Number(type.MinimumRange);
        out.Number(type.Speed);
        out.Number(type.Burst);
        out.Byte(type.OmniFire);
        out.Byte(type.Lobber);
        optionalName(out, type.Warhead);
        optionalName(out, type.Projectile);
        if (const auto* projectile = type.Projectile) {
            out.Byte(projectile->AA);
            out.Byte(projectile->AG);
            out.Byte(projectile->Inaccurate);
            out.Byte(projectile->FlakScatter);
            out.Byte(projectile->Arcing);
            out.Byte(projectile->SubjectToCliffs);
            out.Byte(projectile->SubjectToWalls);
            out.Byte(projectile->SubjectToElevation);
            optionalName(out, projectile->AirburstWeapon);
        }
        return true;
    })) return 0;

    if (!AddCoreTable(h, WarheadTypeClass::Array, [](auto& out, const WarheadTypeClass& type) {
        out.Name(BoundedRuleName(type.ID));
        out.Real(type.CellSpread);
        out.Real(type.PercentAtMax);
        out.Byte(type.AffectsAllies);
        out.Byte(type.MindControl);
        out.Byte(type.Temporal);
        out.Byte(type.Wall);
        for (double value : type.Verses) out.Real(value);

        // Use read-only loaded data, not a damage probe. An inaccessible extension is not proof of compatibility.
        const auto verses = AresInterop::ViewVersesDirect(&type);
        if (verses.empty()) return false;
        out.Number(static_cast<uint32_t>(verses.size()));
        for (const auto& value : verses) {
            out.Real(value.Verses);
            out.Byte((value.ForceFire ? 1u : 0u) |
                     (value.Retaliate ? 2u : 0u) |
                     (value.PassiveAcquire ? 4u : 0u));
        }
        const auto ext = AresInterop::ReadWarheadExt(&type);
        if (!ext.Valid) return false;
        out.Number(ext.EmpDuration);
        out.Number(ext.EmpCap);
        out.Byte(ext.AffectsEnemies);
        out.Number(ext.DisableWeaponsDuration);
        out.Number(ext.AttachEffectDuration);
        out.Byte(ext.AttachEffectCumulative);
        out.Real(ext.AttachEffectFirepowerMult);
        out.Real(ext.AttachEffectArmorMult);
        out.Real(ext.AttachEffectRofMult);
        out.Real(ext.AttachEffectSpeedMult);
        return true;
    })) return 0;

    return h.Result();
}

uint32_t ObserveCoreRules(const LanRoster& roster, int engineCount, int expectedCount, int frame) noexcept {
    const auto* scenario = ScenarioClass::Instance;
    const auto* rules = RulesClass::Instance;
    const auto fullMap = scenario ? BoundedRuleName(scenario->FileName) : std::string_view{};
    const auto slash = fullMap.find_last_of("/\\");
    const auto map = slash == std::string_view::npos ? fullMap : fullMap.substr(slash + 1);
    const auto& technos = TechnoTypeClass::Array;
    const auto& weapons = WeaponTypeClass::Array;
    const auto& warheads = WarheadTypeClass::Array;
    const auto& ares = AresInterop::GetStatus();
    if (map.empty() || !rules || !ares.DirectInteropEnabled || !roster.Valid(engineCount, expectedCount) ||
        !CoreTableReady(technos) || !CoreTableReady(weapons) || !CoreTableReady(warheads)) {
        g_mp.RuleCache.Reset();
        return 0;
    }

    CoreRulesHasher local;
    local.Name(fullMap);
    const auto legacyHash = static_cast<uint32_t>(CCINIClass::RulesHash);
    const CoreRuleBindings bindings{scenario, rules, technos.Items, weapons.Items, warheads.Items,
        technos.Count, weapons.Count, warheads.Count, local.Result(), legacyHash, ares.PeTimestamp};
    return g_mp.RuleCache.Refresh(true, bindings, frame, [&]() {
        return ComputeCoreRulesSignature(map, legacyHash);
    });
}

inline uint32_t HashUid(uint32_t uid) noexcept {
    return (uid * 2654435761u) >> 22;
}

const char* GameModeName(GameMode mode) noexcept {
    switch (mode) {
    case GameMode::Campaign: return "Campaign";
    case GameMode::LAN:      return "LAN";
    case GameMode::Internet: return "Internet";
    case GameMode::Skirmish: return "Skirmish";
    default:                 return "Other";
    }
}

const wchar_t* ShortModeName(FireControlMode mode) noexcept {
    switch (mode) {
    case FireControlMode::Off:          return L"关闭";
    case FireControlMode::SelectedOnly: return L"仅选中";
    case FireControlMode::AllUnits:     return L"全军";
    default:                            return L"?";
    }
}

int ComputeDynamicFlightTtl() noexcept {
    const auto& sess = SessionClass::Instance;
    const int raw = sess.MaxAhead + sess.FrameSendRate + 4;
    return std::clamp(raw, 12, 96);
}

int ComputeMinRetargetSwitchDelay() noexcept {
    // Do not send a second competing retarget while the first is still in flight to a live,
    // non-invulnerable target; once executed in Hook E (or if that target dies/invulns), allow immediately.
    const auto& sess = SessionClass::Instance;
    return std::clamp(sess.MaxAhead + sess.FrameSendRate, 12, 64);
}

PendingOrderEntry* FindPendingMutable(uint32_t unitUid) noexcept {
    if (unitUid == 0u) {
        return nullptr;
    }
    uint32_t idx = HashUid(unitUid) & kPendingTableMask;
    for (uint32_t probe = 0; probe < kPendingProbeLimit; ++probe) {
        auto& e = g_mp.Pending[idx];
        if (e.UnitUid == unitUid) {
            return &e;
        }
        if (e.UnitUid == 0u) {
            return nullptr;
        }
        idx = (idx + 1u) & kPendingTableMask;
    }
    return nullptr;
}

PendingOrderEntry* FindOrInsertPending(uint32_t unitUid, int32_t currentFrame) noexcept {
    if (unitUid == 0u) {
        return nullptr;
    }
    uint32_t idx = HashUid(unitUid) & kPendingTableMask;
    constexpr uint32_t kInvalid = ~0u;
    uint32_t firstFreeOrExpired = kInvalid;
    uint32_t oldestIdx = idx;
    int32_t oldestFrame = 0x7FFFFFFF;

    for (uint32_t probe = 0; probe < kPendingProbeLimit; ++probe) {
        auto& e = g_mp.Pending[idx];
        if (e.UnitUid == unitUid) {
            return &e;
        }
        if (e.UnitUid == 0u) {
            const uint32_t targetIdx = (firstFreeOrExpired != kInvalid) ? firstFreeOrExpired : idx;
            auto& slot = g_mp.Pending[targetIdx];
            slot = PendingOrderEntry{};
            slot.UnitUid = unitUid;
            return &slot;
        }
        if (firstFreeOrExpired == kInvalid && (e.Kind == PendingKind::None || currentFrame >= e.ExpireFrame)) {
            firstFreeOrExpired = idx;
        }
        if (e.SentFrame < oldestFrame) {
            oldestFrame = e.SentFrame;
            oldestIdx = idx;
        }
        idx = (idx + 1u) & kPendingTableMask;
    }

    const uint32_t evictIdx = (firstFreeOrExpired != kInvalid) ? firstFreeOrExpired : oldestIdx;
    auto& slot = g_mp.Pending[evictIdx];
    slot = PendingOrderEntry{};
    slot.UnitUid = unitUid;
    return &slot;
}

bool IsMissionBlockedForRxRetarget(Mission m) noexcept {
    switch (m) {
    case Mission::Sleep:
    case Mission::Enter:
    case Mission::Capture:
    case Mission::Eaten:
    case Mission::Harvest:
    case Mission::Return:
    case Mission::Stop:
    case Mission::Unload:
    case Mission::Sabotage:
    case Mission::Construction:
    case Mission::Selling:
    case Mission::Repair:
    case Mission::Missile:
    case Mission::Harmless:
    case Mission::Open:
    case Mission::Wait:
        return true;
    default:
        return false;
    }
}

TechnoClass* ResolveAliveTechnoByUid(uint32_t uid) noexcept {
    if (uid == 0u) {
        return nullptr;
    }
    TargetClass t{};
    t.m_ID = static_cast<int>(uid);
    t.m_RTTI = static_cast<unsigned char>(AbstractType::Abstract);
    TechnoClass* p = t.As_Techno();
    if (!p || !p->IsAlive || p->InLimbo || p->Health <= 0) {
        return nullptr;
    }
    return p;
}

bool IsEnemyVisibleToHouse(TechnoClass* pEnemy, HouseClass* pHouse) noexcept {
    if (!pEnemy || !pHouse) {
        return false;
    }
    if (pEnemy->CloakState == CloakState::Cloaked) {
        CellClass* pCell = pEnemy->GetCell();
        if (!pCell) {
            return false;
        }
        const int houseIdx = pHouse->ArrayIndex;
        if (houseIdx < 0 || static_cast<uint32_t>(houseIdx) >= MpB3Transport::kMaxSensorHouses) {
            return false;
        }
        if (!pCell->Sensors_InclHouse(static_cast<unsigned int>(houseIdx))) {
            return false;
        }
    }
    return true;
}

bool IsHostileToHouse(TechnoClass* pTarget, HouseClass* pHouse) noexcept {
    if (!pTarget || !pTarget->Owner || !pHouse) {
        return false;
    }
    if (pTarget->Owner == pHouse || pHouse->IsAlliedWith(pTarget->Owner)) {
        return false;
    }
    if (pTarget->Owner->Type && pTarget->Owner->Type->MultiplayPassive && !pTarget->IsMindControlled()) {
        return false;
    }
    return true;
}

bool IsUnitMovingNow(TechnoClass* pUnit) noexcept {
    if (auto* pFoot = abstract_cast<FootClass*>(pUnit)) {
        if (auto* pType = pUnit->GetTechnoType()) {
            if (pType->BalloonHover && pFoot->Locomotor.GetInterfacePtr() != nullptr) {
                return pFoot->Locomotor->Is_Moving_Now();
            }
        }
        return pFoot->Destination != nullptr;
    }
    return false;
}

bool EnqueueArchiveSentinel(
    int houseIdx,
    uint32_t whom1Id,
    uint8_t whom1Tag,
    uint32_t whom2Id,
    uint8_t whom2Byte,
    int outListLimit) noexcept {
    const auto access = MpB3Transport::Access();
    if (!(whom1Tag == MpB3Transport::kTagCapability ? access.Announce : access.Transmit) ||
        houseIdx < 0 || !HouseClass::CurrentPlayer || HouseClass::CurrentPlayer->ArrayIndex != houseIdx ||
        !MpB3Transport::IsCombatSendFrame(Unsorted::CurrentFrame) || EventClass::OutList.Count >= outListLimit) {
        return false;
    }
    TargetClass src{};
    src.m_ID = static_cast<int>(whom1Id);
    src.m_RTTI = whom1Tag;

    TargetClass dst{};
    dst.m_ID = static_cast<int>(whom2Id);
    dst.m_RTTI = whom2Byte;

    EventClass ev(houseIdx, EventType::Archive, src, dst);
    return EventClass::OutList.Add(ev);
}

void FormatHouseDisplayName(HouseClass* pHouse, int houseIdx, wchar_t* outBuf, size_t outChars) noexcept {
    if (pHouse && pHouse->PlainName[0] != '\0') {
        std::swprintf(outBuf, outChars, L"P%d(%S)", houseIdx, pHouse->PlainName);
    } else if (pHouse && pHouse->UIName[0] != L'\0') {
        std::swprintf(outBuf, outChars, L"P%d(%ls)", houseIdx, pHouse->UIName);
    } else {
        std::swprintf(outBuf, outChars, L"P%d", houseIdx);
    }
}

void SendDiagnosticPing() noexcept {
    if (!MpB3Transport::Access().Transmit || Unsorted::CurrentFrame <= 0) {
        return;
    }
    HouseClass* pPlayer = HouseClass::CurrentPlayer;
    if (!pPlayer) {
        return;
    }

    TechnoClass* pSample = nullptr;
    const auto& selected = ObjectClass::CurrentObjects;
    for (int i = 0; i < selected.Count; ++i) {
        auto* pTech = abstract_cast<TechnoClass*>(selected.Items[i]);
        if (pTech && pTech->IsAlive && !pTech->InLimbo && pTech->Owner == pPlayer) {
            pSample = pTech;
            break;
        }
    }
    if (!pSample) {
        const auto& technos = TechnoClass::Array;
        for (int i = 0; i < technos.Count; ++i) {
            TechnoClass* pTech = technos.Items[i];
            if (pTech && pTech->IsAlive && !pTech->InLimbo && pTech->Health > 0 && pTech->Owner == pPlayer) {
                pSample = pTech;
                break;
            }
        }
    }

    const uint32_t sampleUid = pSample ? static_cast<uint32_t>(pSample->UniqueID) : 0u;
    const uint16_t seq = ++g_mp.TxSeq;
    const uint32_t payload2 = kMagicPrefix | static_cast<uint32_t>(seq);
    const int houseIdx = pPlayer->ArrayIndex;

    const bool ok = EnqueueArchiveSentinel(
        houseIdx, sampleUid, MpB3Transport::kTagPing, payload2, kPingCheckByte, OrderDispatcher::kOutListSafeLimit);
    if (ok) {
        ++g_mp.Stats.TxPing;
    }

    auto* pType = pSample ? pSample->GetTechnoType() : nullptr;
    Logger::Log(
        "[MP-B3][TX][PING] ok=%d SendF=%d House=%d Seq=%u Sample=%s(UID=0x%08lX) MaxAhead=%d SendRate=%d OutList=%d",
        ok ? 1 : 0, Unsorted::CurrentFrame, houseIdx, static_cast<unsigned>(seq),
        pType ? pType->ID : "<none>", static_cast<unsigned long>(sampleUid),
        SessionClass::Instance.MaxAhead, SessionClass::Instance.FrameSendRate, EventClass::OutList.Count);

    wchar_t msg[160]{};
    std::swprintf(msg, 160,
        L"[智能火控 B3] %ls同步检测#%u (%S) | 延迟:%df 队列:%d",
        ok ? L"已发送" : L"未发送",
        static_cast<unsigned>(seq),
        pType ? pType->ID : "无单位",
        SessionClass::Instance.MaxAhead,
        EventClass::OutList.Count);
    MessageListClass::Instance.PrintMessage(msg, 120);
}

void HandleRxPing(const EventClass* pEvent, HouseClass* pSenderHouse, int houseIdx) noexcept {
    const uint32_t sampleUid = static_cast<uint32_t>(pEvent->Archive.Whom1.m_ID);
    const uint32_t payload2  = static_cast<uint32_t>(pEvent->Archive.Whom2.m_ID);
    const uint8_t  chkByte   = pEvent->Archive.Whom2.m_RTTI;

    if ((payload2 & 0xFFFF0000u) != kMagicPrefix || chkByte != kPingCheckByte) {
        ++g_mp.Stats.RxBadPacket;
        Logger::Log("[MP-B3][RX-BAD][PING] ExecF=%d House=%d Whom2=0x%08lX Chk=0x%02X",
            Unsorted::CurrentFrame, houseIdx, static_cast<unsigned long>(payload2), static_cast<unsigned>(chkByte));
        return;
    }

    ++g_mp.Stats.RxPing;
    const uint16_t seq = static_cast<uint16_t>(payload2 & 0xFFFFu);
    TechnoClass* pSample = ResolveAliveTechnoByUid(sampleUid);
    auto* pType = pSample ? pSample->GetTechnoType() : nullptr;
    const bool ownerOk = pSample && (pSample->Owner == pSenderHouse);

    Logger::Log(
        "[MP-B3][RX][PING] OK ExecF=%d EvFrame=%u House=%d Seq=%u UID=0x%08lX Resolved=%s OwnerMatch=%d HP=%d",
        Unsorted::CurrentFrame, pEvent->Frame, houseIdx, static_cast<unsigned>(seq),
        static_cast<unsigned long>(sampleUid), pType ? pType->ID : "<none/dead>",
        ownerOk ? 1 : 0, pSample ? pSample->Health : 0);

    wchar_t who[48]{};
    FormatHouseDisplayName(pSenderHouse, houseIdx, who, 48);
    wchar_t msg[160]{};
    std::swprintf(msg, 160,
        L"[智能火控 B3] 同步检测#%u OK | 来自:%ls @F%d 单位:%S",
        static_cast<unsigned>(seq), who, Unsorted::CurrentFrame, pType ? pType->ID : "无/已毁");
    MessageListClass::Instance.PrintMessage(msg, 140);
}

void HandleRxModeStatus(const EventClass* pEvent, HouseClass* pSenderHouse, int houseIdx) noexcept {
    const uint32_t payload1 = static_cast<uint32_t>(pEvent->Archive.Whom1.m_ID);
    const uint32_t payload2 = static_cast<uint32_t>(pEvent->Archive.Whom2.m_ID);
    const uint8_t  chkByte  = pEvent->Archive.Whom2.m_RTTI;

    if ((payload1 & 0xFFFF0000u) != kMagicPrefix ||
        (payload2 & 0xFFFF0000u) != kMagicPrefix ||
        chkByte != kStatusCheckByte) {
        ++g_mp.Stats.RxBadPacket;
        Logger::Log("[MP-B3][RX-BAD][STATUS] ExecF=%d House=%d P1=0x%08lX P2=0x%08lX Chk=0x%02X",
            Unsorted::CurrentFrame, houseIdx,
            static_cast<unsigned long>(payload1), static_cast<unsigned long>(payload2), static_cast<unsigned>(chkByte));
        return;
    }

    const uint8_t protoVer = static_cast<uint8_t>((payload1 >> 8) & 0xFFu);
    const uint8_t rawMode  = static_cast<uint8_t>(payload1 & 0xFFu);

    if (!g_mp.Admission.RecordMode(houseIdx, protoVer, rawMode)) {
        ++g_mp.Stats.RxBadPacket;
        Logger::Log("[MP-B3][STATUS-REJECT] F=%d house=%d remote=v%u local=v%u mode=%u blocked=%d",
            Unsorted::CurrentFrame, houseIdx,
            static_cast<unsigned>(protoVer), static_cast<unsigned>(MpB3Transport::kProtocolVersion),
            static_cast<unsigned>(rawMode), g_mp.Admission.Blocked);
        return;
    }

    ++g_mp.Stats.RxStatus;

    Logger::Log("[MP-B3][STATUS] ExecF=%d House=%d(%s) ProtoV=%u Mode=%u",
        Unsorted::CurrentFrame, houseIdx,
        (pSenderHouse && pSenderHouse->PlainName[0]) ? pSenderHouse->PlainName : "?",
        static_cast<unsigned>(protoVer), static_cast<unsigned>(rawMode));

#if !SFC_AUTO_EDITION
    // Avoid duplicate local toast for sender (sender already got immediate F8 toast),
    // while opponent and observers always see transparent status changes!
    if (pSenderHouse != HouseClass::CurrentPlayer) {
        wchar_t who[48]{};
        FormatHouseDisplayName(pSenderHouse, houseIdx, who, 48);
        wchar_t msg[160]{};
        std::swprintf(msg, 160, L"[智能火控] %ls 切换火控 -> [%ls]",
            who, FireControlState::GetModeDisplayName(g_mp.Admission.Modes[houseIdx].Mode));
        MessageListClass::Instance.PrintMessage(msg, 150);
    }
#endif
}

void HandleRxSilentRetarget(const EventClass* pEvent, HouseClass* pSenderHouse, int houseIdx) noexcept {
    const uint32_t unitUid = static_cast<uint32_t>(pEvent->Archive.Whom1.m_ID);
    const uint32_t tgtUid  = static_cast<uint32_t>(pEvent->Archive.Whom2.m_ID);
    const uint8_t  flags   = pEvent->Archive.Whom2.m_RTTI;

    if ((flags & 0xF0u) != kRetargetMagicHi || (flags & kRetargetReservedMask) != 0u) {
        ++g_mp.Stats.RxBadPacket;
        Logger::Log("[MP-B3][RX-BAD][RETARGET] ExecF=%d House=%d Flags=0x%02X",
            Unsorted::CurrentFrame, houseIdx, static_cast<unsigned>(flags));
        return;
    }

    const bool isLocalPlayerSender = (pSenderHouse == HouseClass::CurrentPlayer);
    if (isLocalPlayerSender) {
        if (auto* pe = FindPendingMutable(unitUid)) {
            if (pe->Kind == PendingKind::Retarget && pe->TargetUid == tgtUid) {
                pe->Kind = PendingKind::None;
                pe->TargetUid = 0;
            }
        }
    }

    // Only synchronized world facts may affect execution on players and observers.
    TechnoClass* pUnit = ResolveAliveTechnoByUid(unitUid);
    TechnoClass* pTarget = ResolveAliveTechnoByUid(tgtUid);
    if (!pUnit || pUnit->Owner != pSenderHouse || !pTarget) {
        ++g_mp.Stats.RxStaleDrop;
        return;
    }

    if (pUnit->Berzerk || pUnit->FirepowerMultiplier <= 0.0 ||
        pUnit->EMPLockRemaining > 0 || pUnit->Deactivated || pUnit->BeingWarpedOut ||
        pUnit->SpawnManager != nullptr || pUnit->SpawnOwner != nullptr) {
        ++g_mp.Stats.RxStaleDrop;
        return;
    }

    if (IsMissionBlockedForRxRetarget(pUnit->CurrentMission) ||
        (pUnit->TemporalImUsing && pUnit->TemporalImUsing->Target)) {
        ++g_mp.Stats.RxStaleDrop;
        return;
    }

    if (!IsHostileToHouse(pTarget, pSenderHouse) ||
        pTarget->IsIronCurtained() ||
        pTarget->ArmorMultiplier >= kInvulnArmorThresh ||
        !IsEnemyVisibleToHouse(pTarget, pSenderHouse)) {
        ++g_mp.Stats.RxStaleDrop;
        return;
    }

    const bool movingNow = IsUnitMovingNow(pUnit);
    if (movingNow) {
        auto* pUnitType = pUnit->GetTechnoType();
        if (!pUnitType || !pUnitType->OpportunityFire) {
            ++g_mp.Stats.RxStaleDrop;
            return;
        }
    }

    const int wIdx = pUnit->SelectWeapon(pTarget);
    if (wIdx < 0) {
        ++g_mp.Stats.RxStaleDrop;
        return;
    }

    // Slot and capacity may have changed in flight. Never trust the old special bit.
    WeaponStruct* pSlot = pUnit->GetWeapon(wIdx);
    auto* wh = (pSlot && pSlot->WeaponType) ? pSlot->WeaponType->Warhead : nullptr;
    auto* cap = pUnit->CaptureManager;
    if (!wh || (wh->MindControl && (!cap ||
        !HasCaptureSlot(cap->InfiniteMindControl, cap->ControlNodes.Count, cap->MaxControlNodes) ||
        !cap->CanCapture(pTarget))) ||
        (wh->Temporal && pUnit->TemporalImUsing && !pUnit->TemporalImUsing->CanWarpTarget(pTarget))) {
        ++g_mp.Stats.RxStaleDrop;
        return;
    }

    const FireError fe = pUnit->GetFireError(pTarget, wIdx, true);
    if (!IsFireErrorAcceptable(fe, movingNow) ||
        (NeedsRangeRecheck(fe) && !pUnit->IsCloseEnough(pTarget, wIdx))) {
        ++g_mp.Stats.RxStaleDrop;
        return;
    }

    if (OrderDispatcher::ExecuteAssignTargetSilentDirect(pUnit, pTarget, movingNow, isLocalPlayerSender)) {
        ++g_mp.Stats.RxRetarget;
    }
}

bool ShouldApplyDeterministicCeaseFire(TechnoClass* pUnit, HouseClass* pSenderHouse, CeaseFireReason reason) noexcept {
    switch (reason) {
    case CeaseFireReason::AntiHealNegFP: {
        if (pUnit->FirepowerMultiplier <= 0.0) {
            return true;
        }
        if (pUnit->Passengers.NumPassengers > 0) {
            if (auto* pType = pUnit->GetTechnoType()) {
                if (pType->OpenTopped) {
                    for (FootClass* pPass = pUnit->Passengers.GetFirstPassenger();
                         pPass != nullptr;
                         pPass = abstract_cast<FootClass*>(pPass->NextObject)) {
                        if (pPass->FirepowerMultiplier <= 0.0) {
                            return true;
                        }
                    }
                }
            }
        }
        return false; // Debuff already expired before packet arrived -> safe deterministic drop
    }
    case CeaseFireReason::InvulnShell: {
        if (pUnit->Target != nullptr) {
            if (auto* pTgt = abstract_cast<TechnoClass*>(pUnit->Target)) {
                if (pTgt->IsIronCurtained() || pTgt->ArmorMultiplier >= kInvulnArmorThresh) {
                    return true;
                }
            }
        }
        if (pUnit->Passengers.NumPassengers > 0) {
            if (auto* pType = pUnit->GetTechnoType()) {
                if (pType->OpenTopped) {
                    for (FootClass* pPass = pUnit->Passengers.GetFirstPassenger();
                         pPass != nullptr;
                         pPass = abstract_cast<FootClass*>(pPass->NextObject)) {
                        if (auto* pPTgt = pPass->Target ? abstract_cast<TechnoClass*>(pPass->Target) : nullptr) {
                            if (pPTgt->IsIronCurtained() || pPTgt->ArmorMultiplier >= kInvulnArmorThresh) {
                                return true;
                            }
                        }
                    }
                }
            }
        }
        return false; // Invuln expired or unit already switched target -> safe deterministic drop
    }
    case CeaseFireReason::MindOverload: {
        if (!pUnit->CaptureManager || !pUnit->CaptureManager->InfiniteMindControl) {
            return false;
        }
        int safeNodes = 3;
        if (RulesClass* pRules = RulesClass::Instance) {
            if (pRules->OverloadCount.Count > 0 && pRules->OverloadCount.Items[0] > 0) {
                safeNodes = pRules->OverloadCount.Items[0];
            }
        }
        return pUnit->CaptureManager->ControlNodes.Count >= safeNodes;
    }
    case CeaseFireReason::UnintendedFriendly: {
        if (pUnit->Berzerk || pUnit->Target == nullptr) {
            return false;
        }
        auto* pTgt = abstract_cast<TechnoClass*>(pUnit->Target);
        if (!pTgt || !pTgt->Owner) {
            return false;
        }
        return (pTgt->Owner == pSenderHouse || pSenderHouse->IsAlliedWith(pTgt->Owner));
    }
    case CeaseFireReason::SolverClear:
    case CeaseFireReason::General:
        return true;
    default:
        return false;
    }
}

void HandleRxSilentCeaseFire(const EventClass* pEvent, HouseClass* pSenderHouse, int houseIdx) noexcept {
    const uint32_t unitUid  = static_cast<uint32_t>(pEvent->Archive.Whom1.m_ID);
    const uint32_t payload2 = static_cast<uint32_t>(pEvent->Archive.Whom2.m_ID);
    const uint8_t  chkByte  = pEvent->Archive.Whom2.m_RTTI;

    if ((payload2 & 0xFFFF0000u) != kMagicPrefix || chkByte != kCeaseCheckByte) {
        ++g_mp.Stats.RxBadPacket;
        Logger::Log("[MP-B3][RX-BAD][CEASE] ExecF=%d House=%d P2=0x%08lX Chk=0x%02X",
            Unsorted::CurrentFrame, houseIdx, static_cast<unsigned long>(payload2), static_cast<unsigned>(chkByte));
        return;
    }

    const uint32_t rawReason = (payload2 >> 12) & 0x0Fu;
    if (rawReason > static_cast<uint32_t>(CeaseFireReason::SolverClear)) {
        ++g_mp.Stats.RxBadPacket;
        Logger::Log("[MP-B3][RX-BAD][CEASE-REASON] ExecF=%d House=%d Reason=%u P2=0x%08lX",
            Unsorted::CurrentFrame, houseIdx, static_cast<unsigned>(rawReason), static_cast<unsigned long>(payload2));
        return;
    }

    const bool isLocalPlayerSender = (pSenderHouse == HouseClass::CurrentPlayer);
    if (isLocalPlayerSender) {
        if (auto* pe = FindPendingMutable(unitUid)) {
            if (pe->Kind == PendingKind::CeaseFire) {
                pe->Kind = PendingKind::None;
                pe->TargetUid = 0;
            }
        }
    }

    TechnoClass* pUnit = ResolveAliveTechnoByUid(unitUid);
    if (!pUnit || pUnit->Owner != pSenderHouse ||
        pUnit->SpawnManager != nullptr || pUnit->SpawnOwner != nullptr) {
        ++g_mp.Stats.RxStaleDrop;
        return;
    }

    const auto reason = static_cast<CeaseFireReason>(rawReason);
    if (!ShouldApplyDeterministicCeaseFire(pUnit, pSenderHouse, reason)) {
        ++g_mp.Stats.RxStaleDrop;
        return;
    }

    if (OrderDispatcher::ExecuteCeaseFireSilentDirect(pUnit, isLocalPlayerSender)) {
        ++g_mp.Stats.RxCease;
    }
}

} // namespace

void MpB3Transport::ResetMatch() noexcept {
    g_mp = MpB3RuntimeState{};
}

SessionScope MpB3Transport::Scope() noexcept {
    const auto& cfg = Config::Get();
    return ClassifySession(SessionClass::Instance.GameMode, cfg.ExperimentalLAN, cfg.ExpectedLanParticipants);
}

SessionAccess MpB3Transport::Access() noexcept {
    const auto scope = Scope();
    if (scope == SessionScope::Silent) return {};
    auto* player = HouseClass::CurrentPlayer;
    return EvaluateAccess(scope, g_mp.Admission, player ? player->ArrayIndex : -1, IsReplayPlayback(),
                          HouseClass::IsCurrentPlayerObserver() || HouseClass::IsCurrentPlayerDefeatedObserver,
                          !player || player->Defeated);
}

bool MpB3Transport::CanSubmitOrders() noexcept {
    if (!Access().Transmit) return false;
    const int house = HouseClass::CurrentPlayer->ArrayIndex;
    return g_mp.Admission.CanOrder(house) &&
           g_mp.Admission.Modes[house].Mode == FireControlState::GetMode();
}

bool MpB3Transport::IsReplayPlayback() noexcept {
    return SessionClass::Instance.Play != 0u;
}

bool MpB3Transport::IsLocalSpectatorOrDefeated() noexcept {
    HouseClass* pPlayer = HouseClass::CurrentPlayer;
    if (!pPlayer) {
        return true;
    }
    return HouseClass::IsCurrentPlayerObserver() ||
           HouseClass::IsCurrentPlayerDefeatedObserver ||
           pPlayer->Defeated;
}

bool MpB3Transport::IsCombatSendFrame(int currentFrame) noexcept {
    if (Scope() != SessionScope::ExperimentalLan || IsReplayPlayback()) return false;
    // Skip Frame 0 (Queue_AI_Multiplayer skips Wait_For_Players/Execute_DoList on Frame 0).
    if (currentFrame <= 0) {
        return false;
    }
    // Align MP packet submission to Process_Send_Period (Frame % FrameSendRate == 0) under MULTI_E_COMP
    // so B3 packets drain immediately into Send_Packets() instead of occupying OutList during non-send frames.
    const auto& sess = SessionClass::Instance;
    if (sess.CommProtocol == COMM_PROTOCOL_MULTI_E_COMP && sess.FrameSendRate > 1) {
        return (currentFrame % sess.FrameSendRate) == 0;
    }
    return true;
}

bool MpB3Transport::IsProtocolBlocked() noexcept {
    return g_mp.Admission.Blocked;
}

void MpB3Transport::BeginFrame(int currentFrame) noexcept {
    if (Scope() != SessionScope::ExperimentalLan) return;
    g_mp.CurrentFrame = currentFrame;
    g_mp.RetargetsThisFrame = 0;
    g_mp.TotalPacketsThisFrame = 0;

    if (EventClass::OutList.Count > g_mp.Stats.PeakOutList) {
        g_mp.Stats.PeakOutList = EventClass::OutList.Count;
    }
    if (EventClass::DoList.Count > g_mp.Stats.PeakDoList) {
        g_mp.Stats.PeakDoList = EventClass::DoList.Count;
    }
}

void MpB3Transport::OnMainLoopTick(bool& hudEnabled, bool& hudCompact) noexcept {
    if (Scope() != SessionScope::ExperimentalLan) return;

    const auto& sess = SessionClass::Instance;
    const int frame = Unsorted::CurrentFrame;
    const bool isReplay = IsReplayPlayback();
    const bool isSpectatorOrDefeated = isReplay || IsLocalSpectatorOrDefeated();
    HouseClass* pPlayer = HouseClass::CurrentPlayer;

    if (!g_mp.InitLogged) {
        g_mp.InitLogged = true;
        AresInterop::Initialize();
        const auto& ares = AresInterop::GetStatus();
        Logger::Log(
            "[MP-B3][INIT] F=%d GameMode=%d(%s) Play=%d Obs=%d Defeated=%d PlayerHouse=%d Houses=%d | "
            "CommProto=%d MaxAhead=%d SendRate=%d DesiredFPS=%d | Ares=%s(0x%08X) Build=%08X",
            frame, static_cast<int>(sess.GameMode), GameModeName(sess.GameMode),
            isReplay ? 1 : 0,
            HouseClass::IsCurrentPlayerObserver() ? 1 : 0,
            (pPlayer && pPlayer->Defeated) ? 1 : 0,
            pPlayer ? pPlayer->ArrayIndex : -1, HouseClass::Array.Count,
            static_cast<int>(sess.CommProtocol), sess.MaxAhead, sess.FrameSendRate, sess.DesiredFrameRate,
            ares.VersionLabel, ares.PeTimestamp, SFC_COMPAT_ID);
    }

    auto& admission = g_mp.Admission;
    const auto& ares = AresInterop::GetStatus();
    if (admission.Blocked) {
        g_mp.RuleCache.Reset();
        return;
    }
    const int expectedCount = Config::Get().ExpectedLanParticipants;
    const LanRoster roster = ReadRoster();
    const uint32_t coreRules = ObserveCoreRules(roster, sess.MPlayerCount, expectedCount, frame);
    admission.Observe(roster, sess.MPlayerCount, expectedCount, SFC_COMPAT_ID,
                      ares.DirectInteropEnabled ? ares.PeTimestamp : 0u, coreRules);
    if (admission.Blocked) {
        g_mp.RuleCache.Reset();
        Logger::Log("[MP-B3][BLOCKED] Participant list or core rules unavailable/changed at F=%d", frame);
        return;
    }
    // Every endpoint (also Debug Off and initial OB) confirms once. Playback
    // only consumes recorded events. A full OutList retries on the next send frame.
    if (!g_mp.CapabilityQueued && Access().Announce && IsCombatSendFrame(frame) && pPlayer) {
        g_mp.CapabilityQueued = EnqueueArchiveSentinel(pPlayer->ArrayIndex, admission.Fingerprint,
            kTagCapability, admission.Rules, kProtocolVersion, OrderDispatcher::kOutListSafeLimit);
    }
    if (!admission.Ready()) {
        if (!admission.Blocked && frame % 150 == 0) {
            Logger::Log("[MP-B3][WAIT] F=%d engine=%d expected=%d roster=%06X confirmed=%06X "
                "core=%08X state=%s (not full rules/map verification)",
                frame, sess.MPlayerCount, expectedCount, admission.Roster.Members, admission.Confirmed,
                coreRules, coreRules ? "awaiting peers" : "unavailable");
        }
        return;
    }

    // Retry deferred ModeStatus broadcast on valid send frames (handles Frame 0 deferral & OutList saturation)
    if (!isSpectatorOrDefeated && g_mp.PendingStatusBroadcast && IsCombatSendFrame(frame)) {
        if (BroadcastModeStatus(g_mp.PendingStatusMode)) {
            g_mp.PendingStatusBroadcast = false;
            g_mp.StatusBroadcastRetries = 0u;
        } else if (++g_mp.StatusBroadcastRetries >= kMaxStatusRetries) {
            g_mp.PendingStatusBroadcast = false;
            Logger::Log("[MP-B3][STATUS] Deferred ModeStatus broadcast gave up after %u retries (F=%d OutList=%d)",
                static_cast<unsigned>(g_mp.StatusBroadcastRetries), frame, EventClass::OutList.Count);
        }
    }

    // Periodic lightweight network telemetry every ~5s
    if (frame < g_mp.LastNetLogFrame || (frame - g_mp.LastNetLogFrame) >= 150) {
        g_mp.LastNetLogFrame = frame;
        Logger::Log(
            "[MP-B3][NET] F=%d Mode=%d(%s) MaxAhead=%d SendRate=%d OutList=%d(Peak=%d) DoList=%d(Peak=%d) | "
            "TX(R=%u C=%u Dedup=%u Cap=%u) RX(R=%u C=%u St=%u Drop=%u Bad=%u)",
            frame, static_cast<int>(sess.GameMode), GameModeName(sess.GameMode),
            sess.MaxAhead, sess.FrameSendRate,
            EventClass::OutList.Count, g_mp.Stats.PeakOutList,
            EventClass::DoList.Count, g_mp.Stats.PeakDoList,
            g_mp.Stats.TxRetarget, g_mp.Stats.TxCease, g_mp.Stats.TxDedupSkip, g_mp.Stats.TxBudgetSkip,
            g_mp.Stats.RxRetarget, g_mp.Stats.RxCease, g_mp.Stats.RxStatus,
            g_mp.Stats.RxStaleDrop, g_mp.Stats.RxBadPacket);
    }

    if (!Game::IsFocused) {
        return;
    }

    // Observers, defeated players, and replay playback get F7 / Shift+F7 HUD controls only
    if (isSpectatorOrDefeated) {
        const bool f7Down = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
        if (f7Down && !g_mp.PrevObsF7Down) {
#if SFC_AUTO_EDITION
            hudEnabled = !hudEnabled;
#else
            const bool shiftDown = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            if (shiftDown) {
                hudEnabled = true;
                hudCompact = !hudCompact;
                Config::SaveHudVisible(true);
                Config::SaveHudCompact(hudCompact);
            } else {
                hudEnabled = !hudEnabled;
                Config::SaveHudVisible(hudEnabled);
            }
#endif
        }
        g_mp.PrevObsF7Down = f7Down;
        return;
    }

#if !SFC_AUTO_EDITION
    // Optional Shift+F12 manual sync diagnostic ping for active MP players (zero accidental F12 triggers)
    if (pPlayer) {
        const bool shiftF12Down =
            ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0) &&
            ((GetAsyncKeyState(VK_F12) & 0x8000) != 0);
        if (shiftF12Down && !g_mp.PrevShiftF12Down) {
            g_mp.PendingPing = true;
        }
        if (g_mp.PendingPing && IsCombatSendFrame(frame)) {
            g_mp.PendingPing = false;
            SendDiagnosticPing();
        }
        g_mp.PrevShiftF12Down = shiftF12Down;
    }
#endif
}

void MpB3Transport::OnEventExecute(EventClass* pEvent) noexcept {
    if (Scope() != SessionScope::ExperimentalLan || g_mp.Admission.Blocked ||
        !pEvent || pEvent->Type != EventType::Archive) {
        return;
    }

    const uint8_t tag = pEvent->Archive.Whom1.m_RTTI;
    if (tag != kTagPing && tag != kTagSilentRetarget &&
        tag != kTagSilentCeaseFire && tag != kTagModeStatus && tag != kTagCapability) {
        return;
    }

    const int houseIdx = static_cast<int>(static_cast<signed char>(pEvent->HouseIndex));
    if (houseIdx < 0 || houseIdx >= HouseClass::Array.Count || houseIdx >= kMaxTrackedHouses) {
        ++g_mp.Stats.RxBadPacket;
        Logger::Log("[MP-B3][RX-BAD][HOUSE] ExecF=%d Tag=0x%02X HouseIdx=%d Count=%d",
            Unsorted::CurrentFrame, static_cast<unsigned>(tag), houseIdx, HouseClass::Array.Count);
        return;
    }

    HouseClass* pSenderHouse = HouseClass::Array.Items[houseIdx];
    if (!pSenderHouse) {
        ++g_mp.Stats.RxBadPacket;
        return;
    }

    if (tag == kTagCapability) {
        auto& admission = g_mp.Admission;
        admission.Confirm(houseIdx, pEvent->Archive.Whom2.m_RTTI,
            static_cast<uint32_t>(pEvent->Archive.Whom1.m_ID),
            static_cast<uint32_t>(pEvent->Archive.Whom2.m_ID));
        Logger::Log("[MP-B3][CAP] F=%d house=%d version=%u fingerprint=%08X/%08X core=%08X/%08X "
                    "confirmed=%06X required=%06X ready=%d blocked=%d (not full rules/map verification)",
            Unsorted::CurrentFrame, houseIdx, static_cast<unsigned>(pEvent->Archive.Whom2.m_RTTI),
            static_cast<uint32_t>(pEvent->Archive.Whom1.m_ID), admission.Fingerprint,
            static_cast<uint32_t>(pEvent->Archive.Whom2.m_ID), admission.Rules,
            admission.Confirmed, admission.Roster.Members,
            admission.Ready(), admission.Blocked);
        return;
    }
    if (pSenderHouse->Defeated) return;
    if (tag == kTagModeStatus) {
        // A v1 announcement blocks this match even before the F5 quorum.
        HandleRxModeStatus(pEvent, pSenderHouse, houseIdx);
        return;
    }
    if (!g_mp.Admission.CanIssue(houseIdx)) return;
    if (tag == kTagPing) {
        HandleRxPing(pEvent, pSenderHouse, houseIdx);
    } else if (!g_mp.Admission.CanOrder(houseIdx)) {
        ++g_mp.Stats.RxStaleDrop;
    } else if (tag == kTagSilentRetarget) {
        HandleRxSilentRetarget(pEvent, pSenderHouse, houseIdx);
    } else if (tag == kTagSilentCeaseFire) {
        HandleRxSilentCeaseFire(pEvent, pSenderHouse, houseIdx);
    }
}

bool MpB3Transport::SubmitSilentRetarget(
    TechnoClass* pUnit,
    TechnoClass* pTarget,
    bool isMoving,
    bool isSpecialChannel) noexcept {
    if (!CanSubmitOrders()) {
        return false;
    }
    const int32_t frame = Unsorted::CurrentFrame;
    if (!IsCombatSendFrame(frame)) {
        return false;
    }
    HouseClass* pPlayer = HouseClass::CurrentPlayer;
    if (!pUnit || !pTarget || !pPlayer) {
        return false;
    }
    if (pUnit->Owner != pPlayer || pUnit->Target == pTarget) {
        return false;
    }

    const uint32_t unitUid = static_cast<uint32_t>(pUnit->UniqueID);
    const uint32_t tgtUid  = static_cast<uint32_t>(pTarget->UniqueID);

    // In-flight deduplication & anti-chatter check
    if (auto* pe = FindPendingMutable(unitUid)) {
        if (pe->Kind == PendingKind::Retarget && frame < pe->ExpireFrame) {
            if (pe->TargetUid == tgtUid) {
                ++g_mp.Stats.TxDedupSkip;
                return false;
            }
            const int minSwitch = ComputeMinRetargetSwitchDelay();
            if ((frame - pe->SentFrame) < minSwitch) {
                TechnoClass* pPendingTgt = ResolveAliveTechnoByUid(pe->TargetUid);
                if (pPendingTgt && !pPendingTgt->IsIronCurtained() && pPendingTgt->ArmorMultiplier < kInvulnArmorThresh) {
                    ++g_mp.Stats.TxDedupSkip;
                    return false;
                }
            }
        }
    }

    // Per-frame rate limit + OutList human-command headroom protection
    if (g_mp.RetargetsThisFrame >= kMaxRetargetPerFrame ||
        g_mp.TotalPacketsThisFrame >= kMaxTotalPacketsPerFrame ||
        EventClass::OutList.Count >= kRetargetOutListLimit) {
        ++g_mp.Stats.TxBudgetSkip;
        return false;
    }

    uint8_t flags = kRetargetMagicHi;
    if (isMoving) {
        flags |= kRetargetFlagMove;
    }
    if (isSpecialChannel) {
        flags |= kRetargetFlagSpecial;
    }

    if (!EnqueueArchiveSentinel(
            pPlayer->ArrayIndex, unitUid, kTagSilentRetarget, tgtUid, flags, kRetargetOutListLimit)) {
        ++g_mp.Stats.TxBudgetSkip;
        return false;
    }

    ++g_mp.RetargetsThisFrame;
    ++g_mp.TotalPacketsThisFrame;
    ++g_mp.Stats.TxRetarget;

    if (auto* pe = FindOrInsertPending(unitUid, frame)) {
        pe->Kind = PendingKind::Retarget;
        pe->TargetUid = tgtUid;
        pe->SentFrame = frame;
        pe->ExpireFrame = frame + ComputeDynamicFlightTtl();
        pe->Reason = 0;
    }
    return true;
}

bool MpB3Transport::SubmitSilentCeaseFire(
    TechnoClass* pUnit,
    CeaseFireReason reason) noexcept {
    if (!CanSubmitOrders()) {
        return false;
    }
    const int32_t frame = Unsorted::CurrentFrame;
    if (!IsCombatSendFrame(frame)) {
        return false;
    }
    HouseClass* pPlayer = HouseClass::CurrentPlayer;
    if (!pUnit || !pPlayer) {
        return false;
    }
    if (pUnit->Owner != pPlayer) {
        return false;
    }

    const uint32_t unitUid = static_cast<uint32_t>(pUnit->UniqueID);

    // Prevent 1-frame FastCeaseFireGuard from flooding identical CeaseFire packets while in flight
    if (auto* pe = FindPendingMutable(unitUid)) {
        if (pe->Kind == PendingKind::CeaseFire && frame < pe->ExpireFrame) {
            ++g_mp.Stats.TxDedupSkip;
            return false;
        }
    }

    if (g_mp.TotalPacketsThisFrame >= kMaxTotalPacketsPerFrame ||
        EventClass::OutList.Count >= kCeaseOutListLimit) {
        ++g_mp.Stats.TxBudgetSkip;
        return false;
    }

    const uint16_t seq12 = static_cast<uint16_t>((++g_mp.TxSeq) & 0x0FFFu);
    const uint32_t reasonBits = (static_cast<uint32_t>(reason) & 0x0Fu) << 12;
    const uint32_t payload2 = kMagicPrefix | reasonBits | static_cast<uint32_t>(seq12);

    if (!EnqueueArchiveSentinel(
            pPlayer->ArrayIndex, unitUid, kTagSilentCeaseFire, payload2, kCeaseCheckByte, kCeaseOutListLimit)) {
        ++g_mp.Stats.TxBudgetSkip;
        return false;
    }

    ++g_mp.TotalPacketsThisFrame;
    ++g_mp.Stats.TxCease;

    if (auto* pe = FindOrInsertPending(unitUid, frame)) {
        pe->Kind = PendingKind::CeaseFire;
        pe->TargetUid = 0;
        pe->SentFrame = frame;
        pe->ExpireFrame = frame + ComputeDynamicFlightTtl();
        pe->Reason = static_cast<uint8_t>(reason);
    }
    return true;
}

bool MpB3Transport::BroadcastModeStatus(FireControlMode mode) noexcept {
    if (!Access().Transmit) {
        return false;
    }
    if (Unsorted::CurrentFrame <= 0) {
        return false;
    }
    HouseClass* pPlayer = HouseClass::CurrentPlayer;
    if (!pPlayer) {
        return false;
    }

    const uint32_t payload1 =
        kMagicPrefix |
        (static_cast<uint32_t>(kProtocolVersion) << 8) |
        static_cast<uint32_t>(mode);
    const uint16_t seq = ++g_mp.TxSeq;
    const uint32_t payload2 = kMagicPrefix | static_cast<uint32_t>(seq);

    const bool ok = EnqueueArchiveSentinel(
        pPlayer->ArrayIndex, payload1, kTagModeStatus, payload2, kStatusCheckByte, OrderDispatcher::kOutListSafeLimit);
    if (ok) {
        ++g_mp.Stats.TxStatus;
    }
    return ok;
}

void MpB3Transport::RequestModeStatusBroadcast(FireControlMode mode) noexcept {
    if (!Access().Transmit) {
        g_mp.PendingStatusBroadcast = false;
        return;
    }
    g_mp.PendingStatusMode = mode;
    g_mp.StatusBroadcastRetries = 0u;
    if (IsCombatSendFrame(Unsorted::CurrentFrame) && BroadcastModeStatus(mode)) {
        g_mp.PendingStatusBroadcast = false;
        return;
    }
    g_mp.PendingStatusBroadcast = true;
}

uint32_t MpB3Transport::GetPendingRetargetTarget(uint32_t unitUid, int currentFrame) noexcept {
    if (!Access().Transmit || unitUid == 0u) {
        return 0u;
    }
    const auto* pe = FindPendingMutable(unitUid);
    if (!pe || pe->Kind != PendingKind::Retarget || currentFrame >= pe->ExpireFrame) {
        return 0u;
    }
    return pe->TargetUid;
}

void MpB3Transport::ClearPendingUnit(uint32_t unitUid) noexcept {
    if (auto* pe = FindPendingMutable(unitUid)) {
        pe->Kind = PendingKind::None;
        pe->TargetUid = 0;
    }
}

void MpB3Transport::DrawMultiplayerHud(
    bool compact,
    int /*bulletCount*/,
    int /*humanCmdCount*/,
    const char* /*lastHumanCmd*/) noexcept {
    if (Scope() != SessionScope::ExperimentalLan) {
        return;
    }
    DSurface* pSurface = DSurface::Composite;
    if (!pSurface) {
        return;
    }

    const auto& sess = SessionClass::Instance;
    const bool isReplay = IsReplayPlayback();
    const bool isObs = isReplay || IsLocalSpectatorOrDefeated();
    RectangleStruct rect = pSurface->GetRect();
    Point2D pos1{ 14, 34 };
    Point2D pos2{ 14, 52 };

    if (!g_mp.Admission.Ready()) {
        const auto color = static_cast<COLORREF>(Drawing::RGB_To_Int(255, 180, 110));
        pSurface->DrawText(IsProtocolBlocked() ? L"智能火控 [实验 LAN 不兼容，已停用]" :
            L"智能火控 [等待实验 LAN 全员确认，含观战端]", &rect, &pos1, color, 0,
            TextPrintType::UseGradPal | TextPrintType::Background);
        return;
    }

    if (isObs) {
        const COLORREF colObs = static_cast<COLORREF>(Drawing::RGB_To_Int(130, 235, 255));
        wchar_t line1[224]{};
        std::swprintf(line1, 224,
            L"智能火控 [%ls同步·%S | 延迟:%df] | 同步执行 切靶:%u 停火:%u 拦截:%u | [F7]隐HUD",
            isReplay ? L"录像" : L"观战",
            GameModeName(sess.GameMode), sess.MaxAhead,
            g_mp.Stats.RxRetarget, g_mp.Stats.RxCease, g_mp.Stats.RxStaleDrop);
        pSurface->DrawText(line1, &rect, &pos1, colObs, 0, TextPrintType::UseGradPal | TextPrintType::Background);

        if (!compact) {
            wchar_t statusBuf[224]{};
            int pos = std::swprintf(statusBuf, 224, L"选手状态:");
            bool anyKnown = false;
            for (int i = 0; i < kMaxTrackedHouses && pos < 190; ++i) {
                if (g_mp.Admission.Modes[i].Known) {
                    anyKnown = true;
                    pos += std::swprintf(statusBuf + pos, 224 - pos, L" P%d[%ls]",
                        i, ShortModeName(g_mp.Admission.Modes[i].Mode));
                }
            }
            if (!anyKnown) {
                std::swprintf(statusBuf + pos, 224 - pos, L" 暂无开启记录 (开局默认关闭)");
            }
            const COLORREF colObs2 = static_cast<COLORREF>(Drawing::RGB_To_Int(235, 235, 160));
            pSurface->DrawText(statusBuf, &rect, &pos2, colObs2, 0, TextPrintType::UseGradPal | TextPrintType::Background);
        }
        return;
    }

    const auto mode = FireControlState::GetMode();
    if (mode != FireControlMode::Off && !CanSubmitOrders()) {
        const auto color = static_cast<COLORREF>(Drawing::RGB_To_Int(255, 180, 110));
        pSurface->DrawText(L"智能火控 [等待模式同步，暂停发令]", &rect, &pos1, color, 0,
            TextPrintType::UseGradPal | TextPrintType::Background);
        return;
    }
    const auto& st2 = FireControlState::GetStats();

    COLORREF colLine1 = static_cast<COLORREF>(Drawing::RGB_To_Int(195, 195, 195));
    if (mode == FireControlMode::SelectedOnly) {
        colLine1 = static_cast<COLORREF>(Drawing::RGB_To_Int(110, 235, 255));
    } else if (mode == FireControlMode::AllUnits) {
        colLine1 = static_cast<COLORREF>(Drawing::RGB_To_Int(120, 255, 150));
    }
    const COLORREF colLine2 = static_cast<COLORREF>(Drawing::RGB_To_Int(235, 235, 160));

    if (compact) {
        wchar_t line1[200]{};
        if (mode == FireControlMode::Off) {
            std::swprintf(line1, 200,
                L"智能火控 [联机B3·关闭 | 延迟:%df] | [F8]开启/切模式 [F7]隐HUD",
                sess.MaxAhead);
        } else {
            std::swprintf(line1, 200,
                L"智能火控 [联机B3·%ls | 延迟:%df] | 托管:%d 切靶:%u | [F8]模式 [F7]隐HUD",
                ShortModeName(mode), sess.MaxAhead, st2.LastCycleManaged, st2.TotalSilentRetargets);
        }
        pSurface->DrawText(line1, &rect, &pos1, colLine1, 0, TextPrintType::UseGradPal | TextPrintType::Background);
        return;
    }

    wchar_t line1[224]{};
    wchar_t line2[224]{};
    std::swprintf(line1, 224,
        L"智能火控 [联机B3·%ls | %S 延迟:%df] | 纳管:%d(移射:%d 让权:%d) | 切靶:%u 熔断:%u | %.0fus",
        FireControlState::GetModeDisplayName(mode),
        GameModeName(sess.GameMode), sess.MaxAhead,
        st2.LastCycleManaged, st2.LastCycleMovingFire, st2.LastCycleSkippedManual,
        st2.TotalSilentRetargets, st2.TotalCeaseFireBreaks, st2.LastCycleUs);

    std::swprintf(line2, 224,
        L"发包(切:%u 停:%u 去重:%u 限流:%u) 收包(切:%u 停:%u 拦截:%u) 队列:%d | [Shift+F7]极简 [Shift+F12]同步检测",
        g_mp.Stats.TxRetarget, g_mp.Stats.TxCease, g_mp.Stats.TxDedupSkip, g_mp.Stats.TxBudgetSkip,
        g_mp.Stats.RxRetarget, g_mp.Stats.RxCease, g_mp.Stats.RxStaleDrop,
        EventClass::OutList.Count);

    pSurface->DrawText(line1, &rect, &pos1, colLine1, 0, TextPrintType::UseGradPal | TextPrintType::Background);
    pSurface->DrawText(line2, &rect, &pos2, colLine2, 0, TextPrintType::UseGradPal | TextPrintType::Background);
}

const MpB3Stats& MpB3Transport::GetStats() noexcept {
    return g_mp.Stats;
}

} // namespace sfc
