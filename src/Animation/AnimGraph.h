#pragma once
// The data-driven animation state machine: a layered graph loaded from JSON (AnimGraphDef, shared and immutable) and a
// per-character instance (AnimGraphInstance) that a driver feeds AnimParams every frame.
//
// Layers run bottom to top, each its own state machine: locomotion (override, the whole body), an upper-body action
// (override under a mask), an aim offset (mesh-space rotation additive on the spine), hit reacts (local additive). A
// state plays one clip, a 2D blend space, or nothing ("empty": the layer fades out). States name clips by id; the ids
// are resolved through the ClipProvider given to Bind, so the graph never depends on how clips are stored.
//
// Transitions are checked in file order, the first whose conditions all hold fires (one per layer per frame):
//   inertial    switch now; the layer's output is dead-blended (Inertialization) from what was shown
//   waitForEnd  as inertial, but only once the current clip has reached `exitTime` of its length (a loop: crossed the
//               end of a cycle this frame)
//   clip        an authored transition clip (start / stop / pivot) plays first, picked by the angle bucket nearest the
//               angle parameter (e.g. 45/90/135/180, - left, + right) and the current foot phase (LU / RU); the layer
//               is in the target state meanwhile (its transitions can interrupt), and the clip blends out into it at
//               its end
// `matchFoot` starts the target where the foot that last planted in the old clip planted in the new one.
// A transition clip starts at its "start" (seconds: a pivot's run-up skipped); with the transition's `matchSpeed`, no
// earlier than where its root speed meets the current speed (ClipMeta::SpeedMatchTime: a stop entered at the speed the
// body has, a start re-entered mid-stop). With `matchDistance` (stops) the clip never moves the body: its time is held
// where its root has as far still to go as the body has left to brake (AnimParams::StopDistance, ClipMeta::
// DistanceMatchTime), so the input alone decides where the body goes and the feet plant where it really stops; once
// the body stands the clip plays out its settle.
//
// Blend-space marker sync: every sample needs the same foot sequence, up to where it starts (L R and R L both sync).
//
// Play rate: a state with speedMatch plays at speed / clipSpeed clamped to +-playRateDeviation (10%); what is left
// over is reported as StrideWarp() for the leg IK to make up.
//
// Events: every clip event crossed this frame (loops, play rate and blends handled; in a blend only from clips weighted
// at least eventWeightThreshold, each event name once per layer per frame) goes to the callback and the frame's list.
//
// JSON:
// {
//   "eventWeightThreshold": 0.3, "playRateDeviation": 0.1,
//   "masks": { "upperBody": [ { "bone": "spine_01", "weight": 0.5, "descendants": false },
//                             { "bone": "spine_02", "weight": 1.0 } ] },
//   "carry": [ { "bone": "ik_hand_gun", "with": "hand_r" } ],
//   "blendSpaces": { "move": { "x": "direction", "y": "speed", "xPeriod": 360, "sync": "markers" | "phase",
//                              "fill": "nearest" | "interpolate",
//                              "samples": [ { "clip": "Idle", "y": 0, "anyX": true },
//                                           { "clip": "Walk_F", "x": 0, "y": 1.5 }, ... ] } },
//   "layers": [
//     { "name": "locomotion", "blend": "override" | "additive" | "meshAdditive" | "meshOverride", "mask": "upperBody",
//       "weight": 1, "fadeIn": 0.15, "fadeOut": 0.2, "entry": "Idle",
//       "states": [ { "name": "Idle", "clip": "Idle" },
//                   { "name": "Move", "blendSpace": "move", "speedMatch": true, "rate": 1 },
//                   { "name": "None", "empty": true },
//                   { "name": "Aim", "blendSpace": "aimOffset", "additiveRef": "Aim_C", "additiveRefTime": 0 },
//                   { "name": "Kick", "clip": "Fire", "additiveScale": 1.5 },   (additive layers only)
//                   { "name": "Reload", "clip": "Reload", "time": "actionTime" } ],
//       "transitions": [
//         { "from": "Idle", "to": "Move", "kind": "clip", "angleParam": "direction", "blendOut": 0.2,
//           "when": [ { "param": "speed", "op": ">", "value": 0.3 } ],
//           "clips": [ { "clip": "Start_F", "angle": 0 }, { "clip": "Start_R090", "angle": 90 }, ... ] },
//         { "from": "Move", "to": "Idle", "kind": "clip", "duration": 0.15,
//           "when": [ { "param": "speed", "op": "<", "value": 0.2 } ],
//           "clips": [ { "clip": "Stop_LU", "angle": 0, "foot": "LU" }, { "clip": "Stop_RU", "angle": 0, "foot": "RU" } ] },
//         { "from": "*", "to": "Jump", "when": [ { "event": "jump" } ] },
//         { "from": ["Reload", "Equip"], "to": "None", "kind": "waitForEnd", "exitTime": 1 },
//         { "from": "None", "to": "Reload", "when": [ { "event": "reload" }, { "param": "weaponClass", "op": "==", "value": "rifle" } ] }
//       ] } ]
// }
// Conditions: "param" one of speed, direction, stance, posture, aimYaw, aimPitch, facingYaw, hitDirection, weaponClass,
// grounded, wishSpeed, wishDirection, gaitSpeed, wishGait, facingError, strafe, transitionClip (1 while one plays), stateTime,
// normalizedTime, action, actionTime, fire, fireTime, weapon; "op" one of > >= < <= == !=; "value" a number or a name (relaxed /
// aim, stand / crouch, a weapon class, a weapon's id for weapon: == and != only); "abs": true compares |param|. Or "event": fire / reload / equip / jump / land / hit.
//
// Driven time: a state with "time": "<param>" plays its clip at that parameter's seconds instead of advancing it by dt
// (a weapon action's clip held to the weapon's own clock, WeaponTimeWarp). Its events fire as the time crosses them.
//
// Carry: a bone the rig parents away from the hand that holds it (ik_hand_gun hangs off the root) is re-placed after
// layering so it keeps the relation to its "with" bone that the override layers' clips give it (blended as they
// blend). Additive layers (aim offset, recoil) move the hand; the carried bone goes with it, and so does the foot
// grounding's pelvis (AnimCharacter re-applies it).
#include "AnimBlend.h"
#include "AnimClip.h"
#include "AnimParams.h"
#include "Inertialization.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace Anim {

