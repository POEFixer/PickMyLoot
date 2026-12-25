// PickMyLoot.cpp - lifecycle and the per-frame pickup tick.
//
// Pick My Loot, originally created by Omer Faruk ARPA
// (https://github.com/omrfarukarpa/poefixer-pickmyloot), maintained by POEFixer.
// Licensed under the GNU General Public License v3.0 (see LICENSE).
//
// Texts follow the program language (PluginI18n.h): lang/<code>.json next to the DLL, English
// compiled in; after editing lang/en.json run python tools/plugin_i18n/gen.py Plugins/PickMyLoot.
// The game's item names stay as the game writes them.
#include "../../../POEFixer/plugin_sdk/PluginSDK.h"
#include "lang_en.generated.h"   // once per DLL, after PluginSDK.h

#include "PickMyLootPlugin.h"

#include "common/GameGates.h"
#include "input/Win32Input.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <string>

namespace I18n = PluginSDK::I18n;

namespace {
unsigned long long NowMs() { return ::GetTickCount64(); }
}  // namespace

const char* PickMyLootPlugin::GetName() const { return PluginSDK_GetInfo()->name; }

bool PickMyLootPlugin::WantsOverlay() const {
    return m_settings.showOverlay || m_settings.showRangeCircle || m_settings.showEnemyCircle;
}

const char* PickMyLootPlugin::StateText(State s) {
    switch (s) {
        case State::Off:          return I18n::Tr("state_off");
        case State::Binding:      return I18n::Tr("state_binding");
        case State::NotInGame:    return I18n::Tr("state_waiting_game");
        case State::MenuOpen:     return I18n::Tr("state_paused_menu");
        case State::HostBusy:     return I18n::Tr("state_paused_host");
        case State::PanelOpen:    return I18n::Tr("state_paused_panel");
        case State::GamePaused:   return I18n::Tr("state_paused_game");
        case State::TreeOpen:     return I18n::Tr("state_paused_tree");
        case State::Dead:         return I18n::Tr("state_paused_dead");
        case State::TownHideout:  return I18n::Tr("state_paused_town");
        case State::EnemyNear:    return I18n::Tr("state_paused_enemy");
        case State::UserClicking: return I18n::Tr("state_paused_clicking");
        case State::NoTarget:     return I18n::Tr("state_nothing");
        case State::Cooldown:     return I18n::Tr("state_picking");
        case State::Aiming:       return I18n::Tr("state_picking");
        case State::Clicked:      return I18n::Tr("state_picking");
    }
    return "";
}

void PickMyLootPlugin::EnsureLoaded() {
    if (m_loaded) return;
    const std::filesystem::path dir = DirectoryPath();
    if (dir.empty()) return;
    const PfIo::LoadStatus st = m_settings.Load(dir);
    m_saveGuard.OnLoad(st, NowMs());
    if (st == PfIo::LoadStatus::Corrupt)
        ctx()->Log.Warn("Pick My Loot: config/settings.json is not valid JSON - kept as settings.json.corrupt; "
                        "running on defaults, nothing is saved until a setting is changed");
    else if (st == PfIo::LoadStatus::Unreadable)
        ctx()->Log.Warn("Pick My Loot: config/settings.json exists but could not be read - running on defaults "
                        "without overwriting it; it is read again every second");
    m_catalog.Load(dir);
    m_loaded = true;
}

void PickMyLootPlugin::MarkDirty() {
    m_save.OnChange(NowMs());
    m_saveGuard.OnUserChange();
    PushSettings();
}

void PickMyLootPlugin::PushSettings() {
    m_worker.SetSettings(std::make_shared<const PickMyLootConfig::Settings>(m_settings));
}

void PickMyLootPlugin::OnKeyBound(int vk) {
    m_waitReleaseVk = vk;
    MarkDirty();
}

