#include "GameViewPanel.h"
#include "EditorTheme.h"
#include "EditorPanels.h"
#include "EditorUIHelpers.h"
#include "EditorUIPrimitives.h"
#include "EditorSettings.h"
#include <IconsFontAwesome6.h>
#include <imgui_internal.h> // ImRect, FindWindowByName (the action bar's rect)
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace {
// The largest rect of `targetAspect` (width / height) centred in `container`; <= 0 fills it.
struct LetterboxRect { ImVec2 Offset, Size; };
LetterboxRect CalculateLetterboxRect(ImVec2 container, float targetAspect) {
    if (targetAspect <= 0.0f || container.x <= 0.0f || container.y <= 0.0f) return {ImVec2(0.0f, 0.0f), container};
    ImVec2 size;
    if (container.x / container.y > targetAspect) { size.y = container.y; size.x = size.y * targetAspect; } // pillarbox
    else { size.x = container.x; size.y = size.x / targetAspect; }                                        // letterbox
    return {ImVec2((container.x - size.x) * 0.5f, (container.y - size.y) * 0.5f), size};
}
} // namespace

void GameViewPanel::ComputeTargetSize(ImVec2 available, int& outWidth, int& outHeight) const {
    outWidth = HasFixedResolution() ? m_FixedW : (int)available.x;
    outHeight = HasFixedResolution() ? m_FixedH : (int)available.y;
    outWidth = std::max(outWidth, 1);
    outHeight = std::max(outHeight, 1);
}

void GameViewPanel::DrawAspectControl() {
    const float h = ImGui::GetFrameHeight();
    // #140 — the Game view's own stats overlay had no toggle anywhere (the toolbar Stats button
    // drives the Scene-side Statistics panel), so it could never be turned off.
    {
        bool showStats = EditorSettings::Get().GameViewShowStats;
        ImGui::PushStyleColor(ImGuiCol_Button, EditorUIPrimitives::kHudPlateColor);
        ImGui::PushStyleColor(ImGuiCol_Text, showStats ? EditorTheme::U32(EditorTheme::Accent)
                                                        : EditorTheme::U32(EditorTheme::Secondary));
        if (ImGui::Button(ICON_FA_CHART_SIMPLE "##gvstats", ImVec2(h, h))) {
            EditorSettings::Get().GameViewShowStats = !showStats;
            EditorSettings::Save();
        }
        ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered()) EditorUI::SetTooltip(showStats ? "Hide the Game view stats overlay"
                                                                   : "Show the Game view stats overlay");
    }
}

