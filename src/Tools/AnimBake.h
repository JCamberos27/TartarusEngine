#pragma once

// --bake-anims <config.json>: bakes third-person animation packs (FBX, three source skeleton families: UE4 mannequin,
// MotusMan, UE5 mannequin) onto Quantum's core skeleton. Per clip: a packed .tanim (Animation/AnimClipPack.h) under the
// config's output folder (generated from licensed data: never committed) and an entry in the library manifest JSON
// (measured contacts, footsteps, stride / cadence / speed, loop seam, the root velocity curve of the root-motion twin,
// the left-hand IK weight and weapon event placeholders). With --spot-check only the config's spot-check clips are
// baked and a report (JSON + markdown) of their quality meters is written to --out (default: the temp folder). With an
// .fbx instead of a config it prints that file's skeleton, clips and mesh bounds (for writing bone maps).

#include "Animation.h" // LocalTRS

#include <glm/glm.hpp>

#include <string>
#include <utility>
#include <vector>

namespace AnimBake {

// A held prop's frame on the source skeleton: either a bone of its own (Epic's ik_hand_gun) or a fixed offset from a
// bone (Rifle Pro's M4 on RightHandMiddle1, from the pack's README). Baked into `Target` (ik_hand_gun), riding on
// target bone `Anchor` (hand_r).
struct PropDef {
    bool Present = false;
    std::string SourceBone;     // the bone carrying the prop (its own bone, or the one the offset is from)
    bool Offset = false;        // true: SourceBone * Local is the prop frame
    glm::mat4 Local{1.0f};      // meters, in SourceBone's frame
    std::string Target = "ik_hand_gun";
    std::string Anchor = "hand_r";
    std::string Frame;          // the convention the baked frame follows, recorded in the manifest
};

struct BoneMap {
    std::string Family;                                          // ue4 / ue5 / motusman
    std::vector<std::pair<std::string, std::string>> Bones;      // (target bone, source bone)
    PropDef Prop;
    std::vector<std::string> RestRelative; // target bones retargeted rest-relative (AnimRetargeter::Init)
};

// Parses a bone map JSON document: {"family", "bones": {target: source}, "prop": {...}, "restRelative": [target bones]}.
// False with `error` set on malformed input (an empty map, a non-string source, a prop without its bone, a restRelative
// that isn't a list of names).
bool ParseBoneMap(const std::string& json, BoneMap& out, std::string& error);
bool LoadBoneMap(const std::string& path, BoneMap& out, std::string& error);

// A Maya-style local transform: translate (cm) then rotate (degrees) in `order` ("xyz": X applied first), as meters.
glm::mat4 MayaLocal(const glm::vec3& translateCm, const glm::vec3& rotateDeg, const std::string& order);

// The library's one naming scheme, <Pack>_<Stance>_<Gait>_<Dir>_<Kind>, from a source clip name:
// "MOB1_CrouchWalk_F_Loop_IPC" -> MOB_CrouchRelaxed_Walk_F_Loop. Stance = posture (Stand / Crouch) + mode
// (Relaxed / Aim / Hip / Ironsights / Fight, `defaultMode` when the name has none); Gait = Idle / Walk / Jog / Run /
// Sprint / Jump / Hop or Static; Dir = F / B / L / R / FL / FR / BL / BR or a turn (L90, R180) or N; Kind = the rest
// (Loop, Start, ToStandRelaxed, Reload...), "Turn" for a bare turn, "Pose" when nothing is left.
struct ClipName {
    std::string Id, Stance, Gait, Dir, Kind;
    bool InPlace = false; // the name says IPC
};
// `prefixTokens` are dropped from the front of the name, `dropTokens` anywhere ("IPC" always); `loop` names an
// otherwise bare loop "Loop".
ClipName ParseClipName(const std::string& pack, const std::string& sourceStem, const std::string& defaultMode,
                       const std::vector<std::string>& prefixTokens, const std::vector<std::string>& dropTokens = {},
                       bool loop = false);

// Whether a relative path ('/'-separated) matches a glob: '*' and '?' within a folder name, "**" across folders.
bool GlobMatch(const std::string& pattern, const std::string& path);

// The left-hand IK weight a clip starts with (0 while the support hand leaves the gun: reloads, holster, equip,
// unjam, weapon swaps; else 1).
float LeftHandIkWeight(const std::string& sourceName);

// Loop closing, per bone: corrected fully, all but the horizontal (x, z) translation (the pelvis: its travel is the
// motion), or left alone (the root, and bones rebuilt from others afterwards).
enum class LoopCloseMode : unsigned char { Full, KeepHorizontal, Skip };
// How the jump at the wrap is read per bone: from the next frame the last two predict to the first frame
// (Extrapolated), or the step across the wrap less the mean of the steps either side of it (Central: a limb on a tight
// curve there isn't taken for a jump).
enum class LoopJump : unsigned char { Central, Extrapolated };
// Closes a looping clip's seam in local space. `frames` is the loop's distinct frames (frames x bones; the frame after
// the last is the first again). Per bone the jump at the wrap is split in half: the last `window` frames ease toward the
// first frame by half of it, the first `window` frames ease back from it by the other half (smoothstep weights, flat at
// both ends). The pose joins up across the wrap and keeps its velocity; frames away from the seam are untouched.
void CloseLoop(std::vector<std::vector<LocalTRS>>& frames, const std::vector<LoopCloseMode>& modes, int window,
               LoopJump jump = LoopJump::Central);

// The tool. `configPath` a bake config or an .fbx (probe); `outDir` the report folder; `match` limits the bake to
// clips whose source name contains it; `spotCheck` bakes only the config's spot-check list and writes the report.
int Run(const std::string& configPath, const std::string& outDir, const std::string& match, bool spotCheck,
        const char* argv0);

} // namespace AnimBake