void PickMyLootPlugin::OnEnable(bool) {
    if (!HostCompatible()) {
        ctx()->Log.Error("Pick My Loot: this POEFixer version is not compatible with the plugin - disabled");
        return;
    }
    if (ctx()->ImGuiContext) ImGui::SetCurrentContext(static_cast<ImGuiContext*>(ctx()->ImGuiContext));
    EnsureLoaded();
    m_active = false;
    m_togglePrev = true;  // a key still held at enable time must not start picking
    m_state = State::Off;
    m_areaCounter = ctx()->Game.GetAreaChangeCounter();
    ResetSession();
    m_frame.reset();
    m_learnedSeq = 0;
    m_prices.Clear();
    PushSettings();
    m_worker.Start();

    auto& events = const_cast<PluginSDK::EventsService&>(ctx()->Events);
    if (!m_frameTok.Valid()) m_frameTok = events.OnFrame([this] {
        try {
            FrameTick();
        } catch (...) {
            m_active = false;
            StopPicking(State::Off, NowMs());
        }
    });
    m_enabled = true;
    ctx()->Log.Info("Pick My Loot enabled");
}

void PickMyLootPlugin::OnDisable() {
    auto& events = const_cast<PluginSDK::EventsService&>(ctx()->Events);
    if (m_frameTok.Valid()) events.Unsubscribe(m_frameTok);
    m_frameTok = {};
    m_worker.Stop();  // joined: no host call from the worker after this
    m_active = false;
    // Disabling from the POEFixer menu: put the cursor back only if the game or
    // POEFixer is in front, and release the aim plugin at once.
    if (m_haveSaved && !ctx()->Game.IsHostAutomationActive() &&
        PfInput::FrontWindow(ctx()->Game.GetGameWindow()) != PfInput::Front::Other)
        PfInput::MoveCursorDesktop(m_saved);
    ForgetCursor();
    m_pickBusy.MarkIdle();
    m_busyMarked = false;
    m_phase = Phase::Idle;
    m_state = State::Off;
    m_enabled = false;
    m_frame.reset();
    m_prices.Clear();
    SaveSettings();
    ctx()->Log.Info("Pick My Loot disabled");
}

void PickMyLootPlugin::SaveSettings() {
    if (!m_loaded) return;
    const std::filesystem::path dir = DirectoryPath();
    const PfIo::SaveReport report =
        PfIo::SaveSettingsFile(m_settings, dir, PickMyLootConfig::Settings::SettingsPath(dir), m_saveGuard, m_save, NowMs());
    if (report.adopted) {
        PushSettings();
        ctx()->Log.Info("Pick My Loot: config/settings.json could be read now - its settings are in use");
    }
    if (report.corrupt)
        ctx()->Log.Warn("Pick My Loot: config/settings.json is not valid JSON - kept as settings.json.corrupt");
    if (report.movedAside)
        ctx()->Log.Warn("Pick My Loot: config/settings.json still cannot be read - kept as settings.json.unreadable, the "
                        "settings changed meanwhile are saved in a new file");
    if (report.writeFailed)
        ctx()->Log.Warn(("Pick My Loot: config/settings.json could not be written (Windows error " +
                         std::to_string(report.error) + ") - the settings stay in use, the file is tried again").c_str());
    if (m_catalog.Dirty()) m_catalog.Save(dir);
}

void PickMyLootPlugin::ForgetCursor() {
    m_haveSaved = false;
    m_restorePending = false;
}

void PickMyLootPlugin::ResetSession() {
    m_phase = Phase::Idle;
    m_targetId = 0;
    m_lastAction = 0;
    m_lastClick = 0;
    m_planner.Reset();
    m_wantedVisible = 0;
}

void PickMyLootPlugin::StopPicking(State s, unsigned long long now) {
    m_state = s;
    m_phase = Phase::Idle;
    m_targetId = 0;
    if (m_busyMarked) {
        m_pickBusy.MarkIdle();
        m_busyMarked = false;
    }
    if (!m_haveSaved) return;
    // Give the game time to take the last click at the item before the cursor
    // goes back; the next tick finishes the restore.
    if (m_lastClick != 0 && now - m_lastClick < kRestoreDelayMs) {
        m_restorePending = true;
        return;
    }
    if (m_mayRestore) PfInput::MoveCursorDesktop(m_saved);
    ForgetCursor();
}