enum class CondOp : std::uint8_t { Gt, Ge, Lt, Le, Eq, Ne };

struct AnimCondition {
    bool IsEvent = false;
    std::uint32_t EventFlag = 0;
    AnimParamId Param = AnimParamId::Speed;
    CondOp Op = CondOp::Gt;
    float Value = 0.0f;
    bool Abs = false;
    std::uint32_t Hash = 0; // weaponClass / weapon: compared by hash
};

enum class TransitionKind : std::uint8_t { Inertial, WaitForEnd, Clip };

struct TransitionClipDef {
    std::string Clip;
    float Angle = 0.0f; // degrees, - left, + right
    FootPhase Foot = FootPhase::Any;
    float Start = 0.0f; // seconds into the clip it starts at
};

struct AnimTransitionDef {
    int From = -1; // state index, -1 = any state (but the target)
    int To = -1;
    std::vector<AnimCondition> When;
    TransitionKind Kind = TransitionKind::Inertial;
    float Duration = 0.2f;   // s, the dead blend into the new state (or into the transition clip)
    float ExitTime = 1.0f;   // waitForEnd: 0..1 of the clip
    bool MatchFoot = false;
    bool MatchSpeed = false; // clip: start the clip where its root speed meets the current speed
    bool MatchDistance = false; // clip: its time follows the brake's distance left; it never moves the body
    // clip: taken while another matchReverse transition's clip still plays (a stand-up cut short by a crouch), it starts
    // as far in as that one had left to go, not from its start (the to-crouch clip from standing: the head went back up
    // 38 cm in 8 steps, 62 mm a step, before it came down).
    bool MatchReverse = false;
    std::vector<TransitionClipDef> Clips;
    AnimParamId AngleParam = AnimParamId::Direction;
    float BlendOut = 0.2f;   // s, the dead blend from the transition clip into the target state
    // s, the layer's own fade (in, from its empty state; out, into it) for this transition instead of the layer's
    // FadeIn / FadeOut (<= 0: the layer's). A reload eases in over longer than a melee.
    float LayerFade = -1.0f;
};

