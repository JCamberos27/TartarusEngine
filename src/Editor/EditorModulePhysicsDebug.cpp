// The editor's Physics Debug window and the in-viewport physics HUD, living inside TartarusEditor.dll
// so their code hot-reloads while the editor stays open with its scene loaded (Phase 7c).
//
// Everything they show or edit is host-owned: EditorModulePhysicsDebugState (EditorModuleAPI.h)
// carries the persisted toggles, the live PhysicsWorld stats and the Scene viewport rect across the
// boundary, so this file never sees PhysicsWorld, EditorSettings or EditorLayer. The module keeps no
// state of its own, so a reload has nothing to carry.
//
// #185 / Phase 6 item 13 - a small physics visual debugger: sim stats, four viewport draw channels,
// a slow-mo slider and a single-substep button. The title matches its Window-menu entry, the Step
// button's tooltip fires even while disabled (that is when it is most useful), the empty state
// offers to enter Play, Slow-mo is session-only so a saved 0x can't freeze physics on a later launch,
// and the HUD anchors to the opposite corner from the Statistics panel's default dock.

#include "EditorModuleAPI.h"
#include "EditorPanels.h"
#include "EditorUIPrimitives.h"

#include <imgui.h>
#include <IconsFontAwesome6.h>

#include <cfloat>
#include <cstdio>

namespace EditorModulePhysicsDebug {

namespace {

void Tip(const EditorModuleHostAPI& host, const char* text) {
    if (host.SetTooltip) host.SetTooltip(text);
}

void DrawWindow(const EditorModuleHostAPI& host, EditorModulePhysicsDebugState& st) {
    if (!st.ShowPanel) return;
    const EditorModulePhysicsDebugState before = st;
    // Wide enough that Slow-mo + 1x + Step never wrap/clip regardless of UI scale (#32).
    ImGui::SetNextWindowSize(ImVec2(360.0f * st.UIScale, 320.0f * st.UIScale), ImGuiCond_FirstUseEver);
    bool open = st.ShowPanel;
    const bool visible = ImGui::Begin(EditorPanels::PhysicsDebug, &open);

    if (visible) {
        if (!st.SimActive) {
            // A real empty state: the whole panel is otherwise inert outside Play, so offer the one
            // action that changes that right here instead of sending the user to the toolbar.
            ImGui::Spacing();
            ImGui::TextDisabled("Physics runs in Play mode.");
            ImGui::Spacing();
            if (EditorUIPrimitives::PrimaryButton(ICON_FA_PLAY "  Enter Play", ImVec2(-FLT_MIN, 0.0f)) && host.RequestPlayStop)
                host.RequestPlayStop();
        } else {
            ImGui::Text("%d bodies  (%d awake)   %d contacts", st.DynamicBodies, st.AwakeBodies, st.ContactsThisFrame);
            ImGui::TextDisabled("substep %.2f ms  x%d   gravity %.0f", st.StepMillis, st.Substeps, st.GravityY);
        }

        ImGui::Spacing();
        EditorUIPrimitives::SectionHeader("Draw channels");
        auto chan = [&](const char* label, unsigned bit, const char* tip) {
            unsigned f = st.DrawFlags;
            if (ImGui::CheckboxFlags(label, &f, bit)) st.DrawFlags = f;
            if (tip && ImGui::IsItemHovered()) Tip(host, tip);
        };
        EditorUIPrimitives::Checkbox("Collider shapes", &st.ShowColliders);
        if (ImGui::IsItemHovered()) Tip(host, "Wireframe of every collider (also on the Gizmos toolbar).");
        chan("Contacts & impacts", kPhysicsDrawContacts,
             "Every touch leaves a fading spark; a firm hit (bounce / drop) flashes brighter,\n"
             "with a normal arrow scaled by the impact impulse.");
        chan("Raycasts", kPhysicsDrawRaycasts,
             "Draws the last ~64 raycasts / sweeps: bright travelled segment, hit burst + hit\n"
             "normal, faint continuation on a miss. Fades over ~half a second.");
        chan("Velocities", kPhysicsDrawVelocity,
             "An arrow from each awake body's center of mass, length and color by speed."); // #19
        chan("Sleeping bodies", kPhysicsDrawSleep, "A dim marker over bodies the solver has put to sleep.");
        chan("Character mover", kPhysicsDrawMovers,
             "The custom character mover's last move (Project Settings > Physics > Custom character mover):\n"
             "walls hit (blue; characters red), slopes (green), the corner slid along (yellow), the floor\n"
             "(green held, orange only the rim on an edge) and each step tried (green climbed, red not, its headroom).");
        EditorUIPrimitives::Checkbox("Log physics events", &st.LogEvents);
        if (ImGui::IsItemHovered())
            Tip(host, "Write trigger enter/exit, firm hits and joint breaks to the Console.\n"
                      "Off by default: busy scenes produce a line per event.");

        ImGui::Spacing();
        EditorUIPrimitives::SectionHeader("Simulation");
        // #39 - SimTimeScale is intentionally never written to editor_prefs.json, so a session left
        // at 0x can't silently freeze physics on every future launch.
        float ts = st.SimTimeScale;
        ImGui::SetNextItemWidth(150.0f * st.UIScale);
        if (ImGui::SliderFloat("Slow-mo", &ts, 0.0f, 2.0f, "%.2fx")) st.SimTimeScale = ts;
        if (ts != 1.0f) {
            ImGui::SameLine();
            ImGui::TextColored(EditorUIPrimitives::WarningColor(), ICON_FA_TRIANGLE_EXCLAMATION);
            if (ImGui::IsItemHovered())
                Tip(host, "Not 1x - the game (physics, Player) runs\n"
                          "faster/slower than real time this session.");
        }
        ImGui::SameLine();
        if (EditorUIPrimitives::SecondaryButton("1x")) st.SimTimeScale = 1.0f;
        // #38 - AllowWhenDisabled: the tooltip explaining WHY Step is greyed out must fire on the
        // disabled button.
        ImGui::BeginDisabled(!st.InPlay);
        if (EditorUIPrimitives::SecondaryButton("Step", ImVec2(-FLT_MIN, 0.0f)) && host.PhysicsStepOneSubstep)
            host.PhysicsStepOneSubstep();
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            // #184 - the substep is Project Settings' Fixed Timestep, not always 1/60 s.
            char tip[200];
            std::snprintf(tip, sizeof(tip), st.InPlay
                ? "Advance one fixed %.4g s substep (Project Settings > Physics > Fixed Timestep). Works while paused."
                : "Advance one fixed %.4g s substep (Project Settings > Physics > Fixed Timestep). Only while Playing.",
                st.FixedTimestep);
            Tip(host, tip);
        }
    }
    ImGui::End();
    st.ShowPanel = open;

