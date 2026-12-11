#pragma once
// A weapon clip file (an arms or a weapon-rig FBX take) read for its animation alone, and its binding onto the model it
// plays on (the first-person arms rig, the weapon model).
//
// Read with the same Assimp settings Model's import uses, so its node frames and units are the model's. Unlike a Model,
// a clip file needs no mesh: the retained AK Fire and Aim exports are a bare 263-bone armature, which Model's import
// rejects as an incomplete scene.
//
// The binding maps the clip's channels onto the target's nodes by name. The clip's nodes at the top of what it animates
// (a node whose parent the clip doesn't drive) may sit in another rest frame than the target's (an export with its own
// axis convention): there the clip's rotation and translation are turned by the difference between the two rest
// rotations, so a clip authored on the same skeleton in another frame still lands right. Same-export rigs get none.
#include "Animation/Animation.h"

#include <memory>
#include <string>
#include <vector>

class Model;

class WeaponClip {
public:
    // Reads `absolutePath`'s first animation (and its node tree). Cached per path while the file's size and write time
    // are unchanged. Null (and `error` set) when the file can't be read or has no animation.
    // Thread-safe: a file another thread is reading now is waited for, not read twice (PlayFrame reads every gun's clips
    // on a thread when Play starts, so a pickup finds them read).
    static std::shared_ptr<const WeaponClip> Load(const std::string& absolutePath, std::string& error);
    static void ClearCache();

    const std::string& Path() const { return m_Path; }
    const std::string& Name() const { return m_Clip.Name; }
    float Length() const { return m_Clip.LengthSeconds(); }
    const std::vector<AnimNode>& Nodes() const { return m_Nodes; }
    const AnimationClip& Clip() const { return m_Clip; }
    int NodeIndex(const std::string& name) const;

    // The clip's own pose (one LocalTRS per Nodes() entry) at `seconds` (clamped to the clip).
    void SamplePose(float seconds, std::vector<LocalTRS>& out) const;
    // Model-space (the file's root frame) transforms of every node for a pose from SamplePose.
    void Globals(const std::vector<LocalTRS>& pose, std::vector<glm::mat4>& out) const;

    // Built from parts (tests): nodes parents-first and a clip whose channels name them.
    static std::shared_ptr<WeaponClip> FromParts(std::vector<AnimNode> nodes, AnimationClip clip);

private:
    static std::shared_ptr<const WeaponClip> Read(const std::string& absolutePath, std::string& error); // uncached
    void Index();
    std::string m_Path;
    std::vector<AnimNode> m_Nodes;
    AnimationClip m_Clip;
};

// A clip bound to a target model's nodes.
class WeaponClipBinding {
public:
    WeaponClipBinding() = default;
    // Binds `clip` to `target`. False when no channel names a target node.
    bool Bind(std::shared_ptr<const WeaponClip> clip, const Model& target);
    bool Valid() const { return m_Clip != nullptr; }
    const WeaponClip* Clip() const { return m_Clip.get(); }
    int MatchedNodes() const { return m_Matched; }

    // Writes the clip's sample at `seconds` over the nodes it animates; the rest of `pose` (one LocalTRS per target
    // node) is left as it is.
    void Apply(float seconds, std::vector<LocalTRS>& pose) const;

private:
    std::shared_ptr<const WeaponClip> m_Clip;
    std::vector<int> m_TargetChannel;      // per target node: the clip channel, -1 none
    std::vector<glm::quat> m_Correction;   // per target node: the rest-frame turn (identity: none)
    std::vector<LocalTRS> m_SourceBind;    // per target node: the clip file's own bind of that node
    int m_Matched = 0;
};