struct AnimStateDef {
    std::string Name;
    std::string Clip;
    int BlendSpace = -1;
    bool Empty = false;
    float Rate = 1.0f;
    bool SpeedMatch = false;
    int Loop = -1;           // -1: as the clip says, 0 / 1: forced
    std::string AdditiveRef; // additive layers: the reference clip (default: the state's own clip / first sample)
    float AdditiveRefTime = 0.0f;
    float AdditiveScale = 1.0f; // additive layers: the delta's strength (past 1 exaggerates it: a heavier kick)
    AnimParamId TimeParam = AnimParamId::Count; // driven time (Count: advanced by dt)
};

// MeshOverride: an override whose rotations are blended in model space (BlendMaskedMeshSpace).
enum class LayerBlend : std::uint8_t { Override, Additive, MeshAdditive, MeshOverride };

struct AnimLayerDef {
    std::string Name;
    LayerBlend Blend = LayerBlend::Override;
    int Mask = -1;
    float Weight = 1.0f;
    float FadeIn = 0.15f, FadeOut = 0.2f;
    int Entry = 0;
    std::vector<AnimStateDef> States;
    std::vector<AnimTransitionDef> Transitions;
};

struct AnimBlendSpaceDef {
    BlendSpace2D Space;
    AnimParamId X = AnimParamId::Direction, Y = AnimParamId::Speed;
    bool SyncMarkers = true; // foot markers when every sample has the same ones, else normalized phase
};

struct AnimCarryDef {
    std::string Bone, With;
};

struct AnimGraphDef {
    std::vector<AnimCarryDef> Carries;
    std::vector<std::string> MaskNames;
    std::vector<std::vector<MaskEntry>> Masks;
    std::vector<AnimBlendSpaceDef> BlendSpaces;
    std::vector<AnimLayerDef> Layers;
    float EventWeightThreshold = 0.3f;
    float PlayRateDeviation = 0.1f;
    std::vector<std::string> Warnings;

    bool FromJson(const std::string& text, std::string* error = nullptr);
    bool LoadFile(const std::string& path, std::string* error = nullptr);
    int FindLayer(const std::string& name) const;
    int FindState(int layer, const std::string& name) const;
};

// An event crossed this frame.
struct AnimEventOut {
    std::uint32_t Hash = 0;
    const char* Name = ""; // the clip's (lives as long as the clip provider)
    int Layer = 0;
    float Weight = 0.0f;   // the clip's blend weight
};

class AnimGraphInstance {
public:
    // Resolves the graph against a skeleton and clips; allocates every buffer the updates use. Clips the provider lacks
    // are listed in `missing` (their states play the bind pose). False when the graph has no layers.
    bool Bind(const AnimGraphDef& def, const Skeleton& skel, const ClipProvider& clips, std::vector<std::string>* missing = nullptr);
    // One frame: transitions, time, sampling, blending, inertialization, layering. `out` gets the composed pose (sized
    // to the skeleton). The params' one-shot events are read this frame only.
    void Update(float dt, const AnimParams& params, Pose& out);

    // Events crossed in the last Update (cleared at the start of each), and a callback called for each as it happens.
    const std::vector<AnimEventOut>& Events() const { return m_Events; }
    std::function<void(const AnimEventOut&)> OnEvent;