    if (host.SetPhysicsDebugState &&
        (st.ShowPanel != before.ShowPanel || st.ShowColliders != before.ShowColliders ||
         st.LogEvents != before.LogEvents || st.DrawFlags != before.DrawFlags ||
         st.SimTimeScale != before.SimTimeScale))
        host.SetPhysicsDebugState(&st);
}

// Corner text overlay while playing (#185 D), anchored to the Scene viewport, or the main window
// when maximized (no Scene rect then). Pivot (1,0): the given point is the window's top-right
// corner, so it grows leftward and needs no width estimate.
void DrawHud(const EditorModulePhysicsDebugState& st, bool maximized) {
    if (!st.HudOverlay || !st.InPlay || !st.SimActive) return;
    ImVec2 anchor(st.ViewportX + st.ViewportW - 12.0f, st.ViewportY + 12.0f);
    if (maximized || st.ViewportW < 2.0f) {
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        anchor = ImVec2(vp->WorkPos.x + vp->WorkSize.x - 12.0f * st.UIScale, vp->WorkPos.y + 40.0f * st.UIScale);
    }
    ImGui::SetNextWindowPos(anchor, ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.55f);
    const ImGuiWindowFlags f = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("##physhud", nullptr, f)) {
        ImGui::Text("PHYSICS  x%.2f", st.TimeScale);
        ImGui::Text("substeps %d   %.2f ms", st.Substeps, st.StepMillis);
        ImGui::Text("bodies %d  (%d awake)", st.DynamicBodies, st.AwakeBodies);
        ImGui::Text("contacts %d   triggers %d", st.ContactsThisFrame, st.TriggerOverlaps);
    }
    ImGui::End();
}

void Run(const EditorModuleHostAPI& host, bool maximized) {
    if (!host.GetPhysicsDebugState) return;
    EditorModulePhysicsDebugState st;
    host.GetPhysicsDebugState(&st);
    DrawWindow(host, st);
    DrawHud(st, maximized);
}

} // namespace

void Draw(const EditorModuleHostAPI& host) { Run(host, /*maximized=*/false); }
void DrawPlayOverlays(const EditorModuleHostAPI& host) { Run(host, /*maximized=*/true); }

} // namespace EditorModulePhysicsDebug
