#include "WeaponMovementLayer.h"

#include <algorithm>
#include <cmath>

float WeaponStrideLockedTime(float time, float len, float dip, float phase, float rate, float dt, bool snap) {
    if (!(len > 0.0f)) return 0.0f;
    float u = time / len;
    const float step = rate * dt;
    const float want = dip + phase + step;
    float err = want - (u + step);
    err -= 0.5f * std::floor(err / 0.5f + 0.5f); // to the nearer footfall: [-0.25, 0.25)
    if (snap) u += step + err;
    else u += step + std::clamp(err * std::min(1.0f, dt / 0.25f), -0.35f * step, 0.35f * step);
    u -= std::floor(u);
    return u * len;
}

void WeaponMovementLayer::Step(WeaponMovement want, bool free, float dt, float stridePhase, float strideRate) {
    using C = Clip;
    Switched = false;
    dt = std::max(dt, 0.0f);
    const bool stride = StrideLock && stridePhase >= 0.0f && strideRate > 0.0f;
    bool snap = Weight <= 0.0f; // unseen: straight into step
    auto to = [&](C c) {
        if (c == Current) return;
        Current = c;
        Time = 0.0f;
        Fade = Weight > 0.0f && BlendTime > 0.0f ? 0.0f : 1.0f;
        Switched = true;
        snap = true; // under the switch's fade
    };
    const bool sprinting = Current == C::SprintIn || Current == C::Sprint;
    const C out = Has(C::SprintOut) ? C::SprintOut : C::None;
    // What the legs ask for (a clip that isn't bound shows the idle: None).
    if (want == WeaponMovement::Sprint && Has(C::Sprint)) {
        if (!sprinting) to(Has(C::SprintIn) ? C::SprintIn : C::Sprint);
    } else if (want == WeaponMovement::Walk && Has(C::Walk)) {
        if (sprinting) to(out == C::None ? C::Walk : out);
        else if (Current != C::SprintOut) to(C::Walk);
    } else if (sprinting) {
        to(out);
    }
    // Play on; the one-shots hand over at their end (the overflow carried into the next clip). The loops keep step with
    // the legs when there is a stride to keep to.
    const bool loopNow = Current == C::Walk || Current == C::Sprint;
    if (stride && loopNow) {
        Time = WeaponStrideLockedTime(Time, Length[(int)Current], Dip[(int)Current], stridePhase - PhaseOffset, strideRate, dt, snap);
    } else {
        Time += dt;
        for (int guard = 0; guard < 4; ++guard) {
            const float len = Length[(int)Current];
            if (Current == C::None || !(len > 0.0f) || Time < len) break;
            if (Current == C::Walk || Current == C::Sprint) {
                Time = std::fmod(Time, len);
                break;
            }
            const float over = Time - len;
            if (Current == C::SprintIn) to(C::Sprint);
            else to(want == WeaponMovement::Walk && Has(C::Walk) ? C::Walk : C::None);
            Time = over;
            if (stride && (Current == C::Walk || Current == C::Sprint)) {
                // Handed over to a loop: straight into step (under the switch's fade).
                Time = WeaponStrideLockedTime(0.0f, Length[(int)Current], Dip[(int)Current], stridePhase - PhaseOffset, strideRate, dt, true);
                break;
            }
        }
    }
    if (Fade < 1.0f) Fade = BlendTime > 0.0f ? std::min(1.0f, Fade + dt / BlendTime) : 1.0f;
    // In while the arms are free and a clip is wanted (SprintOut runs to its end); out otherwise.
    const bool wanted = Current == C::SprintOut || (Current == C::Walk && want == WeaponMovement::Walk) ||
                        ((Current == C::SprintIn || Current == C::Sprint) && want == WeaponMovement::Sprint);
    const float goal = free && Current != C::None && wanted ? 1.0f : 0.0f;
    const float step = BlendTime > 0.0f ? dt / BlendTime : 1.0f;
    Weight = goal > Weight ? std::min(goal, Weight + step) : std::max(goal, Weight - step);
    // Eased out with nothing to come back to: rest.
    if (Weight <= 0.0f && free && !wanted && Current != C::None) to(C::None);
}
