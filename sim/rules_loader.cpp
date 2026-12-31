#include "rules_loader.h"

#include "solver/damage_matrix_cache.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace sfc::sim {
namespace {

std::string ToLowerStr(const std::string& s) {
    std::string out = s;
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

std::string TrimStr(const char* begin, const char* end) {
    while (begin < end && (*begin == ' ' || *begin == '\t' || *begin == '\r' || *begin == '\n')) {
        ++begin;
    }
    while (end > begin && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) {
        --end;
    }
    return std::string(begin, end);
}

bool ParseBoolVal(const std::string& v, bool defaultVal) noexcept {
    if (v.empty()) return defaultVal;
    const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(v[0])));
    if (c == 'y' || c == 't' || c == '1') return true;
    if (c == 'n' || c == 'f' || c == '0') return false;
    return defaultVal;
}

double ParseDoubleVal(const std::string& v, double defaultVal) noexcept {
    if (v.empty()) return defaultVal;
    char* endp = nullptr;
    const double val = std::strtod(v.c_str(), &endp);
    if (endp == v.c_str()) return defaultVal;
    return val;
}

double ParsePercentVal(const std::string& v, double defaultVal) noexcept {
    if (v.empty()) return defaultVal;
    char* endp = nullptr;
    double val = std::strtod(v.c_str(), &endp);
    if (endp == v.c_str()) return defaultVal;
    if (*endp == '%') {
        return val * 0.01;
    }
    return val;
}

int ParseIntVal(const std::string& v, int defaultVal) noexcept {
    if (v.empty()) return defaultVal;
    char* endp = nullptr;
    const long val = std::strtol(v.c_str(), &endp, 10);
    if (endp == v.c_str()) return defaultVal;
    return static_cast<int>(val);
}

bool IsDummyWarheadName(const std::string& whName) noexcept {
    if (whName.empty()) return true;
    const std::string lo = ToLowerStr(whName);
    return (lo == "none" || lo == "special" || lo.find("dummy") != std::string::npos);
}

struct IniSection {
    std::vector<std::pair<std::string, std::string>> Ordered;
    std::unordered_map<std::string, std::string> Map; // lowercase key -> last value

    const std::string* Get(const char* keyLower) const noexcept {
        auto it = Map.find(keyLower);
        return (it != Map.end()) ? &it->second : nullptr;
    }
    std::string GetStr(const char* keyLower, const char* def = "") const {
        const std::string* p = Get(keyLower);
        return p ? *p : std::string(def);
    }
    double GetDouble(const char* keyLower, double def) const noexcept {
        const std::string* p = Get(keyLower);
        return p ? ParseDoubleVal(*p, def) : def;
    }
    int GetInt(const char* keyLower, int def) const noexcept {
        const std::string* p = Get(keyLower);
        return p ? ParseIntVal(*p, def) : def;
    }
    bool GetBool(const char* keyLower, bool def) const noexcept {
        const std::string* p = Get(keyLower);
        return p ? ParseBoolVal(*p, def) : def;
    }
};

struct ArmorDef {
    std::string NameLower;
    int         BaseIdx = 0; // Parent armor index for Ares Verses inheritance
};

struct WarheadParsed {
    hit::Warhead Impact{};
    std::string Name;
    uint32_t    Id = 0u;
    double      CellSpread = 0.0;
    float       PercentAtMax = 1.0f;
    bool        AffectsAllies = true;
    bool        AffectsEnemies = true;
    bool        MindControl = false;
    bool        Temporal = false;
    double      HealthFactor = 0.0;
    int32_t     EmpDuration = 0;
    int32_t     EmpCap = -1;
    int32_t     DisableWeaponsDuration = 0;
    int32_t     AttachEffectDuration = 0;
    bool        AttachEffectCumulative = false;
    double      AttachEffectArmorMult = 1.0;
    double      AttachEffectFirepowerMult = 1.0;
    double      AttachEffectSpeedMult = 1.0;
    double      AttachEffectRofMult = 1.0;

    struct VEntry {
        double Verses = 1.0;
        bool  PA = true;
        bool  FF = true;
        bool  Ret = true;
    };
    std::vector<VEntry> VersesVec; // size == ArmorCount (249)
};

} // namespace

struct RulesMoDb::Impl {
    std::unordered_map<std::string, IniSection> Sections; // lowercase section name -> IniSection
    std::vector<ArmorDef> Armors;
    std::unordered_map<std::string, int> ArmorIndexByLower;
    std::vector<WarheadParsed> Warheads; // index = whId - 1
    std::unordered_map<std::string, uint32_t> WarheadIdByLower;
    std::unordered_map<std::string, RealUnitDef> UnitCache;

    const IniSection* FindSection(const std::string& name) const noexcept {
        auto it = Sections.find(ToLowerStr(name));
        return (it != Sections.end()) ? &it->second : nullptr;
    }

