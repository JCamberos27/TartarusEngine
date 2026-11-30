#include "Shortcuts.h"
#include <map>
#include <string_view>

#include "EditorPanels.h"
#include "EditorSound.h"
#include "Log.h"
#include "Core/Paths.h"
#include "AtomicFile.h"
#include "Input.h" // TriggeredGlfw() — main-loop keys, evaluated before an ImGui frame exists

#include <json.hpp>
#include <GLFW/glfw3.h>
#include <imgui_internal.h> // GImGui->NavWindow: ShortcutInvalid only over the main panels

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <unordered_map>

using json = nlohmann::json;

namespace Shortcuts {
namespace {

std::vector<Shortcut> g_Table;
std::uint64_t         g_Frame = 0;
std::uint32_t         g_ContextMask = 0; // the mask the last BeginFrame ran with (Held())

// --- half-entered chord prefix -------------------------------------------------------------
// A single global pending prefix (key + mods), shared by every chorded binding. Set when a
// prefix chord is pressed on its own; cleared on timeout, on any other key press, or when a
// chord completes.
bool     g_PrefixActive = false;
ImGuiKey g_PrefixKey     = ImGuiKey_None;
bool     g_PrefixCtrl = false, g_PrefixShift = false, g_PrefixAlt = false;
double   g_PrefixTime = 0.0;

// Frame the last Triggered() edge was recorded on, per shortcut id. Compared against g_Frame.
std::unordered_map<std::string, std::uint64_t> g_Fired;

// Per-user, per-machine state (#42) — NOT under the project folder; see Core/Paths.h.
const std::string& Path() {
    static const std::string p = UserPaths::Resolve("shortcuts.json");
    return p;
}

// One-time migration (#42): shortcuts.json used to live under the version-controlled project/
// folder. Carry an existing one over once rather than silently resetting every rebind to
// default on first run after upgrading.
void MigrateLegacyIfNeeded() {
    std::error_code ec;
    if (std::filesystem::exists(Path(), ec)) return;
    const std::string legacyPath = ProjectPaths::Resolve("shortcuts.json");
    if (!std::filesystem::exists(legacyPath, ec)) return;
    std::filesystem::copy_file(legacyPath, Path(), ec);
    if (ec) Log::Warn("Shortcuts: found a legacy project/shortcuts.json but couldn't migrate it.");
    else Log::Info("Shortcuts: migrated shortcuts.json out of project/ to per-user storage.");
}

// Modifier keys are never a shortcut's main key — skip them in scans / capture.
bool IsModifierKey(ImGuiKey k) {
    switch (k) {
        case ImGuiKey_LeftCtrl:  case ImGuiKey_RightCtrl:
        case ImGuiKey_LeftShift: case ImGuiKey_RightShift:
        case ImGuiKey_LeftAlt:   case ImGuiKey_RightAlt:
        case ImGuiKey_LeftSuper: case ImGuiKey_RightSuper:
        case ImGuiKey_ReservedForModCtrl: case ImGuiKey_ReservedForModShift:
        case ImGuiKey_ReservedForModAlt:  case ImGuiKey_ReservedForModSuper:
            return true;
        default:
            return false;
    }
}

// Digit rows and the numpad are interchangeable for the view-preset bindings, so a binding on
// ImGuiKey_7 also matches Keypad7 (and vice versa).
ImGuiKey DigitSibling(ImGuiKey k) {
    if (k >= ImGuiKey_0 && k <= ImGuiKey_9)                return (ImGuiKey)(ImGuiKey_Keypad0 + (k - ImGuiKey_0));
    if (k >= ImGuiKey_Keypad0 && k <= ImGuiKey_Keypad9)    return (ImGuiKey)(ImGuiKey_0 + (k - ImGuiKey_Keypad0));
    return ImGuiKey_None;
}

bool KeyPressedInclSibling(ImGuiKey k) {
    if (k == ImGuiKey_None) return false;
    if (ImGui::IsKeyPressed(k, false)) return true;
    ImGuiKey sib = DigitSibling(k);
    return sib != ImGuiKey_None && ImGui::IsKeyPressed(sib, false);
}

bool ModsMatch(const ImGuiIO& io, bool ctrl, bool shift, bool alt, bool super) {
    return io.KeyCtrl == ctrl && io.KeyShift == shift && io.KeyAlt == alt && io.KeySuper == super;
}

bool ChordFires(const Chord& c, const ImGuiIO& io) {
    if (!c.IsBound()) return false;

    if (!c.HasPrefix()) {
        return KeyPressedInclSibling(c.Key) && ModsMatch(io, c.Ctrl, c.Shift, c.Alt, c.Super);
    }

    // Two-key sequence: the prefix must have been latched on an earlier frame and still be
    // within the timeout, then this frame the main key goes down with its modifiers.
    if (!g_PrefixActive) return false;
    if (g_PrefixKey != c.PrefixKey || g_PrefixCtrl != c.PrefixCtrl ||
        g_PrefixShift != c.PrefixShift || g_PrefixAlt != c.PrefixAlt) return false;
    return KeyPressedInclSibling(c.Key) && ModsMatch(io, c.Ctrl, c.Shift, c.Alt, c.Super);
}

// Two bindings genuinely clash only when they can both fire for the same key in the same
// scope: both Global, or the same panel context. A Global binding paired with a panel-scoped
// one on the same key is the intended "panel wins while focused" override (Ctrl+D = duplicate
// entity globally / duplicate asset in the Project panel), not a conflict.
//
// A panel's hover context and its focus context DO overlap: with the Hierarchy focused and the
// mouse over it, both bits are set in the same frame, so the same chord in both would double-fire.
bool SameConflictScope(std::uint32_t a, std::uint32_t b) {
    if (a == b) return true;
    auto pair = [&](std::uint32_t x, std::uint32_t y) { return (a == x && b == y) || (a == y && b == x); };
    return pair(Ctx_Hierarchy, Ctx_HierarchyHover) || pair(Ctx_Project, Ctx_ProjectHover) ||
           pair(Ctx_Inspector, Ctx_InspectorHover);
}

// Id -> table index. std::less<> finds by string_view: the per-frame queries (the F-row's twenty-odd) don't
// build a std::string each (an id over 15 characters would allocate).
std::map<std::string, size_t, std::less<>> g_Index;

Shortcut* FindMut(std::string_view id) {
    const auto it = g_Index.find(id);
    return it != g_Index.end() && it->second < g_Table.size() ? &g_Table[it->second] : nullptr;
}

void Register(const char* id, const char* label, std::uint32_t ctx, Chord def) {
    Shortcut s;
    s.Id = id; s.Label = label; s.Ctx = ctx;
    s.Default = def; s.Current = def; s.Overridden = false;
    g_Index[s.Id] = g_Table.size();
    g_Table.push_back(std::move(s));
}

// Chord builders — keep the table below terse and readable.
Chord K(ImGuiKey k)                            { Chord c; c.Key = k; return c; }
Chord Ck(ImGuiKey k)                           { Chord c; c.Key = k; c.Ctrl = true; return c; }
Chord CSk(ImGuiKey k)                          { Chord c; c.Key = k; c.Ctrl = true; c.Shift = true; return c; }
Chord Sk(ImGuiKey k)                           { Chord c; c.Key = k; c.Shift = true; return c; }
Chord Ak(ImGuiKey k)                           { Chord c; c.Key = k; c.Alt = true; return c; }
Chord ASk(ImGuiKey k)                          { Chord c; c.Key = k; c.Alt = true; c.Shift = true; return c; }
Chord CAk(ImGuiKey k)                          { Chord c; c.Key = k; c.Ctrl = true; c.Alt = true; return c; }

void BuildDefaultTable() {
    g_Table.clear();
    g_Index.clear();

    // --- File / history (Global) ---
    Register("editor.undo",        "Undo",                    Ctx_Global, Ck(ImGuiKey_Z));
    Register("editor.redo",        "Redo",                    Ctx_Global, Ck(ImGuiKey_Y));
    Register("editor.save",        "Save Scene",              Ctx_Global, Ck(ImGuiKey_S));
    Register("editor.saveAs",      "Save Scene As",           Ctx_Global, CSk(ImGuiKey_S));
    Register("editor.newScene",    "New Scene",               Ctx_Global, Ck(ImGuiKey_N));
    Register("editor.openScene",   "Open Scene",              Ctx_Global, Ck(ImGuiKey_O));
    Register("editor.preferences", "Open Preferences",        Ctx_Global, Ck(ImGuiKey_Comma));
    Register("editor.rebuildRestart", "Rebuild && Restart",   Ctx_Global, CAk(ImGuiKey_R));

    // --- Edit (Global) ---
    Register("edit.duplicate",       "Duplicate (in place)",  Ctx_Global, Ck(ImGuiKey_D));
    Register("edit.duplicateArray",  "Duplicate Array\xE2\x80\xA6", Ctx_Global, CSk(ImGuiKey_D));
    Register("edit.selectAll",       "Select All",            Ctx_Global, Ck(ImGuiKey_A));
    Register("edit.deselectAll",     "Deselect All",          Ctx_Global, CSk(ImGuiKey_A));
    Register("edit.invertSelection", "Invert Selection",      Ctx_Global, Ck(ImGuiKey_I));
    Register("edit.copy",            "Copy",                  Ctx_Global, Ck(ImGuiKey_C));
    Register("edit.cut",             "Cut",                   Ctx_Global, Ck(ImGuiKey_X));
    Register("edit.paste",           "Paste",                 Ctx_Global, Ck(ImGuiKey_V));
    Register("edit.delete",          "Delete Selection",      Ctx_Global, K(ImGuiKey_Delete));
    Register("edit.rename",          "Rename Selection",      Ctx_Global, K(ImGuiKey_F2));
    Register("select.historyBack",    "Selection: Back",      Ctx_Global, Ck(ImGuiKey_LeftBracket));
    Register("select.historyForward", "Selection: Forward",   Ctx_Global, Ck(ImGuiKey_RightBracket));

    // --- GameObject (Global) ---
    Register("gameobject.createEmptyChild", "Create Empty Child",   Ctx_Global, CSk(ImGuiKey_N));
    Register("gameobject.toggleActive",     "Toggle Active State",  Ctx_Global, ASk(ImGuiKey_A));
    Register("camera.alignToView",          "Align Camera to View", Ctx_Global, CSk(ImGuiKey_F));

    // --- Viewport tools + framing (Viewport) ---
    Register("gameobject.quickAdd",     "Quick Create (at cursor)",  Ctx_Viewport, Sk(ImGuiKey_A));
    Register("view.frameSelection",     "Frame Selection",           Ctx_Viewport, K(ImGuiKey_F));
    Register("view.vertexSnap",         "Vertex Snap (hold)",        Ctx_Viewport, K(ImGuiKey_V)); // #184
    Register("view.lockToSelection",    "Lock View to Selection",    Ctx_Viewport, Sk(ImGuiKey_F));
    Register("tools.hand",              "Tool: Hand",                Ctx_Viewport, K(ImGuiKey_Q));
    Register("tools.move",              "Tool: Move",                Ctx_Viewport, K(ImGuiKey_W));
    Register("tools.rotate",            "Tool: Rotate",              Ctx_Viewport, K(ImGuiKey_E));
    Register("tools.scale",             "Tool: Scale",               Ctx_Viewport, K(ImGuiKey_R));
    Register("tools.rect",              "Tool: Rect",                Ctx_Viewport, K(ImGuiKey_T));
    Register("tools.transform",         "Tool: Combined Transform",  Ctx_Viewport, K(ImGuiKey_Y));
    // Phase 3 item 7 (audit #5) — "it currently ships unbound" was the audit's exact complaint;
    // M was free (not used by any other viewport/global shortcut).
    Register("tools.measure",           "Tool: Measure / Ruler",     Ctx_Viewport, K(ImGuiKey_M));
    Register("tools.decalPlace",        "Tool: Place Decal",         Ctx_Viewport, K(ImGuiKey_P));
    Register("tools.decalBrush",        "Tool: Decal Brush",         Ctx_Viewport, K(ImGuiKey_B));
    // View presets. The number row and the numpad are interchangeable (see DigitSibling); Ctrl
    // picks the opposite face. In Unity those opposite faces are their own rebindable
    // shortcuts, so they get their own rows rather than a hard-coded Ctrl read.
    Register("view.front",       "View: Front",           Ctx_Viewport, K(ImGuiKey_1));
    Register("view.back",        "View: Back",            Ctx_Viewport, Ck(ImGuiKey_1));
    Register("view.right",       "View: Right",           Ctx_Viewport, K(ImGuiKey_3));
    Register("view.left",        "View: Left",            Ctx_Viewport, Ck(ImGuiKey_3));
    Register("view.top",         "View: Top",             Ctx_Viewport, K(ImGuiKey_7));
    Register("view.bottom",      "View: Bottom",          Ctx_Viewport, Ck(ImGuiKey_7));
    Register("view.persp",       "View: Perspective",     Ctx_Viewport, K(ImGuiKey_0));
    Register("view.toggleOrtho", "Toggle Orthographic",   Ctx_Viewport, K(ImGuiKey_5));
    Register("view.focusScene",  "Focus Scene View",      Ctx_Global,   Ak(ImGuiKey_0));

    // --- Gizmo / grid / snap toggles (Global) — Phase 6 item 11, the audit's "currently
    // unbound: World/Local, Pivot/Center, Snap-to-ground, grid/snap toggles". Alt+letter chords
    // throughout this block: plain letters are already spoken for by the viewport tool row
    // (Q/W/E/R/T/Y/F/M) and Ctrl+letter by Edit, so Alt is the free modifier left to claim.
    Register("gizmo.toggleSpace", "Toggle Gizmo World/Local Space", Ctx_Global, Ak(ImGuiKey_X));
    Register("gizmo.togglePivot", "Toggle Gizmo Pivot/Center",      Ctx_Global, ASk(ImGuiKey_X));
    Register("grid.toggle",       "Toggle Grid",                    Ctx_Global, Ak(ImGuiKey_G));
    Register("snap.toggleGrid",   "Toggle Snap to Grid",            Ctx_Global, ASk(ImGuiKey_G));
    Register("view.toggleGizmos", "Toggle Gizmos",                  Ctx_Viewport, Sk(ImGuiKey_G));
    Register("view.sceneGame",    "Viewport: Scene / Game",         Ctx_Global,   Ck(ImGuiKey_GraveAccent));
    Register("tools.snapToGround","Snap Selection to Ground",       Ctx_Global, Ak(ImGuiKey_H));
    Register("view.nextDrawMode", "Next Draw Mode",                 Ctx_Global, Ak(ImGuiKey_D));
    Register("view.prevDrawMode", "Previous Draw Mode",             Ctx_Global, ASk(ImGuiKey_D));

    // --- Panel toggles beyond the existing focus row (Global) — Console/Statistics/History,
    // the Lighting panel, and Project Settings were all reachable only by mouse. ---
    Register("console.toggle",   "Toggle Console",         Ctx_Global, CSk(ImGuiKey_C));
    // Alt+Shift+T, not Ctrl+Shift+T: that one is "reopen closed tab" (vTabs), the chord every
    // browser and IDE trains. An existing shortcuts.json override of stats.toggle still wins.
    Register("stats.toggle",     "Toggle Statistics",      Ctx_Global, ASk(ImGuiKey_T));
    Register("history.toggle",   "Toggle History",         Ctx_Global, CSk(ImGuiKey_H));
    Register("lighting.toggle",  "Toggle Lighting Panel",  Ctx_Global, CSk(ImGuiKey_L));
    Register("project.settings", "Open Project Settings",  Ctx_Global, CSk(ImGuiKey_P));
    Register("build.settings",   "Open Build Settings",    Ctx_Global, CSk(ImGuiKey_B)); // #174
    Register("build.run",        "Build and Run",          Ctx_Global, Ck(ImGuiKey_B));

    // --- Editor Enhancers / vHierarchy hover keys (Ctx_HierarchyHover) — act on the row under the
    // mouse, or on the whole selection when that row is part of it. Bare letters are safe here:
    // the dispatcher withholds Ctx_Viewport while the mouse is over the Hierarchy, and the panel's
    // type-to-select skips a frame in which one of these acted.
    Register("hierarchy.hover.expand",      "Expand / Collapse Row",          Ctx_HierarchyHover, K(ImGuiKey_E));
    Register("hierarchy.hover.isolate",     "Isolate Row (collapse others)",  Ctx_HierarchyHover, Sk(ImGuiKey_E));
    Register("hierarchy.hover.collapseAll", "Collapse Everything",            Ctx_HierarchyHover, CSk(ImGuiKey_E));
    Register("hierarchy.hover.toggleActive","Toggle Active",                  Ctx_HierarchyHover, K(ImGuiKey_A));
    Register("hierarchy.hover.focus",       "Frame in Scene View",            Ctx_HierarchyHover, K(ImGuiKey_F));
    Register("hierarchy.hover.delete",      "Delete",                         Ctx_HierarchyHover, K(ImGuiKey_X));
    Register("hierarchy.hover.defaultParent","Toggle Default Parent",         Ctx_HierarchyHover, K(ImGuiKey_D));

    // --- Editor Enhancers / vFolders hover keys (Ctx_ProjectHover) — the folder under the mouse
    // in the tree or the grid.
    Register("project.hover.expand",      "Expand / Collapse Folder",          Ctx_ProjectHover, K(ImGuiKey_E));
    Register("project.hover.isolate",     "Isolate Folder (collapse others)",  Ctx_ProjectHover, Sk(ImGuiKey_E));
    Register("project.hover.collapseAll", "Collapse All Folders",              Ctx_ProjectHover, CSk(ImGuiKey_E));

    // --- Editor Enhancers / vInspector hover keys (Ctx_InspectorHover) — the component section
    // under the mouse.
    Register("inspector.hover.collapseAll",   "Collapse / Expand All Components", Ctx_InspectorHover, CSk(ImGuiKey_E));
    Register("inspector.hover.isolate",       "Isolate Component (collapse others)", Ctx_InspectorHover, Sk(ImGuiKey_E));
    Register("inspector.hover.toggleEnabled", "Toggle Component Enabled",         Ctx_InspectorHover, K(ImGuiKey_A));
    Register("inspector.hover.remove",        "Remove Component",                 Ctx_InspectorHover, K(ImGuiKey_X));

    // --- Editor Enhancers / vTabs — the strip of the panel under the mouse. Ctrl+Shift+T was
    // freed for "reopen closed tab" by moving Toggle Statistics to Alt+Shift+T.
    Register("inspector.tabs.new",    "Pin Inspector Tab",          Ctx_InspectorHover, Ck(ImGuiKey_T));
    Register("inspector.tabs.close",  "Close Inspector Tab",        Ctx_InspectorHover, Ck(ImGuiKey_W));
    Register("inspector.tabs.reopen", "Reopen Closed Inspector Tab", Ctx_InspectorHover, CSk(ImGuiKey_T));
    Register("project.tabs.new",      "New Asset Browser Tab",      Ctx_ProjectHover, Ck(ImGuiKey_T));
    Register("project.tabs.close",    "Close Asset Browser Tab",    Ctx_ProjectHover, Ck(ImGuiKey_W));
    Register("project.tabs.reopen",   "Reopen Closed Asset Browser Tab", Ctx_ProjectHover, CSk(ImGuiKey_T));

    // --- Editor Enhancers / vFavorites. Holding Alt over the Asset Browser also shows the
    // overlay (a setting, not a binding); while it is up, every other shortcut is suppressed.
    Register("favorites.toggle",       "Favorites: Keep Open / Close",   Ctx_Global, CAk(ImGuiKey_F));
    Register("favorites.addSelection", "Favorites: Add the Selection",   Ctx_Global, CAk(ImGuiKey_B));

    // --- Editor Enhancers / vRuler - a held binding (Shortcuts::Held), over the Scene view.
    Register("viewport.ruler", "Ruler (hold)", Ctx_Viewport, Sk(ImGuiKey_R));

    // --- Asset Browser (Ctx_Project) — only while the panel has focus, so F / Ctrl+D don't
    // collide with the scene-selection bindings. ---
    Register("project.focusSearch",   "Focus Search",        Ctx_Project, Ck(ImGuiKey_F));
    Register("project.refresh",       "Refresh",             Ctx_Project, Ck(ImGuiKey_R));
    Register("project.frameSelected", "Frame Selected Asset", Ctx_Project, K(ImGuiKey_F));
    Register("project.duplicate",     "Duplicate Asset",     Ctx_Project, Ck(ImGuiKey_D));

    // --- Panel focus (Global) — new with the manager (#236 F). Alt+1..4 rather than Ctrl+
    // so it doesn't collide with the Ctrl+digit opposite-view presets above. ---
    Register("panel.focus.hierarchy",  "Focus Hierarchy Panel",  Ctx_Global, Ak(ImGuiKey_1));
    Register("panel.focus.inspector",  "Focus Inspector Panel",  Ctx_Global, Ak(ImGuiKey_2));
    Register("panel.focus.project",    "Focus Asset Browser",    Ctx_Global, Ak(ImGuiKey_3));
    Register("panel.focus.console",    "Focus Console Panel",    Ctx_Global, Ak(ImGuiKey_4));

    // --- Application / play controls (Ctx_App) — evaluated in the main loop via TriggeredGlfw,
    // so they work with the editor UI hidden and never clash (own scope) with the Global F2
    // rename (edit mode only; F2 pauses in Play) ---
    Register("play.toggle",       "Play / Stop",             Ctx_App, K(ImGuiKey_F1));
    Register("play.pause",        "Pause / Resume",          Ctx_App, K(ImGuiKey_F2));
    Register("play.timeScale",    "Time Scale: Next (1x, 1/2, 1/4, 1/10)", Ctx_App, Ck(ImGuiKey_F2));
    Register("play.step",         "Step One Frame",          Ctx_App, K(ImGuiKey_F3));
    Register("play.maximize",     "Maximize / Restore Game", Ctx_App, K(ImGuiKey_F4));
    // The F-row (FKeyRow.h): F1-F4 play (Ctrl+F2 the time scale), F5-F6 cycle views everywhere (Ctrl resets to off), F7 your
    // clothes and look, F8 the Dev panel, F9-F12 spawn in Play, F10 the animation debug. Shift steps back / picks the next
    // variant. The keys these replaced keep their actions with no default key.
    Register("fkey.drawMode",     "F-Row: Next Draw Mode",        Ctx_App, K(ImGuiKey_F5));
    Register("fkey.drawModeBack", "F-Row: Previous Draw Mode",    Ctx_App, Sk(ImGuiKey_F5));
    Register("fkey.overlay",      "F-Row: Next Debug Overlay",    Ctx_App, K(ImGuiKey_F6));
    Register("fkey.overlayBack",  "F-Row: Previous Debug Overlay", Ctx_App, Sk(ImGuiKey_F6));
    Register("fkey.drawModeOff",  "F-Row: Draw Mode Off (Shaded)", Ctx_App, Ck(ImGuiKey_F5));
    Register("fkey.overlayOff",   "F-Row: Debug Overlay Off",     Ctx_App, Ck(ImGuiKey_F6));
    Register("fkey.outfit",       "F-Row: New Random Outfit",     Ctx_App, K(ImGuiKey_F7));
    Register("fkey.look",         "F-Row: Next Look (Body + Race)", Ctx_App, Sk(ImGuiKey_F7));
    Register("fkey.outfitStyle",  "F-Row: Next Outfit Style",     Ctx_App, Ck(ImGuiKey_F7));
    Register("fkey.lookBack",     "F-Row: Previous Look",         Ctx_App, Chord{});
    Register("fkey.postFx",       "Post FX On / Off",             Ctx_App, Chord{});
    Register("fkey.spawnNpc",     "F-Row: Spawn NPC",             Ctx_App, K(ImGuiKey_F9));
    Register("fkey.nextNpc",      "F-Row: Next NPC Variant",      Ctx_App, Sk(ImGuiKey_F9));
    Register("fkey.spawnItem",    "F-Row: Drop Item",             Ctx_App, K(ImGuiKey_F11));
    Register("fkey.nextItem",     "F-Row: Next Item",             Ctx_App, Sk(ImGuiKey_F11));
    Register("fkey.clearSpawns",  "F-Row: Clear Spawned",         Ctx_App, K(ImGuiKey_F12));
    Register("view.screenshot",   "Screenshot Game View",         Ctx_App, Ck(ImGuiKey_F12));
    Register("dev.panel",         "Dev Panel",                    Ctx_App, K(ImGuiKey_F8));
    Register("anim.overlay",      "Animation Debug Overlay",      Ctx_App, K(ImGuiKey_F10));
    Register("anim.camera",       "Animation Debug: Next Camera", Ctx_App, Sk(ImGuiKey_F10));
    Register("anim.save",         "Animation Debug: Save Moment", Ctx_App, Ck(ImGuiKey_F10));
    // Paused, with the overlay on: step through the recording (held, they repeat).
    Register("anim.back",         "Animation Debug: Frame Back",       Ctx_App, K(ImGuiKey_LeftArrow));
    Register("anim.forward",      "Animation Debug: Frame Forward",    Ctx_App, K(ImGuiKey_RightArrow));
    Register("anim.back10",       "Animation Debug: 10 Frames Back",   Ctx_App, Sk(ImGuiKey_LeftArrow));
    Register("anim.forward10",    "Animation Debug: 10 Frames Forward", Ctx_App, Sk(ImGuiKey_RightArrow));
    Register("anim.oldest",       "Animation Debug: Oldest Frame",     Ctx_App, K(ImGuiKey_Home));
    Register("anim.newest",       "Animation Debug: Newest Frame",     Ctx_App, K(ImGuiKey_End));
    // Moved off the F-row: no default key, still in their menus and rebindable.
    Register("window.fullscreen", "Toggle Window Fullscreen",     Ctx_App, Chord{});
    Register("physics.panel",     "Toggle Physics Debug Panel",   Ctx_App, Chord{});
    Register("dev.godMode",       "God Mode",                     Ctx_App, Chord{});
    Register("dev.sprayCan",      "Spray Can",                    Ctx_App, Chord{});
}

// --- key <-> name (small, covers everything the table + json can hold) --------------------
struct KeyNameEntry { ImGuiKey key; const char* name; };

const std::vector<KeyNameEntry>& KeyNameTable() {
    static std::vector<KeyNameEntry> t = [] {
        std::vector<KeyNameEntry> v;
        for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k) {
            ImGuiKey key = (ImGuiKey)k;
            if (IsModifierKey(key)) continue;
            const char* n = ImGui::GetKeyName(key);
            if (n && n[0] && std::string(n) != "None") v.push_back({key, n});
        }
        return v;
    }();
    return t;
}

} // namespace