    int LayerCount() const { return (int)m_Layers.size(); }
    const AnimGraphDef* Def() const { return m_Def; } // the graph it plays (null before Bind)
    int CurrentState(int layer) const { return m_Layers[(size_t)layer].State; }
    const std::string& CurrentStateName(int layer) const;
    float StateTime(int layer) const { return m_Layers[(size_t)layer].StateTime; }
    bool PlayingTransitionClip(int layer) const { return m_Layers[(size_t)layer].Override != nullptr; }
    const ClipSource* TransitionClip(int layer) const { return m_Layers[(size_t)layer].Override; }
    float TransitionClipTime(int layer) const { return m_Layers[(size_t)layer].OverrideTime; }
    // A matchDistance transition clip plays (a stop fitted to the brake): its root motion is not the body's.
    bool TransitionClipMatchesDistance(int layer) const {
        const LayerRt& L = m_Layers[(size_t)layer];
        return L.Override != nullptr && L.OverrideMatchDistance;
    }
    // The clip leading the layer now (the transition clip, the state's clip, or the blend space's heaviest sample) and
    // its time (wrapped); null when nothing plays.
    const ClipSource* LeadClip(int layer) const;
    // The clips the layer sampled last Update and their blend weights (debug views).
    int PlayCount(int layer) const { return m_Layers[(size_t)layer].PlayCount; }
    const ClipSource* PlayClip(int layer, int k) const { return m_Layers[(size_t)layer].Plays[k].Clip; }
    float PlayWeight(int layer, int k) const { return m_Layers[(size_t)layer].Plays[k].Weight; }
    float PlayTime(int layer, int k) const; // the clip's time (wrapped)
    float LeadClipTime(int layer) const;
    float LayerWeight(int layer) const; // the layer's effective weight now
    // A layer's weight scaled by the caller (1: as authored), for this and later frames: a hip shot's lighter kick.
    void SetLayerScale(int layer, float scale) {
        if (layer > 0 && layer < (int)m_Layers.size()) m_Layers[(size_t)layer].Scale = std::clamp(scale, 0.0f, 1.0f);
    }
    int BlendStarts(int layer) const { return m_Layers[(size_t)layer].BlendStarts; } // diagnostics: blends begun so far
    bool Inertializing(int layer) const { return m_Layers[(size_t)layer].Inert.Blending(); }
    // Sets a layer's state directly (no transition, no blend): tests and tools.
    void ForceState(int layer, int state);

    // For the IK stage, from the last Update:
    float FootContact(int foot) const { return m_Contact[foot]; } // 0..1, the locomotion clips' contact weight
    float LeftHandIKWeight() const { return m_LeftHandIK; }
    float StrideWarp() const { return m_StrideWarp; }             // speed left over after play-rate matching (1 = none)
    float PlayRate(int layer) const { return m_Layers[(size_t)layer].Rate; }
    FootPhase CurrentFootPhase() const;

