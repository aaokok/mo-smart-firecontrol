#include "bridge/mp_b3_transport.h"

#include "bridge/mp_b3_codec.h"
#include "control/fire_control_state.h"

#include <Drawing.h>
#include <EventClass.h>
#include <SessionClass.h>
#include <Surface.h>

#include <cstdio>

namespace sfc {
namespace {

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

} // namespace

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
    const auto& admission = GetAdmission();
    const auto& stats = GetStats();
    const bool isReplay = IsReplayPlayback();
    const bool isObs = isReplay || IsLocalSpectatorOrDefeated();
    RectangleStruct rect = pSurface->GetRect();
    Point2D pos1{ 14, 34 };
    Point2D pos2{ 14, 52 };

    if (!admission.Ready()) {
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
            stats.RxRetarget, stats.RxCease, stats.RxStaleDrop);
        pSurface->DrawText(line1, &rect, &pos1, colObs, 0, TextPrintType::UseGradPal | TextPrintType::Background);

        if (!compact) {
            wchar_t statusBuf[224]{};
            int pos = std::swprintf(statusBuf, 224, L"选手状态:");
            bool anyKnown = false;
            for (int i = 0; i < b3::kMaxTrackedHouses && pos < 190; ++i) {
                if (admission.Modes[i].Known) {
                    anyKnown = true;
                    pos += std::swprintf(statusBuf + pos, 224 - pos, L" P%d[%ls]",
                        i, ShortModeName(admission.Modes[i].Mode));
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
        stats.TxRetarget, stats.TxCease, stats.TxDedupSkip, stats.TxBudgetSkip,
        stats.RxRetarget, stats.RxCease, stats.RxStaleDrop,
        EventClass::OutList.Count);

    pSurface->DrawText(line1, &rect, &pos1, colLine1, 0, TextPrintType::UseGradPal | TextPrintType::Background);
    pSurface->DrawText(line2, &rect, &pos2, colLine2, 0, TextPrintType::UseGradPal | TextPrintType::Background);
}

} // namespace sfc