bool Chord::operator==(const Chord& o) const {
    return Key == o.Key && Ctrl == o.Ctrl && Shift == o.Shift && Alt == o.Alt && Super == o.Super &&
           PrefixKey == o.PrefixKey && PrefixCtrl == o.PrefixCtrl &&
           PrefixShift == o.PrefixShift && PrefixAlt == o.PrefixAlt;
}

const char* KeyName(ImGuiKey k) {
    for (const auto& e : KeyNameTable()) if (e.key == k) return e.name;
    return "";
}

ImGuiKey KeyFromName(const char* n) {
    if (!n || !n[0]) return ImGuiKey_None;
    for (const auto& e : KeyNameTable()) if (std::string(e.name) == n) return e.key;
    return ImGuiKey_None;
}

std::string ToString(const Chord& c) {
    if (!c.IsBound()) return "(unbound)";
    auto one = [](ImGuiKey key, bool ctrl, bool shift, bool alt) {
        std::string s;
        if (ctrl)  s += "Ctrl+";
        if (shift) s += "Shift+";
        if (alt)   s += "Alt+";
        s += KeyName(key);
        return s;
    };
    std::string s;
    if (c.HasPrefix()) s += one(c.PrefixKey, c.PrefixCtrl, c.PrefixShift, c.PrefixAlt) + "  ";
    s += one(c.Key, c.Ctrl, c.Shift, c.Alt);
    return s;
}

