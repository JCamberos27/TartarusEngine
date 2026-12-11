#pragma once

// Baked animation clips (.tanim): one clip per file, written by the bake tool (Tools/AnimBake, --bake-anims) and read
// by whatever plays them. A clip is a fixed-rate frame list over a named bone set (the target skeleton's core bones):
// every bone has a rotation per frame (smallest-three, 48 bits: about 1e-4 rad worst case), and the bones that move
// (root, pelvis, ik_hand_gun) also a float translation per frame. Bones the file doesn't name keep their bind pose.
//
// File layout (little-endian): "TANM", u32 version, f32 fps, u32 frames, u32 bones, u32 flags (bit 0: loop), then per
// bone u16 name length + name bytes + u8 has-translation, then per frame per bone 3 x u16 rotation, then per frame
// per translated bone 3 x f32.

#include "Animation.h"

#include <cstdint>
#include <string>
#include <vector>

struct BakedClip {
    std::string Name;
    float Fps = 30.0f;
    int Frames = 0;
    bool Loop = false;
    std::vector<std::string> Bones;
    std::vector<bool> HasTranslation;       // per bone
    std::vector<glm::quat> Rotations;       // Frames x Bones, frame-major
    std::vector<glm::vec3> Translations;    // Frames x Bones, frame-major (unused entries for bones without one)

    float LengthSeconds() const { return Frames > 1 ? float(Frames - 1) / Fps : 0.0f; }
    glm::quat& Rot(int frame, int bone) { return Rotations[(size_t)frame * Bones.size() + (size_t)bone]; }
    const glm::quat& Rot(int frame, int bone) const { return Rotations[(size_t)frame * Bones.size() + (size_t)bone]; }
    glm::vec3& Pos(int frame, int bone) { return Translations[(size_t)frame * Bones.size() + (size_t)bone]; }
    const glm::vec3& Pos(int frame, int bone) const { return Translations[(size_t)frame * Bones.size() + (size_t)bone]; }
    void Resize(int frames, const std::vector<std::string>& bones);
};

bool WriteBakedClip(const std::string& path, const BakedClip& clip, std::string& error);
bool ReadBakedClip(const std::string& path, BakedClip& clip, std::string& error);

// The clip as an AnimationClip (a key per frame, one tick per frame), channels named after its bones.
AnimationClip BakedClipToAnimation(const BakedClip& clip);

// Per node of `nodes`, the channel of `clip` that animates it (-1 none), by bone name.
std::vector<int> BindClipToNodes(const AnimationClip& clip, const std::vector<std::string>& nodeNames);

// `pose` (one entry per node, the bind pose for the nodes the clip doesn't drive) at clip time `seconds`.
void SampleClipPose(const AnimationClip& clip, const std::vector<int>& nodeChannel, float seconds, AnimationWrapMode wrap,
                    const std::vector<LocalTRS>& bind, std::vector<LocalTRS>& pose);
