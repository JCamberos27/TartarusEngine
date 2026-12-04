#pragma once

#include "HudText.h"

#include <glm/glm.hpp>

// The third-person view's crosshair, drawn over Play. One HudText batch, one draw call.
struct CombatHudInput {
    unsigned Fbo = 0;
    int Width = 0, Height = 0;
};

class CombatHud {
public:
    // Draws the crosshair, at the centre, into `in.Fbo`.
    void Draw(const CombatHudInput& in);

private:
    HudText m_Text;
};
