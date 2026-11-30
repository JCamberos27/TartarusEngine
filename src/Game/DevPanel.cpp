#include "DevPanel.h"

#include "AI/NpcDirector.h"
#include "Combat/PlayerVitals.h"
#include "GameShell.h"
#include "TimeService.h"
#include "imgui.h"

namespace {
// The panel's buttons.
int KillAll(World& world, NpcDirector& npcs) { // returns how many were killed
    int killed = 0;
    for (const auto& up : npcs.Npcs()) {
        if (!up || up->Dead) continue;
        npcs.Kill(world, *up, glm::vec3(0.0f, 0.2f, -1.0f), up->Feet + glm::vec3(0.0f, 1.2f, 0.0f), 20.0f);
        ++killed;
    }
    return killed;
}

// A dummy at every spawn that has none; returns how many spawned.
int RespawnSquad(World& world, AssetLibrary& assets, NpcDirector& npcs) {
    const int spawns = (int)npcs.SpawnPoints().size();
    if (spawns <= 0) return 0;
    int made = 0;
    // Every spawn point that has no living dummy of its own gets one.
    for (int i = 0; i < spawns; ++i) {
        bool has = false;
        for (const auto& up : npcs.Npcs()) has = has || (up && !up->Dead && up->SpawnIndex == i);
        if (!has && npcs.Spawn(world, assets, i) >= 0) ++made;
    }
    return made;
}
} // namespace

void DevPanel::Reset(PlayerVitals& vitals) {
    Open = false;
    InfiniteAmmo = false;
    vitals.GodMode = false;
}

void DevPanel::Draw(const Context& c) {
    if (!Open || !c.Vitals) return;
    ImGui::SetNextWindowPos(ImVec2(24.0f, 80.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(320.0f, 0.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowBgAlpha(0.92f);
    if (!ImGui::Begin("Dev", &Open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::End();
        return;
    }
    ImGui::SeparatorText("Player");
    ImGui::Checkbox("God mode", &c.Vitals->GodMode);
    ImGui::Checkbox("Infinite ammo", &InfiniteAmmo);
    if (c.Npcs) { // (only while the scene has dummies)
        NpcDirector& d = *c.Npcs;
        ImGui::SeparatorText("Dummies");
        if (ImGui::Button("Kill all") && c.WorldPtr) KillAll(*c.WorldPtr, d);
        ImGui::SameLine();
        if (ImGui::Button("Respawn all") && c.WorldPtr && c.Assets) {
            KillAll(*c.WorldPtr, d);
            RespawnSquad(*c.WorldPtr, *c.Assets, d);
        }
        int alive = 0;
        for (const auto& up : d.Npcs()) {
            if (!up || up->Dead) continue;
            ++alive;
        }
        ImGui::Text("%d alive", alive);
    }
    ImGui::SeparatorText("World");
    float scale = Time::TimeScale();
    if (ImGui::SliderFloat("Time scale", &scale, 0.05f, 2.0f, "%.2f")) Time::SetTimeScale(scale);
    ImGui::SameLine();
    if (ImGui::SmallButton("1x")) { // (Ctrl+F2 steps 1x, 1/2, 1/4, 1/10)
        GameShell::PlaySound(GameShell::Sound::TimeReset, GameShell::LastItemScreenX());
        Time::SetTimeScale(1.0f);
    }
    if (c.BloodLab) ImGui::Checkbox("Blood Lab", c.BloodLab);
    ImGui::End();
}
