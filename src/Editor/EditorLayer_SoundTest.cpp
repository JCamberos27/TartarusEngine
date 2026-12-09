// The Sound Test window: audition the game's sound events in edit mode or in Play. Pick an event, play it (or hold to fire it at a
// rate), switch its A/B/C variants and rate them, move the emitter away from the listener and behind walls, force an environment,
// and read the bus meters, the limiter and the ducking. Everything here goes through GameAudio, the same path the game uses.
#include "EditorLayer.h"
#include "EditorPanels.h"
#include "EditorLayerInternal.h"
#include "EditorSettings.h"
#include "EditorUIHelpers.h"
#include "EditorUIPrimitives.h"
#include "World.h"
#include "AudioEngine.h"
#include "Game/Audio/GameAudio.h"

#include <imgui.h>
#include <IconsFontAwesome6.h>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>
#include <string>

namespace {

struct SoundTestState {
    char Filter[96] = "";
    std::string Selected;           // a base id
    float Distance = 0.0f;          // metres in front of the listener (0 = 2D, at the listener)
    float Azimuth = 0.0f;           // degrees, 0 ahead, 90 to the right
    bool Occluder = false;
    int Walls = 1;
    float Rpm = 700.0f;
    double NextShot = -1.0;         // hold-to-fire: the game time of the next shot
    SoundPlayer::InstanceId Loop = SoundPlayer::kNone;
    std::string NotesFor;
    char Notes[512] = "";
    float LimiterHoldDb = 0.0f, LimiterHoldTime = 0.0f;
};
SoundTestState g_St;

glm::vec3 EmitterPosition(const GameAudio& ga) {
    glm::vec3 fwd = ga.ListenerForward();
    fwd.y = 0.0f;
    if (glm::dot(fwd, fwd) < 1e-6f) fwd = glm::vec3(0.0f, 0.0f, -1.0f);
    fwd = glm::normalize(fwd);
    const glm::mat4 r = glm::rotate(glm::mat4(1.0f), glm::radians(-g_St.Azimuth), glm::vec3(0.0f, 1.0f, 0.0f));
    return ga.ListenerPosition() + glm::vec3(r * glm::vec4(fwd, 0.0f)) * g_St.Distance;
}

void Meter(const char* name, const AudioEngine::MeterReading& m) {
    const float t = std::clamp((m.PeakDb + 60.0f) / 60.0f, 0.0f, 1.0f);
    char overlay[64];
    std::snprintf(overlay, sizeof overlay, "%5.1f dBFS  %5.1f LUFS-S", m.PeakDb, m.ShortTermLufs);
    ImGui::TextUnformatted(name);
    ImGui::SameLine(90.0f * ImGui::GetIO().FontGlobalScale);
    ImGui::ProgressBar(t, ImVec2(-FLT_MIN, 0.0f), overlay);
}

} // namespace

