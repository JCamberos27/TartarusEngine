#pragma once
// The speeds a body moves at, from its locomotion loops' measured speeds (the library manifest's, never declared):
// walk, jog and run standing, walk crouched, each in 8 directions 45 degrees apart. A gait and direction without a loop
// (no backward run) is not available there, so the top speed backward is the jog's and crouched the crouch-walk's.
//
// A speed as a gait coordinate: 0 still, 1 the walk's speed for that direction, 2 the jog's, 3 the run's (linear in
// between; crouched 0..1). The locomotion blend spaces' rows are the gaits, so the coordinate picks the rows and the
// play rate (speedMatch) is left only the small remainder.
#include <string>
#include <vector>

namespace Anim {

struct LibraryClipInfo;

enum class Gait : int { Walk = 0, Jog = 1, Run = 2, Count = 3 };

struct LocomotionGaits {
    // m/s per direction slot: 0 forward, then clockwise (+ right): 1 FR, 2 R, 3 BR, 4 B, 5 BL, 6 L, 7 FL. 0 = no loop.
    float Stand[3][8] = {};
    float Crouch[8] = {};
    std::vector<std::string> Clips; // the loops measured (id per filled slot), for the debug panel

    static int Slot(const std::string& dir); // "F", "FR", ... -> 0..7, -1 otherwise
    static const char* SlotName(int slot);
    // From a library: `pack`'s loops, standing in `standStance` (e.g. "StandRelaxed"), crouched in `crouchStance`. A slot
    // takes the clip whose kind is exactly "Loop" over the other loop kinds (BkPdLoop), and skips circling loops (CIR).
    static LocomotionGaits FromLibrary(const std::vector<LibraryClipInfo>& clips, const std::string& pack,
                                       const std::string& standStance, const std::string& crouchStance);
    // Every gait has its forward loop.
    bool Valid() const;

    // A gait's speed `dirDeg` from forward (+ right), between the two slots either side; 0 when either has no loop.
    float SpeedAt(Gait gait, float dirDeg) const;
    float CrouchSpeedAt(float dirDeg) const;
    // The fastest available speed that way (run where it exists, else jog; crouched: the crouch walk's).
    float MaxSpeed(float dirDeg, bool crouched) const;
    // Speed -> gait coordinate (above) and back. Past the top gait the coordinate stays at it.
    float GaitCoordinate(float speed, float dirDeg, bool crouched) const;
    float SpeedAtCoordinate(float coordinate, float dirDeg, bool crouched) const;
};

} // namespace Anim
