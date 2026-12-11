#pragma once
#include "../Renderer/Framebuffer.h"
#include <imgui.h>
#include <string>
#include <vector>

// What the stats overlay shows — filled in by whoever actually rendered the frame (main.cpp),
// kept as plain data here so GameViewPanel doesn't need to know about EditorLayer::RenderStats
// or the Profiler.
struct GameViewStats {
    int FPS = 0;
    float FrameMs = 0.0f;
    int DrawCalls = 0;
    int Triangles = 0;
    int Vertices = 0;
    // Where the frame was rendered from — so a screenshot says exactly where the camera was and
    // what it was looking at (yaw/pitch in degrees, same convention as Camera: yaw -90 = -Z).
    float CamPos[3] = {0.0f, 0.0f, 0.0f};
    float CamYaw = 0.0f;
    float CamPitch = 0.0f;
};

// The player's crosshair over the running game (Play, the player's own view): a small dot; when it is on something
// Interact works on, ringed, with the key and what it does under it ("E  Pick up Volkov-74U").
struct GameHud {
    bool Crosshair = false;
    bool OnSomething = false;
    std::string Prompt;
    float Blink = 0.0f; // the view switch's blink: 0 the eyes open .. 1 shut (PlayerCameraRig::Blink)
};

// Unity-style Game View: a dockable panel showing the scene rendered to fill the panel, with a
// stats overlay. Deliberately knows nothing about World/Camera/Player/Window/GLFW — main.cpp owns
// rendering the scene into this panel's Framebuffer (see GetFramebuffer()/ComputeTargetSize()).
class GameViewPanel {
public:
    // Draws the "Game" ImGui window: toolbar + the letterboxed framebuffer image. Call once per
    // frame (editor mode only — there's no ImGui content in Play Mode), after the framebuffer
    // has already been re-rendered for this frame. `stats` is optional (nullptr hides the
    // overlay regardless of the toggle) — pass it only when the framebuffer was actually
    // refreshed this frame, so the numbers shown are never stale. `isOsFullscreen` is unused.
    // `playing` / `inputEngaged` drive the in-panel play affordances: while the game is
    // running but the player hasn't clicked in yet, a "Click to control / Esc to release"
    // hint is drawn over the view and a left-click inside it is latched (see
    // ConsumeEngageClick) so main.cpp can lock the cursor to the game.
    // `noSceneCamera` (editing only): the scene has no Camera entity, so the view below is the
    // editor camera's — a hint says so, distinguishing it from a render failure (#36 B10).
    void RenderUI(const GameViewStats* stats, bool isOsFullscreen, bool playing, bool inputEngaged,
                  bool noSceneCamera = false);

    // The unified viewport (EditorLayer's Scene panel in Game mode): the same letterboxed view,
    // stats and click-to-engage, drawn into the CURRENT window at [pos, pos + size] instead of
    // this panel's own window, at `alpha` (the Scene -> Game dissolve). Uses the play state handed
    // over by SetFrameState. Counts as the Game view being visible for IsVisible() and sizes the
    // next framebuffer render to `size`.
    void RenderEmbedded(ImVec2 pos, ImVec2 size, float alpha);
    // main.cpp, once per frame after the game render: what RenderEmbedded draws next (it runs
    // inside the editor's own Draw, before this frame's game render).
    void SetFrameState(const GameViewStats& stats, bool playing, bool inputEngaged, bool noSceneCamera) {
        m_FrameStats = stats; m_FramePlaying = playing; m_FrameInputEngaged = inputEngaged; m_FrameNoSceneCamera = noSceneCamera;
    }
    // main.cpp, each frame: the crosshair the view draws over the running game (RenderUI and RenderEmbedded).
    void SetHud(const GameHud& hud) { m_Hud = hud; }
    // The crosshair and prompt centred on [pos, pos + size] (the game's image; the whole window in maximized play).
    static void DrawHud(ImDrawList* dl, ImVec2 pos, ImVec2 size, const GameHud& hud);
    // The Game view's controls (the Game panel's toolbar; the viewport header in Game mode): the stats toggle.
    void DrawAspectControl();

    // True exactly once, the frame the user left-clicked inside the running Game view while
    // it wasn't yet controlling input — main.cpp turns that into "capture mouse/keyboard".
    bool ConsumeEngageClick() { bool v = m_EngageClickPending; m_EngageClickPending = false; return v; }

