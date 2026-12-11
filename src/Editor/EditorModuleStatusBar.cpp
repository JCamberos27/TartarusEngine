// The window-wide status bar under the dock space (Unity / Unreal / VS Code), living inside
// TartarusEditor.dll so its code hot-reloads while the editor stays open (Phase 7c): the latest log
// message on the left (click: the Console), and on the right the active tool, the selection, the
// scene, the frame readout and the build config. Each segment that does something is clickable.
//
// Everything it shows arrives in EditorModuleStatusBarState (EditorModuleAPI.h); a click goes back
// through StatusBarAction, and the log line through the Log callbacks. The little state it keeps
// itself (how long the latest log line has been up, the hitch warning's settle time) is purely
// cosmetic and simply restarts after a reload.

#include "EditorModuleAPI.h"
#include "EditorTheme.h"
#include "EditorUIPrimitives.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <IconsFontAwesome6.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace EditorModuleStatusBar {

namespace {

std::string Compact(int n) {
    char b[32];
    if (n >= 1000000) { std::snprintf(b, sizeof(b), "%.1fM", n / 1e6); return b; }
    if (n >= 1000)    { std::snprintf(b, sizeof(b), "%.1fk", n / 1e3); return b; }
    return std::to_string(n);
}

} // namespace

void Draw(const EditorModuleHostAPI& host) {
    if (!host.GetStatusBarState) return;
    EditorModuleStatusBarState st;
    host.GetStatusBarState(&st);
    const int ww = (int)st.WindowW, wh = (int)st.WindowH;
    const float barH = st.BarH;
    if (ww <= 0 || wh <= 0) return;

    const float fps = st.SmoothedMs > 0.0001f ? 1000.0f / st.SmoothedMs : 0.0f;

    ImGui::SetNextWindowPos(ImVec2(0.0f, (float)wh - barH), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2((float)ww, barH), ImGuiCond_Always);
    ImGui::SetNextWindowViewport(ImGui::GetMainViewport()->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, EditorTheme::Base);
    const bool open = ImGui::Begin("##StatusBar", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
    if (!open) { ImGui::End(); return; }

    auto tip = [&](const char* text) { if (host.SetTooltip) host.SetTooltip(text); };

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 wpos = ImGui::GetWindowPos();
    dl->AddLine(ImVec2(wpos.x, wpos.y + 0.5f), ImVec2(wpos.x + (float)ww, wpos.y + 0.5f),
                EditorTheme::U32(EditorTheme::Hairline));

    EditorTheme::PushMono();
    const float textH = ImGui::GetFontSize();
    const float textY = wpos.y + std::floor((barH - textH) * 0.5f);
    const float padX = EditorTheme::Px(10.0f);
    const float gap = EditorTheme::Px(14.0f);

    // One clickable run of text. Returns true when clicked.
    auto segment = [&](float x, const char* text, ImVec4 col, const char* tipText, const char* id) -> bool {
        const ImVec2 sz = ImGui::CalcTextSize(text);
        ImGui::SetCursorScreenPos(ImVec2(x - EditorTheme::Px(4.0f), wpos.y));
        ImGui::PushID(id);
        const bool clicked = ImGui::InvisibleButton("##seg", ImVec2(sz.x + EditorTheme::Px(8.0f), barH));
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        if (hovered && tipText) {
            dl->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                              EditorTheme::U32(EditorUIPrimitives::FlatHover()));
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            tip(tipText);
        }
        dl->AddText(ImVec2(x, textY), EditorTheme::U32(hovered && tipText ? EditorTheme::Text : col), text);
        return clicked && tipText;
    };

    // --- right cluster, laid out right to left --------------------------------------------------
    struct Seg { std::string Text; ImVec4 Color; const char* Tip; int Action; };
    std::vector<Seg> segs;
    // Release says nothing: the build label is only news when it isn't the normal one.
    if (st.BuildWarning[0]) segs.push_back({st.BuildWarning, EditorTheme::Warning, "A Debug build: expect low frame rates", 0});
    {
        char b[96];
        std::snprintf(b, sizeof(b), "%s draws  %s tris", Compact(st.DrawCalls).c_str(), Compact(st.Triangles).c_str());
        segs.push_back({b, EditorTheme::Dim, "Open the Statistics panel", EditorModuleStatusBarAction_OpenStats});
        std::snprintf(b, sizeof(b), "%.0f fps  %.1f ms", fps, st.SmoothedMs);
        segs.push_back({b, EditorTheme::Secondary, "Open the Statistics panel", EditorModuleStatusBarAction_OpenStats});
        // Launching and opening a scene compile shaders and stream assets: those first seconds
        // always hitch, so the warning waits until the scene has settled.
        static std::string s_HitchScene = st.ScenePath;
        static double s_SettledAt = 5.0;
        if (s_HitchScene != st.ScenePath) { s_HitchScene = st.ScenePath; s_SettledAt = ImGui::GetTime() + 5.0; }
        if (st.WorstFrameMs > 33.0f && ImGui::GetTime() >= s_SettledAt) {
            // A hitch (one frame over 33 ms) stays visible while it's in the recent history; the
            // smoothed figure hides it.
            std::snprintf(b, sizeof(b), "hitch %.0f ms", st.WorstFrameMs);
            static std::string s_HitchTip;
            s_HitchTip = "The slowest recent frame";
            s_HitchTip += st.HitchBreakdown[0] ? std::string(", its slowest parts:") + st.HitchBreakdown : std::string(".");
            s_HitchTip += "\n\nClick to open the Statistics panel.";
            segs.push_back({b, EditorTheme::Warning, s_HitchTip.c_str(), EditorModuleStatusBarAction_OpenStats});
        }
    }
    {
        std::string sceneName = std::filesystem::path(st.ScenePath).filename().string();
        if (sceneName.empty()) sceneName = "Untitled";
        if (st.Dirty) sceneName += " \xe2\x80\xa2"; // a dot: unsaved changes
        segs.push_back({sceneName, st.Dirty ? EditorTheme::Accent : EditorTheme::Secondary,
                        !st.ScenePath[0] ? "Untitled scene: save it to give it a file"
                                         : "Show the scene file in its folder", EditorModuleStatusBarAction_ShowSceneInFolder});
    }
    if (st.LockView)
        segs.push_back({ICON_FA_LOCK " following", EditorTheme::Accent, "Stop following the selection (Shift+F)", EditorModuleStatusBarAction_UnlockView});
    {
        char b[48];
        if (st.SelectedCount == 0) std::snprintf(b, sizeof(b), "nothing selected");
        else std::snprintf(b, sizeof(b), "%d selected", st.SelectedCount);
        segs.push_back({b, st.SelectedCount ? EditorTheme::Secondary : EditorTheme::Dim,
                        st.SelectedCount ? "Frame the selection (F)" : nullptr, EditorModuleStatusBarAction_FrameSelection});
    }
    {
        char b[48];
        std::snprintf(b, sizeof(b), "%s %s", st.HandTool ? ICON_FA_HAND : ICON_FA_UP_DOWN_LEFT_RIGHT, st.ToolName);
        segs.push_back({b, EditorTheme::Secondary,
                        st.HandTool ? "Back to the last transform tool (Q)" : "Hand tool: drag to pan the view (Q)",
                        EditorModuleStatusBarAction_ToggleHandTool});
    }

    float x = (float)ww - padX;
    float leftLimit = x;
    int clickedAction = 0;
    for (size_t i = 0; i < segs.size(); ++i) {
        const float w = ImGui::CalcTextSize(segs[i].Text.c_str()).x;
        x -= w;
        char id[16]; std::snprintf(id, sizeof(id), "s%zu", i);
        if (segment(x, segs[i].Text.c_str(), segs[i].Color, segs[i].Tip, id)) clickedAction = segs[i].Action;
        leftLimit = x;
        x -= gap;
        if (i + 1 < segs.size()) {
            // A short tick between segments.
            const float tx = std::floor(x + gap * 0.5f) + 0.5f;
            dl->AddLine(ImVec2(tx, wpos.y + barH * 0.3f), ImVec2(tx, wpos.y + barH * 0.7f),
                        EditorTheme::U32(EditorTheme::Strong));
        }
    }
    if (clickedAction > 0 && host.StatusBarAction) host.StatusBarAction(clickedAction);

    // --- progress: a module rebuild or an asset import in flight ---------------------------------
    // A mono label plus a thin bar (track Hairline, fill Accent, like the launcher's loading bar),
    // just left of the right cluster; hidden when idle. A module rebuild wins over an import; an
    // indeterminate bar runs a segment across the track.
    if (st.Rebuilding || st.ImportActive) {
        int total = st.ImportTotal;
        const int done = std::max(0, total - st.ImportPending);
        char label[64];
        if (st.Rebuilding) { std::snprintf(label, sizeof(label), "Rebuilding modules..."); total = 0; }
        else if (total > 0) std::snprintf(label, sizeof(label), "Importing %d/%d", std::min(done + 1, total), total);
        else std::snprintf(label, sizeof(label), "Importing...");
        const float labelW = ImGui::CalcTextSize(label).x;
        const float barW = EditorTheme::Px(90.0f);
        const float barH2 = EditorTheme::Px(3.0f);
        const float inner = EditorTheme::Px(8.0f);
        // A determinate bar reads its percentage beside it.
        const float pctW = total > 0 ? inner + ImGui::CalcTextSize("100%").x : 0.0f;
        const float x0 = leftLimit - gap * 1.5f - (labelW + inner + barW + pctW);
        dl->AddText(ImVec2(x0, textY), EditorTheme::U32(EditorTheme::Secondary), label);
        const float bx = x0 + labelW + inner;
        const float by = wpos.y + std::floor((barH - barH2) * 0.5f);
        dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + barW, by + barH2), EditorTheme::U32(EditorTheme::Hairline));
        if (total > 0) {
            const float f = std::clamp((float)done / (float)total, 0.0f, 1.0f);
            dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + barW * f, by + barH2), EditorTheme::U32(EditorTheme::Accent));
            char pct[8];
            std::snprintf(pct, sizeof(pct), "%d%%", (int)(f * 100.0f + 0.5f));
            dl->AddText(ImVec2(bx + barW + inner, textY), EditorTheme::U32(EditorTheme::Secondary), pct);
        } else {
            // Indeterminate: an accent segment running across the track.
            const float t = (float)std::fmod(ImGui::GetTime() * 0.8, 1.0);
            const float segW = barW * 0.3f;
            const float sx = bx - segW + (barW + segW) * t;
            dl->PushClipRect(ImVec2(bx, by), ImVec2(bx + barW, by + barH2), true);
            dl->AddRectFilled(ImVec2(sx, by), ImVec2(sx + segW, by + barH2),
                              EditorTheme::U32(EditorTheme::Accent), barH2 * 0.5f);
            dl->PopClipRect();
        }
        leftLimit = x0;
    }

    // --- left: the latest log message -----------------------------------------------------------
    // An Info line shows for a few seconds and fades; a warning or error stays for half a minute.
    // Either way the bar goes quiet once the news is old - the Console keeps the full history.
    const int entryCount = host.LogEntryCount ? host.LogEntryCount() : 0;
    int level = 0, repeat = 0;
    const char* message = nullptr;
    const char* time = nullptr;
    const bool haveEntry = entryCount > 0 && host.LogGetEntry &&
                           host.LogGetEntry(entryCount - 1, &level, &message, &time, &repeat) && message;
    static unsigned long long s_LogSeq = 0;
    static int s_LogRepeat = 0;
    static double s_LogAt = -1000.0;
    if (haveEntry) {
        const unsigned long long seq = host.LogGetEntrySeq ? host.LogGetEntrySeq(entryCount - 1) : 0ull;
        if (seq != s_LogSeq || repeat != s_LogRepeat) {
            s_LogSeq = seq; // a new entry, or the same message collapsing again
            s_LogRepeat = repeat;
            s_LogAt = ImGui::GetTime();
        }
    }
    float logAlpha = 0.0f;
    if (haveEntry) {
        const bool loud = level != EditorModuleLogLevel_Info;
        const double hold = loud ? 30.0 : 5.0, fade = 1.0;
        const double age = ImGui::GetTime() - s_LogAt;
        logAlpha = age < hold ? 1.0f : (float)std::clamp(1.0 - (age - hold) / fade, 0.0, 1.0);
    }
    if (haveEntry && logAlpha > 0.0f) {
        const ImVec4 col = EditorTheme::WithAlpha(level == EditorModuleLogLevel_Error ? EditorTheme::Danger
                         : level == EditorModuleLogLevel_Warning ? EditorTheme::Warning : EditorTheme::Secondary, logAlpha);
        const char* icon = level == EditorModuleLogLevel_Error ? ICON_FA_CIRCLE_XMARK
                         : level == EditorModuleLogLevel_Warning ? ICON_FA_TRIANGLE_EXCLAMATION : ICON_FA_CIRCLE_INFO;
        std::string line = message;
        if (const size_t nl = line.find('\n'); nl != std::string::npos) line.resize(nl);
        const float maxW = leftLimit - gap * 2.0f - padX;
        if (maxW > EditorTheme::Px(60.0f)) {
            const ImVec2 mn(wpos.x, wpos.y), mx(wpos.x + padX + maxW, wpos.y + barH);
            ImGui::SetCursorScreenPos(mn);
            const bool clicked = ImGui::InvisibleButton("##lastlog", ImVec2(mx.x - mn.x, barH));
            const bool hovered = ImGui::IsItemHovered();
            if (hovered) {
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                tip((std::string(message) + "\n\nClick to open the Console.").c_str());
            }
            if (clicked) {
                if (host.ConsoleState) host.ConsoleState()->Visible = true;
                if (ImGuiWindow* w = ImGui::FindWindowByName(ICON_FA_TERMINAL "  Console###Console")) ImGui::FocusWindow(w);
            }
            dl->PushClipRect(mn, mx, true);
            dl->AddText(ImVec2(wpos.x + padX, textY), EditorTheme::U32(col), icon);
            const float ix = wpos.x + padX + ImGui::CalcTextSize(icon).x + EditorTheme::Px(7.0f);
            dl->AddText(ImVec2(ix, textY), EditorTheme::U32(hovered ? EditorTheme::Text : col), line.c_str());
            if (hovered) s_LogAt = std::max(s_LogAt, ImGui::GetTime() - 1.0); // hold it while it's being read
            dl->PopClipRect();
        }
    }
    EditorTheme::PopFont();
    ImGui::End();
}

} // namespace EditorModuleStatusBar
