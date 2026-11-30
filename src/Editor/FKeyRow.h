#pragma once
#include <imgui.h>
#include <string>

class EditorLayer;

// The F-row: F1-F4 play controls (Shortcuts' play.*; Ctrl+F2 the time scale), F5-F6 view states that cycle (Ctrl: back to
// off), F7 the player's clothes and look (PlayerLook: Shift the look, Ctrl the style), F8 the Dev panel, F9 / F11 / F12
// Play-only spawns (DevSpawner; Ctrl+F12 a screenshot), F10 the animation debug overlay. Every key is one action or one
// state you flip through - no menus. The view states live in EditorSettings (FRowOverlay / FRowLightDebug, plus the editor's own shading mode for
// F5), so they survive Play and restarts. Each press says what it did in a glass pill over the view (Show / Draw).
namespace FKeyRow {

enum Overlay : int { OverlayOff = 0, OverlayPhysics, OverlayAi, OverlayNav, OverlayHitboxes, OverlayCount };
enum LightView : int { LightOff = 0, LightLighting, LightAlbedo, LightRoughMetal, LightComplexity, LightGI, LightCount };

// F5-F6 (Shift back, Ctrl off), from the main loop through Shortcuts::TriggeredGlfw, in any mode, and Ctrl+F2 in Play.
// Outside Play F6 skips AI and Hitboxes (they need living NPCs).
void PollViews(EditorLayer& editor, bool playing);

int  CurrentOverlay();
bool PostFxOff();
// The model shader's uDebugView for a view drawn with `shadingIndex` (EditorLayer::ShadingMode): F5's light views (the
// end of its cycle) override Normals / Cascades / Mip.
int DebugViewFor(int shadingIndex);

// The pill: "F9" | "NPC" | "Training Dummy"; `step` of `count` draws the cycle's dots (count 0: none).
// A new press replaces the one showing and pops again.
void Show(const char* key, const std::string& title, const std::string& value, int step = 0, int count = 0);
// A pill that stays up while something loads ("Dressing... 3/7"): `value` changes in place, no pop. Release ends it
// with `value` ("Ready"), and it fades as usual.
void Hold(const char* key, const std::string& title, const std::string& value);
void Release(const std::string& value);
// Draws the pill at the bottom centre of [min, max] (screen px), clear of the toolbars. Inside an ImGui frame.
void Draw(ImVec2 min, ImVec2 max);

} // namespace FKeyRow