    // --perf-bench only: render at exactly w x h this run, letterboxed in the panel (0 x 0 = fill
    // the panel, the default). Not written to the prefs.
    void SetFixedResolution(int w, int h) { m_FixedW = w; m_FixedH = h; }
    bool HasFixedResolution() const { return m_FixedW > 0 && m_FixedH > 0; }

    // The framebuffer pixel dimensions for the space actually available this frame (the Game panel's own content region while editing — see
    // GetLastAvailableRegion() — or the window's client size while a locked-aspect Play Mode is
    // blitting straight to the backbuffer). Always returns at least 1x1.
    void ComputeTargetSize(ImVec2 available, int& outWidth, int& outHeight) const;

    // The Game panel's own content-region size as of the LAST frame it was drawn (zero before
    // the first draw). One-frame-stale by construction: this frame's framebuffer render has to
    // happen before RenderUI (so the texture it displays is ready), but RenderUI is the only
    // place that knows the panel's actual size (only known once ImGui::Begin has run) — using
    // last frame's size instead of blocking on this frame's is the standard, imperceptible
    // resolution for that ordering problem.
    ImVec2 GetLastAvailableRegion() const { return m_LastAvailableRegion; }

    // Screen-space rect of the rendered game image (inside the letterbox) as of the last
    // RenderUI call; zero size before the first draw or when the panel is too small to draw
    // into. Lets an overlay (the viewport Stop/Fullscreen control) anchor to the game view.
    ImVec2 GetViewImagePos() const { return m_ViewImagePos; }
    ImVec2 GetViewImageSize() const { return m_ViewImageSize; }

    // True when the Game tab was the visible one (not a background dock tab) as of the last
    // RenderUI call - the equivalent of EditorLayer::IsSceneViewportVisible() (#172), so the
    // offscreen Game render can be skipped when the Scene tab has focus instead. One-frame-stale
    // by the same construction as GetLastAvailableRegion() above: this frame's render (main.cpp)
    // has to run before RenderUI does, so it reads whichever tab was active last frame.
    bool IsVisible() const { return m_Visible; }

    Framebuffer& GetFramebuffer() { return m_Framebuffer; }
    bool IsWindowOpen() const { return m_WindowOpen; }
    // Window > Game menu entry (#4 item 5) — the tab's own X sets m_WindowOpen false with no way
    // back; this is that way back (and an explicit close to match, for symmetry).
    void SetWindowOpen(bool open) { m_WindowOpen = open; }
    // main.cpp skips RenderUI entirely while closed (#69 QA — see its call site), so nothing else
    // resets IsVisible()/the view rect back to "not shown" on its own; this is that reset.
    void NotifyClosed() { m_Visible = false; m_LastAvailableRegion = ImVec2(0.0f, 0.0f); m_ViewImageSize = ImVec2(0.0f, 0.0f); }

private:
    Framebuffer m_Framebuffer;
    int m_FixedW = 0, m_FixedH = 0; // SetFixedResolution
    ImVec2 m_LastAvailableRegion{0.0f, 0.0f};
    ImVec2 m_ViewImagePos{0.0f, 0.0f};
    ImVec2 m_ViewImageSize{0.0f, 0.0f};
    bool m_Visible = true; // see IsVisible()

    bool m_WindowOpen = false; // popped out into its own window (Window > Game); otherwise it lives in the viewport
    bool m_EngageClickPending = false;
    bool m_ViewHovered = false;

    // The play state RenderEmbedded draws with (SetFrameState).
    GameViewStats m_FrameStats{};
    bool m_FramePlaying = false, m_FrameInputEngaged = false, m_FrameNoSceneCamera = false;
    GameHud m_Hud;
    // The image, letterbox, engage click and stats overlay, laid out in
    // [containerStart, containerStart + avail] of the current window (RenderUI and RenderEmbedded).
    void DrawView(ImVec2 containerStart, ImVec2 avail, float alpha, const GameViewStats* stats, bool playing,
                  bool inputEngaged, bool noSceneCamera);
    // The stats overlay's FPS, held so it changes only on a real change (not the frame-to-frame jitter).
    int    m_ShownFps = -1;
    double m_ShownFpsAt = 0.0;
};
