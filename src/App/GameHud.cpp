#include "App/GameHud.h"

#include <algorithm>
#include <cmath>

namespace {
// The prompt's plate: the editor's HUD plate (EditorUIPrimitives::DrawHudPlate), drawn without the editor.
constexpr ImU32 kPlateColor = IM_COL32(0x00, 0x00, 0x00, 219);
constexpr ImU32 kPlateEdge = IM_COL32(0x24, 0x24, 0x24, 255);
constexpr ImU32 kTextColor = IM_COL32(0xE6, 0xE8, 0xE6, 255);
} // namespace

void DrawGameHud(ImDrawList* dl, ImVec2 pos, ImVec2 size, const GameHud& hud) {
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
    const ImVec2 mn(at.x - 8.0f, at.y - 4.0f), mx(at.x + ts.x + 8.0f, at.y + ts.y + 4.0f);
    dl->AddRectFilled(mn, mx, kPlateColor, 4.0f);
    dl->AddRect(mn, mx, kPlateEdge, 4.0f, 0, 1.0f);
    dl->AddText(at, kTextColor, hud.Prompt.c_str());
}