    uint32_t GetOrParseWarhead(const std::string& whName) {
        if (whName.empty()) return 0u;
        const std::string lo = ToLowerStr(whName);
        if (lo == "none") return 0u;
        auto it = WarheadIdByLower.find(lo);
        if (it != WarheadIdByLower.end()) {
            return it->second;
        }
        if (Warheads.size() + 1u >= kOfflineMaxWarheads) {
            return 0u;
        }

        WarheadParsed wp{};
        wp.Name = whName;
        wp.Id = static_cast<uint32_t>(Warheads.size() + 1u);
        const int armorCount = static_cast<int>(Armors.size());
        wp.VersesVec.resize(static_cast<size_t>(armorCount));

        // Base defaults matching YR / Ares 3.0 WarheadTypeClass defaults (100% across all base armors)
        for (int a = 0; a < armorCount; ++a) {
            wp.VersesVec[a] = { 1.0f, true, true, true };
        }

        if (const IniSection* sec = FindSection(whName)) {
            wp.Impact.Flags = sec->GetBool("penetratesbunker", false) ? hit::Penetrating : hit::Ordinary;
            if (sec->GetBool("radiation", false)) wp.Impact.Flags |= hit::Radiation;
            if (sec->GetBool("poison", false)) wp.Impact.Flags |= hit::Poison;
            if (sec->GetBool("psychicdamage", false)) wp.Impact.Flags |= hit::Psychic;
            if (const auto* prone = sec->Get("pronedamage"))
                wp.Impact.ProneDamage = ParsePercentVal(*prone, 0.5);
            else wp.Impact.ProneDamage = 0.5;
            wp.CellSpread                = sec->GetDouble("cellspread", 0.0);
            wp.PercentAtMax              = static_cast<float>(sec->GetDouble("percentatmax", 1.0));
            wp.AffectsAllies             = sec->GetBool("affectsallies", true);
            wp.AffectsEnemies            = sec->GetBool("affectsenemies", true);
            auto& ext = wp.Impact.Ext;
            ext.Enemies = wp.AffectsEnemies;
            ext.Owner = sec->Get("affectsowner") ? int(sec->GetBool("affectsowner", false)) : -1;
            ext.AirThreshold = sec->GetInt("damageairthreshold", 0);
            ext.IsRelative = sec->GetBool("relativedamage", false);
            if (ext.IsRelative) {
                int index = 0;
                for (const char* key : {"relativedamage.buildings", "relativedamage.aircraft",
                    "relativedamage.infantry", "relativedamage.vehicles", "relativedamage.terrain"})
                    ext.Relative[index++] = sec->GetInt(key, 0);
            }
            wp.MindControl               = sec->GetBool("mindcontrol", false);
            if (const auto* text = sec->Get("temporal.healthfactor")) {
                const double factor = std::strtod(text->c_str(), nullptr);
                if (std::isfinite(factor))
                    wp.HealthFactor = text->find('%') == std::string::npos ? factor : engine_math::Percent(factor);
            }
            wp.Temporal                  = sec->GetBool("temporal", false);
            wp.EmpDuration               = sec->GetInt("emp.duration", 0);
            wp.EmpCap                    = sec->GetInt("emp.cap", -1);
            wp.DisableWeaponsDuration    = sec->GetInt("disableweapons.duration", 0);
            wp.AttachEffectDuration      = sec->GetInt("attacheffect.duration", 0);
            wp.AttachEffectCumulative    = sec->GetBool("attacheffect.cumulative", false);
            wp.AttachEffectArmorMult     = sec->GetDouble("attacheffect.armormultiplier", 1.0);
            wp.AttachEffectFirepowerMult = sec->GetDouble("attacheffect.firepowermultiplier", 1.0);
            wp.AttachEffectSpeedMult     = sec->GetDouble("attacheffect.speedmultiplier", 1.0);
            wp.AttachEffectRofMult       = sec->GetDouble("attacheffect.rofmultiplier", 1.0);

            // 1. Parse base 11 Verses=v0,v1,...,v10 (Ares default thresholds: FF > 0, Ret > 0.01, PA > 0.02)
            if (const std::string* vs = sec->Get("verses")) {
                const char* p = vs->c_str();
                int idx = 0;
                while (*p != '\0' && idx < 11 && idx < armorCount) {
                    const char* comma = std::strchr(p, ',');
                    std::string tok = comma ? TrimStr(p, comma) : TrimStr(p, p + std::strlen(p));
                    const double val = ParsePercentVal(tok, 1.0);
                    auto& e = wp.VersesVec[idx];
                    e.Verses = val;
                    e.FF     = (std::fabs(val) > 0.0001);
                    e.Ret    = (std::fabs(val) > 0.0101);
                    e.PA     = (std::fabs(val) > 0.0201);
                    ++idx;
                    if (!comma) break;
                    p = comma + 1;
                }
            }

            // 2. Collect explicit Versus.<armor>[.PassiveAcquire/.ForceFire/.Retaliate] overrides
            struct OverrideFlags {
                bool HasVal = false;
                double Val = 0.0;
                bool HasPA = false, PA = false;
                bool HasFF = false, FF = false;
                bool HasRet = false, Ret = false;
            };
            std::vector<OverrideFlags> ov(static_cast<size_t>(armorCount));
            for (const auto& kv : sec->Ordered) {
                const std::string kLo = ToLowerStr(kv.first);
                if (kLo.rfind("versus.", 0) != 0) {
                    continue;
                }
                const std::string rest = kLo.substr(7);
                const size_t dot = rest.find('.');
                const std::string armName = (dot == std::string::npos) ? rest : rest.substr(0, dot);
                auto ait = ArmorIndexByLower.find(armName);
                if (ait == ArmorIndexByLower.end()) {
                    continue;
                }
                const int aIdx = ait->second;
                if (dot == std::string::npos) {
                    ov[aIdx].HasVal = true;
                    ov[aIdx].Val = ParsePercentVal(kv.second, 0.0);
                } else {
                    const std::string sub = rest.substr(dot + 1);
                    if (sub == "passiveacquire") {
                        ov[aIdx].HasPA = true;
                        ov[aIdx].PA = ParseBoolVal(kv.second, true);
                    } else if (sub == "forcefire") {
                        ov[aIdx].HasFF = true;
                        ov[aIdx].FF = ParseBoolVal(kv.second, true);
                    } else if (sub == "retaliate") {
                        ov[aIdx].HasRet = true;
                        ov[aIdx].Ret = ParseBoolVal(kv.second, true);
                    }
                }
            }

            // 3. Apply explicit overrides to base armors 0..10 first
            for (int a = 0; a < 11 && a < armorCount; ++a) {
                auto& e = wp.VersesVec[a];
                if (ov[a].HasVal) {
                    e.Verses = ov[a].Val;
                    e.FF     = (std::fabs(e.Verses) > 0.0001f);
                    e.Ret    = (std::fabs(e.Verses) > 0.0101f);
                    e.PA     = (std::fabs(e.Verses) > 0.0201f);
                }
                if (ov[a].HasFF)  e.FF  = ov[a].FF;
                if (ov[a].HasRet) e.Ret = ov[a].Ret;
                if (ov[a].HasPA)  e.PA  = ov[a].PA;
            }

            // 4. Propagate Ares inheritance for custom armors 11..248 in declaration order
            for (int a = 11; a < armorCount; ++a) {
                const int base = Armors[a].BaseIdx;
                if (base >= 0 && base < armorCount && base != a) {
                    wp.VersesVec[a] = wp.VersesVec[base];
                }
                auto& e = wp.VersesVec[a];
                if (ov[a].HasVal) {
                    e.Verses = ov[a].Val;
                    e.FF     = (std::fabs(e.Verses) > 0.0001f);
                    e.Ret    = (std::fabs(e.Verses) > 0.0101f);
                    e.PA     = (std::fabs(e.Verses) > 0.0201f);
                }
                if (ov[a].HasFF)  e.FF  = ov[a].FF;
                if (ov[a].HasRet) e.Ret = ov[a].Ret;
                if (ov[a].HasPA)  e.PA  = ov[a].PA;
            }
        }

        const uint32_t assignedId = wp.Id;
        WarheadIdByLower[lo] = assignedId;
        Warheads.push_back(std::move(wp));
        return assignedId;
    }