const std::vector<Shortcut>& All() { return g_Table; }

Shortcut* Find(const char* id) { return FindMut(id ? id : ""); }

void SetChord(const char* id, const Chord& chord) {
    Shortcut* s = FindMut(id ? std::string_view(id) : std::string_view());
    if (!s) return;
    s->Current = chord;
    s->Overridden = (chord != s->Default);
}

void ResetToDefault(const char* id) {
    Shortcut* s = FindMut(id ? std::string_view(id) : std::string_view());
    if (!s) return;
    s->Current = s->Default;
    s->Overridden = false;
}

void ResetAllToDefault() {
    for (auto& s : g_Table) { s.Current = s.Default; s.Overridden = false; }
}

std::vector<std::string> Conflicts(const char* selfId, const Chord& chord) {
    std::vector<std::string> out;
    if (!chord.IsBound()) return out;
    const Shortcut* self = FindMut(selfId ? selfId : "");
    const std::uint32_t selfCtx = self ? self->Ctx : (std::uint32_t)Ctx_Global;
    for (const auto& s : g_Table) {
        if (&s == self) continue;
        if (s.Current == chord && SameConflictScope(selfCtx, s.Ctx)) out.push_back(s.Id);
    }
    return out;
}

bool CaptureChord(Chord& out) {
    const ImGuiIO& io = ImGui::GetIO();
    for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k) {
        ImGuiKey key = (ImGuiKey)k;
        if (IsModifierKey(key)) continue;
        if (!ImGui::IsKeyPressed(key, false)) continue;
        out = Chord{};
        out.Key = key;
        out.Ctrl = io.KeyCtrl; out.Shift = io.KeyShift; out.Alt = io.KeyAlt; out.Super = io.KeySuper;
        return true;
    }
    return false;
}

