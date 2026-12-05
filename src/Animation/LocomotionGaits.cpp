#include "LocomotionGaits.h"

#include "LibraryClips.h"

#include <algorithm>
#include <cmath>

namespace Anim {

namespace {
const char* const kSlots[8] = {"F", "FR", "R", "BR", "B", "BL", "L", "FL"};

// The two slots around `dirDeg` and the fraction between them.
void Around(float dirDeg, int& a, int& b, float& f) {
    float d = std::fmod(dirDeg, 360.0f);
    if (d < 0.0f) d += 360.0f;
    const float x = d / 45.0f;
    a = (int)std::floor(x) % 8;
    b = (a + 1) % 8;
    f = x - std::floor(x);
    if (f > 1.0f - 1e-4f) {
        a = b;
        f = 0.0f;
    }
}

float Interp(const float* row, float dirDeg) {
    int a, b;
    float f;
    Around(dirDeg, a, b, f);
    if (f < 1e-4f) return row[a];
    if (!(row[a] > 0.0f) || !(row[b] > 0.0f)) return 0.0f;
    return row[a] + (row[b] - row[a]) * f;
}
} // namespace

int LocomotionGaits::Slot(const std::string& dir) {
    for (int i = 0; i < 8; ++i)
        if (dir == kSlots[i]) return i;
    return -1;
}

const char* LocomotionGaits::SlotName(int slot) { return slot >= 0 && slot < 8 ? kSlots[slot] : "?"; }

LocomotionGaits LocomotionGaits::FromLibrary(const std::vector<LibraryClipInfo>& clips, const std::string& pack,
                                             const std::string& standStance, const std::string& crouchStance) {
    LocomotionGaits g;
    bool exact[4][8] = {};
    for (const LibraryClipInfo& c : clips) {
        if (c.Pack != pack || !c.Meta.Loop || c.Kind.find("Loop") == std::string::npos || c.Kind.find("CIR") != std::string::npos)
            continue;
        const int slot = Slot(c.Dir);
        if (slot < 0 || !(c.Meta.Speed > 0.0f)) continue;
        int row = -1;
        if (c.Stance == standStance) {
            if (c.Gait == "Walk") row = 0;
            else if (c.Gait == "Jog") row = 1;
            else if (c.Gait == "Run") row = 2;
        } else if (c.Stance == crouchStance && c.Gait == "Walk") {
            row = 3;
        }
        if (row < 0) continue;
        const bool isExact = c.Kind == "Loop";
        float& cell = row < 3 ? g.Stand[row][slot] : g.Crouch[slot];
        if (cell > 0.0f && (exact[row][slot] || !isExact)) continue;
        cell = c.Meta.Speed;
        exact[row][slot] = isExact;
        g.Clips.push_back(c.Id);
    }
    return g;
}

bool LocomotionGaits::Valid() const { return Stand[0][0] > 0.0f && Stand[1][0] > 0.0f && Stand[2][0] > 0.0f && Crouch[0] > 0.0f; }

float LocomotionGaits::SpeedAt(Gait gait, float dirDeg) const { return Interp(Stand[(int)gait], dirDeg); }

float LocomotionGaits::CrouchSpeedAt(float dirDeg) const { return Interp(Crouch, dirDeg); }

float LocomotionGaits::MaxSpeed(float dirDeg, bool crouched) const {
    if (crouched) return CrouchSpeedAt(dirDeg);
    for (int g = 2; g >= 0; --g)
        if (const float s = SpeedAt((Gait)g, dirDeg); s > 0.0f) return s;
    return 0.0f;
}

float LocomotionGaits::GaitCoordinate(float speed, float dirDeg, bool crouched) const {
    speed = std::max(0.0f, speed);
    if (crouched) {
        const float c = CrouchSpeedAt(dirDeg);
        return c > 0.0f ? std::min(1.0f, speed / c) : 0.0f;
    }
    float below = 0.0f;
    for (int g = 0; g < 3; ++g) {
        const float s = SpeedAt((Gait)g, dirDeg);
        if (!(s > below)) return (float)g; // no faster gait this way: the coordinate stays at the last one
        if (speed <= s) return (float)g + (speed - below) / (s - below);
        below = s;
    }
    return 3.0f;
}

float LocomotionGaits::SpeedAtCoordinate(float coordinate, float dirDeg, bool crouched) const {
    coordinate = std::max(0.0f, coordinate);
    if (crouched) return CrouchSpeedAt(dirDeg) * std::min(1.0f, coordinate);
    float below = 0.0f;
    for (int g = 0; g < 3; ++g) {
        const float s = SpeedAt((Gait)g, dirDeg);
        if (!(s > below)) return below;
        if (coordinate <= (float)(g + 1)) return below + (s - below) * (coordinate - (float)g);
        below = s;
    }
    return below;
}

} // namespace Anim
