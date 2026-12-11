#pragma once

#include <string>

#include <imgui.h>

// What the game draws over its view: the crosshair, the interaction prompt and the view switch's blink.
struct GameHud {
    bool Crosshair = false;
    bool OnSomething = false;
    std::string Prompt;
    float Blink = 0.0f; // the view switch's blink: 0 the eyes open .. 1 shut (PlayerCameraRig::Blink)
};

// Draws `hud` over the view at pos/size: the editor's Game view and maximized Play, and the player build.
void DrawGameHud(ImDrawList* dl, ImVec2 pos, ImVec2 size, const GameHud& hud);