    // Recursively inspect weapon + AirburstWeapon / ShrapnelWeapon chain (depth <= 4)
    void CollectWeaponControlEffects(const std::string& wpnName, int depth, RealWeaponDef& out) {
        if (depth > 4 || wpnName.empty()) return;
        const IniSection* wSec = FindSection(wpnName);
        if (!wSec) return;

        const std::string whName = wSec->GetStr("warhead");
        if (!whName.empty() && !IsDummyWarheadName(whName)) {
            const uint32_t whId = GetOrParseWarhead(whName);
            if (whId > 0u && whId <= Warheads.size()) {
                const WarheadParsed& wp = Warheads[whId - 1u];
                if (wp.EmpDuration > out.EmpDuration) {
                    out.EmpDuration = wp.EmpDuration;
                    out.EmpCap = wp.EmpCap;
                    out.ControlMask |= ControlBits::Emp;
                }
                if (wp.DisableWeaponsDuration > out.DisableWeaponsDuration) {
                    out.DisableWeaponsDuration = wp.DisableWeaponsDuration;
                    out.ControlMask |= ControlBits::FirepowerDown;
                }
                if (wp.AttachEffectDuration > 0) {
                    if (wp.AttachEffectDuration > out.AttachEffectDuration) {
                        out.AttachEffectDuration = wp.AttachEffectDuration;
                        out.AttachEffectCumulative = wp.AttachEffectCumulative;
                    }
                    if (wp.AttachEffectArmorMult < 0.90) {
                        if (wp.AttachEffectArmorMult < out.AttachEffectArmorMult) {
                            out.AttachEffectArmorMult = wp.AttachEffectArmorMult;
                        }
                        out.ControlMask |= ControlBits::ArmorShred;
                    }
                    if (wp.AttachEffectFirepowerMult <= 0.70) {
                        if (wp.AttachEffectFirepowerMult < out.AttachEffectFirepowerMult) {
                            out.AttachEffectFirepowerMult = wp.AttachEffectFirepowerMult;
                        }
                        out.ControlMask |= ControlBits::FirepowerDown;
                    }
                    if (wp.AttachEffectSpeedMult <= 0.70) {
                        if (wp.AttachEffectSpeedMult < out.AttachEffectSpeedMult) {
                            out.AttachEffectSpeedMult = wp.AttachEffectSpeedMult;
                        }
                        out.ControlMask |= ControlBits::SpeedDown;
                    }
                    if (wp.AttachEffectRofMult > 1.0) {
                        out.AttachEffectRofMult = std::max(out.AttachEffectRofMult, wp.AttachEffectRofMult);
                    }
                }
                if (wp.MindControl) {
                    out.ControlMask |= ControlBits::MindControl;
                }
            }
        }

        const std::string projName = wSec->GetStr("projectile");
        if (!projName.empty()) {
            if (const IniSection* pSec = FindSection(projName)) {
                const std::string airburst = pSec->GetStr("airburstweapon");
                if (!airburst.empty()) {
                    CollectWeaponControlEffects(airburst, depth + 1, out);
                }
                const std::string shrapnel = pSec->GetStr("shrapnelweapon");
                if (!shrapnel.empty()) {
                    CollectWeaponControlEffects(shrapnel, depth + 1, out);
                }
            }
        }
    }