void Init() {
    BuildDefaultTable();
    Load();
}

void Load() {
    for (auto& s : g_Table) { s.Current = s.Default; s.Overridden = false; }

    MigrateLegacyIfNeeded();
    std::ifstream in(Path());
    if (!in.is_open()) return; // no overrides yet — defaults stand, not an error

    json root;
    try {
        in >> root;
    } catch (const std::exception& e) {
        Log::Warn(std::string("Shortcuts: failed to parse '") + Path() + "': " + e.what());
        return;
    }

    const auto binds = root.find("bindings");
    if (binds == root.end() || !binds->is_object()) return;

    auto readChord = [](const json& j, Chord& c) {
        c = Chord{};
        c.Key         = KeyFromName(j.value("key", std::string()).c_str());
        c.Ctrl        = j.value("ctrl", false);
        c.Shift       = j.value("shift", false);
        c.Alt         = j.value("alt", false);
        c.Super       = j.value("super", false);
        c.PrefixKey   = KeyFromName(j.value("prefixKey", std::string()).c_str());
        c.PrefixCtrl  = j.value("prefixCtrl", false);
        c.PrefixShift = j.value("prefixShift", false);
        c.PrefixAlt   = j.value("prefixAlt", false);
    };

    for (auto& s : g_Table) {
        const auto it = binds->find(s.Id);
        if (it == binds->end() || !it->is_object()) continue;
        Chord c;
        readChord(*it, c);
        if (!c.IsBound() && !it->value("unbound", false)) continue; // ignore garbage rows
        s.Current = c;
        s.Overridden = (c != s.Default);
    }
}

