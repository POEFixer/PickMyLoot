// Overlay.cpp - Pick My Loot in-game drawing: the status chip and the pickup /
// enemy range rings.
#include "../PickMyLootPlugin.h"

#include "../common/GameGates.h"
#include "../common/OverlayDraw.h"

#include <imgui.h>

#include <algorithm>
#include <string>

namespace I18n = PluginSDK::I18n;

void PickMyLootPlugin::DrawUI() {
    if (!m_enabled || !ctx()->ImGuiContext) return;
    if (!m_settings.showOverlay && !m_settings.showRangeCircle && !m_settings.showEnemyCircle) return;
    ImGui::SetCurrentContext(static_cast<ImGuiContext*>(ctx()->ImGuiContext));
    if (!ctx()->Game.IsInGame() || !ctx()->Game.IsForeground()) return;

    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const float scale = m_settings.overlayScale;

    if (m_settings.showRangeCircle || m_settings.showEnemyCircle) {
        // A cheap player read (no entity enumeration): the ring follows the
        // character every frame, also between two picks and while picking pauses.
        const PluginSDK::Entity p = ctx()->Entities.GetPlayer();
        if (p.IsValid) {
            if (m_settings.showRangeCircle)
                DrawGroundRing(dl, p, static_cast<float>(m_settings.pickupRange), m_settings.rangeCircleColor, scale);
            if (m_settings.showEnemyCircle)
                DrawGroundRing(dl, p, static_cast<float>(m_settings.enemyRange), m_settings.enemyCircleColor, scale);
        }
    }

    if (m_settings.showOverlay) {
        const PluginSDK::ScreenSize disp = ctx()->Game.GetScreenSize();
        ImU32 col = IM_COL32(170, 170, 170, 255);
        const bool picking = m_state == State::Aiming || m_state == State::Clicked || m_state == State::Cooldown;
        if (picking) col = IM_COL32(110, 220, 130, 255);
        else if (m_state == State::NoTarget) col = IM_COL32(120, 170, 240, 255);
        else if (StateIsActive(m_state)) col = IM_COL32(230, 190, 90, 255);
        const std::string state =
            StateIsActive(m_state) && m_wantedVisible > 0
                ? I18n::TrF("overlay_state_left",
                            { { "state", StateText(m_state) }, { "count", std::to_string(m_wantedVisible) } })
                : std::string(StateText(m_state));
        PfOverlay::StatusChip(dl, ImVec2(disp.Width, disp.Height), static_cast<PfOverlay::Anchor>(m_settings.statusAnchor), 0,
                         scale, GetName(), state.c_str(), col, m_settings.overlayOpacity);
    }
}

void PickMyLootPlugin::DrawGroundRing(ImDrawList* dl, const PluginSDK::Entity& player, float gridRadius,
                                      const float color[4], float scale) {
    const auto project = [this](float x, float y, float z, float& sx, float& sy) {
        return ctx()->Render.WorldToScreen(x, y, z, sx, sy);
    };
    PfOverlay::GroundRing(dl, project, player.WorldX, player.WorldY, player.WorldZ, gridRadius * PfGates::kGridToWorld,
                          PfOverlay::ToU32(color), std::max(1.0f, 1.5f * scale));
}
