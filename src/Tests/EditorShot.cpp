#include "Tests/EditorShot.h"

#include "App/LaunchOptions.h"
#include "Components.h"
#include "EditorLayer.h"
#include "Tests/HarnessView.h"
#include "Core/Log.h"
#include "EditorModuleAPI.h" // EditorConsoleState
#include "HotReloadEditorModule.h" // EditorModuleHost::ConsoleState
#include "Tests/FrameCapture.h"
#include "Window.h"
#include "World.h"

#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_internal.h> // finds dock tabs by title

#include <cstring>
#include <iostream>
#include <iterator>

EditorShot::EditorShot(const LaunchOptions& opt)
    : m_Dir(opt.editorShotDir),
      m_Views{"overview", "inspector", "console", "game", "settings", "settings-viewport", "settings-performance",
              "project-settings", "project-tags", "lighting", "animator"} {}

void EditorShot::BeforeUi(EditorLayer& editor, World& world) {
    // --editor-shot: set up the next view a second ahead of its capture (AfterFrame).
    if (m_Dir.empty()) return;
    // The views draw Shaded and lit whatever the prefs say (HarnessView.h); each capture checks they still do.
    if (m_Frame == 0 && !HarnessView::Force(editor, "EditorShot")) ++m_Failures;
    m_ViewLit = HarnessView::Lit(HarnessView::Current(editor));
    const int step = m_Frame++ / kFrames;
    if (m_Frame % kFrames == kFrames / 2 && step < (int)std::size(m_Views)) {
        const std::string view = m_Views[step];
        auto focus = [](const char* title) {
            for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
                if (std::strstr(w->Name, title) && std::strncmp(w->Name, "##", 2) != 0 && !(w->Flags & ImGuiWindowFlags_ChildWindow)) {
                    // A docked window: select its tab too (focus alone can lose to a tab that asks for focus).
                    if (w->DockNode && w->DockNode->TabBar) w->DockNode->TabBar->NextSelectedTabId = w->TabId;
                    ImGui::SetWindowFocus(w->Name);
                }
        };
        if (view == "overview") {
            EditorModuleHost::ConsoleState().Visible = true; // a tab now, in front for "console"
            for (auto [e, n] : world.Registry.view<NameComponent>().each())
                if (n.Name == "Player Spawn") {
                    if (const auto* o = world.Registry.try_get<OrderComponent>(e)) editor.SelectEntityByOrder(world, o->Value);
                    break;
                }
            focus("###Scene");
            focus("###Assets");
        }
        else if (view == "inspector") editor.SetExpandAllComponents(true);
        else if (view == "console") { editor.SetExpandAllComponents(false); EditorModuleHost::ConsoleState().Visible = true; focus("###Console"); }
        // The Game tab the way Play brings it forward: focusing the window alone left
        // Scene in front, so this shot showed the Scene view.
        else if (view == "game") editor.RequestGameTabFocus();
        else if (view == "settings") { editor.RequestSceneTabFocus(); editor.OpenPreferences(); }
        else if (view == "settings-viewport") editor.OpenSettingsCategory(false, 1);
        else if (view == "settings-performance") editor.OpenSettingsCategory(false, 4);
        else if (view == "project-settings") editor.OpenProjectSettings();
        else if (view == "project-tags") editor.OpenSettingsCategory(true, 1);
        else if (view == "lighting") { editor.CloseSettingsWindow(); editor.SetShowLighting(true); }
        else if (view == "animator") {
            editor.SetShowLighting(false);
            editor.OpenAnimatorWindow("assets/Weapons/Revolver38/Revolver38.controller");
        }
    }
}

void EditorShot::AfterFrame(Window& window, bool& exitApproved) {
    // --editor-shot: the whole window, once each view has settled.
    if (!m_Dir.empty() && m_Frame > 0 && m_Frame % kFrames == 0) {
        const int step = m_Frame / kFrames - 1;
        if (step < (int)std::size(m_Views) && !m_ViewLit) {
            Log::Error(std::string("[EditorShot] ") + m_Views[step] + ": the view isn't Shaded and lit; not captured");
            ++m_Failures;
        } else if (step < (int)std::size(m_Views)) {
            int w = 0, h = 0;
            glfwGetFramebufferSize(window.Handle(), &w, &h);
            std::vector<unsigned char> flipped = FrameCapture::GrabTopDown(0, w, h);
            for (size_t i = 3; i < flipped.size(); i += 4) flipped[i] = 255;
            const std::string out = FrameCapture::WritePngTo(m_Dir, m_Views[step], w, h, flipped);
            if (!out.empty()) {
                std::cout << "[EditorShot] " << out << std::endl;
                ++m_Written;
            } else {
                std::cerr << "[EditorShot] FAILED: couldn't write " << m_Views[step] << " to " << m_Dir << std::endl;
                ++m_Failures;
            }
        }
        if (step + 1 >= (int)std::size(m_Views)) { exitApproved = true; window.SetShouldClose(true); }
    }
}