void Save() {
    json root;
    root["bindings"] = json::object();
    for (const auto& s : g_Table) {
        if (!s.Overridden) continue;
        json j;
        j["key"]   = KeyName(s.Current.Key);
        j["ctrl"]  = s.Current.Ctrl;
        j["shift"] = s.Current.Shift;
        j["alt"]   = s.Current.Alt;
        if (s.Current.Super) j["super"] = true;
        if (!s.Current.IsBound()) j["unbound"] = true;
        if (s.Current.HasPrefix()) {
            j["prefixKey"]   = KeyName(s.Current.PrefixKey);
            j["prefixCtrl"]  = s.Current.PrefixCtrl;
            j["prefixShift"] = s.Current.PrefixShift;
            j["prefixAlt"]   = s.Current.PrefixAlt;
        }
        root["bindings"][s.Id] = j;
    }

    // Atomic: a crash mid-write must not truncate the keybindings file (audit CPP-206).
    if (!AtomicFile::WriteJson(Path(), root))
        Log::Warn(std::string("Shortcuts: could not write '") + Path() + "'");
}

namespace {
// ShortcutInvalid: Ctrl or Alt (not both: that is AltGr on many layouts) + a letter or digit that no shortcut took this
// frame. Deliberately narrow, since a wrong "nothing here" is worse than a missing one: only with a main panel focused
// (the Script IDE, the Animator and floating windows have their own hard-wired keys), no mouse button or widget held, one
// key down, and never a chord bound to anything in any context (Ctrl+R outside the Asset Browser is still "something").
void PlayIfInvalidChord(const ImGuiIO& io) {
    if (io.KeyCtrl == io.KeyAlt || io.KeySuper) return;
    if (ImGui::IsAnyMouseDown() || ImGui::IsAnyItemActive()) return;
    ImGuiWindow* nav = GImGui->NavWindow ? GImGui->NavWindow->RootWindow : nullptr;
    if (nav) {
        static const char* const kPanels[] = {EditorPanels::Scene, EditorPanels::Game, EditorPanels::Hierarchy,
            EditorPanels::Inspector, EditorPanels::Assets, EditorPanels::Console, EditorPanels::GlassHierarchy,
            EditorPanels::GlassInspector, EditorPanels::GlassAssets, "##DockHost", "##Toolbar"};
        bool known = false;
        for (const char* name : kPanels) known |= nav == ImGui::FindWindowByName(name);
        if (!known) return;
    }
    ImGuiKey pressed = ImGuiKey_None;
    auto scan = [&](int first, int last) {
        for (int k = first; k <= last; ++k) {
            if (!ImGui::IsKeyPressed((ImGuiKey)k, false)) continue;
            if (pressed != ImGuiKey_None) return false; // two at once: a roll, not a chord
            pressed = (ImGuiKey)k;
        }
        return true;
    };
    if (!scan(ImGuiKey_A, ImGuiKey_Z) || !scan(ImGuiKey_0, ImGuiKey_9) || pressed == ImGuiKey_None) return;
    if (io.KeyCtrl && io.KeyShift && pressed == ImGuiKey_Z) return; // the hard-wired second Redo (EditorLayer)
    if (io.KeyAlt && pressed >= ImGuiKey_0 && pressed <= ImGuiKey_9) return; // vFavorites' Alt overlay pages by digit
    for (const auto& s : g_Table) {
        const Chord& c = s.Current;
        if ((c.Key == pressed || DigitSibling(c.Key) == pressed) && ModsMatch(io, c.Ctrl, c.Shift, c.Alt, c.Super)) return;
        if (c.HasPrefix() && c.PrefixKey == pressed && ModsMatch(io, c.PrefixCtrl, c.PrefixShift, c.PrefixAlt, false)) return;
    }
    EditorSound::Play(EditorSound::Event::ShortcutInvalid);
}
} // namespace