    bool ParseWeapon(const std::string& wpnName, const IniSection* unitSec, bool isLandNotOk,
                     RealWeaponDef& out, bool allowSplit = true) {
        out = RealWeaponDef{};
        if (wpnName.empty() || ToLowerStr(wpnName) == "none") {
            return false;
        }
        const IniSection* wSec = FindSection(wpnName);
        if (!wSec) {
            return false;
        }
        out.Id = wpnName;
        out.WarheadName = wSec->GetStr("warhead");
        out.WarheadId = GetOrParseWarhead(out.WarheadName);
        if (out.WarheadId == 0u) {
            return false;
        }

        out.Damage = wSec->GetDouble("damage", 0.0);
        out.Burst = std::max(1, wSec->GetInt("burst", 1));
        out.VolleyDamage = out.Damage * static_cast<double>(out.Burst);
        out.ROF = std::max(1, wSec->GetInt("rof", 30));
        out.RangeLeptons = static_cast<int32_t>(std::lround(wSec->GetDouble("range", 0.0) * 256.0));
        out.MinRangeLeptons = static_cast<int32_t>(std::lround(wSec->GetDouble("minimumrange", 0.0) * 256.0));
        out.RadLevel = wSec->GetInt("radlevel", 0);
        out.OmniFire = wSec->GetBool("omnifire", false);
        out.IsSuicide = wSec->GetBool("suicide", false);

        // Compute realistic burst timing using Unit's BurstDelay0..3 (or YR 4f default)
        int interShotSum = 0;
        for (int b = 0; b < 4; ++b) {
            out.BurstDelays[b] = 4;
            if (unitSec) {
                char key[32];
                std::snprintf(key, sizeof(key), "burstdelay%d", b);
                const int v = unitSec->GetInt(key, -1);
                if (v >= 0) {
                    out.BurstDelays[b] = v;
                    out.ExplicitDelay[b] = true;
                }
            }
        }
        if (out.Burst > 1) {
            for (int b = 0; b < out.Burst - 1; ++b) {
                const int delay = b < 4 ? out.BurstDelays[b] : 4;
                interShotSum += delay;
                out.SpacedBurst |= delay >= 15;
            }
        }
        out.EffROF = std::max(1.0, static_cast<double>(out.ROF + interShotSum));

        const WarheadParsed& wp = Warheads[out.WarheadId - 1u];
        const IniSection* pSec = FindSection(wSec->GetStr("projectile"));
        const bool split = allowSplit && pSec && pSec->GetBool("splits", false) &&
            pSec->GetBool("aroundtarget", true) && pSec->GetInt("cluster", 1) > 0;
        if (wSec->GetBool("neveruse", false) || (allowSplit && !split && !wp.AffectsEnemies && out.Damage >= 0.0)) {
            return false;
        }
        if (!split && IsDummyWarheadName(wp.Name) && !out.IsSuicide) {
            return false;
        }
        out.SplashRadiusLeptons = static_cast<int32_t>(wp.CellSpread * 256.0);
        out.Impact = wp.Impact;
        out.PercentAtMax = wp.PercentAtMax;
        out.AffectsAllies = wp.AffectsAllies;
        out.AffectsEnemies = wp.AffectsEnemies;
        out.IsMindControl = wp.MindControl;
        out.IsTemporal = wp.Temporal;
        out.TemporalHealthFactor = wp.HealthFactor;

        // Projectile flags (matching YR & shooter_builder.cpp:124-130)
        bool isInviso = false;
        if (pSec) {
            const bool aa = pSec->GetBool("aa", false);
            const bool ag = pSec->GetBool("ag", true);
            const bool projAllowsGroundTechno = ag || !aa;
            out.CanAA = aa;
            out.CanAG = !isLandNotOk && projAllowsGroundTechno;
            out.PassiveGround = !isLandNotOk && ag;
            out.IsArcing = pSec->GetBool("arcing", false);
            out.IsInaccurate = pSec->GetBool("inaccurate", false);
            out.FlakScatter = pSec->GetBool("flakscatter", false);
            out.SubjectToElevation = pSec->GetBool("subjecttoelevation", true);
            const bool cliffs = pSec->GetBool("subjecttocliffs", false);
            const bool walls = pSec->GetBool("subjecttowalls", false);
            out.SubjectToObstacles = cliffs || walls || out.IsArcing;
            isInviso = pSec->GetBool("inviso", false);
        } else {
            out.CanAA = false;
            out.CanAG = !isLandNotOk;
        }

        // Mirror ResolveWeaponPayload: only ordinary Airburst uses damage heuristics.
        if (allowSplit && pSec && (split || (pSec->GetBool("airburst", false) && !pSec->GetBool("splits", false))) &&
            out.Damage >= 0.0 && (split || out.Damage <= 15.0) && !out.IsMindControl && !out.IsTemporal && !out.IsSuicide) {
            const std::string abName = pSec->GetStr("airburstweapon");
            if (!abName.empty() && ToLowerStr(abName) != ToLowerStr(wpnName)) {
                if (const IniSection* abSec = FindSection(abName)) {
                    const double abDmg = abSec->GetDouble("damage", 0.0);
                    const std::string abWhName = abSec->GetStr("warhead");
                    const bool abOk = (abDmg > (split ? 0.0 : 15.0)) && !abSec->GetBool("suicide", false) &&
                                      !abSec->GetBool("areafire", false) && !IsDummyWarheadName(abWhName);
                    if (abOk) {
                        const uint32_t abWhId = GetOrParseWarhead(abWhName);
                        if (abWhId > 0u) {
                            const WarheadParsed& abWp = Warheads[abWhId - 1u];
                            if (split || abWp.AffectsEnemies) {
                                if (split) out.Carrier = std::make_shared<RealWeaponDef>(out);
                                const int cluster = std::clamp(pSec->GetInt("cluster", 1), 1, 2);
                                out.WarheadName = abWp.Name;
                                out.WarheadId = abWhId;
                                out.Damage = abDmg * static_cast<double>(cluster);
                                out.VolleyDamage = out.Damage * static_cast<double>(out.Burst);
                                out.SplashRadiusLeptons = static_cast<int32_t>(abWp.CellSpread * 256.0);
                                out.Impact = abWp.Impact;
                                out.SubRounds = cluster;
                                out.Promoted = true;
                                if (split) {
                                    const auto* childProj = FindSection(abSec->GetStr("projectile"));
                                    out.Split.Count = std::max(1, pSec->GetInt("cluster", 1));
                                    if (const auto* keep = pSec->Get("retargetaccuracy"))
                                        out.Split.Keep = std::clamp(ParsePercentVal(*keep, 0), 0.0, 1.0);
                                    out.Split.RetargetSelf = pSec->GetBool("retargetself", true);
                                    out.Split.CanAA = childProj && childProj->GetBool("aa", false);
                                }
                                out.PercentAtMax = abWp.PercentAtMax;
                                out.AffectsAllies = abWp.AffectsAllies;
                                out.AffectsEnemies = abWp.AffectsEnemies;
                                if (out.RadLevel <= 0) {
                                    out.RadLevel = abSec->GetInt("radlevel", 0);
                                }
                                // Only model ranged, around-target Splits with a real child projectile.
                                // Other carriers keep the pre-existing proxy and cannot recurse.
                                const double range = wSec->GetDouble("projectilerange", 0);
                                const int count = pSec->GetInt("cluster", 1);
                                if (out.Split.Count > 0 && count <= 64 && range > 0 && range <= 512) {
                                    auto child = std::make_shared<RealWeaponDef>();
                                    if (ParseWeapon(abName, nullptr, false, *child, false) && child->FlightSpeed > 0) {
                                        out.Fragment = child;
                                        out.Cluster = count;
                                        out.SplitRange = static_cast<int>(std::lround(range * 256));
                                        out.SplitRadius = 5 * 256;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        const int wSpeed = wSec->GetInt("speed", 100);
        if (pSec && !isInviso && !out.IsMindControl && !out.IsTemporal) {
            out.FlightSpeed = std::max(1, static_cast<int>(std::lround(std::clamp(wSpeed, 0, 100) * 2.55)));
            out.Guided = pSec->GetInt("rot", 0) > 0;
            out.Acceleration = std::max(0, pSec->GetInt("acceleration", 0));
            out.ScatterMin = pSec->GetDouble("ballisticscatter.min", -1.0) * 256.0;
            out.ScatterMax = pSec->GetDouble("ballisticscatter.max", -1.0) * 256.0;
        }
        if (isInviso || wSpeed >= 100 || out.IsMindControl || out.IsTemporal) {
            out.ProjectileSpeed = 0; // Hitscan / instant
        } else {
            // YR projectile speed ~= Speed * 2.5 leptons/frame (Speed=40 -> ~100 leptons/frame)
            out.ProjectileSpeed = std::max(25, static_cast<int32_t>(std::lround(static_cast<double>(wSpeed) * 2.5)));
        }

        // Resolve just the one-hop instantaneous case. Do not follow another
        // ShrapnelWeapon from a child or combine it with a physical split.
        if (allowSplit && isInviso && !out.Fragment && pSec->GetInt("shrapnelcount", 0) == 1) {
            const auto name = pSec->GetStr("shrapnelweapon");
            auto child = std::make_shared<RealWeaponDef>();
            if (ToLowerStr(name) != ToLowerStr(wpnName) && ParseWeapon(name, nullptr, false, *child, false)
                && child->FlightSpeed == 0 && child->Damage > 0 && child->AffectsEnemies &&
                !child->IsControlOnly && !child->IsSuicide) {
                out.Shrapnel = child;
            }
        }

        // Gather debuff/control chain
        CollectWeaponControlEffects(wpnName, 0, out);

        if (out.IsMindControl || out.IsTemporal) {
            out.IsControlOnly = true;
        } else if (out.ControlMask != ControlBits::None && out.VolleyDamage <= 15.0) {
            out.IsControlOnly = true;
        }
        return (out.RangeLeptons > 0);
    }

    void BuildRangeParams(RulesRangeParams& rp) {
        rp = RulesRangeParams{};
        if (const IniSection* em = FindSection("ElevationModel")) {
            rp.ElevationIncrement = std::max(1, em->GetInt("elevationincrement", 1));
            rp.ElevationIncrementBonus = std::max(0.0, em->GetDouble("elevationincrementbonus", 0.0));
            rp.ElevationBonusCap = std::max(0.0, em->GetDouble("elevationbonuscap", 0.0));
        }
        rp.MaxElevBonusLeptons = static_cast<int32_t>(rp.ElevationBonusCap * 256.0);

        if (const IniSection* cd = FindSection("CombatDamage")) {
            const int bnk = cd->GetInt("bunkerweaponrangebonus", 2);
            rp.BunkerRangeBonusLeptons = (bnk > 0) ? (bnk << 8) : 0;
            const int ot = cd->GetInt("opentoppedrangebonus", 0);
            rp.OpenToppedRangeBonusLeptons = (ot > 0) ? (ot << 8) : 0;
            rp.OpenToppedDamageMult = static_cast<float>(cd->GetDouble("opentoppeddamagemultiplier", 1.0));
            if (const std::string* oc = cd->Get("overloadcount")) {
                const int firstSafe = ParseIntVal(*oc, 3);
                if (firstSafe > 0) rp.OverloadSafeCount = firstSafe;
            }
            const double bs = cd->GetDouble("ballisticscatter", 1.0);
            rp.BallisticScatterLeptons = (bs > 0.1) ? static_cast<int32_t>(std::lround(bs * 256.0)) : 256;
        }
        if (const IniSection* rad = FindSection("Radiation")) {
            const std::string radWh = rad->GetStr("radsitewarhead", "RadSite");
            const uint32_t radWhId = GetOrParseWarhead(radWh);
            rp.RadSiteWarhead = MakeWarheadHandle(radWhId);
            rp.RadLevelFactor = rad->GetDouble("radlevelfactor", 0.2);
        }

        // Exact 32-level integer LUT mirroring PopulateRulesRangeParams in battlefield_snapshot.cpp
        for (int lvl = 0; lvl < solver_cfg::kElevLutSize; ++lvl) {
            int64_t rangeBonus = 0;
            if (lvl > 0 && rp.ElevationIncrementBonus > 0.0 && rp.ElevationBonusCap > 0.0) {
                const double rawBonus = static_cast<double>(lvl / rp.ElevationIncrement) * rp.ElevationIncrementBonus;
                const double bonusCells = (rawBonus < rp.ElevationBonusCap) ? rawBonus : rp.ElevationBonusCap;
                rangeBonus = static_cast<int64_t>(static_cast<int32_t>(bonusCells)) << 8;
            }
            rp.ElevBonusArcing[lvl] = static_cast<int32_t>(rangeBonus);
            const int64_t h = static_cast<int64_t>(lvl) * solver_cfg::kLevelLeptonHeight;
            rp.ElevBonusDirect[lvl] = (lvl > 0)
                ? static_cast<int32_t>(std::sqrt(static_cast<double>(rangeBonus * rangeBonus + h * h)))
                : 0;
        }
    }
};

RulesMoDb::~RulesMoDb() noexcept {
    delete m_impl;
    m_impl = nullptr;
}

bool RulesMoDb::LoadFromIni(const char* iniPath) noexcept {
    const auto t0 = std::chrono::steady_clock::now();
    delete m_impl;
    m_impl = nullptr;
    m_stats = RulesLoadStats{};

    if (!iniPath || iniPath[0] == '\0') {
        return false;
    }

    FILE* fp = nullptr;
#ifdef _WIN32
    auto tryOpenWide = [](const char* path, UINT cp) -> FILE* {
        const int wlen = MultiByteToWideChar(cp, (cp == CP_UTF8) ? MB_ERR_INVALID_CHARS : 0, path, -1, nullptr, 0);
        if (wlen <= 0) return nullptr;
        std::wstring wpath(static_cast<size_t>(wlen), L'\0');
        MultiByteToWideChar(cp, 0, path, -1, wpath.data(), wlen);
        return _wfopen(wpath.c_str(), L"rb");
    };
    fp = tryOpenWide(iniPath, CP_UTF8);
    if (!fp) {
        fp = tryOpenWide(iniPath, CP_ACP);
    }
#else
    fp = std::fopen(iniPath, "rb");
#endif
    if (!fp) {
        return false;
    }

    std::fseek(fp, 0, SEEK_END);
    const long fileSize = std::ftell(fp);
    std::fseek(fp, 0, SEEK_SET);
    if (fileSize <= 0) {
        std::fclose(fp);
        return false;
    }

    std::string buf(static_cast<size_t>(fileSize), '\0');
    const size_t nread = std::fread(buf.data(), 1, static_cast<size_t>(fileSize), fp);
    std::fclose(fp);
    buf.resize(nread);

    m_impl = new Impl();
    m_impl->Sections.reserve(4096);

    // Single-pass INI parser
    IniSection* curSec = nullptr;
    const char* p = buf.data();
    const char* end = p + buf.size();
    while (p < end) {
        const char* lineStart = p;
        const char* nl = static_cast<const char*>(std::memchr(p, '\n', static_cast<size_t>(end - p)));
        const char* lineEnd = nl ? nl : end;
        p = nl ? (nl + 1) : end;

        // Strip ';' comment
        const char* semi = static_cast<const char*>(std::memchr(lineStart, ';', static_cast<size_t>(lineEnd - lineStart)));
        if (semi) lineEnd = semi;

        while (lineStart < lineEnd && (*lineStart == ' ' || *lineStart == '\t' || *lineStart == '\r')) ++lineStart;
        while (lineEnd > lineStart && (lineEnd[-1] == ' ' || lineEnd[-1] == '\t' || lineEnd[-1] == '\r')) --lineEnd;
        if (lineStart >= lineEnd) continue;

        if (*lineStart == '[') {
            const char* rb = static_cast<const char*>(std::memchr(lineStart, ']', static_cast<size_t>(lineEnd - lineStart)));
            if (rb && rb > lineStart + 1) {
                const std::string secName = ToLowerStr(TrimStr(lineStart + 1, rb));
                curSec = &m_impl->Sections[secName];
            }
            continue;
        }

        if (curSec) {
            const char* eq = static_cast<const char*>(std::memchr(lineStart, '=', static_cast<size_t>(lineEnd - lineStart)));
            if (eq && eq > lineStart) {
                const std::string key = TrimStr(lineStart, eq);
                const std::string val = TrimStr(eq + 1, lineEnd);
                if (!key.empty()) {
                    curSec->Ordered.emplace_back(key, val);
                    curSec->Map[ToLowerStr(key)] = val;
                }
            }
        }
    }

    // 1. Build 11 vanilla base armors + [ArmorTypes] Ares custom armors (exact 249-slot layout)
    static const char* kBaseArmors[11] = {
        "none", "flak", "plate", "light", "medium", "heavy",
        "wood", "steel", "concrete", "special_1", "special_2"
    };
    for (int i = 0; i < 11; ++i) {
        m_impl->ArmorIndexByLower[kBaseArmors[i]] = i;
        m_impl->Armors.push_back(ArmorDef{ kBaseArmors[i], i });
    }
    if (const IniSection* armSec = m_impl->FindSection("ArmorTypes")) {
        for (const auto& kv : armSec->Ordered) {
            const std::string nameLo = ToLowerStr(kv.first);
            const std::string baseLo = ToLowerStr(kv.second);
            if (m_impl->ArmorIndexByLower.find(nameLo) != m_impl->ArmorIndexByLower.end()) {
                continue;
            }
            int baseIdx = 0;
            auto bit = m_impl->ArmorIndexByLower.find(baseLo);
            if (bit != m_impl->ArmorIndexByLower.end()) {
                baseIdx = bit->second;
            }
            const int newIdx = static_cast<int>(m_impl->Armors.size());
            if (newIdx >= static_cast<int>(kOfflineMaxArmors)) break;
            m_impl->ArmorIndexByLower[nameLo] = newIdx;
            m_impl->Armors.push_back(ArmorDef{ nameLo, baseIdx });
        }
    }

    // 2. Parse all listed [Warheads] so IDs & Verses tables are complete
    if (const IniSection* whList = m_impl->FindSection("Warheads")) {
        for (const auto& kv : whList->Ordered) {
            if (!kv.second.empty()) {
                m_impl->GetOrParseWarhead(kv.second);
            }
        }
    }

    // 3. Build RulesRangeParams (ElevationModel / CombatDamage / Radiation)
    m_impl->BuildRangeParams(m_rangeParams);
    const auto* av = m_impl->FindSection("AudioVisual");
    const auto* cd = m_impl->FindSection("CombatDamage");
    const auto* general = m_impl->FindSection("General");
    m_teamRetaliate = general && general->GetBool("teamretaliate", false);
    m_gravity = av ? std::max(0.1, av->GetDouble("gravity", 6.0)) : 6.0;
    m_minDamage = cd ? std::max(0, cd->GetInt("mindamage", 1)) : 1;
    m_maxDamage = cd ? std::max(1, cd->GetInt("maxdamage", 1000)) : 1000;
    m_minDamage = std::min(m_minDamage, m_maxDamage);
    m_rangeParams.MaxDamage = m_maxDamage;

    // 4. Populate offline Ares stub with full 734 x 249 matrix
    ApplyToOfflineStub();

    // 5. Cross-check against real-game [SELFTEST] samples captured from Ares 3.0 (0x5FC37EF6)
    int passed = 0;
    int total = 0;
    auto checkVerses = [&](const char* wh, int armIdx, double expectV, bool expectPA) {
        ++total;
        const uint32_t id = FindWarheadId(wh);
        if (id == 0u) return;
        const CachedVerses cv = DamageMatrixCache::Query(MakeWarheadHandle(id), static_cast<uint32_t>(armIdx));
        if (cv.Valid && std::fabs(static_cast<double>(cv.Verses) - expectV) < 0.015 && cv.PassiveAcquire == expectPA) {
            ++passed;
        }
    };
    DamageMatrixCache::Reset();
    // Real-game SmartFireControl.log [SELFTEST][SAMPLE] ground truth:
    checkVerses("RiotGunWH", 4,   0.05, false); // medium
    checkVerses("RiotGunWH", 5,   0.05, false); // heavy
    checkVerses("RiotGunWH", 6,   0.05, true);  // wood
    checkVerses("RiotGunWH", 149, 1.50, true);  // riot (inherits flak=150%)
    checkVerses("RiotGunWH", 109, 0.05, false); // f_cryoc
    const int garrA = FindArmorIndex("garrison_a");
    if (garrA >= 0) {
        checkVerses("RiotGunWH", garrA, 0.00, false);
        checkVerses("RiotGrenadeWH", garrA, 0.01, true);
    }

    const auto t1 = std::chrono::steady_clock::now();
    m_stats.Loaded = true;
    m_stats.SourcePath = iniPath;
    m_stats.TotalSections = static_cast<int>(m_impl->Sections.size());
    m_stats.ArmorCount = static_cast<int>(m_impl->Armors.size());
    m_stats.WarheadCount = static_cast<int>(m_impl->Warheads.size());
    m_stats.SelfTestPassed = passed;
    m_stats.SelfTestTotal = total;
    m_stats.LoadTimeMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    return true;
}

void RulesMoDb::ApplyToOfflineStub() const noexcept {
    if (!m_impl) return;
    ResetOfflineVersesTable();
    for (const auto& wp : m_impl->Warheads) {
        for (size_t a = 0; a < wp.VersesVec.size(); ++a) {
            const auto& e = wp.VersesVec[a];
            SetOfflineVerses(wp.Id, static_cast<uint32_t>(a), e.Verses, e.PA, e.FF, e.Ret);
        }
    }
    DamageMatrixCache::Reset();
}

int RulesMoDb::FindArmorIndex(const char* armorName) const noexcept {
    if (!m_impl || !armorName) return -1;
    auto it = m_impl->ArmorIndexByLower.find(ToLowerStr(armorName));
    return (it != m_impl->ArmorIndexByLower.end()) ? it->second : -1;
}

uint32_t RulesMoDb::FindWarheadId(const char* whName) const noexcept {
    if (!m_impl || !whName) return 0u;
    auto it = m_impl->WarheadIdByLower.find(ToLowerStr(whName));
    return (it != m_impl->WarheadIdByLower.end()) ? it->second : 0u;
}

const RealUnitDef* RulesMoDb::ResolveUnit(const char* unitId) noexcept {
    if (!m_impl || !unitId || unitId[0] == '\0') return nullptr;
    const std::string key = ToLowerStr(unitId);
    auto cit = m_impl->UnitCache.find(key);
    if (cit != m_impl->UnitCache.end()) {
        return &cit->second;
    }

    const IniSection* sec = m_impl->FindSection(unitId);
    if (!sec) return nullptr;

    RealUnitDef u{};
    u.Id = unitId;
    u.Name = sec->GetStr("name", unitId);
    u.ArmorName = sec->GetStr("armor", "none");
    const int aIdx = FindArmorIndex(u.ArmorName.c_str());
    u.ArmorIdx = (aIdx >= 0) ? static_cast<uint32_t>(aIdx) : 0u;
    u.MaxHp = std::max(1.0, sec->GetDouble("strength", 100.0));
    u.Cost = sec->GetDouble("cost", 0.0);
    if (u.Cost <= 0.0) {
        u.Cost = sec->GetDouble("soylent", 200.0);
    }
    const double rawSpeed = sec->GetDouble("speed", 0.0);
    // YR ground speed ~= Speed * 3.0 leptons/frame (Speed=5 -> 15 leptons/frame ~= 1.75 cells/sec at 30fps)
    u.SpeedLeptonsPerFrame = (rawSpeed > 0.0) ? (rawSpeed * 3.0) : 0.0;
    u.TurnRateROT = sec->GetInt("rot", 8);
    u.HasTurret = sec->GetBool("turret", true);
    u.JumpjetSpeed = sec->GetDouble("jumpjetspeed", rawSpeed);
    u.IsInfantry = ToLowerStr(sec->GetStr("category")) == "soldier";
    u.TypeKey = static_cast<uint32_t>(m_impl->UnitCache.size()) + 1;
    if (sec->GetBool("immune", false)) u.DefenseFlags |= hit::Immune;
    if (sec->GetBool("immunetoradiation", false)) u.DefenseFlags |= hit::Radiation;
    if (sec->GetBool("immunetopoison", false)) u.DefenseFlags |= hit::Poison;
    if (sec->GetBool("immunetopsionicweapons", false)) u.DefenseFlags |= hit::Psychic;
    u.TypeImmune = sec->GetBool("typeimmune", false);
    auto listed = [&](const char* section) {
        const auto* list = m_impl->FindSection(section);
        return list && std::any_of(list->Ordered.begin(), list->Ordered.end(),
            [&](const auto& entry) { return ToLowerStr(entry.second) == key; });
    };
    u.InfantryType = listed("InfantryTypes");
    u.IsAircraft = listed("AircraftTypes");
    const bool building = listed("BuildingTypes");
    if (building && !sec->GetBool("canc4", true)) u.DefenseFlags |= hit::NonC4Building;
    const char* armorKey = u.InfantryType ? "armorinfantrymult" :
        listed("VehicleTypes") ? "armorunitsmult" : listed("AircraftTypes") ? "armoraircraftmult" :
        building ? (ToLowerStr(sec->GetStr("buildcat")) == "combat"
            ? "armordefensesmult" : "armorbuildingsmult") : nullptr;
    if (const auto* countries = m_impl->FindSection("Countries"); countries && armorKey) {
        if (const auto* country = m_impl->FindSection(countries->GetStr("0"))) {
            const double armor = country->GetDouble(armorKey, 1.0);
            if (std::isfinite(armor) && armor > 0) u.WaveArmor = static_cast<float>(armor);
            else u.DefenseFlags |= hit::FallbackArmor;
        }
    }
    u.LeadershipRating = sec->GetInt("leadershiprating", 0);
    u.SightLeptons = std::clamp(sec->GetInt("sight", 0), 0, 512) * 256;
    if (u.IsInfantry) {
        u.HasTurret = true; // Infantry rotate instantaneously in YR
    }
    u.IsTurretlessSlowTurn = (!u.HasTurret && u.TurnRateROT > 0 && u.TurnRateROT <= 4);
    u.IsBuilding = (sec->Get("adjacent") != nullptr) || (rawSpeed <= 0.0 && sec->Get("power") != nullptr);
    u.IsInAir = sec->GetBool("jumpjet", false) || sec->GetBool("balloonhover", false) ||
                (ToLowerStr(sec->GetStr("category")) == "airpower");
    u.DamageKind = building ? hit::Category::Building :
        u.InfantryType ? hit::Category::Infantry :
        u.IsAircraft || sec->GetBool("consideredaircraft", false) ? hit::Category::Aircraft :
        sec->GetBool("organic", false) ? hit::Category::Infantry : hit::Category::Vehicle;
    if (u.IsInAir) {
        const auto* defaults = m_impl->FindSection(u.IsAircraft ? "General" : "JumpjetControls");
        const int altitude = defaults ? defaults->GetInt(u.IsAircraft ? "flightlevel" : "height", hit::UnknownHeight) : hit::UnknownHeight;
        u.AirHeight = sec->GetInt(u.IsAircraft ? "flightlevel" : "jumpjetheight", altitude);
    }
    u.IsMindControllable = !sec->GetBool("immunetopsionics", false) && !u.IsBuilding;
    u.IsWarpable = sec->GetBool("warpable", true);
    u.DamageSelf = sec->GetBool("damageself", false);
    u.IsGattling = sec->GetBool("isgattling", false);
    u.MaxAmmo = sec->GetInt("ammo", -1);
    u.ReloadAmount = std::clamp(sec->GetInt("reloadamount", 1), 1, std::max(1, u.MaxAmmo));
    u.ReloadFrames = std::max(sec->GetInt("emptyreload", 0), sec->GetInt("reload", 0));
    u.NoAmmoWeapon = static_cast<int8_t>(sec->GetInt("noammoweapon", -1));
    u.NoAmmoAmount = sec->GetInt("noammoamount", 0);

    // LandTargeting / NavalTargeting
    const int landTgt = sec->GetInt("landtargeting", 0);
    const bool isLandNotOk = (landTgt == 1);
    u.NavalTargeting = static_cast<uint8_t>(std::clamp(sec->GetInt("navaltargeting", 0), 0, 7));

    // Resolve Primary / Secondary or Gattling Stage-1 combat weapons (mirrors live UnitProfileCache + Stage1 combat)
    std::string priName;
    std::string secName;
    if (u.IsGattling) {
        const int rateDown = sec->GetInt("ratedown", 1);
        const std::string w1 = sec->GetStr("weapon1");
        const std::string w2 = sec->GetStr("weapon2");
        if (rateDown >= 100 && sec->GetInt("weaponcount", 2) >= 6) {
            // Progressive charge beam (e.g. CRYO Cryobeam1..6): use mid-stage Weapon5 (Cryobeam3) with realistic charge cadence
            priName = sec->GetStr("weapon5", w1.c_str());
        } else {
            // Standard Gattling tank (PANTHER Stage1=210f JagdPanther, MAMM Stage1=200f 120mmx + ApocMissile AA)
            priName = !w1.empty() ? w1 : sec->GetStr("primary");
            if (!w2.empty() && ToLowerStr(w2) != ToLowerStr(priName)) {
                RealWeaponDef tmp2{};
                if (m_impl->ParseWeapon(w2, sec, isLandNotOk, tmp2) && tmp2.CanAA) {
                    secName = w2;
                }
            }
        }
    } else {
        priName = sec->GetStr("primary");
        secName = sec->GetStr("secondary");
    }

    const bool waterOnly = IsNavalOnly(isLandNotOk, sec->GetBool("naval", false),
        sec->GetBool("underwater", false), static_cast<NavalTargetingType>(u.NavalTargeting));
    auto tryAddWeapon = [&](const std::string& wn) {
        if (u.WeaponCount >= 2u || wn.empty()) return;
        RealWeaponDef rw{};
        if (m_impl->ParseWeapon(wn, sec, isLandNotOk, rw)) {
            if (waterOnly) {
                const auto* weapon = m_impl->FindSection(wn);
                if (!weapon || weapon->GetBool("areafire", false)) return;
                rw.WaterOnly = !rw.CanAA;
                const auto* wh = m_impl->FindSection(rw.WarheadName);
                if (wh && wh->GetBool("psychedelic", false)) {
                    rw.ControlMask = ControlBits::Chaos;
                    rw.IsControlOnly = true;
                }
            }
            // Continuous 1-2f tick control beams (CRYO/COON) use a realistic 20-35f pulse interval in discrete tick sim
            if (rw.IsControlOnly && rw.ROF <= 5 && !rw.IsMindControl && !rw.IsTemporal) {
                rw.ROF = 24;
                rw.EffROF = 24.0;
            }
            u.Weapons[u.WeaponCount++] = rw;
        }
    };
    tryAddWeapon(priName);
    if (!waterOnly && !secName.empty() && ToLowerStr(secName) != ToLowerStr(priName)) {
        tryAddWeapon(secName);
    }

    // Only cyclic ground slots. Retain the solver's fixed profile and AA slot.
    const int stages = sec->GetInt("weaponstages", 0);
    if (u.IsGattling && sec->GetBool("gattling.cycle", false) && stages >= 2 && stages <= 16) {
        u.RateUp = std::max(1, sec->GetInt("rateup", 1));
        u.RateDown = std::max(0, sec->GetInt("ratedown", 1));
        int previous = 0;
        for (int i = 1; i <= stages; ++i) {
            GroundWeaponStage stage;
            stage.End = sec->GetInt(("stage" + std::to_string(i)).c_str(), 0);
            const auto name = sec->GetStr(("weapon" + std::to_string(2 * i - 1)).c_str());
            if (stage.End <= previous || !m_impl->ParseWeapon(name, sec, isLandNotOk, stage.Weapon) ||
                !stage.Weapon.CanAG) {
                u.GroundCycle.clear();
                break;
            }
            previous = stage.End;
            u.GroundCycle.push_back(std::move(stage));
        }
    }

    // Channel routing & threat DPS estimation (mirrors UnitProfileCache::GetOrBuild)
    u.Channel = ChannelBits::Direct;
    double maxDps = 0.0;
    for (uint8_t wi = 0; wi < u.WeaponCount; ++wi) {
        const auto& w = u.Weapons[wi];
        if (w.IsSuicide) u.IsSuicide = true;
        if ((w.ControlMask & ControlBits::Emp) != 0u) u.HasEmpEffect = true;
        if (w.IsMindControl) {
            u.SlotChannel[wi] = ChannelBits::MindControl;
            u.Channel = ChannelBits::MindControl;
            u.MaxControlNodes = static_cast<int16_t>(std::max(1, sec->GetInt("damage", 1)));
            // Mastermind has Damage=3 / MultipleMindControlTank -> InfiniteMindControl=yes
            const IniSection* wSec = m_impl->FindSection(w.Id);
            if (wSec && wSec->GetInt("damage", 1) > 1) {
                u.MaxControlNodes = static_cast<int16_t>(wSec->GetInt("damage", 3));
                u.InfiniteMindControl = true;
            } else {
                u.MaxControlNodes = 1;
                u.InfiniteMindControl = false;
            }
        } else if (w.IsTemporal) {
            u.SlotChannel[wi] = ChannelBits::Temporal;
            if (u.Channel == ChannelBits::Direct) {
                u.Channel = ChannelBits::Temporal;
            }
        } else if (w.IsControlOnly) {
            u.SlotChannel[wi] = ChannelBits::Control;
        } else if (w.VolleyDamage > 0.0 && !IsDummyWarheadName(w.WarheadName)) {
            u.SlotChannel[wi] = ChannelBits::Direct;
        }
        double dps = (w.VolleyDamage * 30.0) / w.EffROF;
        if (w.SplashRadiusLeptons >= solver_cfg::kThreatAoeRadiusLeptons) dps *= 1.35;
        if (w.RadLevel > 0) dps += static_cast<double>(w.RadLevel) * 0.25;
        if (dps > maxDps) maxDps = dps;
    }

    // Dedicated control units (CRYO, COYO, COON, SUPR): 0-dmg or low-dmg <= 15 with strong debuff
    if (u.Channel == ChannelBits::Direct && u.WeaponCount > 0u) {
        bool anyControl = false;
        double peakDirect = 0.0;
        for (uint8_t wi = 0; wi < u.WeaponCount; ++wi) {
            if (u.Weapons[wi].ControlMask != ControlBits::None) anyControl = true;
            if (!IsDummyWarheadName(u.Weapons[wi].WarheadName)) {
                peakDirect = std::max(peakDirect, u.Weapons[wi].VolleyDamage);
            }
        }
        if (anyControl && (peakDirect <= kDedicatedControlMaxDmg || (waterOnly && u.Weapons[0].IsControlOnly))) {
            u.Channel = ChannelBits::Control;
        }
    }

    // Special threat floor for controllers / suicide / temporal
    if (u.IsSuicide) {
        maxDps = std::max(maxDps, 200.0);
    } else if (u.Channel == ChannelBits::MindControl) {
        maxDps = std::max(maxDps, u.InfiniteMindControl ? 110.0 : 85.0);
    } else if (u.Channel == ChannelBits::Temporal) {
        maxDps = std::max(maxDps, 75.0);
    } else if (u.Channel == ChannelBits::Control) {
        maxDps = std::max(maxDps, 45.0);
    }
    u.StaticThreatDps = maxDps;

    // For Mastermind, rulesmo [MIND] uses InfiniteMindControl=yes (or Damage=3 on weapon)
    if (sec->GetBool("infinitemindcontrol", false)) {
        u.InfiniteMindControl = true;
    }

    auto inserted = m_impl->UnitCache.emplace(key, std::move(u));
    return &inserted.first->second;
}

void RulesMoDb::DumpUnitSummary(const char* unitId) noexcept {
    const RealUnitDef* u = ResolveUnit(unitId);
    if (!u) {
        std::printf("  [UNIT] '%s' NOT FOUND in rulesmo.ini\n", unitId);
        return;
    }
    const char* chName = "Direct";
    if (u->Channel == ChannelBits::Control)     chName = "Control";
    if (u->Channel == ChannelBits::MindControl) chName = "MindControl";
    if (u->Channel == ChannelBits::Temporal)    chName = "Temporal";
    std::printf("  [UNIT] %-8s (%s) | HP=%.0f Cost=$%.0f Arm=%s(%u) Spd=%.1f Ch=%s Air=%d Suicide=%d\n",
                u->Id.c_str(), u->Name.c_str(), u->MaxHp, u->Cost,
                u->ArmorName.c_str(), u->ArmorIdx, u->SpeedLeptonsPerFrame,
                chName, u->IsInAir ? 1 : 0, u->IsSuicide ? 1 : 0);
    for (uint8_t wi = 0; wi < u->WeaponCount; ++wi) {
        const auto& w = u->Weapons[wi];
        std::printf("         W[%u]=%s WH=%s(%u) Dmg=%.0fx%d EffROF=%.0f Rng=%.1f..%.1f Spr=%.2f Rad=%d Ctrl=0x%02X AG=%d AA=%d Obs=%d\n",
                    wi, w.Id.c_str(), w.WarheadName.c_str(), w.WarheadId,
                    w.Damage, w.Burst, w.EffROF,
                    w.MinRangeLeptons / 256.0, w.RangeLeptons / 256.0,
                    w.SplashRadiusLeptons / 256.0, w.RadLevel, w.ControlMask,
                    w.CanAG ? 1 : 0, w.CanAA ? 1 : 0, w.SubjectToObstacles ? 1 : 0);
    }
}

void RulesMoDb::PrintLoadSummary() const noexcept {
    std::printf("====================================================================\n");
    std::printf(" [MO 3.3.6 REAL RULES] Loaded %s\n", m_stats.SourcePath.c_str());
    std::printf("   Sections=%d | Armors=%d | Warheads=%d | Load=%.1f ms\n",
                m_stats.TotalSections, m_stats.ArmorCount, m_stats.WarheadCount, m_stats.LoadTimeMs);
    std::printf("   Ares 3.0 Verses Cross-Check: %d/%d matched real-game [SELFTEST]\n",
                m_stats.SelfTestPassed, m_stats.SelfTestTotal);
    std::printf("   ElevationModel: Inc=%d Bonus=%.0f Cap=%.0f | OverloadSafe=%d | RadFactor=%.2f\n",
                m_rangeParams.ElevationIncrement, m_rangeParams.ElevationIncrementBonus,
                m_rangeParams.ElevationBonusCap, m_rangeParams.OverloadSafeCount,
                m_rangeParams.RadLevelFactor);
    std::printf("====================================================================\n\n");
}

ResolvedWeapon BuildResolvedWeaponFromReal(const RealWeaponDef& w, int8_t slotIdx) noexcept {
    ResolvedWeapon rw{};
    rw.Warhead = MakeWarheadHandle(w.WarheadId);
    rw.MinRange = w.MinRangeLeptons;
    const int margin = (w.RangeLeptons <= 384) ? (w.RangeLeptons / 4) : solver_cfg::kDefaultRangeMarginLeptons;
    rw.EffMaxRange = (w.RangeLeptons > margin) ? (w.RangeLeptons - margin) : w.RangeLeptons;
    rw.MinRangeSq = static_cast<int64_t>(rw.MinRange) * static_cast<int64_t>(rw.MinRange);
    rw.EffMaxRangeSq = static_cast<int64_t>(rw.EffMaxRange) * static_cast<int64_t>(rw.EffMaxRange);
    rw.SplashRadiusLeptons = w.SplashRadiusLeptons;
    rw.SplashRadiusSq = static_cast<int64_t>(w.SplashRadiusLeptons) * static_cast<int64_t>(w.SplashRadiusLeptons);
    rw.RadLevel = w.RadLevel;
    rw.PercentAtMax = w.PercentAtMax;
    rw.Impact = w.Impact;
    rw.BaseVolleyDmg = w.VolleyDamage;
    if (w.Damage > 0 && !w.IsTemporal && !w.IsMindControl && !w.IsControlOnly)
    {
        rw.Split = w.Split;
        rw.Rounds = RemainingShots(w.Burst, 0, w.SpacedBurst);
        rw.BaseVolleyDmg = rw.Rounds * (w.Damage / w.SubRounds);
    }
    rw.EffROF = (w.EffROF >= 1.0) ? w.EffROF : 15.0;
    if (w.SpacedBurst && w.Burst > 1) rw.EffROF /= w.Burst;
    rw.SlotIdx = slotIdx;
    rw.ControlMask = w.ControlMask;
    rw.CanAG = w.CanAG;
    rw.WaterOnly = w.WaterOnly;
    rw.CanAA = w.CanAA;
    rw.OmniFire = w.OmniFire;
    rw.AffectsAllies = w.AffectsAllies;
    rw.HasRadiation = (w.RadLevel > 0);
    rw.IsAoe = w.SplashRadiusLeptons > 0 || w.RadLevel > 0 || rw.Split.Count > 0;
    rw.IsLocomotor = false;
    rw.IsArcing = w.IsArcing;
    rw.IsInaccurate = w.IsInaccurate;
    rw.FlakScatter = w.FlakScatter;
    rw.SubjectToElevation = w.SubjectToElevation;
    rw.SubjectToObstacles = w.SubjectToObstacles;
    rw.IsMindControl = w.IsMindControl;
    rw.IsTemporal = w.IsTemporal;
    rw.TemporalHealthFactor = w.TemporalHealthFactor;
    if (rw.IsTemporal) rw.BaseVolleyDmg = w.Damage;
    rw.IsControlOnly = w.IsControlOnly;
    return rw;
}

} // namespace sfc::sim
