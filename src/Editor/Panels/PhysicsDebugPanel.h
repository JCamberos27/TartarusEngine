#pragma once
// The Physics Debug window (solver stats, debug-draw flags) and the in-viewport physics HUD overlay.
#include "EditorLayer.h"

class PhysicsDebugPanel {
public:
    explicit PhysicsDebugPanel(EditorLayer& ed) : m_Ed(ed) {}
    PhysicsDebugPanel(const PhysicsDebugPanel&) = delete;
    PhysicsDebugPanel& operator=(const PhysicsDebugPanel&) = delete;

    EditorLayer& m_Ed; // the shared editor state (selection, scene, undo) and the services every panel uses


    // Physics debug panel + Play HUD overlay (#185). Host-side (EditorLayer is in the exe), so
    // both call PhysicsWorld:: directly. Visibility persists in EditorSettings.
    void DrawPhysicsDebugWindow(World& world);
    void DrawPhysicsHud(bool maximized = false);
};