void BeginFrame(std::uint32_t contextMask) {
    ++g_Frame;
    g_ContextMask = contextMask;

    if (contextMask == 0) {
        g_PrefixActive = false;
        return;
    }

    const ImGuiIO& io = ImGui::GetIO();
    const double now = ImGui::GetTime();

    if (g_PrefixActive && (now - g_PrefixTime) > kChordTimeoutSeconds)
        g_PrefixActive = false;

    // Resolve completed chords first, so the key that completes a sequence isn't also
    // interpreted as the start of a new prefix this same frame.
    bool anyFired = false;
    for (auto& s : g_Table) {
        // A binding fires only when its own context bit is in the active mask. Global bindings
        // carry Ctx_Global, which BeginFrame's caller always includes.
        if (!(contextMask & s.Ctx)) continue;
        if (ChordFires(s.Current, io)) {
            g_Fired[s.Id] = g_Frame;
            anyFired = true;
        }
    }
    if (anyFired) g_PrefixActive = false;

    // Latch a new prefix: a bare press of some binding's prefix key (with its prefix mods and
    // no other non-modifier key this frame). Cheap scan over the distinct prefixes in use.
    if (!g_PrefixActive && !anyFired) {
        for (const auto& s : g_Table) {
            const Chord& c = s.Current;
            if (!c.HasPrefix()) continue;
            if (ImGui::IsKeyPressed(c.PrefixKey, false) &&
                ModsMatch(io, c.PrefixCtrl, c.PrefixShift, c.PrefixAlt, false)) {
                g_PrefixActive = true;
                g_PrefixKey = c.PrefixKey;
                g_PrefixCtrl = c.PrefixCtrl; g_PrefixShift = c.PrefixShift; g_PrefixAlt = c.PrefixAlt;
                g_PrefixTime = now;
                break;
            }
        }
    }
    // contextMask != 0 here: the keyboard is the shortcuts' (no text field, no game input, no popup).
    if (!anyFired && !g_PrefixActive) PlayIfInvalidChord(io);
}