void GameViewPanel::RenderUI(const GameViewStats* stats, bool /*isOsFullscreen*/, bool playing, bool inputEngaged,
                            bool noSceneCamera) {
    m_ViewHovered = false;

    // NoFocusOnAppearing: Game goes unsubmitted for the whole duration of Play Mode, which makes
    // it "just activated by user" the instant it's Begin()'d again after Stop - without this
    // flag, ImGui auto-focuses it purely for having reappeared, which a separate docking code
    // path then reads to force it back to being the active tab over Scene every single time,
    // regardless of anything EditorLayer explicitly requests afterward. See EditorLayer's
    // matching flag on "Scene" for the full explanation (found in ImGui's own source, not
    // guessed) - both windows need it, since either one's auto-focus alone can win this fight.
    m_Visible = ImGui::Begin(EditorPanels::Game, &m_WindowOpen, ImGuiWindowFlags_NoFocusOnAppearing);
    if (!m_Visible) {
        m_LastAvailableRegion = ImVec2(0.0f, 0.0f);
        m_ViewImageSize = ImVec2(0.0f, 0.0f);
        ImGui::End();
        return;
    }

    // #29 — a real toolbar row (in normal ImGui layout flow, like the Asset Browser's own
    // toolbar strip) instead of the aspect/resolution control floating as a bottom-left overlay
    // on top of the rendered image. The control's own styling/popup is unchanged; only where it's
    // drawn from moved.
    ImGui::BeginChild("##GameToolbar", ImVec2(0.0f, ImGui::GetFrameHeight()), ImGuiChildFlags_None,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    DrawAspectControl();
    ImGui::EndChild();

    ImVec2 avail = ImGui::GetContentRegionAvail();
    DrawView(ImGui::GetCursorScreenPos(), avail, 1.0f, stats, playing, inputEngaged, noSceneCamera);

    ImGui::End();
}

void GameViewPanel::DrawView(ImVec2 containerStart, ImVec2 avail, float alpha, const GameViewStats* stats, bool playing,
                             bool inputEngaged, bool noSceneCamera) {
    m_LastAvailableRegion = avail;
    m_ViewImageSize = ImVec2(0.0f, 0.0f);

    if (avail.x > 1.0f && avail.y > 1.0f && m_Framebuffer.IsValid()) {
        const float targetAspect = HasFixedResolution() ? (float)m_FixedW / (float)m_FixedH : -1.0f;
        const LetterboxRect rect = CalculateLetterboxRect(avail, targetAspect);

        ImDrawList* dl = ImGui::GetWindowDrawList();
        // Explicit black bars rather than leaving the panel's own background showing through -
        // reads as an intentional letterbox/pillarbox instead of an unrendered gap.
        dl->AddRectFilled(containerStart, ImVec2(containerStart.x + avail.x, containerStart.y + avail.y), IM_COL32(0, 0, 0, (int)(255.0f * alpha)));

        const ImVec2 imagePos(containerStart.x + rect.Offset.x, containerStart.y + rect.Offset.y);
        m_ViewImagePos = imagePos;
        m_ViewImageSize = rect.Size;
        ImGui::SetCursorScreenPos(imagePos);
        // OpenGL textures are bottom-left origin and ImGui::Image expects top-left, so v runs 1 -> 0.
        ImGui::ImageWithBg((ImTextureID)(intptr_t)m_Framebuffer.ColorTexture(), rect.Size, ImVec2(0.0f, 1.0f), ImVec2(1.0f, 0.0f),
                           ImVec4(0.0f, 0.0f, 0.0f, 0.0f), ImVec4(1.0f, 1.0f, 1.0f, alpha));
        m_ViewHovered = ImGui::IsItemHovered();
        // #54 — used to sample the rendered image's luminance behind the top-left and bottom
        // overlays (throttled ~10 Hz, eased) and steer them between light-on-dark and
        // dark-on-light. Fixed opaque plates + fixed light text are legible over anything.

        // In-panel play: first click inside the running view captures mouse/keyboard for the
        // game. (Esc releases — handled in main.cpp.)
        if (alpha < 1.0f) {
            // Mid-dissolve: the view isn't interactive yet.
        } else if (playing && !inputEngaged) {
            if (m_ViewHovered && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
                m_EngageClickPending = true;
            }
        } else if (!playing && noSceneCamera) {
            const char* hint = "No Camera in scene - previewing the editor view. Create " ICON_FA_ANGLE_RIGHT " Camera to place one.";
            ImVec2 ts = ImGui::CalcTextSize(hint);
            ImVec2 anchor(imagePos.x + (rect.Size.x - ts.x) * 0.5f,
                          imagePos.y + rect.Size.y - ts.y - 14.0f);
            EditorUIPrimitives::DrawHudPlate(dl, ImVec2(anchor.x - 10.0f, anchor.y - 6.0f),
                              ImVec2(anchor.x + ts.x + 10.0f, anchor.y + ts.y + 6.0f), 4.0f);
            dl->AddText(anchor, EditorUIPrimitives::kHudTextColor, hint);
        }
        if (playing && alpha >= 1.0f) DrawHud(dl, imagePos, rect.Size, m_Hud);
        // (The persistent "Esc to release the cursor" banner was removed — that binding now
        // lives in Preferences ▸ Shortcuts like every other key.)

        if (EditorSettings::Get().GameViewShowStats && stats && alpha >= 1.0f) {
            ImVec2 statsPos(imagePos.x + 8.0f, imagePos.y + 8.0f);
            char buf[320];
            // The FPS is a held value: it moves on a change of 2 or more, or after a second, so the
            // readout doesn't churn on frame-to-frame jitter.
            const double now = ImGui::GetTime();
            if (m_ShownFps < 0 || std::abs(stats->FPS - m_ShownFps) >= 2 || (stats->FPS != m_ShownFps && now - m_ShownFpsAt > 1.0)) {
                m_ShownFps = stats->FPS;
                m_ShownFpsAt = now;
            }
            char fpsTail[48];
            snprintf(fpsTail, sizeof(fpsTail), " FPS (%.2f ms)", stats->FrameMs);
            snprintf(buf, sizeof(buf), "%d%s\n%d draw calls\n%d tris / %d verts\n"
                     "cam (%.2f, %.2f, %.2f)\nyaw %.1f  pitch %.1f",
                m_ShownFps, fpsTail, stats->DrawCalls, stats->Triangles, stats->Vertices,
                stats->CamPos[0], stats->CamPos[1], stats->CamPos[2], stats->CamYaw, stats->CamPitch);
            ImVec2 textSize = ImGui::CalcTextSize(buf);
            // The floating action bar (EditorLayer::DrawViewportActionBar) is centred along the
            // image's top edge; in a Game panel narrower than about twice its width it reached
            // over this plate and covered the end of the FPS line. Drop below it then. Its rect
            // is last frame's, which is where it is drawn again this frame.
            if (ImGuiWindow* bar = ImGui::FindWindowByName("##ViewportActionBar");
                bar && bar->WasActive && !bar->Hidden) {
                const ImRect plate(statsPos, ImVec2(statsPos.x + textSize.x + 12.0f, statsPos.y + textSize.y + 8.0f));
                if (plate.Overlaps(bar->Rect())) statsPos.y = bar->Rect().Max.y + 6.0f;
            }
            EditorUIPrimitives::DrawHudPlate(dl, statsPos,
                ImVec2(statsPos.x + textSize.x + 12.0f, statsPos.y + textSize.y + 8.0f), 3.0f);
            dl->AddText(ImVec2(statsPos.x + 6.0f, statsPos.y + 4.0f), EditorUIPrimitives::kHudTextColor, buf);
        }

        ImGui::SetCursorScreenPos(ImVec2(containerStart.x, containerStart.y + avail.y));
        // Submit a zero-size item so ImGui registers the extended content bounds - without a
        // trailing item after SetCursorScreenPos() its error-recovery check flags this as a bug.
        ImGui::Dummy(ImVec2(0.0f, 0.0f));
    }

}

void GameViewPanel::DrawHud(ImDrawList* dl, ImVec2 pos, ImVec2 size, const GameHud& hud) {
    if (!dl || size.x < 8.0f || size.y < 8.0f) return;
    // The blink: two lids, curved like an eye's (closing first at the middle), a soft edge into the view, the view dimmed
    // under them; shut, they meet and it is black.
    if (hud.Blink > 0.0f) {
        const float b = std::clamp(hud.Blink, 0.0f, 1.0f);
        const ImVec2 mx(pos.x + size.x, pos.y + size.y);
        dl->PushClipRect(pos, mx, true);
        dl->AddRectFilled(pos, mx, IM_COL32(0, 0, 0, (int)(110.0f * b)));
        const float soft = size.y * 0.16f;
        constexpr int kStrips = 48;
        const float w = size.x / kStrips;
        for (int i = 0; i < kStrips; ++i) {
            const float x0 = pos.x + w * i, x1 = x0 + w + 1.0f;
            const float u = (i + 0.5f) / kStrips * 2.0f - 1.0f;              // -1 .. 1 across
            const float reach = size.y * 0.5f * b * (1.0f + 0.12f * (1.0f - u * u)) + soft * b; // further at the middle
            const float top = pos.y + reach, bottom = mx.y - reach;
            const ImU32 black = IM_COL32(0, 0, 0, 255), clear = IM_COL32(0, 0, 0, 0);
            dl->AddRectFilled(ImVec2(x0, pos.y), ImVec2(x1, top - soft), black);
            dl->AddRectFilledMultiColor(ImVec2(x0, top - soft), ImVec2(x1, top), black, black, clear, clear);
            dl->AddRectFilled(ImVec2(x0, bottom + soft), ImVec2(x1, mx.y), black);
            dl->AddRectFilledMultiColor(ImVec2(x0, bottom), ImVec2(x1, bottom + soft), clear, clear, black, black);
        }
        dl->PopClipRect();
    }
    if (!hud.Crosshair || hud.Blink > 0.25f) return;
    // Sized to the image (a 1080-line view: a 4 px dot), so it reads the same in a small panel and full screen.
    const float s = std::clamp(size.y / 1080.0f, 0.6f, 2.5f);
    const ImVec2 c(std::floor(pos.x + size.x * 0.5f) + 0.5f, std::floor(pos.y + size.y * 0.5f) + 0.5f);
    // A light dot in a dark rim: seen on snow and in the dark.
    dl->AddCircleFilled(c, 3.2f * s, IM_COL32(0, 0, 0, 120), 16);
    dl->AddCircleFilled(c, 2.0f * s, IM_COL32(255, 255, 255, hud.OnSomething ? 255 : 210), 16);
    if (!hud.OnSomething) return;
    dl->AddCircle(c, 10.0f * s, IM_COL32(0, 0, 0, 110), 32, 3.0f * s);
    dl->AddCircle(c, 10.0f * s, IM_COL32(255, 255, 255, 230), 32, 1.5f * s);
    if (hud.Prompt.empty()) return;
    const ImVec2 ts = ImGui::CalcTextSize(hud.Prompt.c_str());
    const ImVec2 at(std::floor(c.x - ts.x * 0.5f), std::floor(c.y + 22.0f * s));
    EditorUIPrimitives::DrawHudPlate(dl, ImVec2(at.x - 8.0f, at.y - 4.0f), ImVec2(at.x + ts.x + 8.0f, at.y + ts.y + 4.0f), 4.0f);
    dl->AddText(at, EditorUIPrimitives::kHudTextColor, hud.Prompt.c_str());
}

void GameViewPanel::RenderEmbedded(ImVec2 pos, ImVec2 size, float alpha) {
    m_ViewHovered = false;
    m_Visible = true;
    ImGui::SetCursorScreenPos(pos);
    DrawView(pos, size, std::clamp(alpha, 0.0f, 1.0f), &m_FrameStats, m_FramePlaying, m_FrameInputEngaged, m_FrameNoSceneCamera);
}