    // Carried bones (the graph's "carry"): re-places each in `pose` from its "with" bone by the relation the last Update
    // found, `globals` (model space, matching `pose`) kept in step. Update applies it already; a stage that moves the
    // "with" bone afterwards (foot grounding) calls it again.
    void ApplyCarries(Pose& pose, std::vector<glm::mat4>& globals) const;
    int CarryCount() const { return (int)m_Carry.size(); }
    // The carried bone in its "with" bone's frame, as the last Update blended it.
    const glm::mat4& CarryRelation(int i) const { return m_Carry[(size_t)i].Rel; }

private:
    struct Play {
        const ClipSource* Clip = nullptr;
        float Prev = 0.0f, Now = 0.0f; // clip seconds this frame covered: [Prev, Now), Now >= Prev (Now may pass Length)
        float Weight = 0.0f;
        int Sample = -1;               // the blend-space sample (or -1)
    };
    struct StateRt {
        const ClipSource* Clip = nullptr;
        std::vector<const ClipSource*> Samples; // blend space
        bool Loop = true;
        bool Markers = false;
        int MarkerCount = 0;
        std::vector<int> MarkerOffset; // per sample: its marker k + offset lines up with the first sample's k
        Pose RefPose;                     // additive layers
        std::vector<glm::quat> RefModel;  // mesh-space additive
        bool HaveRef = false;
    };
    struct LayerRt {
        int State = 0;
        int BlendStarts = 0; // transitions blended in since the start (diagnostics)
        int RefState = 0; // the last state that wasn't empty (additive reference while fading out)
        // The reference before RefState's, eased into RefState's over the transition (RefBlend 0..1 over RefBlendTime):
        // the layer's pose blends over it, so its delta against a reference switched at once jumped (aimed crouch ->
        // stand: the crouched aim pose against the standing reference dropped the chest and lunged it 17-27 cm a step).
        int PrevRef = -1;
        float RefBlend = 1.0f, RefBlendTime = 0.0f;
        Pose RefMix;
        std::vector<glm::quat> RefModelMix;
        float StateTime = 0.0f;
        float Time = 0.0f; // single clip: unwrapped seconds
        float Sync = 0.0f; // blend space: markers [0, M) or phase [0, 1)
        float Rate = 1.0f;
        float StrideWarp = 1.0f;
        const ClipSource* Override = nullptr; // a transition clip playing
        float OverrideTime = 0.0f;
        float OverrideBlendOut = 0.2f;
        bool OverrideMatchFoot = false;
        bool OverrideMatchDistance = false;
        bool OverrideReverse = false; // the playing transition clip is a matchReverse one
        bool LeadEnded = false; // the leading clip reached its end (a loop: a cycle's end) this frame
        float NormalizedTime = 0.0f;
        Play Plays[4];
        int PlayCount = 0;
        int Lead = -1;
        float Fade = 0.0f;
        float FadeTime = -1.0f; // the last transition's LayerFade (<= 0: the layer's FadeIn / FadeOut)
        float Scale = 1.0f;     // SetLayerScale
        bool LeadLoops = true;
        int Shown = 0; // frames shown since Bind (an inertialization needs one, its velocity two)
        Pose Target, Out, Prev, Prev2, Delta;
        Pose Samples[4];
        std::vector<glm::quat> DeltaModel;
        // The bones a masked layer uses (its mask's, plus their ancestors for a mesh-space additive), ascending; empty
        // = every bone. Only these are sampled, blended and layered.
        std::vector<int> Bones;
        Inertialization Inert;
        float LastDt = 1.0f / 60.0f;
        std::uint32_t Emitted[16] = {};
        int EmittedCount = 0;
    };

    void EnterState(int layerIndex, int state, const ClipSource* fromClip, float fromTime, bool matchFoot);
    void Advance(int layerIndex, float dt, const AnimParams& params);
    void BuildPlays(int layerIndex, float dt, const AnimParams& params, bool advance);
    bool CheckConditions(const AnimTransitionDef& t, const LayerRt& layer, const AnimParams& params) const;
    int PickTransitionClip(int layerIndex, int transition, const AnimParams& params) const; // a choice, -1 none
    void PlaceTime(int layerIndex, const ClipSource* fromClip, float fromTime, bool matchFoot);
    void StartBlend(LayerRt& layer, float duration);
    void EmitEvents(int layerIndex, const Play& play);
    void SampleLayer(int layerIndex);
    FootPhase LayerFootPhase(const LayerRt& layer) const;

    const AnimGraphDef* m_Def = nullptr;
    const Skeleton* m_Skel = nullptr;
    std::vector<BoneMask> m_Masks;
    std::vector<std::vector<StateRt>> m_States; // [layer][state]
    std::vector<std::vector<std::vector<const ClipSource*>>> m_TransitionClips; // [layer][transition][choice]
    std::vector<LayerRt> m_Layers;
    std::vector<AnimEventOut> m_Events;
    std::vector<glm::quat> m_ScratchA, m_ScratchB;
    struct CarryRt {
        int Bone = -1, With = -1;
        glm::mat4 Rel{1.0f};
    };
    std::vector<CarryRt> m_Carry;
    std::vector<glm::mat4> m_CarryGlobals;
    glm::mat4 CarryRelationIn(const Pose& pose, const CarryRt& c) const;
    float m_Contact[2] = {0.0f, 0.0f};
    float m_LeftHandIK = 1.0f;
    float m_StrideWarp = 1.0f;
};

} // namespace Anim