bool Triggered(const char* id) {
    if (!id) return false;
    const auto it = g_Fired.find(id);
    return it != g_Fired.end() && it->second == g_Frame;
}

bool Held(const char* id, bool ignoreContext) {
    const Shortcut* s = Find(id);
    if (!s || !s->Current.IsBound() || s->Current.HasPrefix()) return false;
    if (!ignoreContext && !(g_ContextMask & s->Ctx)) return false;
    const Chord& c = s->Current;
    return ImGui::IsKeyDown(c.Key) && ModsMatch(ImGui::GetIO(), c.Ctrl, c.Shift, c.Alt, c.Super);
}

bool Pressed(const char* id) {
    const Shortcut* s = Find(id);
    if (!s || !s->Current.IsBound() || s->Current.HasPrefix()) return false;
    const Chord& c = s->Current;
    return KeyPressedInclSibling(c.Key) && ModsMatch(ImGui::GetIO(), c.Ctrl, c.Shift, c.Alt, c.Super);
}

// --- GLFW-input path (main loop, no ImGui frame) ------------------------------------------
namespace {
int GlfwKeyFromImGui(ImGuiKey k) {
    // #141 — the full ImGui -> GLFW inverse of imgui_impl_glfw's key table, so a binding to
    // punctuation, F13-F24, a keypad operator, etc. fires on this path too instead of silently
    // never triggering.
    if (k >= ImGuiKey_A && k <= ImGuiKey_Z)  return GLFW_KEY_A + (k - ImGuiKey_A);
    if (k >= ImGuiKey_0 && k <= ImGuiKey_9)  return GLFW_KEY_0 + (k - ImGuiKey_0);
    if (k >= ImGuiKey_Keypad0 && k <= ImGuiKey_Keypad9) return GLFW_KEY_KP_0 + (k - ImGuiKey_Keypad0);
    if (k >= ImGuiKey_F1 && k <= ImGuiKey_F24) return GLFW_KEY_F1 + (k - ImGuiKey_F1);
    switch (k) {
        case ImGuiKey_Space:          return GLFW_KEY_SPACE;
        case ImGuiKey_Enter:          return GLFW_KEY_ENTER;
        case ImGuiKey_Tab:            return GLFW_KEY_TAB;
        case ImGuiKey_Escape:         return GLFW_KEY_ESCAPE;
        case ImGuiKey_Backspace:      return GLFW_KEY_BACKSPACE;
        case ImGuiKey_Delete:         return GLFW_KEY_DELETE;
        case ImGuiKey_Insert:         return GLFW_KEY_INSERT;
        case ImGuiKey_Home:           return GLFW_KEY_HOME;
        case ImGuiKey_End:            return GLFW_KEY_END;
        case ImGuiKey_PageUp:         return GLFW_KEY_PAGE_UP;
        case ImGuiKey_PageDown:       return GLFW_KEY_PAGE_DOWN;
        case ImGuiKey_LeftArrow:      return GLFW_KEY_LEFT;
        case ImGuiKey_RightArrow:     return GLFW_KEY_RIGHT;
        case ImGuiKey_UpArrow:        return GLFW_KEY_UP;
        case ImGuiKey_DownArrow:      return GLFW_KEY_DOWN;
        case ImGuiKey_Apostrophe:     return GLFW_KEY_APOSTROPHE;
        case ImGuiKey_Comma:          return GLFW_KEY_COMMA;
        case ImGuiKey_Minus:          return GLFW_KEY_MINUS;
        case ImGuiKey_Period:         return GLFW_KEY_PERIOD;
        case ImGuiKey_Slash:          return GLFW_KEY_SLASH;
        case ImGuiKey_Semicolon:      return GLFW_KEY_SEMICOLON;
        case ImGuiKey_Equal:          return GLFW_KEY_EQUAL;
        case ImGuiKey_LeftBracket:    return GLFW_KEY_LEFT_BRACKET;
        case ImGuiKey_Backslash:      return GLFW_KEY_BACKSLASH;
        case ImGuiKey_RightBracket:   return GLFW_KEY_RIGHT_BRACKET;
        case ImGuiKey_GraveAccent:    return GLFW_KEY_GRAVE_ACCENT;
        case ImGuiKey_CapsLock:       return GLFW_KEY_CAPS_LOCK;
        case ImGuiKey_ScrollLock:     return GLFW_KEY_SCROLL_LOCK;
        case ImGuiKey_NumLock:        return GLFW_KEY_NUM_LOCK;
        case ImGuiKey_PrintScreen:    return GLFW_KEY_PRINT_SCREEN;
        case ImGuiKey_Pause:          return GLFW_KEY_PAUSE;
        case ImGuiKey_Menu:           return GLFW_KEY_MENU;
        case ImGuiKey_KeypadDecimal:  return GLFW_KEY_KP_DECIMAL;
        case ImGuiKey_KeypadDivide:   return GLFW_KEY_KP_DIVIDE;
        case ImGuiKey_KeypadMultiply: return GLFW_KEY_KP_MULTIPLY;
        case ImGuiKey_KeypadSubtract: return GLFW_KEY_KP_SUBTRACT;
        case ImGuiKey_KeypadAdd:      return GLFW_KEY_KP_ADD;
        case ImGuiKey_KeypadEnter:    return GLFW_KEY_KP_ENTER;
        case ImGuiKey_KeypadEqual:    return GLFW_KEY_KP_EQUAL;
        default:                      return -1;
    }
}
} // namespace

