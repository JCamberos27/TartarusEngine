#include "CombatHud.h"

#include <cmath>

// Four short ticks round a gap and a dot, each over a dark outline so it reads on sky and on shadow alike.
void CombatHud::Draw(const CombatHudInput& in) {
    if (in.Width <= 0 || in.Height <= 0) return;
    m_Text.Begin(in.Width, in.Height);
    const float s = m_Text.Scale();
    const glm::vec2 c(std::floor(in.Width * 0.5f) + 0.5f, std::floor(in.Height * 0.5f) + 0.5f);
    const float gap = 5.0f * s, len = 7.0f * s;
    const glm::vec4 dark(0.0f, 0.0f, 0.0f, 0.55f), light(1.0f, 1.0f, 1.0f, 0.9f);
    const glm::vec2 dirs[4] = {{1.0f, 0.0f}, {-1.0f, 0.0f}, {0.0f, 1.0f}, {0.0f, -1.0f}};
    for (const glm::vec4& col : {dark, light}) {
        const float w = (col.a == dark.a ? 4.0f : 2.0f) * s;
        for (const glm::vec2& d : dirs) m_Text.Line(c + d * gap, c + d * (gap + len), w, col);
        const float dot = (col.a == dark.a ? 4.0f : 2.0f) * s;
        m_Text.Rect(c.x - dot * 0.5f, c.y - dot * 0.5f, dot, dot, col);
    }
    m_Text.Flush(in.Fbo);
}
