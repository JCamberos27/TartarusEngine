#pragma once
// The first-person arms' movement layer as a state machine, apart from the rig so it can be tested alone (see
// FirstPersonWeapon::MovementLayer, its name there).

// What the player's legs are doing, for the arms (PlayFrame: walking = Walk held or crouched; Sprint = the faster
// gaits, jog and run).
enum class WeaponMovement { None, Walk, Sprint };

// The arms' movement layer (WeaponFirstPersonView::Movement). Each Step: Walk loops while walking; on Sprint, SprintIn
// plays once and then Sprint loops; leaving Sprint (or SprintIn) plays SprintOut once, then whatever is wanted. Clips
// play at their own pace. When the arms aren't `free` (an action is playing, the sights are up, the gun is away) Weight
// eases to 0 over BlendTime with the clip still running, and back up once they are; standing still eases it out the same
// way after a walk (after SprintOut, which ends on the idle).
struct WeaponMovementLayer {
    enum class Clip { None, Walk, SprintIn, Sprint, SprintOut };
    Clip Current = Clip::None;
    float Time = 0.0f;    // s into Current
    float Weight = 0.0f;  // 0 the idle (or action) .. 1 the movement clip
    float Fade = 1.0f;    // 0..1: from the pose shown at the last switch to Current's own
    bool Switched = false;// out, per Step: Current changed (the caller keeps the pose it was showing, to fade from)
    float Length[5] = {}; // s, per Clip: 0 = not bound (that clip is skipped, or the movement shows the idle)
    float BlendTime = 0.2f;
    // In step with the legs: Walk and Sprint follow the body's stride (Frame::StridePhase) when there is one, each
    // loop's step dip (Dip: its share of the loop where the gun is lowest, 0..0.5; found at spawn) on a footfall,
    // PhaseOffset (of a stride) later. Without a stride they play on their own clock, as authored.
    bool StrideLock = true;
    float Dip[5] = {};
    float PhaseOffset = 0.0f;
    bool Has(Clip c) const { return Length[(int)c] > 0.0f; }
    void Step(WeaponMovement want, bool free, float dt, float stridePhase = -1.0f, float strideRate = 0.0f);
};

// A loop of `len` s (two steps: a dip each half) at `time`, moved on `dt` in step with the legs: at their stride rate,
// and drawn toward the phase that puts its dip (`dip`, a share of the loop) on a footfall (`phase`, 0..1, plus the
// rate's share of this frame: the body's phase is a frame old). Either footfall will do (the loop's two steps look
// alike), so the pull is never more than a quarter loop. `snap` jumps there (a switch, under its fade; or unseen).
float WeaponStrideLockedTime(float time, float len, float dip, float phase, float rate, float dt, bool snap);