namespace {
bool GlfwChord(const char* id, bool held) {
    Shortcut* s = FindMut(id ? std::string_view(id) : std::string_view());
    if (!s || !s->Current.IsBound()) return false;
    const Chord& c = s->Current; // sequences never reach this path; the prefix half is ignored
    const int gk = GlfwKeyFromImGui(c.Key);
    if (gk < 0 || !(held ? Input::IsKeyDown(gk) : Input::IsKeyPressed(gk))) return false;
    const bool ctrl  = Input::IsKeyDown(GLFW_KEY_LEFT_CONTROL) || Input::IsKeyDown(GLFW_KEY_RIGHT_CONTROL);
    const bool shift = Input::IsKeyDown(GLFW_KEY_LEFT_SHIFT)   || Input::IsKeyDown(GLFW_KEY_RIGHT_SHIFT);
    const bool alt   = Input::IsKeyDown(GLFW_KEY_LEFT_ALT)     || Input::IsKeyDown(GLFW_KEY_RIGHT_ALT);
    const bool super = Input::IsKeyDown(GLFW_KEY_LEFT_SUPER)   || Input::IsKeyDown(GLFW_KEY_RIGHT_SUPER); // #141
    return ctrl == c.Ctrl && shift == c.Shift && alt == c.Alt && super == c.Super;
}
} // namespace

bool TriggeredGlfw(const char* id) { return GlfwChord(id, false); }
bool HeldGlfw(const char* id) { return GlfwChord(id, true); }

bool GlfwCanTrigger(const Chord& c) {
    return !c.HasPrefix() && (!c.IsBound() || GlfwKeyFromImGui(c.Key) >= 0);
}

} // namespace Shortcuts