void PickMyLootPlugin::LearnFromFrame(const PickMyLoot::LootFrame& frame, unsigned long long now) {
    if (frame.seq == m_learnedSeq) return;
    m_learnedSeq = frame.seq;
    // A base the catalog does not list (a new league item) joins the category the
    // price service files it under, by its English identity name.
    for (const auto& g : frame.items) {
        if (g.englishName.empty()) continue;
        m_seenNames.Note(g.englishName, g.baseName);
        if (g.priceCategory == PickMyLoot::Category::Count || m_catalog.Knows(g.englishName)) continue;
        m_catalog.Learn(g.englishName, g.priceCategory);
    }
    if (m_catalog.Dirty() && now - m_catalogSavedAt > 30000) {
        m_catalogSavedAt = now;
        m_catalog.Save(DirectoryPath());
    }
}

// Render thread, every frame. The expensive game reads (inventory listing, entity
// snapshots, names, prices) happen on the worker (game/LootWorker.h); this only reads
// keys and cheap host scalars, picks the target from the latest worker frame and
// sends the cursor move and the click.
void PickMyLootPlugin::FrameTick() {
    if (!HostCompatible()) return;
    const unsigned long long now = NowMs();
    if (m_saveGuard.RetryDue(now)) SaveSettings();
    if (m_waitReleaseVk != 0 && !PfInput::IsKeyDown(m_waitReleaseVk)) m_waitReleaseVk = 0;
    const bool keyJustBound = m_waitReleaseVk != 0;

    const HWND wnd = ctx()->Game.GetGameWindow();
    const PfInput::Front front = PfInput::FrontWindow(wnd);
    PfGates::TickFacts facts;
    facts.gameFront = front == PfInput::Front::Game;
    facts.programFront = front == PfInput::Front::Program;
    facts.hostFront = facts.programFront && ctx()->Game.IsForeground();
    facts.inGame = ctx()->Game.IsInGame();
    facts.menuOpen = ctx()->Game.IsMenuVisible();
    facts.hostBusy = ctx()->Game.IsHostAutomationActive();
    const PfGates::TickStop stop = PfGates::DecideTick(facts);
    m_mayRestore = front != PfInput::Front::Other && !facts.hostBusy;

    if (m_restorePending && m_phase == Phase::Idle && now - m_lastClick >= kRestoreDelayMs) {
        if (m_mayRestore) PfInput::MoveCursorDesktop(m_saved);
        ForgetCursor();
    }

    // On the press itself, never for a just-bound key that is still held, nor while
    // the POEFixer menu or another window has the keyboard.
    const bool toggleDown = PfInput::IsKeyDown(m_settings.toggleKey);
    if (toggleDown && !m_togglePrev && facts.Playing() && !facts.menuOpen && !keyJustBound) {
        m_active = !m_active;
        m_planner.Reset();
        if (!m_active) StopPicking(State::Off, now);
    }
    m_togglePrev = toggleDown;

    m_worker.Heartbeat(m_active && !keyJustBound && stop == PfGates::TickStop::None);

    if (keyJustBound) { StopPicking(State::Binding, now); return; }
    if (!m_active) { StopPicking(State::Off, now); return; }
    switch (stop) {
        case PfGates::TickStop::NotInGame:
            // Another window or a loading screen: the saved place means nothing there.
            ForgetCursor();
            StopPicking(State::NotInGame, now);
            return;
        case PfGates::TickStop::MenuOpen: StopPicking(State::MenuOpen, now); return;
        case PfGates::TickStop::HostBusy: StopPicking(State::HostBusy, now); return;
        case PfGates::TickStop::None:     break;
    }

    const unsigned long long interval = static_cast<unsigned long long>(m_settings.actionIntervalMs);
    if (now - m_lastAction < interval) return;
    m_lastAction = now;

    if (m_lastClick != 0 && now - m_lastClick < static_cast<unsigned long long>(m_settings.pauseBetweenClicksMs)) {
        m_state = State::Cooldown;
        return;
    }
    // Fail safe: an unread or stale listing counts as open (common/PanelGate.h).
    if (m_settings.gatePanelOpen && m_worker.PanelOpen(now)) { StopPicking(State::PanelOpen, now); return; }

    const std::shared_ptr<const PickMyLoot::LootFrame> frame = m_worker.Latest();
    const unsigned long long maxAge = std::max(kFrameMaxAgeMs, interval * 3);
    if (!frame || PfGates::AgeMs(frame->timeMs, now) > maxAge) {
        // No fresh scan yet (picking just started or the worker is behind).
        StopPicking(State::NoTarget, now);
        return;
    }
    m_frame = frame;
    if (!frame->inGame) { StopPicking(State::NotInGame, now); return; }

    if (frame->areaCounter != m_areaCounter) {
        m_areaCounter = frame->areaCounter;
        ForgetCursor();
        StopPicking(State::NoTarget, now);
        ResetSession();
    }
    // A frame from the area the player just left: wait for the next pass.
    if (ctx()->Game.GetAreaChangeCounter() != frame->areaCounter) { StopPicking(State::NoTarget, now); return; }
    if (frame->paused) { StopPicking(State::GamePaused, now); return; }
    if (frame->treeOpen) { StopPicking(State::TreeOpen, now); return; }
    if (frame->dead) { StopPicking(State::Dead, now); return; }
    if (m_settings.gateTownHideout && frame->townOrHideout) { StopPicking(State::TownHideout, now); return; }
    if (m_settings.gateEnemyNear && frame->enemyNear) { StopPicking(State::EnemyNear, now); return; }
    // Our own click is a left-button press too: ignore the button right after it.
    if (m_settings.pauseWhileUserClicks && PfInput::IsKeyDown(VK_LBUTTON) &&
        (m_lastClick == 0 || now - m_lastClick > 150)) {
        StopPicking(State::UserClicking, now);
        return;
    }
    if (!frame->itemsScanned) { StopPicking(State::NoTarget, now); return; }

    const PluginSDK::ScreenSize disp = ctx()->Game.GetScreenSize();
    if (disp.Width < 16.f || disp.Height < 16.f) { StopPicking(State::NotInGame, now); return; }

    LearnFromFrame(*frame, now);

    // The worker's on-screen answer is as old as its snapshot and the camera follows
    // the player, so the label is projected again now (cheap: no entity read).
    const PickMyLoot::PickPlanner::Choice choice = m_planner.Choose(
        frame->items, frame->timeMs, now, [&](const PickMyLoot::GroundItem& g, float& x, float& y) {
            return ctx()->Render.WorldToScreen(g.worldX, g.worldY, g.worldZ, x, y) && x >= 0.f && y >= 0.f &&
                   x < disp.Width && y < disp.Height;
        });
    m_wantedVisible = choice.wantedVisible;
    const PickMyLoot::GroundItem* const target = choice.item;
    // On the way to the clicked item the cursor goes back, as between two piles.
    if (!target) { StopPicking(choice.walking ? State::Cooldown : State::NoTarget, now); return; }

    const int clickX = static_cast<int>(std::lround(choice.screenX));
    const int clickY = std::max(0, static_cast<int>(std::lround(choice.screenY)) - m_settings.labelClickOffsetY);

    if (m_phase == Phase::Idle || target->id != m_targetId) {
        m_restorePending = false;
        if (m_settings.restoreCursor && !m_haveSaved) m_haveSaved = PfInput::GetCursorDesktop(m_saved);
        PfInput::MoveCursorClient(wnd, clickX, clickY);
        m_pickBusy.MarkBusy(m_settings.BusyAfterMoveMs());
        m_busyMarked = true;
        m_targetId = target->id;
        m_armTime = now;
        m_phase = Phase::Armed;
        m_state = State::Aiming;
        if (m_settings.hoverSettleMs > 0) return;
    }

    if (now - m_armTime >= static_cast<unsigned long long>(m_settings.hoverSettleMs)) {
        PfInput::LeftClickClient(wnd, clickX, clickY);
        m_pickBusy.MarkBusy(m_settings.BusyAfterClickMs());
        m_busyMarked = true;
        m_lastClick = now;
        m_planner.OnClicked(choice, now);
        m_phase = Phase::Idle;
        m_targetId = 0;
        m_state = State::Clicked;
    }
}

extern "C" PLUGIN_API PluginSDK::Plugin* CreatePlugin() { return new PickMyLootPlugin(); }
extern "C" PLUGIN_API void DestroyPlugin(PluginSDK::Plugin* p) { delete p; }

// Plugin info: the host checks it before CreatePlugin; the publish tool reads it.
POEFIXER_PLUGIN_INFO(
    "PickMyLoot",
    "Pick My Loot",
    "1.2.9",
    "Omer Faruk ARPA, POEFixer",
    "Picks up the ground items you tick, or anything above a price you set, nearest first, using POEFixer prices; pauses on panels, enemies, town or menu.")