void EditorLayer::DrawSoundTestWindow(World& /*world*/) {
    EditorSettings& es = EditorSettings::Get();
    if (!es.ShowSoundTestPanel) return;
    ImGui::SetNextWindowSize(ImVec2(420.0f * m_UIScale, 640.0f * m_UIScale), ImGuiCond_FirstUseEver);
    bool open = es.ShowSoundTestPanel;
    const bool visible = ImGui::Begin(EditorPanels::SoundTest, &open);
    GameAudio* ga = GameAudio::Get();
    if (visible) {
        if (!ga || !AudioEngine::IsInitialized()) {
            ImGui::TextDisabled("Audio is off (no device, or TARTARUS_AUDIO_OFF).");
        } else {
            SoundBank& bank = ga->Bank();
            SoundPlayer& player = ga->Player();
            AudioSpace& space = ga->Space();

            // --- Status -------------------------------------------------------------------------------------------------------
            ImGui::Text("%d events   %d voices   %d instances", (int)bank.Events().size(), AudioEngine::VoiceCount(),
                        player.InstanceCount());
            ImGui::TextDisabled("stolen %d   dropped %d%s", player.Stolen(), player.Dropped(),
                                ga->PendingDecodes() ? "   decoding..." : "");
            ImGui::SameLine();
            if (EditorUIPrimitives::SecondaryButton(ICON_FA_ROTATE " Reload")) ga->ReloadAll();
            if (ImGui::IsItemHovered()) EditorUI::SetTooltip("Reload project/audio (also automatic when a .json there changes).");
            for (const std::string& e : ga->Errors()) ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s", e.c_str());

            // --- Events -------------------------------------------------------------------------------------------------------
            ImGui::Spacing();
            EditorUIPrimitives::SectionHeader("Events");
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::InputTextWithHint("##filter", "Filter (e.g. aks74u, step)", g_St.Filter, sizeof g_St.Filter);
            std::set<std::string> bases;
            for (const auto& [id, e] : bank.Events())
                if (!g_St.Filter[0] || e.Base.find(g_St.Filter) != std::string::npos) bases.insert(e.Base);
            if (ImGui::BeginChild("##events", ImVec2(0.0f, 140.0f * m_UIScale), ImGuiChildFlags_Borders)) {
                for (const std::string& b : bases)
                    if (ImGui::Selectable(b.c_str(), g_St.Selected == b)) g_St.Selected = b;
            }
            ImGui::EndChild();

            const SoundEvent* ev = g_St.Selected.empty() ? nullptr : bank.Find(g_St.Selected);
            if (ev) {
                // Variants: the selection is what the game plays (saved to mix.json).
                const std::vector<std::string> variants = bank.Variants(ev->Base);
                if (variants.size() > 1) {
                    ImGui::TextUnformatted("Variant");
                    for (const std::string& v : variants) {
                        ImGui::SameLine();
                        const std::string label = (v.empty() ? std::string("-") : v) + "##var";
                        if (ImGui::RadioButton(label.c_str(), ev->Variant == v)) {
                            bank.SelectVariant(ev->Base, v);
                            ga->SaveVariantSelection();
                            ev = bank.Find(g_St.Selected);
                        }
                    }
                }
                int takes = 0;
                for (const SoundLayer& l : ev->Layers) takes += (int)l.Takes.size();
                static const char* kBus[] = {"Weapons", "Footsteps", "Ambience"};
                ImGui::TextDisabled("%s   %d layers, %d takes   %s%s", kBus[(int)ev->Bus], (int)ev->Layers.size(), takes,
                                    ev->Loop ? "loop " : "", ev->Reflections ? "echoes" : "");
                if (!ev->Notes.empty()) ImGui::TextWrapped("%s", ev->Notes.c_str());

                const glm::vec3 pos = EmitterPosition(*ga);
                const glm::vec3* at = g_St.Distance > 0.01f ? &pos : nullptr;
                if (ev->Loop) {
                    const bool on = g_St.Loop != SoundPlayer::kNone && player.IsPlaying(g_St.Loop);
                    if (EditorUIPrimitives::PrimaryButton(on ? ICON_FA_STOP " Stop loop" : ICON_FA_REPEAT " Play loop")) {
                        if (on) {
                            player.Stop(g_St.Loop, 250.0f);
                            g_St.Loop = SoundPlayer::kNone;
                        } else {
                            g_St.Loop = ga->Play(ev->Id, at);
                        }
                    }
                    if (on && at) player.SetPosition(g_St.Loop, pos);
                } else {
                    if (EditorUIPrimitives::PrimaryButton(ICON_FA_PLAY " Play")) ga->Play(ev->Id, at);
                    ImGui::SameLine();
                    EditorUIPrimitives::SecondaryButton(ICON_FA_CROSSHAIRS " Hold to fire");
                    if (ImGui::IsItemActive()) {
                        // Shots on an exact grid in game time: each lands on its own engine frame, however the editor's frames fall.
                        const double interval = 60.0 / std::max(60.0f, g_St.Rpm);
                        if (g_St.NextShot < ga->Now()) g_St.NextShot = ga->Now();
                        while (g_St.NextShot < ga->Now() + 0.05) {
                            ga->Play(ev->Id, at, g_St.NextShot);
                            g_St.NextShot += interval;
                        }
                    } else {
                        g_St.NextShot = -1.0;
                    }
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    ImGui::DragFloat("##rpm", &g_St.Rpm, 5.0f, 60.0f, 1200.0f, "%.0f rpm");
                }
                ImGui::SameLine();
                if (EditorUIPrimitives::DangerIconButton(ICON_FA_STOP, "Stop every sound (30 ms fade).", &EditorInternal::ForwardHostTooltip)) {
                    player.StopAll(30.0f);
                    g_St.Loop = SoundPlayer::kNone;
                }

                // Rating of the variant playing: 1..5 and notes, project/audio/ratings.json.
                GameAudio::Rating& r = ga->Ratings()[ev->Id];
                if (g_St.NotesFor != ev->Id) {
                    g_St.NotesFor = ev->Id;
                    std::snprintf(g_St.Notes, sizeof g_St.Notes, "%s", r.Notes.c_str());
                }
                ImGui::Text("Rating %s", ev->Variant.empty() ? "" : ev->Variant.c_str());
                for (int s = 1; s <= 5; ++s) {
                    ImGui::SameLine();
                    ImGui::PushID(s);
                    static const char* kStarTip[] = {"", "1: wrong", "2: weak", "3: usable", "4: good", "5: right"};
                    if (EditorUIPrimitives::ActionButton(ICON_FA_STAR, kStarTip[s], &EditorInternal::ForwardHostTooltip, s <= r.Stars)) {
                        r.Stars = r.Stars == s ? 0 : s;
                        ga->SaveRatings();
                    }
                    ImGui::PopID();
                }
                ImGui::InputTextMultiline("##notes", g_St.Notes, sizeof g_St.Notes, ImVec2(-FLT_MIN, 48.0f * m_UIScale));
                if (ImGui::IsItemDeactivatedAfterEdit()) {
                    r.Notes = g_St.Notes;
                    ga->SaveRatings();
                }
            }

            // --- Emitter and space --------------------------------------------------------------------------------------------
            ImGui::Spacing();
            EditorUIPrimitives::SectionHeader("Emitter");
            ImGui::SliderFloat("Distance", &g_St.Distance, 0.0f, 400.0f, g_St.Distance < 0.01f ? "2D" : "%.0f m",
                               ImGuiSliderFlags_Logarithmic);
            ImGui::SliderFloat("Direction", &g_St.Azimuth, -180.0f, 180.0f, "%.0f deg");
            ImGui::Checkbox("Occluder", &g_St.Occluder);
            ImGui::SameLine();
            ImGui::BeginDisabled(!g_St.Occluder);
            ImGui::SetNextItemWidth(120.0f * m_UIScale);
            ImGui::SliderInt("walls", &g_St.Walls, 1, 3);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered()) EditorUI::SetTooltip("Pretend this many walls stand between you and every positioned sound (off: the real rays).");
            player.ForcedWalls = g_St.Occluder ? g_St.Walls : -1;

            const std::vector<std::string> presets = space.PresetNames();
            const char* current = space.ForcedPreset.empty() ? "(follow the rooms)" : space.ForcedPreset.c_str();
            if (ImGui::BeginCombo("Environment", current)) {
                if (ImGui::Selectable("(follow the rooms)", space.ForcedPreset.empty())) space.ForcedPreset.clear();
                for (const std::string& p : presets)
                    if (ImGui::Selectable(p.c_str(), space.ForcedPreset == p)) space.ForcedPreset = p;
                ImGui::EndCombo();
            }
            ImGui::TextDisabled("room: %s   reverb: %s   (%d rooms)", space.CurrentRoom().empty() ? "outdoors" : space.CurrentRoom().c_str(),
                                space.CurrentPreset().empty() ? "-" : space.CurrentPreset().c_str(), space.RoomCount());

            // --- Mix ----------------------------------------------------------------------------------------------------------
            ImGui::Spacing();
            EditorUIPrimitives::SectionHeader("Mix");
            static const char* kMeter[] = {"Master", "Weapons", "Footsteps", "Ambience", "Reverb"};
            for (int i = 0; i < AudioEngine::MeterCount; ++i) Meter(kMeter[i], AudioEngine::GetMeter(i));
            const float gr = AudioEngine::TakeLimiterGainReductionDb();
            g_St.LimiterHoldTime -= ImGui::GetIO().DeltaTime;
            if (gr >= g_St.LimiterHoldDb || g_St.LimiterHoldTime <= 0.0f) {
                g_St.LimiterHoldDb = gr;
                g_St.LimiterHoldTime = 1.5f;
            }
            ImGui::Text("Limiter -%.1f dB   Ambience duck -%.1f dB", g_St.LimiterHoldDb,
                        AudioEngine::DuckReductionDb(AudioEngine::Bus::Ambience));
        }
    }
    ImGui::End();
    if (open != es.ShowSoundTestPanel) {
        es.ShowSoundTestPanel = open;
        EditorSettings::Save();
    }
}
