#include "ThirdPersonWeapon.h"
#include "Core/Env.h"

#include "Animation/AnimPose.h"
#include "Animation/LibraryClips.h"
#include "Renderer/Resources/AssetLibrary.h"
#include "Components.h"
#include "Core/Paths.h"
#include "Log.h"
#include "Renderer/Model.h"
#include "World.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>

namespace {

float Smooth01(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

glm::quat RotationOf(const glm::mat4& m) {
    return glm::normalize(glm::quat_cast(glm::mat3(glm::normalize(glm::vec3(m[0])), glm::normalize(glm::vec3(m[1])),
                                                   glm::normalize(glm::vec3(m[2])))));
}

glm::mat4 Rigid(const glm::vec3& t, const glm::quat& r) {
    glm::mat4 m = glm::mat4_cast(r);
    m[3] = glm::vec4(t, 1.0f);
    return m;
}

// a toward b the way that q's sign gives (no shortest-path flip), s in 0..1; a full turn (a and b opposite signs of one
// rotation) is taken the short way instead.
glm::quat ArcTo(const glm::quat& a, const glm::quat& b, float s) {
    const float c = glm::dot(a, b);
    if (c < -0.9995f) return ArcTo(a, -b, s);
    if (c > 0.9995f) return glm::normalize(a * (1.0f - s) + b * s);
    const float angle = std::acos(c);
    return glm::normalize((a * std::sin((1.0f - s) * angle) + b * std::sin(s * angle)) / std::sin(angle));
}

glm::mat4 BlendRigid(const glm::mat4& a, const glm::mat4& b, float s) {
    return Rigid(glm::mix(glm::vec3(a[3]), glm::vec3(b[3]), s), glm::slerp(RotationOf(a), RotationOf(b), s));
}

// The action the body leaves out: shown by the first-person rig only.
constexpr const char* kFirstPersonOnly = "regrip";

bool FileOnDisk(const std::string& rel) {
    std::error_code ec;
    return std::filesystem::is_regular_file(ProjectPaths::Resolve(rel), ec);
}

float EventTime(const WeaponClipTiming& t, const char* name) {
    for (const WeaponEvent& e : t.Events)
        if (e.Name == name) return e.Time;
    return -1.0f;
}


} // namespace

// A hand's fingers turned as thirdPerson.leftHand / rightHand give them (in the hand's frame), over the first-person
// grip's; parents first (SetFingers poses each from its parent's posed frame).
void ThirdPersonWeapon::OverrideFingers(int side, const std::vector<std::pair<std::string, glm::quat>>& fingers, const Anim::Skeleton& skel) {
    const int hand = side == 0 ? m_HandL : m_HandR;
    std::vector<int>& nodes = m_FingerNodes[side];
    std::vector<glm::quat>& rots = m_FingerRot[side];
    for (const auto& [bone, inHand] : fingers) {
        const int n = skel.Find(bone);
        if (n < 0) continue;
        int up = skel.Parents[(size_t)n];
        while (up > hand) up = skel.Parents[(size_t)up];
        if (up != hand) continue;
        const auto it = std::find(nodes.begin(), nodes.end(), n);
        if (it != nodes.end()) {
            rots[(size_t)(it - nodes.begin())] = inHand;
        } else {
            nodes.push_back(n);
            rots.push_back(inHand);
        }
    }
    std::vector<size_t> order(nodes.size());
    for (size_t k = 0; k < order.size(); ++k) order[k] = k;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return nodes[a] < nodes[b]; });
    std::vector<int> n2; std::vector<glm::quat> r2;
    for (size_t k : order) { n2.push_back(nodes[k]); r2.push_back(rots[k]); }
    nodes = n2; rots = r2;
}

bool ThirdPersonWeapon::TrackBone(const Anim::ClipSource& clip, const Anim::Skeleton& skel, int frameBone,
                                  const glm::mat4& frameOffset, int bone, ClipEvents::HandTrack& out, float rate) {
    out.Points.clear();
    out.SampleRate = rate;
    if (frameBone < 0 || bone < 0 || frameBone >= skel.Count() || bone >= skel.Count() || !(rate > 0.0f)) return false;
    const float length = clip.Meta().Length;
    Anim::Pose pose;
    std::vector<glm::mat4> g;
    for (int i = 0; (float)i / rate <= length + 1e-4f; ++i) {
        clip.Sample(std::min((float)i / rate, length), pose);
        Anim::LocalToModel(skel, pose, g);
        const glm::mat4 frame = g[(size_t)frameBone] * frameOffset;
        out.Points.push_back(glm::vec3(AffineInverse(frame) * g[(size_t)bone][3]));
    }
    return !out.Points.empty();
}

float ThirdPersonWeapon::GripWeight(float distance) { return 1.0f - Smooth01((distance - 0.03f) / 0.07f); }

namespace {
float CurveAt(const std::vector<float>& curve, float t) {
    if (curve.empty()) return 1.0f;
    const float x = std::clamp(t * 30.0f, 0.0f, (float)(curve.size() - 1));
    const size_t i = (size_t)x;
    const size_t j = std::min(i + 1, curve.size() - 1);
    return glm::mix(curve[i], curve[j], x - (float)i);
}
} // namespace

float ThirdPersonWeapon::RightCurveAt(const ClipData& c, float t) { return CurveAt(c.RightCurve, t); }

float ThirdPersonWeapon::MotionEnd(const ClipData& c) {
    for (size_t k = c.Speed.size(); k-- > 0;)
        if (c.Speed[k] > kMotionEndSpeed) return std::min(c.Length, (float)(k + 1) / 30.0f);
    return c.Speed.empty() ? c.Length : 0.0f;
}

float ThirdPersonWeapon::GripCurveAt(const ClipData& c, float t) {
    if (c.GripCurve.empty()) return 1.0f;
    const float x = std::clamp(t * 30.0f, 0.0f, (float)(c.GripCurve.size() - 1));
    const size_t i = (size_t)x;
    const size_t j = std::min(i + 1, c.GripCurve.size() - 1);
    return glm::mix(c.GripCurve[i], c.GripCurve[j], x - (float)i);
}

const ThirdPersonWeapon::ClipData* ThirdPersonWeapon::FindClipData(const std::string& id) const {
    const auto it = m_ClipData.find(id);
    return it == m_ClipData.end() ? nullptr : &it->second;
}

const WeaponTimeWarp* ThirdPersonWeapon::Warp(const std::string& action, bool crouched) const {
    const auto it = m_Tp.find(action);
    if (it == m_Tp.end()) return nullptr;
    return &it->second.Warp[crouched ? 1 : 0];
}

bool ThirdPersonWeapon::MuzzleWorld(glm::mat4& out) const {
    if (!m_Spawned || !m_Placed) return false;
    out = m_MuzzleWorld;
    return true;
}

bool ThirdPersonWeapon::SightWorld(glm::mat4& out) const {
    if (!m_Placed || !m_HaveSight) return false;
    glm::mat4 sight(1.0f);
    if (!m_Gun || !m_Gun->NodeModelTransform(m_SightNode, sight)) return false;
    out = m_GunWorld * sight * m_Def->FirstPerson.Sight.Offset.Matrix();
    return true;
}

static glm::vec3 BackInBone(const Anim::Skeleton& skel, int bone); // straight back off the body, in `bone`'s frame at bind

bool ThirdPersonWeapon::Spawn(World& world, AssetLibrary& assets, const WeaponDefinition& def, const Anim::Skeleton& skel,
                              const Anim::LibraryClipProvider& clips, std::string* why, const WeaponHandGrip* handGrip) {
    Despawn(nullptr);
    auto fail = [&](const std::string& w) {
        if (why) *why = w;
        m_Gun.reset();
        m_ClipData.clear();
        m_Tp.clear();
        m_Rig.clear();
        return false;
    };
    if (!FileOnDisk(def.WeaponModel)) return fail(def.WeaponModel + " is not on disk");
    m_Skel = &skel;
    m_Gun = assets.InstantiateModel(ProjectPaths::Resolve(def.WeaponModel));
    if (!m_Gun || !m_Gun->IsSkinned()) return fail("the weapon model did not import as a skinned rig");
    m_Def = &def;
    m_ClassHash = Anim::AnimHash(WeaponClassName(def.Class));
    m_IdHash = Anim::AnimHash(def.Id);
    m_IkHandGun = skel.Find(def.ThirdPersonAttach.Bone);
    m_HolsterBone = skel.Find(def.Holster.Bone);
    m_HandL = skel.Find("hand_l");
    m_HandR = skel.Find("hand_r");
    m_LowerArmR = skel.Find("lowerarm_r");
    m_ActionBone = def.ThirdPersonActionAttach.Bone.empty() ? -1 : skel.Find(def.ThirdPersonActionAttach.Bone);
    m_ActionAttach = def.ThirdPersonActionAttach.Offset.Matrix();
    m_FollowHand = false;
    if (!def.ThirdPersonActionAttach.Bone.empty() && m_ActionBone < 0)
        return fail("the body has no " + def.ThirdPersonActionAttach.Bone + " (thirdPerson.actionAttach)");
    if (m_IkHandGun < 0 || m_HolsterBone < 0 || m_HandL < 0 || m_HandR < 0)
        return fail("the body has no " + def.ThirdPersonAttach.Bone + " / " + def.Holster.Bone + " / hand bones");
    m_RootNode = m_Gun->NodeIndex(def.FirstPerson.WeaponRoot);
    m_MuzzleNode = m_Gun->NodeIndex(def.Muzzle.Bone);
    m_MagNode = def.MagazineBone.empty() ? -1 : m_Gun->NodeIndex(def.MagazineBone);
    m_ShellNode = def.ShellBone.empty() ? -1 : m_Gun->NodeIndex(def.ShellBone);
    const int gripNode = m_Gun->NodeIndex(def.LeftHandGrip.Bone);
    m_GripNode = gripNode;
    // The single-shot recoil clip starts where its round leaves: the fire action's third-person "shot" mark (a pistol's
    // own Fire clip), else the Rifle pack's (FireSingle kicks 0.03 s in, FirePowerful on its first frame).
    m_FireLead = def.Class == WeaponClass::Shotgun ? 0.0f : kSingleClipLead;
    if (const WeaponAction* fire = def.FindAction("fire"))
        for (const WeaponEvent& e : fire->ThirdPerson.Timing.Events)
            if (e.Name == "shot") m_FireLead = e.Time;
    if (m_RootNode < 0 || m_MuzzleNode < 0 || gripNode < 0) return fail("the weapon rig has no root / muzzle / grip bone");
    m_SpareNodes.clear();
    for (const std::string& b : def.FirstPerson.SpareMagazineBones)
        if (const int n = m_Gun->NodeIndex(b); n >= 0) m_SpareNodes.push_back(n);
    m_AllNodes.assign(1, 0); // the root node's subtree is the whole gun
    m_Gun->BindLocalPose(m_Bind);
    m_Gun->SetLocalPose(m_Bind);
    glm::mat4 rootBind(1.0f), gripBind(1.0f), magBind(1.0f);
    m_Gun->NodeModelTransform(m_RootNode, rootBind);
    m_Gun->NodeModelTransform(gripNode, gripBind);
    if (m_MagNode >= 0) m_Gun->NodeModelTransform(m_MagNode, magBind);
    const glm::mat4 toRoot = AffineInverse(rootBind);
    m_Attach = def.ThirdPersonAttach.Offset.Matrix();
    m_Holster = def.Holster.Offset.Matrix();
    m_LeftGripOffset = def.LeftHandGrip.Offset.Matrix();
    const bool fpGrip = handGrip && handGrip->Valid;
    for (int s = 0; s < 2; ++s) {
        m_FingerNodes[s].clear();
        m_FingerRot[s].clear();
    }
    if (fpGrip) {
        // The gun stays where the clips carry it (the gun bone's frame x the weapon's attach: upright, its bore down the
        // clips' prop's). The hands come to it as the first-person grip holds it: the clips' own wrists were authored
        // around another gun's grip (the Rifle pack's M4: the AK's grip sits ~70 degrees round from that hand's roll).
        m_LeftGripOffset = handGrip->LeftInGrip;
        const int hands[2] = {m_HandL, m_HandR};
        for (int s = 0; s < 2; ++s)
            for (const WeaponHandGrip::Finger& fg : handGrip->Fingers[s]) {
                const int n = skel.Find(fg.Bone);
                if (n < 0) continue;
                int up = skel.Parents[(size_t)n];
                while (up > hands[s]) up = skel.Parents[(size_t)up];
                if (up != hands[s]) continue; // not below this hand on the body
                m_FingerNodes[s].push_back(n);
                m_FingerRot[s].push_back(fg.InHand);
            }
    }
    // The body's own left hand on this gun, where the weapon has one (thirdPerson.leftHand): its hand and fingers over the
    // first-person grip's, the hand shift with it.
    glm::vec3 leftShift = def.ThirdPersonLeftHandShift;
    if (def.ThirdPersonLeftHand.Valid) {
        const WeaponDefinition::ThirdPersonHand& h = def.ThirdPersonLeftHand;
        m_LeftGripOffset = glm::translate(glm::mat4(1.0f), h.Position) * glm::mat4_cast(h.Rotation);
        leftShift = glm::vec3(0.0f);
        OverrideFingers(0, h.Fingers, skel);
    }
    if (def.ThirdPersonRightHand.Valid) OverrideFingers(1, def.ThirdPersonRightHand.Fingers, skel);
    m_FingerAim.clear();
    if (def.ThirdPersonRightHand.Valid && !def.ThirdPersonRightHand.AimFingers.empty()) {
        m_FingerAim = m_FingerRot[1];
        for (const auto& [bone, q] : def.ThirdPersonRightHand.AimFingers) {
            const auto it = std::find(m_FingerNodes[1].begin(), m_FingerNodes[1].end(), skel.Find(bone));
            if (it != m_FingerNodes[1].end()) m_FingerAim[(size_t)(it - m_FingerNodes[1].begin())] = q;
        }
    }
    m_LeftHandShift = leftShift;
    m_CheekLift = def.ThirdPersonCheekLift;
    m_CrouchUpright = def.ThirdPersonCrouchUpright;
    if (fpGrip)
        Log::Info("[ThirdPersonWeapon] " + def.Id + ": the first-person grip, fingers " + std::to_string(m_FingerNodes[0].size()) +
                  " left / " + std::to_string(m_FingerNodes[1].size()) + " right");
    m_GripL = glm::translate(glm::mat4(1.0f), m_LeftHandShift) * toRoot * gripBind * m_LeftGripOffset;
    m_GripLNow = m_GripL;
    {
        glm::mat4 muzzleBind(1.0f);
        m_Gun->NodeModelTransform(m_MuzzleNode, muzzleBind);
        m_MuzzleOnBone = m_Attach * toRoot * muzzleBind * def.Muzzle.Offset.Matrix();
        // The sights: their eye point, on the gun's own bone (the cheek weld brings the eye onto their line).
        const int sightNode = def.FirstPerson.Sight.Bone.empty() ? -1 : m_Gun->NodeIndex(def.FirstPerson.Sight.Bone);
        glm::mat4 sightBind(1.0f);
        m_HaveSight = sightNode >= 0 && m_Gun->NodeModelTransform(sightNode, sightBind);
        m_SightNode = sightNode;
        if (m_HaveSight) m_SightOnBone = m_Attach * toRoot * sightBind * def.FirstPerson.Sight.Offset.Matrix();
        m_RaiseOnBone = glm::vec3(0.0f);
        if (m_HaveSight)
            for (int a = 0; a < 3; ++a) // the sights' axes, unit length (the attach may scale)
                if (const glm::vec3 axis(m_SightOnBone[a]); glm::length(axis) > 1e-6f)
                    m_RaiseOnBone += glm::normalize(axis) * def.ThirdPersonAimOffset[a];
    }
    // The gun's shape on its bone, for keeping it out of the torso: its triangles (skinned at bind; the round and the
    // magazines left out, as props) as its cross-sections along the sights' axes.
    m_Shape = Anim::GunShape();
    m_ShapeNoStock = m_StockShape = Anim::GunShape();
    if (def.ThirdPersonTorsoGuard) {
        const glm::mat4 onBone = m_Attach * toRoot; // (the gun model -> its root -> the bone)
        auto prop = [&](int node) {
            return node >= 0 && (node == m_ShellNode || node == m_MagNode ||
                                 std::find(m_SpareNodes.begin(), m_SpareNodes.end(), node) != m_SpareNodes.end());
        };
        // A folding stock (holsterSling.fold) is also kept apart, on its own node: the gun as drawn, whatever the fold
        // (Place's transit guard), is the rest on the bone and the stock where its node is.
        const int foldNode = def.HolsterSlingFoldNode.empty() || !m_HaveSight ? -1 : m_Gun->NodeIndex(def.HolsterSlingFoldNode);
        auto underFold = [&](int node) {
            for (int at = node; foldNode >= 0 && at >= 0; at = m_Gun->NodeParent(at))
                if (at == foldNode) return true;
            return false;
        };
        std::vector<glm::mat4> palette((size_t)std::max(m_Gun->BoneCount(), 0), glm::mat4(1.0f));
        for (int b = 0; b < m_Gun->BoneCount(); ++b) {
            glm::mat4 node(1.0f);
            if (m_Gun->BoneNode(b) >= 0) m_Gun->NodeModelTransform(m_Gun->BoneNode(b), node);
            palette[(size_t)b] = node * m_Gun->InverseBindMatrix(b);
        }
        // part: -1 the whole gun, 0 all but the folding stock, 1 the folding stock alone; corners into `frame` (from the
        // gun model), the gun's axes there `axes`.
        auto shapeOf = [&](int part, const glm::mat4& frame, const glm::mat3& axes) {
            std::vector<glm::vec3> corners;
            std::vector<std::uint32_t> tris;
            for (int mi = 0; mi < m_Gun->MeshCount(); ++mi) {
                const ModelMesh& mesh = m_Gun->Mesh(mi);
                const auto& pos = mesh.LocalPositions();
                const auto& idx = mesh.LocalIndices();
                const bool skinned = mesh.Skinned() && mesh.Skin().size() == pos.size();
                const std::uint32_t base = (std::uint32_t)corners.size();
                std::vector<char> out(pos.size(), 0);
                for (size_t v = 0; v < pos.size(); ++v) {
                    glm::vec3 at = pos[v];
                    if (skinned) {
                        const SkinInfluence& inf = mesh.Skin()[v];
                        glm::vec4 p(0.0f);
                        float sum = 0.0f, best = 0.0f;
                        int top = -1;
                        for (int k = 0; k < MAX_BONE_INFLUENCE; ++k) {
                            const int b = (int)inf.Bones[k];
                            if (inf.Weights[k] <= 0.0f || b < 0 || (size_t)b >= palette.size()) continue;
                            p += inf.Weights[k] * (palette[(size_t)b] * glm::vec4(pos[v], 1.0f));
                            sum += inf.Weights[k];
                            if (inf.Weights[k] > best) best = inf.Weights[k], top = b;
                        }
                        if (sum > 0.0f) at = glm::vec3(p) / sum;
                        out[v] = top >= 0 && prop(m_Gun->BoneNode(top)) ? 1 : 0;
                        if (part >= 0 && (top < 0 || underFold(m_Gun->BoneNode(top)) != (part == 1))) out[v] = 1;
                    } else if (part == 1) {
                        out[v] = 1;
                    }
                    corners.emplace_back(frame * glm::vec4(at, 1.0f));
                }
                for (size_t t = 0; t + 2 < idx.size(); t += 3) {
                    const unsigned a = idx[t], b = idx[t + 1], c = idx[t + 2];
                    if (a >= pos.size() || b >= pos.size() || c >= pos.size() || out[a] || out[b] || out[c]) continue;
                    tris.insert(tris.end(), {base + a, base + b, base + c});
                }
            }
            return Anim::GunShape::FromTriangles(corners, tris, axes);
        };
        const glm::mat3 axes(m_HaveSight ? m_SightOnBone : m_Attach);
        m_Shape = shapeOf(-1, onBone, axes);
        m_ShapeFromModel = onBone;
        if (foldNode >= 0) {
            // Both on the bone at bind: the stock's moves with its node's (Place: the node now against its bind).
            m_Gun->NodeModelTransform(foldNode, m_StockAtBind);
            m_ShapeNoStock = shapeOf(0, onBone, axes);
            m_StockShape = shapeOf(1, onBone, axes);
        }
        Log::Info("[ThirdPersonWeapon] " + def.Id + ": torso guard shape, " + std::to_string(m_Shape.NY) + " x " + std::to_string(m_Shape.NZ) +
                  " cells" + (foldNode >= 0 ? " (the folding stock also apart)" : ""));
    }

    const glm::mat4 magInRoot = toRoot * magBind;
    const glm::vec3 magwell(magInRoot[3]), grip(m_GripL[3]);

    // The third-person clips, measured.
    m_ClipData.clear();
    m_Tp.clear();
    std::vector<glm::mat4> g;
    Anim::Pose pose;
    // The bone a clip carries the gun on, and the gun root's offset there.
    auto carrier = [&](bool onHand) { return onHand ? m_ActionBone : m_IkHandGun; };
    auto carried = [&](bool onHand) { return onHand ? m_ActionAttach : m_Attach; };
    auto measure = [&](const std::string& id, const WeaponClipTiming& timing, bool onHand) -> const ClipData* {
        if (auto it = m_ClipData.find(id); it != m_ClipData.end()) return &it->second;
        const Anim::ClipSource* c = clips.FindClip(id);
        if (!c) return nullptr;
        ClipData& d = m_ClipData[id];
        d.Clip = c;
        d.Length = c->Meta().Length;
        d.OnHand = onHand;
        ClipEvents::HandTrack hand;
        TrackBone(*c, skel, carrier(onHand), carried(onHand), m_HandL, hand);
        d.GripCurve.clear();
        for (const glm::vec3& p : hand.Points) d.GripCurve.push_back(GripWeight(glm::length(p - grip)));
        d.RightCurve.clear();
        if (onHand && m_ActionBone != m_HandR) { // a set carried on its own gun bone (the AK's)
            ClipEvents::HandTrack right;
            TrackBone(*c, skel, carrier(onHand), carried(onHand), m_HandR, right);
            bool lets = false;
            for (const glm::vec3& p : right.Points) {
                d.RightCurve.push_back(GripWeight(glm::length(p - right.Points.front())));
                lets = lets || d.RightCurve.back() < 1.0f;
            }
            if (!lets) d.RightCurve.clear();
        }
        {
            // How fast the hands move through the take (the body's frame), for the warp's pacing.
            ClipEvents::HandTrack l, r;
            TrackBone(*c, skel, 0, glm::mat4(1.0f), m_HandL, l);
            TrackBone(*c, skel, 0, glm::mat4(1.0f), m_HandR, r);
            const std::size_t n = std::min(l.Points.size(), r.Points.size());
            d.Speed.assign(n, 0.0f);
            for (std::size_t k = 1; k < n; ++k)
                d.Speed[k] = 30.0f * (glm::length(l.Points[k] - l.Points[k - 1]) + glm::length(r.Points[k] - r.Points[k - 1]));
            if (n > 1) d.Speed[0] = d.Speed[1];
        }
        d.Grab = EventTime(timing, "grab");
        d.Release = EventTime(timing, "release");
        d.MagOut = EventTime(timing, "mag_out");
        d.MagIn = EventTime(timing, "mag_in");
        d.RoundIn = EventTime(timing, "round_in");
        d.ShellGrab = EventTime(timing, "shell_grab");
        d.ShellIn = EventTime(timing, "shell_in");
        if (d.MagOut >= 0.0f) { // the magazine as the hand takes it: seated, in the hand's frame
            c->Sample(d.MagOut, pose);
            Anim::LocalToModel(skel, pose, g);
            d.HandToMag = AffineInverse(g[(size_t)m_HandL]) * g[(size_t)carrier(onHand)] * carried(onHand) * magInRoot;
        }
        return &d;
    };
    bool haveGripR = false;
    for (const WeaponAction& a : def.Actions) {
        const WeaponThirdPersonClips& tp = a.ThirdPerson;
        if (tp.Body.empty() || a.Id == "fire") continue; // fire is the recoil layer, at the round's cadence
        // The regrip is first person only: the body's clip twitched the whole upper body for a hand's shift on the grip.
        if (a.Id == kFirstPersonOnly) continue;
        if (tp.OnHand && m_ActionBone < 0) return fail("actions." + a.Id + ".thirdPerson.onHand: no thirdPerson.actionAttach");
        TpAction& t = m_Tp[a.Id];
        t.Kind = Anim::AnimActionForWeaponAction(a.Id);
        t.LeftOnGun = tp.LeftHandOnGun;
        for (int crouched = 0; crouched < 2; ++crouched) {
            const std::string& id = tp.BodyFor(crouched != 0);
            const WeaponClipTiming& timing = tp.TimingFor(crouched != 0);
            const ClipData* d = measure(id, timing, tp.OnHand);
            if (!d) return fail("actions." + a.Id + ": third-person clip " + id + " is not in the library");
            t.Clip[crouched] = d;
            const float length = timing.Length > 0.0f ? timing.Length : d->Length;
            std::string err;
            if (!WeaponTimeWarp::Build(a.Duration, a.Events, length, timing.Events, t.Warp[crouched], &err))
                return fail("actions." + a.Id + ".thirdPerson: " + err);
            // A take stretched or squeezed onto the timeline gives and takes its time at its slow frames, not uniformly
            // (the AK's 2 s reload on a 2.83 s timeline was slow motion through the magazine change).
            t.Warp[crouched].Pace(d->Speed);
            // The aim poses (the reloads start in one) hold the gun where the right hand's grip is, and the muzzle
            // the aim takes its line from.
            if (t.Kind == Anim::AnimAction::Reload || t.Kind == Anim::AnimAction::ReloadStart) {
                d->Clip->Sample(0.0f, pose);
                Anim::LocalToModel(skel, pose, g);
                const glm::mat4 root = g[(size_t)carrier(d->OnHand)] * carried(d->OnHand);
                glm::mat4 muzzleBind(1.0f);
                m_Gun->NodeModelTransform(m_MuzzleNode, muzzleBind);
                m_AimMuzzle[crouched] = root * toRoot * muzzleBind * def.Muzzle.Offset.Matrix();
                if (!haveGripR) m_GripR = fpGrip ? handGrip->RightInRoot : AffineInverse(root) * g[(size_t)m_HandR];
                haveGripR = true;
            }
        }
    }
    if (!haveGripR) return fail("no reload names a third-person clip (the aim pose's grip comes from it)");
    // The clips' own grip: the gun the left hand meets in a clip is placed by it (the hand's move below only moves the hand).
    const glm::mat4 clipGripR = m_GripR;
    if (def.ThirdPersonRightHand.Valid && def.ThirdPersonRightHand.HasPose) // the body's own right hand: moved on the grip
        m_GripR = m_GripR * glm::translate(glm::mat4(1.0f), def.ThirdPersonRightHand.Position) * glm::mat4_cast(def.ThirdPersonRightHand.Rotation);
    // The left hand on the gun, whole, per 1/60 s (a leftHandOnGun's: at 1/30 s a hand going round the gun at speed cut
    // the corners of its path through it), in the frame of the gun as the clip's right hand
    // holds it by the grip (an onHand clip's carry offset can be off that grip by a little: the body's right hand is
    // taken onto the grip, so the gun the left hand meets is the grip's). On the pump while it holds the grip's place and
    // turn: across the bore at most a few mm off it, along it within the pump's travel (the 870's 7.5 cm, the bore the
    // root's +y).
    {
        const glm::quat gripTurn = glm::normalize(glm::quat_cast(glm::mat3(m_GripL)));
        for (auto& [id, d] : m_ClipData) {
            d.HandInRoot.clear();
            d.OnPump.clear();
            d.FingersInHand.clear();
            for (int i = 0; (float)i / kHandRate <= d.Length + 1e-4f; ++i) {
                d.Clip->Sample(std::min((float)i / kHandRate, d.Length), pose);
                Anim::LocalToModel(skel, pose, g);
                const glm::mat4 frame = d.OnHand && m_ActionBone == m_HandR ? g[(size_t)m_HandR] * AffineInverse(clipGripR)
                                                                           : g[(size_t)carrier(d.OnHand)] * carried(d.OnHand);
                const glm::mat4 h = AffineInverse(frame) * g[(size_t)m_HandL];
                d.HandInRoot.push_back(h);
                const glm::quat handTurn = glm::normalize(glm::quat_cast(glm::mat3(g[(size_t)m_HandL])));
                std::vector<glm::quat> fingers;
                for (int n : m_FingerNodes[0])
                    fingers.push_back(glm::normalize(glm::inverse(handTurn) * glm::quat_cast(glm::mat3(g[(size_t)n]))));
                d.FingersInHand.push_back(std::move(fingers));
                const glm::vec3 e = glm::vec3(h[3]) - grip;
                const float across = glm::length(glm::vec2(e.x, e.z)), along = e.y;
                const float turn = glm::degrees(glm::angle(glm::normalize(glm::quat_cast(glm::mat3(h))) * glm::inverse(gripTurn)));
                d.OnPump.push_back((1.0f - Smooth01((across - 0.004f) / 0.016f)) * (1.0f - Smooth01((turn - 6.0f) / 10.0f)) *
                                   (1.0f - Smooth01((-along - 0.005f) / 0.02f)) * (1.0f - Smooth01((along - 0.085f) / 0.02f)));
            }
            // In time, not only in space: the gate switched as fast as the clip's hand crossed it (the 870 empty start's
            // 0.07 -> 0.68 -> 1 in 3 samples, the hand jerked onto the pump whatever the clip did). Widened by
            // kPumpWiden samples and averaged over a raised cosine of kPumpSoften either side: whole wherever the gate
            // was, ramped over 0.2 s around it. The fingers' track averaged the same way over kFingerSoften (a finger
            // key's turn in 1-2 samples spiked the middle finger 12-20 mm/step^2).
            const int n = (int)d.OnPump.size();
            std::vector<float> wide((size_t)n, 0.0f);
            for (int i = 0; i < n; ++i)
                for (int k = std::max(0, i - kPumpWiden); k <= std::min(n - 1, i + kPumpWiden); ++k)
                    wide[(size_t)i] = std::max(wide[(size_t)i], d.OnPump[(size_t)k]);
            auto soften = [n](int i, int half, auto&& at) {
                float weight = 0.0f;
                for (int k = -half; k <= half; ++k) {
                    const int j = std::clamp(i + k, 0, n - 1);
                    const float w = 0.5f + 0.5f * std::cos(glm::pi<float>() * (float)k / (float)(half + 1));
                    at(j, w);
                    weight += w;
                }
                return weight;
            };
            for (int i = 0; i < n; ++i) {
                float sum = 0.0f;
                const float weight = soften(i, kPumpSoften, [&](int j, float w) { sum += w * wide[(size_t)j]; });
                d.OnPump[(size_t)i] = std::clamp(sum / weight, 0.0f, 1.0f);
            }
            const std::vector<std::vector<glm::quat>> raw = d.FingersInHand;
            for (int i = 0; i < n && i < (int)raw.size(); ++i)
                for (size_t f = 0; f < raw[(size_t)i].size(); ++f) {
                    const glm::quat mid = raw[(size_t)i][f];
                    glm::vec4 sum(0.0f);
                    soften(i, kFingerSoften, [&](int j, float w) {
                        if (f >= raw[(size_t)j].size()) return;
                        const glm::quat q = glm::dot(raw[(size_t)j][f], mid) < 0.0f ? -raw[(size_t)j][f] : raw[(size_t)j][f];
                        sum += w * glm::vec4(q.x, q.y, q.z, q.w);
                    });
                    if (glm::length(sum) > 1e-6f) d.FingersInHand[(size_t)i][f] = glm::normalize(glm::quat(sum.w, sum.x, sum.y, sum.z));
                }
        }
    }

    // The weapon rig's own clips (the bolt, the magazine), on the first-person timing.
    m_Rig.clear();
    for (const WeaponAction& a : def.Actions) {
        if (a.FirstPerson.Weapon.empty() || !FileOnDisk(a.FirstPerson.Weapon) || a.Id == kFirstPersonOnly) continue;
        std::string err;
        auto clip = WeaponClip::Load(ProjectPaths::Resolve(a.FirstPerson.Weapon), err);
        if (!clip) return fail(a.FirstPerson.Weapon + ": " + err);
        RigAction& r = m_Rig[a.Id];
        if (!r.Clip.Bind(clip, *m_Gun)) return fail(a.FirstPerson.Weapon + " names no node of the weapon");
        const float length = a.FirstPerson.Timing.Length > 0.0f ? a.FirstPerson.Timing.Length : clip->Length();
        if (!WeaponTimeWarp::Build(a.Duration, a.Events, length, a.FirstPerson.Timing.Events, r.Warp, &err))
            return fail("actions." + a.Id + ".firstPerson: " + err);
    }

    // The parts that load a round: the round in the left hand as the first-person clip holds it (the data), and where
    // the weapon rig seats it at round_in (its first-person clip's event).
    if (m_ShellNode >= 0) {
        for (const WeaponAction& a : def.Actions) {
            const auto tp = m_Tp.find(a.Id);
            const auto rig = m_Rig.find(a.Id);
            if (tp == m_Tp.end() || rig == m_Rig.end() || !a.FirstPerson.HasShellInHand) continue;
            float rigRoundIn = EventTime(a.FirstPerson.Timing, "round_in");
            if (rigRoundIn < 0.0f)
                for (const WeaponEvent& e : a.Events)
                    if (e.Name == "round_in") rigRoundIn = rig->second.Warp.ClipTime(e.Time);
            if (rigRoundIn < 0.0f) continue;
            m_Pose = m_Bind;
            rig->second.Clip.Apply(rigRoundIn, m_Pose);
            m_Gun->SetLocalPose(m_Pose);
            glm::mat4 root(1.0f), shell(1.0f);
            m_Gun->NodeModelTransform(m_RootNode, root);
            m_Gun->NodeModelTransform(m_ShellNode, shell);
            tp->second.HasShell = true;
            tp->second.ShellInHand = a.ThirdPerson.HasShellInHand ? a.ThirdPerson.ShellInHand.Matrix() : a.FirstPerson.ShellInHand.Matrix();
            tp->second.OwnInsert = a.ThirdPerson.HasShellInHand;
            tp->second.SeatInRoot = AffineInverse(root) * shell;
        }
        m_Gun->SetLocalPose(m_Bind);
    }

    m_Entity = world.CreateModelEntity(m_Gun, glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(1.0f), "Quantum's gun (runtime)");
    world.Registry.emplace_or_replace<PlayerBodyTag>(m_Entity);
    if (auto* rc = world.Registry.try_get<RenderableComponent>(m_Entity); rc && world.ModelOf(*rc)) {
        MaterialSlots slots = world.MaterialsOf(*rc);
        assets.ApplyMaterialRemap(*world.ModelOf(*rc), slots);
        world.SetMaterials(*rc, std::move(slots));
    }
    if (def.HolsterSling && m_HaveSight) m_Holster = SlingOffset(def, skel);
    m_SlingOut = BackInBone(skel, m_HolsterBone);
    m_FoldNode = def.HolsterSlingFoldNode.empty() || !m_HaveSight ? -1 : m_Gun->NodeIndex(def.HolsterSlingFoldNode);
    if (m_FoldNode >= 0) {
        std::vector<LocalTRS> bindPose;
        m_Gun->BindLocalPose(bindPose);
        m_FoldBind = bindPose[(size_t)m_FoldNode].ToMatrix();
        m_FoldParent = glm::mat4(1.0f);
        if (const int parent = m_Gun->NodeParent(m_FoldNode); parent >= 0) m_Gun->NodeModelTransform(parent, m_FoldParent);
        glm::mat4 rootAtBind(1.0f);
        m_Gun->NodeModelTransform(m_RootNode, rootAtBind);
        m_FoldSights = rootAtBind * AffineInverse(m_Attach) * m_SightOnBone;
        m_FoldSide = def.HolsterSlingFoldSide;
        m_Fold = m_InHand ? 0.0f : 1.0f;
    }
    m_SlingLayer = m_SlingLayerNow = 0.0f;
    m_TransitTurn = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    m_SwayLive = false;
    m_Fittings.Spawn(world, assets, def, *m_Gun, 0.0f);
    m_SceneLoads = world.SceneLoads;
    m_Shown = nullptr;
    m_Live = false;
    m_Drawn = m_InHand = false;
    m_HandBlend = 0.0f;
    m_SinceShot = 1e3f;
    m_Auto = false;
    m_Swap = 0.0f;
    m_Placed = false;
    m_HiddenFromCamera = false;
    m_InsertWeight = 0.0f;
    m_Spawned = true;
    return true;
}

void ThirdPersonWeapon::Despawn(World* world) {
    if (world && m_Spawned && world->SceneLoads == m_SceneLoads && world->Registry.valid(m_Entity))
        world->DestroyEntityAndChildren(m_Entity);
    if (world) m_Fittings.Despawn(*world);
    m_Entity = entt::null;
    m_Gun.reset();
    m_ClipData.clear();
    m_Tp.clear();
    m_Rig.clear();
    m_Shown = nullptr;
    m_Spawned = false;
    m_Placed = false;
}

void ThirdPersonWeapon::Drive(const Input& in, Anim::AnimParams& p, Anim::AnimFrameInput& f) {
    f.LeftHandIK = f.RightHandIK = false;
    f.FollowWeight = 0.0f;
    LeftHandWeight = 0.0f;
    LeftOnMagazine = false;
    ActionClipTime = -1.0f;
    ActionClip.clear();
    if (!m_Spawned || !in.Controller) {
        m_Drawn = m_InHand = false;
        return;
    }
    const float dt = std::max(in.Dt, 0.0f);
    const WeaponController& c = *in.Controller;
    const WeaponActionTimeline& tl = c.Timeline();
    const WeaponAction* action = tl.Playing() ? tl.Action() : nullptr;
    m_Drawn = !c.Holstered();
    p.WeaponClass = m_Drawn ? m_ClassHash : 0u;
    p.Weapon = m_Drawn ? m_IdHash : 0u;

    // The action shown: the playing one's clip at its warped time; once it is over, the rest of its clip at 1x until
    // anything else starts (or the posture changes).
    const TpAction* tp = nullptr;
    if (action)
        if (auto it = m_Tp.find(action->Id); it != m_Tp.end()) tp = &it->second;
    // A melee whose clip has stopped moving before its timeline ends lets go of the body there: the layer fades out of
    // the last of its motion, not out of a statue held to the action's end (the AK's stood still 0.2 s, then lurched).
    if (tp != m_Cut || (tp && tl.Time() < m_CutAt)) m_Cut = nullptr; // (another action, or the same one again)
    if (tp && tp == m_Cut) tp = nullptr;
    if (tp && tp->Kind == Anim::AnimAction::Melee) {
        const ClipData* d = tp->Clip[in.Crouched ? 1 : 0];
        const float stops = d ? MotionEnd(*d) : 0.0f, still = stops - kMotionEndLead;
        if (d && still > 0.0f && stops < d->Length - 1.0f / 30.0f && tp->Warp[in.Crouched ? 1 : 0].ClipTime(tl.Time()) >= still) {
            m_Cut = tp;
            m_CutAt = tl.Time();
            tp = nullptr;
            if (m_Shown && m_Live) m_Shown = nullptr;
        }
    }
    if (tp) {
        m_Shown = tp;
        m_Live = true;
        m_ShownCrouched = in.Crouched;
        m_ClipTime = tp->Warp[in.Crouched ? 1 : 0].ClipTime(tl.Time());
    } else if (m_Shown && m_Live) {
        m_Live = false;
        // On from where the live clip left it: a frame on, never that frame again (a timeline whose last frame sat on its
        // end showed the clip's last frame twice, a one-frame freeze mid-motion).
        m_ClipTime = std::max(m_Shown->Warp[m_ShownCrouched ? 1 : 0].ClipLength(), m_ClipTime + dt);
    } else if (m_Shown) {
        m_ClipTime += dt;
    }
    if (m_Shown && !m_Live) {
        const ClipData* d = m_Shown->Clip[m_ShownCrouched ? 1 : 0];
        // A draw hands over to the hold where its timeline ends: the layer fades out from the clip still moving (the
        // graph carries that motion on and eases it out), one move to the hold. The 870's rest after its timeline
        // swung the gun 4 cm forward and back, dipped it 3 cm, stood still 0.1 s, and only then faded to the hold: a
        // second move, the gun overshooting the hold on the way.
        const bool stopped = d && m_Shown->Kind == Anim::AnimAction::Draw;
        if (tl.Playing() || in.Crouched != m_ShownCrouched || !d || m_ClipTime >= d->Length || stopped) m_Shown = nullptr;
    }
    const ClipData* clip = m_Shown ? m_Shown->Clip[m_ShownCrouched ? 1 : 0] : nullptr;
    p.Action = clip ? m_Shown->Kind : Anim::AnimAction::None;
    p.ActionTime = clip ? m_ClipTime : 0.0f;
    if (clip) {
        ActionClipTime = m_ClipTime;
        for (const auto& [id, d] : m_ClipData)
            if (&d == clip) ActionClip = id;
    }

    // In the hand: drawn, from the draw's grab to the holster's release.
    bool inHand = m_Drawn;
    if (clip && m_Shown->Kind == Anim::AnimAction::Draw && m_Live) inHand = m_ClipTime >= (clip->Grab >= 0.0f ? clip->Grab : 0.0f);
    if (clip && m_Shown->Kind == Anim::AnimAction::Holster)
        inHand = m_Live && m_ClipTime < (clip->Release >= 0.0f ? clip->Release : clip->Length);
    // A clip that never takes the gun to the holster (no grab, no release): carried there by hand (see kStowSeconds).
    {
        const bool carryHolster = clip && m_Shown->Kind == Anim::AnimAction::Holster && m_Live && clip->Release < 0.0f;
        const bool carryDraw = clip && m_Shown->Kind == Anim::AnimAction::Draw && clip->Grab < 0.0f;
        if (m_CarryClip && !carryHolster && !m_Drawn && !clip) m_StowTime = 0.0f; // the holster clip just ended: stow
        m_CarryClip = carryHolster;
        if (m_Drawn || clip) m_StowTime = -1.0f;
        if (m_Drawn || clip || m_HandBlend <= 0.0f) m_LettingGo = false;
        m_StowMix = m_LettingGo ? 1.0f : 0.0f;
        if (carryHolster) {
            inHand = true;
        } else if (m_StowTime >= 0.0f) {
            m_StowTime += dt;
            const float s = std::min(m_StowTime / kStowSeconds, 1.0f);
            m_StowMix = s * s * (3.0f - 2.0f * s);
            inHand = s < 1.0f;
            if (!inHand) {
                m_StowTime = -1.0f;
                m_StowMix = 1.0f; // let go at the holster: the hand eases off it there
                m_LettingGo = true;
            }
        } else if (carryDraw) {
            const float s = std::clamp((m_ClipTime - kReachSeconds) / kLiftSeconds, 0.0f, 1.0f);
            m_StowMix = 1.0f - s * s * (3.0f - 2.0f * s);
            inHand = true;
        }
    }
    // Carried to or from the holster, the gun is where the hand has it: no glide of its own.
    if (inHand != m_InHand) m_Swap = m_StowMix > 0.0f || m_StowTime >= 0.0f || m_LettingGo ? 0.0f : 1.0f;
    m_InHand = inHand;
    m_Swap = std::max(0.0f, m_Swap - dt / kSwapSeconds);
    m_HandBlend = std::clamp(m_HandBlend + (m_InHand ? 1.0f : -1.0f) * dt / kSwapSeconds, 0.0f, 1.0f);

    // Recoil: the rounds' cadence picks the clip and its time.
    const float cycle = std::max(1e-3f, m_Def->Fire.CycleSeconds());
    const float loop = 4.0f * kAutoClipKickSpacing;
    m_SinceShot += dt;
    if (m_Auto) m_AutoTime = std::fmod(m_AutoTime + dt * kAutoClipKickSpacing / cycle, loop);
    if (c.ShotsThisStep() > 0) {
        const bool burst = c.Mode() == WeaponFireMode::Auto && m_SinceShot <= kBurstCycles * cycle;
        if (burst && !m_Auto) m_AutoTime = kAutoClipFirstKick;
        m_Auto = burst;
        m_SinceShot = 0.0f;
    }
    if (m_Auto && m_SinceShot > kBurstCycles * cycle) m_Auto = false;
    if (!m_Drawn) {
        m_Auto = false;
        m_SinceShot = 1e3f;
    }
    p.Fire = m_Auto ? Anim::AnimFire::Auto : (m_SinceShot < kSingleClipSeconds ? Anim::AnimFire::Single : Anim::AnimFire::None);
    p.FireTime = m_Auto ? m_AutoTime : m_SinceShot + m_FireLead;

    // The aim: from the muzzle (where it was last frame; the aim pose's before then) to the aim point, body frame.
    // Last frame's muzzle only where the point is far enough that the aim pose's own swing of the muzzle can't swing the
    // aim back: near (the crosshair on a tree at the shoulder), along the crosshair's own ray, which no pose moves. The
    // two fed each other: backing into a tree, the aim flipped +-80 degrees every frame and the gun with it. (Not from
    // the stance's fixed muzzle: a post a hand in front of the eye is behind the muzzle, and the aim turned round.)
    m_AimPoint = in.AimPoint;
    m_Aiming = in.Aiming;
    {
        // (A ray that starts inside what it hits has no length: a point along its direction instead, near, so it is
        // measured from the ray's start as near points are: from the live muzzle, the aim swung it and flickered.)
        glm::vec3 aimAt = in.AimPoint;
        if (in.HaveAimFrom && glm::length(in.AimDir) > 0.5f && glm::length(in.AimPoint - in.AimFrom) < 0.05f)
            aimAt = in.AimFrom + glm::normalize(in.AimDir) * (0.5f * kAimNearMetres);
        const glm::vec3 target = glm::vec3(AffineInverse(in.BodyToWorld) * glm::vec4(aimAt, 1.0f));
        const glm::vec3 fixed = in.HaveAimFrom ? glm::vec3(AffineInverse(in.BodyToWorld) * glm::vec4(in.AimFrom, 1.0f))
                                               : glm::vec3(m_AimMuzzle[in.Crouched ? 1 : 0][3]);
        const float live =
            m_Placed && m_Aiming ? Smooth01((glm::length(target - fixed) - kAimNearMetres) / kAimNearMetres) : 0.0f;
        const glm::vec3 muzzle = glm::mix(fixed, glm::vec3(m_MuzzleInBody[3]), live);
        const glm::vec3 d = target - muzzle;
        const float len = glm::length(d);
        if (len > 0.05f) {
            p.AimYaw = glm::degrees(std::atan2(-d.x, d.z));
            p.AimPitch = glm::degrees(std::asin(std::clamp(d.y / len, -1.0f, 1.0f)));
        }
    }

    // The weapon rig's pose on the action timeline (the first-person clip's warp: its events are the timeline's).
    m_Pose = m_Bind;
    // (Not inspect's: with no third-person clip the body just holds the gun, so its bolt and magazine stay put.)
    if (action && (tp || action->Id == "fire"))
        if (auto it = m_Rig.find(action->Id); it != m_Rig.end()) it->second.Clip.Apply(it->second.Warp.ClipTime(tl.Time()), m_Pose);
    for (int n : m_SpareNodes) m_Pose[(size_t)n].S = glm::vec3(0.0f); // the first-person pouch's magazine
    // The shell: on the left hand from when the rig's clip takes it out of the gun until round_in (Place puts it there);
    // otherwise where the gun keeps it out of sight (the rig's clip walks it along the first-person hand's path).
    ShellOnHand = false;
    const bool loads = m_ShellNode >= 0 && clip && m_Live && m_Shown->HasShell && clip->RoundIn > 0.0f;
    glm::mat4 shellPath(1.0f); // the rig's round this frame (the gun root's frame): its way into the gun
    if (loads) {
        const bool out = glm::length(m_Pose[(size_t)m_ShellNode].T - m_Bind[(size_t)m_ShellNode].T) > 1e-3f;
        ShellOnHand = out && m_InHand && m_ClipTime < clip->InsertAt() && m_ClipTime >= clip->ShellGrab;
    }
    m_Gun->SetLocalPose(m_Pose);
    if (loads) {
        glm::mat4 root(1.0f), shell(1.0f);
        m_Gun->NodeModelTransform(m_RootNode, root);
        m_Gun->NodeModelTransform(m_ShellNode, shell);
        // (After a take's own shell_in the rig still holds its round in the gun: the hand follows it there.)
        shellPath = m_ClipTime < clip->InsertAt() || clip->ShellIn >= 0.0f ? AffineInverse(root) * shell : m_Shown->SeatInRoot;
    }
    if (m_ShellNode >= 0 && !ShellOnHand) m_Gun->SetNodeLocal(m_ShellNode, m_Bind[(size_t)m_ShellNode]);
    // The left hand's grip as the rig is posed: it rides its bone (the 870's pump slides under the hand).
    m_GripLNow = m_GripL;
    if (m_GripNode >= 0 && m_GripNode != m_RootNode) {
        glm::mat4 root(1.0f), grip(1.0f);
        m_Gun->NodeModelTransform(m_RootNode, root);
        m_Gun->NodeModelTransform(m_GripNode, grip);
        m_GripLNow = glm::translate(glm::mat4(1.0f), m_LeftHandShift) * AffineInverse(root) * grip * m_LeftGripOffset;
    }

    // An onHand clip carries the gun on its hand: the gun bone taken there by the action layer's weight (the body sets the
    // layer), until a clip that carries it on the gun bone shows.
    if (clip && m_Shown->Kind != Anim::AnimAction::Pump) m_FollowHand = clip->OnHand; // (a pump is the cycle layer's)
    f.FollowBone = m_IkHandGun;
    f.FollowTarget = m_ActionBone;
    f.FollowOffset = m_ActionAttach * AffineInverse(m_Attach);
    f.FollowWeight = m_FollowHand && m_ActionBone >= 0 ? 1.0f : 0.0f;
    f.FollowFreeze = m_FollowHand && !clip; // its clip over, its layer fading: the gun eases straight back (see FollowFreeze)
    // The gun's own hold clips carry it on the same hand (by the hold layer's weight, the body sets the layer).
    f.FollowHoldWeight = m_Def->ThirdPersonHoldOnHand && m_ActionBone >= 0 && m_InHand ? 1.0f : 0.0f;
    // ...or on the right hand at the gun's own grip (thirdPerson.holdOnGrip: the AK's sprint carry), while no action
    // carries it on its own target.
    if (m_Def->ThirdPersonHoldOnGrip && m_InHand && m_HandR >= 0 && f.FollowWeight <= 0.0f) {
        f.FollowTarget = m_HandR;
        f.FollowOffset = AffineInverse(m_Attach * m_GripR);
        f.FollowHoldWeight = 1.0f;
    }

    // The hands.
    f.RightHandIK = m_HandBlend > 0.0f;
    f.RightHandTargetBone = m_IkHandGun;
    f.RightHandTargetOffset = m_Attach * m_GripR;
    f.RightHandWeight = Smooth01(m_HandBlend);
    f.RightHandTargetBone2 = m_HolsterBone;
    f.RightHandRoot1 = m_Attach;
    f.RightHandRoot2 = m_Holster;
    f.RightHandGrip = m_GripR;
    f.RightHandTargetMix = m_StowMix;
    // A clip whose right hand lets go of the gun (it carries the gun on its own bone): the hand goes with the clip there.
    if (clip && m_Shown->Kind != Anim::AnimAction::Pump && !clip->RightCurve.empty())
        f.RightHandWeight *= glm::mix(1.0f, RightCurveAt(*clip, m_ClipTime), std::clamp(in.ActionLayerWeight, 0.0f, 1.0f));
    float left = m_InHand ? 1.0f : 0.0f;
    // (A pump is added over the hold, not an action-layer clip: the hand stays on the pump through it.)
    if (clip && m_Shown->Kind != Anim::AnimAction::Pump) {
        float grip = m_InHand ? GripCurveAt(*clip, m_ClipTime) : 0.0f;
        // The draw's end: the hand onto the gun over its last kDrawGripSeconds, all the way on as the clip ends (it
        // jumped there from the clip's curve, 7 cm on the AK and 48 cm on the 870, the frame the clip let go).
        if (m_InHand && m_Shown->Kind == Anim::AnimAction::Draw)
            grip = glm::mix(grip, 1.0f, Smooth01(1.0f - (clip->Length - kDrawGripEndLead - m_ClipTime) / kDrawGripSeconds));
        // A holster's let-go on its clip's curve as it is (the hand off the pump as the clip's hand leaves it), not
        // eased in with the layer's fade-in: by the layer's weight the hand was still 0.87 / 0.62 on at clip t 0.067 /
        // 0.083 where the clip has it off (0.51 / 0), and let go 1-1.5 frames late, onto a clip hand already 14-23 cm
        // away. (TARTARUS_ANIM_TUNE holsterlayer=1: by the layer's weight, as before.)
        static const bool holsterLayer = Env::Str(Env::Var::AnimTune).find("holsterlayer=1") != std::string::npos;
        if (m_Shown->Kind == Anim::AnimAction::Holster && !holsterLayer) left = std::min(left, grip);
        else left = glm::mix(left, grip, std::clamp(in.ActionLayerWeight, 0.0f, 1.0f));
    }
    left *= Smooth01(m_HandBlend) * (1.0f - m_StowMix); // (not onto a gun still at the holster)
    // A reload's let-go: eased off (a critically damped follow of the clip's curve): the crouched AK's curve let go in 5
    // steps with the clip's hand already 5 cm off the gun, and the hand flicked to it. Not a holster's: its clip leaves the
    // pump eased (the 870's: 1 to t 0.033, off by 0.083, the hand at most 5.8 cm a frame), and the follow kept the hand
    // on the pump 0.05-0.08 s longer, dragged after it at 10 cm a frame (147 mm/step) while the clip's hand was 22-34 cm
    // off. Taken on eased the same way under any clip: the 870
    // draw's curve went 0.12 -> 0.58 -> 0.99 in two steps, the hand 10 cm across in each (half way from the clip's hand
    // to the pump, then on it). An ease under way runs to its end, the clip over or not.
    const Anim::AnimAction letGo = clip ? m_Shown->Kind : Anim::AnimAction::None;
    const bool easeLetGo = letGo == Anim::AnimAction::Reload ||
                           letGo == Anim::AnimAction::ReloadStart || letGo == Anim::AnimAction::ReloadStartEmpty;
    const bool easing = m_LeftEasedRate != 0.0f;
    // (drawLeftEase: a draw's clip over, the hand on from where the clip left it too, not onto the grip in one step.)
    if (clip) m_AfterDraw = m_Shown->Kind == Anim::AnimAction::Draw && m_Def->ThirdPersonDrawLeftEase;
    if (!m_InHand) m_AfterDraw = false;
    const bool easeOff = left < m_LeftEased && (easeLetGo || easing);
    const bool easeOn = left > m_LeftEased && ((clip && m_Shown->Kind != Anim::AnimAction::Pump) || easing || m_AfterDraw);
    if ((easeOff || easeOn) && dt > 0.0f) {
        const float omega = 2.0f / kHolsterReleaseSmooth, x = omega * dt;
        const float decay = 1.0f / (1.0f + x + 0.48f * x * x + 0.235f * x * x * x);
        const float change = m_LeftEased - left;
        const float temp = (m_LeftEasedRate + omega * change) * dt;
        m_LeftEasedRate = (m_LeftEasedRate - omega * temp) * decay;
        const float next = left + (change + temp) * decay;
        m_LeftEased = easeOff ? std::clamp(next, left, 1.0f) : std::clamp(next, 0.0f, left); // (never past the curve)
        if (std::abs(m_LeftEased - left) < 1e-3f) m_LeftEased = left, m_LeftEasedRate = 0.0f; // there
        left = m_LeftEased;
    } else {
        m_LeftEased = left;
        m_LeftEasedRate = 0.0f;
    }
    if (!clip && m_LeftEasedRate == 0.0f) m_AfterDraw = false; // (the hand on: the ease over)
    f.LeftHandIK = true;
    f.LeftHandClipCurve = false;
    f.LeftHandTargetBone = m_IkHandGun;
    f.LeftHandTargetOffset = m_Attach * m_GripLNow;
    float fingers = -1.0f; // (< 0: as the hand's weight)
    bool ownFingers = false; // the take's own fingers (m_FingerNow), not the grip's
    LeftOnPump = 0.0f;
    // A take authored on this gun: the hand where the clip has it on the gun, all through (from the hold by the layer's
    // weight), and on the pump the gun's own pump carries it (the rig's pump keeps the first-person timing); its fingers
    // the clip's, but for the grip's on the pump.
    if (clip && m_Shown->LeftOnGun && m_Shown->Kind != Anim::AnimAction::Pump && !clip->HandInRoot.empty() && m_InHand) {
        const float a = std::clamp(in.ActionLayerWeight, 0.0f, 1.0f);
        const float x = std::clamp(m_ClipTime * kHandRate, 0.0f, (float)(clip->HandInRoot.size() - 1));
        const size_t i = (size_t)x, j = std::min(i + 1, clip->HandInRoot.size() - 1);
        const float u = x - (float)i;
        auto blend = [](const glm::mat4& p, const glm::mat4& q, float w) {
            glm::quat r = glm::slerp(glm::normalize(glm::quat_cast(glm::mat3(p))), glm::normalize(glm::quat_cast(glm::mat3(q))), w);
            glm::mat4 m = glm::mat4_cast(glm::normalize(r));
            m[3] = glm::vec4(glm::mix(glm::vec3(p[3]), glm::vec3(q[3]), w), 1.0f);
            return m;
        };
        const float onPump = glm::mix(clip->OnPump[i], clip->OnPump[j], u);
        // (Not eased in from the hold by the layer's weight: the take starts and ends on the hold's grip, and a hand half
        // the hold's, half the take's, with fingers half of each, went through the pump as the take slid it off.)
        (void)a;
        f.LeftHandTargetOffset = m_Attach * blend(blend(clip->HandInRoot[i], clip->HandInRoot[j], u), m_GripLNow, onPump);
        left = Smooth01(m_HandBlend) * (1.0f - m_StowMix);
        const std::vector<glm::quat>&fi = clip->FingersInHand[i], &fj = clip->FingersInHand[j];
        m_FingerNow.resize(m_FingerRot[0].size());
        for (size_t k = 0; k < m_FingerNow.size() && k < fi.size(); ++k) {
            glm::quat q = glm::slerp(fi[k], glm::dot(fi[k], fj[k]) < 0.0f ? -fj[k] : fj[k], u);
            const glm::quat& grip = m_FingerRot[0][k];
            m_FingerNow[k] = glm::normalize(glm::slerp(q, glm::dot(q, grip) < 0.0f ? -grip : grip, onPump));
        }
        fingers = left;
        ownFingers = true;
        LeftOnPump = onPump;
    }
    // A reload's insert: the hand onto the magazine's path, over the last kInsertSeconds before mag_in (and off again
    // just after), the magazine where the weapon rig's clip has it.
    m_InsertWeight = 0.0f;
    if (clip && m_Live && m_MagNode >= 0 && clip->MagIn > 0.0f && clip->MagOut >= 0.0f) {
        const float t = m_ClipTime;
        if (t > clip->MagIn - kInsertSeconds && t < clip->MagIn + kSwapSeconds)
            m_InsertWeight = t <= clip->MagIn ? Smooth01((t - (clip->MagIn - kInsertSeconds)) / kInsertSeconds)
                                              : 1.0f - Smooth01((t - clip->MagIn) / kSwapSeconds);
        if (m_InsertWeight > 0.0f) {
            glm::mat4 root(1.0f), mag(1.0f);
            m_Gun->NodeModelTransform(m_RootNode, root);
            m_Gun->NodeModelTransform(m_MagNode, mag);
            f.LeftHandTargetOffset = m_Attach * AffineInverse(root) * mag * AffineInverse(clip->HandToMag);
            left = m_InsertWeight;
            LeftOnMagazine = true;
        }
    }
    // A round's insert, the same way: over the last kInsertSeconds before round_in the hand onto the round's path into
    // the gun (the round in the hand as the first-person clip holds it), held on the seat just after.
    if (loads && m_InHand && !m_Shown->OwnInsert && !m_Shown->LeftOnGun) { // (a leftHandOnGun's clip carries it in)
        const float t = m_ClipTime, at = clip->InsertAt();
        float w = 0.0f;
        if (t > at - kInsertSeconds && t < at + kSwapSeconds)
            w = t <= at ? Smooth01((t - (at - kInsertSeconds)) / kInsertSeconds) : 1.0f - Smooth01((t - at) / kSwapSeconds);
        if (w > 0.0f) {
            f.LeftHandTargetOffset = m_Attach * shellPath * AffineInverse(m_Shown->ShellInHand);
            left = w;
            LeftOnMagazine = true;
        }
    }
    f.LeftHandWeight = left;
    f.LeftHandReachDegrees = kLeftReachDegrees;
    LeftTargetInRoot = AffineInverse(m_Attach) * f.LeftHandTargetOffset;
    // The stock's reach to the fore-end measured to the grip at rest (the pump forward): the hand riding the pump moved
    // the reach 7.5 cm, the torso bladed in and out with it and the gun jumped ~10 cm a step at pump_back and forward.
    f.StockReachGripSet = true;
    f.StockReachGrip = m_Attach * m_GripL;
    LeftClipTime = clip ? m_ClipTime : -1.0f;
    LeftLayerWeight = std::clamp(in.ActionLayerWeight, 0.0f, 1.0f);
    LeftHandWeight = left;
    // The fingers close on the gun as the first-person grip's do, while the hand holds it (not on a magazine or a round).
    f.HandFingers[0] = {m_HandL, &m_FingerNodes[0], ownFingers ? &m_FingerNow : &m_FingerRot[0],
                        LeftOnMagazine ? 0.0f : fingers >= 0.0f ? fingers : left};
    f.HandFingers[1] = {m_HandR, &m_FingerNodes[1], &m_FingerRot[1], Smooth01(m_HandBlend)};

    // The aim correction: the spine turns the bore the rest of the way onto the aim point (the aim offset's poses get it
    // close; their grid's gaps and the clips' own sway leave a few degrees). Off through an action (the clip moves the
    // gun), held through a recoil (its kick stays), eased in and out. Through the hold it can only ease out: the turn is
    // not solved then, and a weight grown under it would land all at once when the hold ends (a hip shot's ready hold
    // starts at 0: the gun snapped 13 degrees onto the target 1 s after the shot).
    const float aimTarget = (m_Aiming && m_InHand) ? 1.0f - std::clamp(in.ActionLayerWeight, 0.0f, 1.0f) : 0.0f;
    const bool hold = p.Fire != Anim::AnimFire::None;
    // (Lowered, the stance's weights out over kAimOutSeconds with the graph's aim layer; an action's clip taking the gun
    // keeps the quicker ease, with its layer.)
    const float outRate = dt / (in.ActionLayerWeight > 0.01f ? kAimCorrectSeconds : kAimOutSeconds);
    m_AimCorrectWeight += std::clamp(aimTarget - m_AimCorrectWeight, -outRate, hold ? 0.0f : dt / kAimCorrectSeconds);
    f.AimCorrect = m_AimCorrectWeight > 0.0f;
    f.AimBone = m_IkHandGun;
    f.AimMuzzleOffset = m_MuzzleOnBone;
    // Its target no nearer the eye than kAimCorrectMinMetres along the crosshair's ray: a point a hand from the muzzle
    // has no line, and the capped turn flipped side to side as the gun swayed past it.
    // The ray's own direction, not the point's: standing with a trunk at the shoulder the ray starts inside it, its
    // point is its start, and aimed at that the capped turn flipped the gun 30 cm every frame.
    glm::vec3 correctAt = in.AimPoint;
    if (in.HaveAimFrom && glm::length(in.AimDir) > 0.5f) {
        const float len = glm::length(in.AimPoint - in.AimFrom);
        // (Aimed 60 degrees down, the floor is 2 m off and the gun points 10-16 degrees past it, at the pushed point:
        // aimed at the floor itself, a metre from the muzzle, it was 47-54 degrees off, past the correction's cap.)
        if (len < kAimCorrectMinMetres) correctAt = in.AimFrom + glm::normalize(in.AimDir) * kAimCorrectMinMetres;
    }
    f.AimTarget = glm::vec3(AffineInverse(in.BodyToWorld) * glm::vec4(correctAt, 1.0f));
    f.AimWeight = Smooth01(m_AimCorrectWeight) * Smooth01(m_HandBlend);
    // Held too while easing out (the aim let go, or an action's clip taking the gun): the last solved turn faded, not
    // re-solved on a pose that is leaving the aim (a hip shot's ready hold ends with the recoil's: the turn re-solved
    // on the dropping gun jumped 2-7 degrees in a step and then chased the target down; a reload from the aim turned
    // the spine 14 degrees in its first 4 steps chasing the muzzle its clip was taking off the target).
    f.AimHold = hold || aimTarget < m_AimCorrectWeight;
    // The cheek on the stock while aimed: the head comes down onto the sights as the spine brings the gun on target.
    // The gun at the shoulder and the cheek on it: aimed and through no action but an aimable one (a reload, an inspect
    // take it down; a weapon-rig-only action has no body clip, so the action layer's weight alone doesn't show it).
    // (TARTARUS_ANIM_TUNE hipshoulder=1: a hip shot shouldered as before, for a before capture.)
    static const bool hipShoulder = Env::Str(Env::Var::AnimTune).find("hipshoulder=1") != std::string::npos;
    // The stance's weights (shouldered, the stock in, the chest upright) follow the stance alone; an action's clip takes
    // them over by its layer's own weight, multiplied in after: the clip's pose and the corrected hold blend as the graph
    // blends them. (Followed toward 1 - the layer's weight, at most 4/s and eased again, the corrections lagged the
    // layer: the gun left the clip's last pose for the uncorrected hold and came back, after a draw a dip of 2.5 cm then
    // a rise of 4 cm; a reload's start kinked and its end came in two stages.)
    // In step both ways: followed back in behind the layer's let-go, the stock's held solve (StockHold, while the layer
    // has any weight) was swapped for a fresh one at half weight as the layer reached 0, the upper body snapping in one
    // step 0.25 s after each AK reload (the head 121 mm, the lean 27 -> 17 degrees, the guard's push to 80 mm).
    const float layerFree = 1.0f - std::clamp(in.ActionLayerWeight, 0.0f, 1.0f);
    // (An action with no body clip of its own takes the shoulder by the stance: the layer's weight doesn't show it.)
    const bool shouldered =
        m_Aiming && (in.Shouldered || hipShoulder) && m_InHand && !in.FirstPerson && (!action || action->Aimable || clip);
    m_ShoulderWeight += std::clamp((shouldered ? 1.0f : 0.0f) - m_ShoulderWeight, -outRate, dt / kAimCorrectSeconds);
    const float shoulderW = Smooth01(m_ShoulderWeight) * layerFree * Smooth01(m_HandBlend);
    f.CheekWeld = m_Def && m_Def->ThirdPersonCheekWeld && m_HaveSight && shoulderW > 0.0f;
    f.CheekBone = m_IkHandGun;
    f.CheekSightOffset = m_SightOnBone * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, m_CheekLift, 0.0f));
    f.CheekWeight = shoulderW;
    // In the aim stance (shouldered, or a hip shot's), the right fingers to their aimed turns (the index into the guard),
    // eased with the stance; carried, the hand's own.
    if (!m_FingerAim.empty() && m_FingerAim.size() == m_FingerRot[1].size()) {
        const float aimW = std::max(shoulderW, in.FirstPerson ? 0.0f : Smooth01(m_UprightWeight) * layerFree * Smooth01(m_HandBlend));
        m_FingerAimNow.resize(m_FingerAim.size());
        for (size_t k = 0; k < m_FingerAim.size(); ++k) m_FingerAimNow[k] = glm::slerp(m_FingerRot[1][k], m_FingerAim[k], aimW);
        f.HandFingers[1].InHand = &m_FingerAimNow;
    }
    // The head no more than kCheekHeadRoll onto its side on the sights (the weld's neck bend tipped it 28 degrees), the
    // gun up to kCheekGunMetres across to the face for what that leaves.
    f.CheekHeadRollMaxDegrees = kCheekHeadRoll;
    f.CheekGunMaxMetres = kCheekGunMetres;
    if (m_CrouchMix < 0.0f) m_CrouchMix = in.Crouched ? 1.0f : 0.0f;
    m_CrouchMix = std::clamp(m_CrouchMix + (in.Crouched ? 1.0f : -1.0f) * dt / kCrouchMixSeconds, 0.0f, 1.0f);
    const float crouchW = Smooth01(m_CrouchMix);
    f.CheekNeckMaxDegrees = glm::mix(kCheekNeck, kCheekNeckCrouched, crouchW);
    f.StockUprightDegrees = glm::mix(kStockUpright, m_CrouchUpright >= 0.0f ? m_CrouchUpright : kStockUpright, crouchW);
    f.StockLiftMaxDegrees = kStockLift;
    f.StockSupportMaxDegrees = in.FirstPerson ? 0.0f : kStockSupport;
    f.RaiseBone = m_IkHandGun;
    f.RaiseOnBone = m_RaiseOnBone;
    f.RaiseWeight = shoulderW;
    const bool haveButt = m_Def && m_HaveSight && m_Def->ThirdPersonButt != glm::vec3(0.0f);
    f.ButtMeasure = haveButt && m_InHand;
    if (haveButt) f.ButtOnBone = glm::vec3(m_SightOnBone * glm::vec4(m_Def->ThirdPersonButt, 1.0f));
    // The stock in the shoulder pocket (thirdPerson.stockToShoulder): at the hip and aimed, through the pump and the
    // kick, eased out through an action with its own hold of the gun (the action layer's weight: a reload, a draw).
    // A weapon without stockInCarry: only in the aim stance (its relaxed carry is the clip's; pulled to the pocket there
    // the AK swung 26 cm across the chest in the 0.3 s after its draw ended).
    const bool stock = haveButt && m_Def->ThirdPersonStockToShoulder && m_InHand && !in.FirstPerson &&
                       (m_Def->ThirdPersonStockInCarry || m_Aiming);
    m_StockWeight += std::clamp((stock ? 1.0f : 0.0f) - m_StockWeight, -outRate, dt / kAimCorrectSeconds);
    const float stockW = Smooth01(m_StockWeight) * layerFree;
    f.StockWeight = stockW * Smooth01(m_HandBlend) * (1.0f - m_StowMix);
    // An action's clip taking the gun (a draw, a holster, a reload): the stock's corrections held as last solved and
    // faded with that weight, not re-solved on the gun the clip swings away (the holster's spine turned 10 degrees in
    // a step, the left hand 107 mm a step to the clip's 53).
    f.StockHold = in.ActionLayerWeight > 0.01f;
    // The right elbow swung as the action's clip swings it once the layer is (nearly) whole, the swing limit kept only
    // for the layer's fades (a reload's let-go swung the blended elbow 40 degrees in a frame). Over the last
    // kElbowPoseFrom of the layer's weight. (TARTARUS_ANIM_TUNE elbowlimit=1: always limited, as before.)
    static const bool elbowLimit = Env::Str(Env::Var::AnimTune).find("elbowlimit=1") != std::string::npos;
    f.ElbowFollowPose = elbowLimit ? 0.0f : Smooth01(std::clamp((in.ActionLayerWeight - kElbowPoseFrom) / (1.0f - kElbowPoseFrom), 0.0f, 1.0f));
    // The sights levelled: fully aimed; at the hip kHipLevel of the way with the stock in (the clips cant a low gun 15-20
    // degrees, the magazine swung out: a little is a carry, that much read as a tilted gun).
    f.LevelWeight = m_Def && m_Def->ThirdPersonLevelSights && m_HaveSight
                        ? shoulderW + (1.0f - shoulderW) * kHipLevel * stockW * Smooth01(m_HandBlend)
                        : 0.0f;
    f.StockLiftWeight = shoulderW;         // aimed: the shoulder up into it
    // The chest straightened (the aim clips hunch 33 degrees over the gun) through the whole aim stance: shouldered, and
    // a hip shot's, which points the gun from the pocket without the raise.
    m_UprightWeight += std::clamp((m_Aiming && m_InHand ? 1.0f : 0.0f) - m_UprightWeight, -outRate, dt / kAimCorrectSeconds);
    f.StockUprightWeight = in.FirstPerson ? 0.0f : Smooth01(m_UprightWeight) * layerFree * Smooth01(m_HandBlend);
    if (hipShoulder) f.StockUprightWeight = -1.0f; // (the before: with the lift)
    // A hip shot (the aim stance, not shouldered): the head up, looking at the aim point (the aim clips have it down on
    // the stock, and without the cheek weld it hung there looking at the ground 55 degrees down).
    const float hipAimW = hipShoulder ? 0.0f : std::max(0.0f, f.StockUprightWeight - shoulderW);
    m_HipAimWeight = hipAimW;
    if (hipAimW > 0.0f) {
        f.HeadLook = true;
        f.HeadLookAtPoint = true;
        f.HeadLookPoint = f.AimTarget;
        f.HeadLookWeight = hipAimW;
        f.HeadLookMaxDegrees = kHipLookMaxDegrees;
    }
    // The gun out of the torso, whenever it is in hand (third person): aimed, pushed out along its bore.
    f.GuardGun = m_Shape.Empty() ? nullptr : &m_Shape;
    f.GuardBone = m_IkHandGun;
    f.GuardWeight = m_InHand && !in.FirstPerson ? Smooth01(m_HandBlend) : 0.0f;
    // Into the holster: eased off over the last kGuardFadeSeconds before the hand lets go (it would end in a frame there).
    if (const ClipData* held = m_Shown ? m_Shown->Clip[m_ShownCrouched ? 1 : 0] : nullptr;
        held && m_Shown->Kind == Anim::AnimAction::Holster && held->Release >= 0.0f)
        f.GuardWeight *= Smooth01(std::clamp((held->Release - m_ClipTime) / kGuardFadeSeconds, 0.0f, 1.0f));
    f.GuardAlongBore = shoulderW;
    // Off at the hip: in only over the last of the raise (kGuardHipOffFrom of the shoulder weight on; the stock is out of
    // the body by then, so the push it asks for is the aimed one's), and pushes only (the turn is the hip's).
    if (m_Def && !m_Def->ThirdPersonTorsoGuardHip) {
        f.GuardWeight *= Smooth01(std::clamp((shoulderW - kGuardHipOffFrom) / (1.0f - kGuardHipOffFrom), 0.0f, 1.0f));
        f.GuardTurnMaxDegrees = 0.0f;
    }
    f.GuardBoreOffset = m_HaveSight ? m_SightOnBone : m_MuzzleOnBone;
    // At the hip: the fore-end kept in the support hand's reach (aimed, a hip shot's too, the blade does it: the swing
    // turned the gun 10 degrees off the aim point after the aim correction had put it on).
    f.StockSwingWeight = 1.0f - (hipShoulder ? shoulderW : std::max(shoulderW, std::max(f.StockUprightWeight, 0.0f)));
    // Capture tuning (TARTARUS_ANIM_TUNE): the pose's knobs set by name, to compare settings without a rebuild.
    static const std::vector<std::pair<std::string, float>> tune = [] {
        std::vector<std::pair<std::string, float>> out;
        std::string s = Env::Str(Env::Var::AnimTune);
        size_t at = 0;
        while (at < s.size()) {
            size_t end = s.find(',', at);
            if (end == std::string::npos) end = s.size();
            const std::string kv = s.substr(at, end - at);
            const size_t eq = kv.find('=');
            if (eq != std::string::npos) out.emplace_back(kv.substr(0, eq), std::strtof(kv.c_str() + eq + 1, nullptr));
            at = end + 1;
        }
        return out;
    }();
    for (const auto& [k, v] : tune) {
        if (k == "lift") f.StockLiftMaxDegrees = v;
        else if (k == "lean") f.StockLeanDegrees = v;
        else if (k == "upright") f.StockUprightDegrees = v;
        else if (k == "minlean") f.StockMinLeanDegrees = v;
        else if (k == "neck") f.CheekNeckMaxDegrees = v;
        else if (k == "gun") f.CheekGunMaxMetres = v;
        else if (k == "roll") f.CheekRollMaxDegrees = v;
        else if (k == "reach") f.StockReach = v;
        else if (k == "blade") f.StockBladeMaxDegrees = v;
        else if (k == "keepline") f.StockKeepAimLine = v != 0.0f;
        else if (k == "headroll") f.CheekHeadRollMaxDegrees = v;
        else if (k == "guard") f.GuardWeight *= v; // (0: the torso guard off, for a before)
        else if (k == "stock") f.StockWeight *= v; // (0: the stock to the pocket off)
        else if (k == "swing") f.StockSwingWeight *= v; // (0: the hip swing to the support hand's reach off)
        else if (k == "level") f.LevelWeight *= v;
        else if (k == "aimreach") f.StockAimReach = v;
        else if (k == "support") f.StockSupportMaxDegrees = v;
        else if (k == "cheeklift") f.CheekSightOffset = m_SightOnBone * glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, v, 0.0f));
        else if (k == "uprightc") { if (in.Crouched) f.StockUprightDegrees = v; }
        else if (k == "neckc") { if (in.Crouched) f.CheekNeckMaxDegrees = v; }
        else if (k == "gunc") { if (in.Crouched) f.CheekGunMaxMetres = v; }
        else if (k == "fingeraim" && v == 0.0f) f.HandFingers[1].InHand = &m_FingerRot[1];
    }
}

glm::mat4 ThirdPersonWeapon::SlingOffset(const WeaponDefinition& def, const Anim::Skeleton& skel) const {
    std::vector<glm::mat4> bind;
    Anim::LocalToModel(skel, skel.Bind, bind);
    const int ul = skel.Find("upperarm_l"), ur = skel.Find("upperarm_r");
    if (ul < 0 || ur < 0) return m_Holster;
    // The body at bind: up, its right (shoulder to shoulder, level), forward.
    const glm::vec3 up(0.0f, 1.0f, 0.0f);
    glm::vec3 right = Anim::Position(bind[(size_t)ur]) - Anim::Position(bind[(size_t)ul]);
    right.y = 0.0f;
    if (glm::length(right) < 1e-4f) return m_Holster;
    right = glm::normalize(right);
    const glm::vec3 forward = glm::cross(up, right);
    // The gun's sights frame in its root's: x across, y up (the sights' side), z back (toward the butt).
    const glm::mat4 sight = AffineInverse(m_Attach) * m_SightOnBone;
    const glm::vec3 gz = glm::normalize(glm::vec3(sight[2]));
    const glm::vec3 gy = glm::normalize(glm::vec3(sight[1]) - gz * glm::dot(glm::vec3(sight[1]), gz));
    const glm::vec3 gx = glm::cross(gy, gz);
    // Where they go on the back: the bore down and to the left, the sights' side toward the upper left (the grip and
    // the magazine to the lower right), on its side, flat to the back.
    const float t = glm::radians(def.HolsterSlingTilt);
    const glm::vec3 muzzle = glm::normalize(-up * std::cos(t) - right * std::sin(t));
    const glm::vec3 bz = -muzzle;
    const glm::vec3 by = glm::normalize(up - muzzle * glm::dot(up, muzzle));
    const glm::vec3 bx = glm::cross(by, bz);
    const glm::mat3 rot = glm::mat3(bx, by, bz) * glm::transpose(glm::mat3(gx, gy, gz));
    const glm::vec3 grip = right * def.HolsterSlingGrip.x + up * def.HolsterSlingGrip.y + forward * def.HolsterSlingGrip.z;
    glm::mat4 root(rot);
    root[3] = glm::vec4(grip - rot * Anim::Position(m_GripR), 1.0f);
    return AffineInverse(bind[(size_t)m_HolsterBone]) * root;
}

static glm::vec3 BackInBone(const Anim::Skeleton& skel, int bone) {
    std::vector<glm::mat4> bind;
    Anim::LocalToModel(skel, skel.Bind, bind);
    const int ul = skel.Find("upperarm_l"), ur = skel.Find("upperarm_r");
    if (ul < 0 || ur < 0 || bone < 0) return glm::vec3(0.0f);
    glm::vec3 right = Anim::Position(bind[(size_t)ur]) - Anim::Position(bind[(size_t)ul]);
    right.y = 0.0f;
    if (glm::length(right) < 1e-4f) return glm::vec3(0.0f);
    const glm::vec3 back = -glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), glm::normalize(right));
    return glm::normalize(glm::vec3(AffineInverse(bind[(size_t)bone]) * glm::vec4(back, 0.0f)));
}

glm::quat ThirdPersonWeapon::TransitGuard(const glm::mat4& root, const glm::mat4& rootModel, const std::vector<glm::mat4>& globals) const {
    const glm::quat none(1.0f, 0.0f, 0.0f, 0.0f);
    const bool split = m_FoldNode >= 0 && !m_ShapeNoStock.Empty() && !m_StockShape.Empty();
    const Anim::GunShape& main = split ? m_ShapeNoStock : m_Shape;
    if (!m_GuardTorso || main.Empty()) return none;
    // The body -> the shapes' frame: the gun as drawn (its model now), and the stock where its node is now.
    const glm::mat4 bodyToModel = rootModel * AffineInverse(root);
    const glm::mat4 toMain = m_ShapeFromModel * bodyToModel;
    glm::mat4 toStock(1.0f);
    if (split) {
        glm::mat4 stockNow(1.0f);
        m_Gun->NodeModelTransform(m_FoldNode, stockNow);
        toStock = m_ShapeFromModel * m_StockAtBind * AffineInverse(stockNow) * bodyToModel;
    }
    const glm::vec3 pivot = glm::vec3(root * glm::vec4(glm::vec3(m_GripR[3]), 1.0f));
    const int n = (int)globals.size();
    std::vector<glm::vec3> points;
    for (const Anim::TorsoPoints::Cluster& c : m_GuardTorso->Clusters) {
        if (c.Bone < 0 || c.Bone >= n) continue;
        if (glm::length(glm::vec3(globals[(size_t)c.Bone] * glm::vec4(c.Centre, 1.0f)) - pivot) > kTransitReach + c.Radius) continue;
        for (std::uint32_t i = c.First; i < c.First + c.Count && i < m_GuardTorso->Points.size(); ++i) {
            const Anim::TorsoPoints::Point& pt = m_GuardTorso->Points[i];
            glm::vec3 p(0.0f);
            for (int k = 0; k < Anim::TorsoPoints::kInfluences; ++k)
                if (pt.Bone[k] >= 0 && pt.Bone[k] < n && pt.W[k] > 0.0f)
                    p += pt.W[k] * glm::vec3(globals[(size_t)pt.Bone[k]] * glm::vec4(pt.Local[k], 1.0f));
            points.push_back(p);
        }
    }
    // Clear: no point in the turned gun (each point turned the other way about the grip, as the gun sees it).
    auto clear = [&](const glm::quat& turn) {
        const glm::mat3 back = glm::mat3_cast(glm::conjugate(turn));
        for (const glm::vec3& p : points) {
            const glm::vec4 q(pivot + back * (p - pivot), 1.0f);
            if (main.InsideBy(glm::vec3(toMain * q), kTransitDepth)) return false;
            if (split && m_StockShape.InsideBy(glm::vec3(toStock * q), kTransitDepth)) return false;
        }
        return true;
    };
    if (points.empty() || clear(none)) return none;
    // The least turn about any of the body's axes, either way (none if none clears by kTransitMostDegrees).
    float best = 1e9f;
    glm::quat out = none;
    const float step = glm::radians(kTransitStepDegrees), most = glm::radians(kTransitMostDegrees);
    for (int axis = 0; axis < 3; ++axis)
        for (float sign : {1.0f, -1.0f}) {
            glm::vec3 dir(0.0f);
            dir[axis] = sign;
            for (float a = step; a < std::min(most, best) + 0.5f * step; a += step) {
                if (!clear(glm::angleAxis(std::min(a, most), dir))) continue;
                float lo = a - step, hi = std::min(a, most);
                for (int i = 0; i < 4; ++i) {
                    const float mid = 0.5f * (lo + hi);
                    (clear(glm::angleAxis(mid, dir)) ? hi : lo) = mid;
                }
                if (hi < best) best = hi, out = glm::angleAxis(hi, dir);
                break;
            }
        }
    return out;
}

glm::mat4 ThirdPersonWeapon::GunRootInBody(const std::vector<glm::mat4>& globals, bool inHand) const {
    if (inHand) return globals[(size_t)m_IkHandGun] * m_Attach;
    glm::mat4 layer(1.0f);
    layer[3] = glm::vec4(m_SlingOut * m_SlingLayerNow, 1.0f);
    return globals[(size_t)m_HolsterBone] * layer * m_Holster;
}

void ThirdPersonWeapon::Stow() {
    m_Shown = nullptr;
    m_Live = m_ShownCrouched = false;
    m_ClipTime = 0.0f;
    m_Drawn = m_InHand = false;
    m_HandBlend = m_Swap = m_InsertWeight = m_AimCorrectWeight = m_ShoulderWeight = 0.0f;
    m_StowMix = 0.0f;
    m_StowTime = -1.0f;
    m_CarryClip = m_LettingGo = false;
    m_Aiming = m_Auto = m_FollowHand = false;
    m_StockWeight = m_UprightWeight = m_HipAimWeight = 0.0f;
    m_SinceShot = 1e3f;
    LeftHandWeight = 0.0f;
    LeftOnMagazine = MagazineOnHand = ShellOnHand = false;
    ActionClipTime = -1.0f;
    ActionClip.clear();
    if (m_Gun && !m_Bind.empty()) {
        m_Pose = m_Bind;
        for (int n : m_SpareNodes) m_Pose[(size_t)n].S = glm::vec3(0.0f); // the first-person pouch's magazine stays hidden
        m_Gun->SetLocalPose(m_Pose);
    }
}

void ThirdPersonWeapon::Place(World& world, const glm::mat4& bodyToWorld, const std::vector<glm::mat4>& globals,
                              bool firstPerson, const glm::mat4* heldWorld, float heldWeight) {
    if (!m_Spawned) return;
    const float dt = std::clamp(m_FrameDt, 0.0f, 0.1f);
    m_SlingLayerNow += (m_SlingLayer - m_SlingLayerNow) * (1.0f - std::exp(-dt * 12.0f)); // over a few frames, not a pop
    if (world.SceneLoads != m_SceneLoads || !world.Registry.valid(m_Entity)) { // the world was reloaded under us
        Despawn(nullptr);
        return;
    }
    if (globals.size() <= (size_t)std::max({m_IkHandGun, m_HolsterBone, m_HandL, m_HandR})) return;
    // Hand or back; across a swap, from the other one (each where its bone is now) eased over.
    glm::mat4 rootModel(1.0f);
    m_Gun->NodeModelTransform(m_RootNode, rootModel);
    const auto rootAt = [&](bool inHand) {
        if (inHand && m_StowMix > 0.0f && !heldWorld) // carried by hand to or from the holster
            return BlendRigid(GunRootInBody(globals, true), GunRootInBody(globals, false), std::min(m_StowMix, 1.0f));
        if (!inHand || !heldWorld) return GunRootInBody(globals, inHand);
        const glm::mat4 held = AffineInverse(bodyToWorld) * *heldWorld * rootModel;
        return heldWeight >= 1.0f ? held : BlendRigid(GunRootInBody(globals, true), held, std::max(heldWeight, 0.0f));
    };
    glm::mat4 root = rootAt(m_InHand);
    if (m_Swap > 0.0f) {
        // From where the gun is: off the back it still has the sling's swing it had (it fades with the glide).
        glm::mat4 from = rootAt(!m_InHand);
        if (m_InHand && m_Sway != 0.0f) {
            const glm::vec3 pivot = glm::vec3(from * glm::vec4(glm::vec3(m_GripR[3]), 1.0f));
            from = glm::translate(glm::mat4(1.0f), pivot) * glm::mat4_cast(glm::angleAxis(m_Sway, glm::vec3(0.0f, 0.0f, 1.0f))) *
                   glm::translate(glm::mat4(1.0f), -pivot) * from;
        }
        // The turn keeps to the way it set out: the back and the hand ~180 degrees apart (the AK's grab), the short way
        // round swapped sides as the hand turned and the gun spun 175 degrees in a frame. Of the two ways, the one nearer
        // last frame's.
        const float s = Smooth01(1.0f - m_Swap);
        const glm::quat qa = RotationOf(from), qb = RotationOf(root);
        const glm::quat near = ArcTo(qa, qb, s), far = ArcTo(qa, -qb, s);
        glm::quat q = glm::dot(qa, qb) >= 0.0f ? near : far;
        if (m_SwapTurnLive) q = std::abs(glm::dot(near, m_SwapTurn)) >= std::abs(glm::dot(far, m_SwapTurn)) ? near : far;
        m_SwapTurn = q;
        m_SwapTurnLive = true;
        root = Rigid(glm::mix(glm::vec3(from[3]), glm::vec3(root[3]), s), q);
    } else {
        m_SwapTurnLive = false;
    }
    // On the back: the sling's swing. The bone's acceleration in the body's frame (a jump of more than half a metre in
    // a frame is a teleport: start over); the gun, hanging, swings against it, a spring brings it back.
    const bool slung = !m_InHand && m_Swap <= 0.0f && m_StowMix <= 0.0f;
    if (slung && dt > 1e-4f) {
        const glm::vec3 p = glm::vec3(bodyToWorld * globals[(size_t)m_HolsterBone][3]);
        if (!m_SwayLive || glm::length(p - m_SwayPrev) > 0.5f) {
            m_SwayPrev = p;
            m_SwayVel = glm::vec3(0.0f);
            m_Sway = m_SwayRate = 0.0f;
            m_SwayLive = true;
        }
        const glm::vec3 v = (p - m_SwayPrev) / dt;
        glm::vec3 a = (v - m_SwayVel) / dt;
        m_SwayPrev = p;
        m_SwayVel = v;
        if (glm::length(a) > kSwayMaxAccel) a = glm::normalize(a) * kSwayMaxAccel;
        const glm::mat3 toBody = glm::transpose(glm::mat3(glm::normalize(glm::vec3(bodyToWorld[0])), glm::normalize(glm::vec3(bodyToWorld[1])),
                                                          glm::normalize(glm::vec3(bodyToWorld[2]))));
        const glm::vec3 ab = toBody * a;
        // Sideways and up-down both swing it (it lies across the back, muzzle low): the push is against the motion.
        const float drive = -(ab.x + kSwayVertical * ab.y) / kSwayLength;
        const float w = kSwayHz * 6.2831853f;
        // Semi-implicit Euler (stable at this stiffness for dt up to 0.1 s with the substeps).
        const int steps = std::max(1, (int)std::ceil(dt / 0.008f));
        const float h = dt / (float)steps;
        for (int i = 0; i < steps; ++i) {
            m_SwayRate += (drive - w * w * m_Sway - 2.0f * kSwayDamping * w * m_SwayRate) * h;
            m_Sway += m_SwayRate * h;
        }
        m_Sway = std::clamp(m_Sway, -glm::radians(kSwayMaxDegrees), glm::radians(kSwayMaxDegrees));
        const glm::vec3 pivot = glm::vec3(root * glm::vec4(glm::vec3(m_GripR[3]), 1.0f));
        root = glm::translate(glm::mat4(1.0f), pivot) * glm::mat4_cast(glm::angleAxis(m_Sway, glm::vec3(0.0f, 0.0f, 1.0f))) *
               glm::translate(glm::mat4(1.0f), -pivot) * root;
    } else if (!slung) {
        m_SwayLive = false;
    }
    // The folding stock: folded on the back, open in the hand (over 0.3 s, as the hand takes or leaves it).
    if (m_FoldNode >= 0) {
        const float want = !m_InHand && m_Swap <= 0.0f ? 1.0f : 0.0f;
        const float was = m_Fold;
        m_Fold = std::clamp(m_Fold + std::copysign(dt / 0.3f, want - m_Fold), std::min(m_Fold, want), std::max(m_Fold, want));
        if (m_Fold != was || m_Fold > 0.0f) {
            const glm::vec3 up = glm::normalize(glm::vec3(m_FoldSights[1])), left = -glm::normalize(glm::vec3(m_FoldSights[0]));
            const glm::mat4 stock = m_FoldParent * m_FoldBind;
            const glm::vec3 hinge = glm::vec3(stock[3]) + left * m_FoldSide;
            // Toward the left: the stock (pointing back, +Z of the sights) turns through the gun's left side.
            const glm::mat4 turn = glm::translate(glm::mat4(1.0f), hinge) *
                                   glm::mat4_cast(glm::angleAxis(-glm::pi<float>() * Smooth01(m_Fold), up)) *
                                   glm::translate(glm::mat4(1.0f), -hinge);
            m_Gun->SetNodeLocal(m_FoldNode, LocalTRS::FromMatrix(AffineInverse(m_FoldParent) * turn * stock));
        }
    }
    // On the way between the hand and the back (the draw's glide from the grab, a stock still opening; the holster's
    // glide down): the hand's guard (AnimFrameInput::GuardGun) is not at its full weight yet, and sees the gun open, so the
    // gun as drawn here is turned out of the torso about the right hand's grip (the hand stays on it): the least turn that
    // clears, at once; let go at a rate.
    {
        const bool transit = kTransitGuardOn && !firstPerson && m_GuardTorso &&
                             (m_InHand ? m_Swap > 0.0f || m_StowMix > 0.0f || m_HandBlend < 1.0f || m_Fold > 0.0f : m_Swap > 0.0f || m_StowMix > 0.0f);
        const glm::quat none(1.0f, 0.0f, 0.0f, 0.0f);
        const glm::quat want = transit ? TransitGuard(root, rootModel, globals) : none;
        auto angleOf = [](const glm::quat& q) { return 2.0f * std::acos(std::clamp(std::abs(q.w), 0.0f, 1.0f)); };
        const float wantAngle = angleOf(want), nowAngle = angleOf(m_TransitTurn);
        if (wantAngle >= nowAngle - 1e-5f) {
            m_TransitTurn = want;
        } else {
            const float t = std::min(1.0f, glm::radians(kTransitReleaseDegrees) * dt / std::max(nowAngle - wantAngle, 1e-6f));
            m_TransitTurn = glm::normalize(glm::slerp(m_TransitTurn, want, t));
        }
        if (angleOf(m_TransitTurn) > 1e-5f) {
            const glm::vec3 pivot = glm::vec3(root * glm::vec4(glm::vec3(m_GripR[3]), 1.0f));
            root = glm::translate(glm::mat4(1.0f), pivot) * glm::mat4_cast(m_TransitTurn) * glm::translate(glm::mat4(1.0f), -pivot) * root;
        }
        TransitTurnDegrees = glm::degrees(angleOf(m_TransitTurn));
    }
    const glm::mat4 gunInBody = root * AffineInverse(rootModel);

    // The magazine rides the left hand from mag_out to mag_in (where it was in the hand as it left the gun).
    MagazineOnHand = false;
    const ClipData* clip = m_Shown ? m_Shown->Clip[m_ShownCrouched ? 1 : 0] : nullptr;
    if (clip && m_Live && m_MagNode >= 0 && clip->MagOut >= 0.0f && m_ClipTime >= clip->MagOut && m_ClipTime < clip->MagIn) {
        const glm::mat4 magInGun = AffineInverse(gunInBody) * globals[(size_t)m_HandL] * clip->HandToMag;
        const int parent = m_Gun->NodeParent(m_MagNode);
        glm::mat4 parentModel(1.0f);
        if (parent >= 0) m_Gun->NodeModelTransform(parent, parentModel);
        m_Gun->SetNodeLocal(m_MagNode, LocalTRS::FromMatrix(AffineInverse(parentModel) * magInGun));
        MagazineOnHand = true;
    }

    if (ShellOnHand && m_Shown) {
        const glm::mat4 shellInGun = AffineInverse(gunInBody) * globals[(size_t)m_HandL] * m_Shown->ShellInHand;
        const int parent = m_Gun->NodeParent(m_ShellNode);
        glm::mat4 parentModel(1.0f);
        if (parent >= 0) m_Gun->NodeModelTransform(parent, parentModel);
        m_Gun->SetNodeLocal(m_ShellNode, LocalTRS::FromMatrix(AffineInverse(parentModel) * shellInGun));
    }

    m_GunWorld = bodyToWorld * gunInBody;
    glm::mat4 muzzle(1.0f);
    m_Gun->NodeModelTransform(m_MuzzleNode, muzzle);
    m_MuzzleInBody = gunInBody * muzzle * m_Fittings.MuzzleOffset(Fitted);
    m_MuzzleWorld = bodyToWorld * m_MuzzleInBody;
    world.SetWorldPose(m_Entity, glm::vec3(m_GunWorld[3]), RotationOf(m_GunWorld));
    // First person: off the camera (the first-person rig's gun is the one seen), still in the shadows.
    // A fitted part rides its bone; first person it, too, is only in the shadows.
    m_Fittings.Place(world, m_GunWorld, *m_Gun, Fitted, true, firstPerson);
    if (firstPerson != m_HiddenFromCamera || Fitted != m_HiddenFitted) {
        m_Gun->SetCameraHiddenNodes(firstPerson ? m_AllNodes : m_Fittings.HiddenNodes(Fitted), true);
        m_HiddenFromCamera = firstPerson;
        m_HiddenFitted = Fitted;
    }
    m_Placed = true;

    // The measures.
    RightGripErrorMm = LeftGripErrorMm = RightGripErrorDeg = -1.0f;
    RightWristDeg = 0.0f;
    if (m_LowerArmR >= 0 && (size_t)m_LowerArmR < globals.size()) { // the wrist's bend: the hand against the forearm
        const glm::quat a = glm::normalize(glm::quat_cast(glm::mat3(globals[(size_t)m_LowerArmR]))), b = glm::normalize(glm::quat_cast(glm::mat3(globals[(size_t)m_HandR])));
        RightWristDeg = glm::degrees(2.0f * std::acos(std::clamp(std::abs(glm::dot(a, b)), 0.0f, 1.0f)));
    }
    HandToHolsterGripMm = glm::length(glm::vec3(globals[(size_t)m_HandR][3]) - glm::vec3((GunRootInBody(globals, false) * m_GripR)[3])) * 1000.0f;
    if (m_InHand && m_Swap <= 0.0f) {
        RightGripErrorMm = glm::length(glm::vec3(globals[(size_t)m_HandR][3]) - glm::vec3((root * m_GripR)[3])) * 1000.0f;
        const glm::quat a = glm::normalize(glm::quat_cast(glm::mat3(globals[(size_t)m_HandR]))), b = glm::normalize(glm::quat_cast(glm::mat3(root * m_GripR)));
        RightGripErrorDeg = glm::degrees(2.0f * std::acos(std::clamp(std::abs(glm::dot(a, b)), 0.0f, 1.0f)));
        if (LeftHandWeight >= 0.999f && !LeftOnMagazine)
            LeftGripErrorMm = glm::length(glm::vec3(globals[(size_t)m_HandL][3]) - glm::vec3((root * m_GripLNow)[3])) * 1000.0f;
    }
    const float lastAimError = AimErrorDeg;
    AimErrorDeg = 0.0f;
    if (m_Aiming) {
        const glm::vec3 from(m_MuzzleWorld[3]), bore = -glm::normalize(glm::vec3(m_MuzzleWorld[2]));
        const glm::vec3 to = m_AimPoint - from;
        if (glm::length(to) > 0.05f)
            AimErrorDeg = glm::degrees(std::acos(std::clamp(glm::dot(bore, glm::normalize(to)), -1.0f, 1.0f)));
    }
    // How long the bore has held still on its error (OnTarget): any turn faster than kAimStillDegreesPerSecond restarts it.
    if (!m_Aiming || dt <= 0.0f) m_AimStillSeconds = 0.0f;
    else if (std::abs(AimErrorDeg - lastAimError) <= kAimStillDegreesPerSecond * dt) m_AimStillSeconds += dt;
    else m_AimStillSeconds = 0.0f;
}

glm::vec2 ThirdPersonWeapon::GripDriftMm(const Anim::Pose& animated) const {
    glm::vec2 out(-1.0f);
    if (!m_Placed || !m_Skel || !m_InHand || m_Swap > 0.0f || animated.size() != (size_t)m_Skel->Count()) return out;
    std::vector<glm::mat4> g;
    Anim::LocalToModel(*m_Skel, animated, g);
    const glm::mat4 root = GunRootInBody(g, true);
    out.x = glm::length(glm::vec3(g[(size_t)m_HandR][3]) - glm::vec3((root * m_GripR)[3])) * 1000.0f;
    if (LeftHandWeight >= 0.999f && !LeftOnMagazine)
        out.y = glm::length(glm::vec3(g[(size_t)m_HandL][3]) - glm::vec3((root * m_GripLNow)[3])) * 1000.0f;
    return out;
}

bool ThirdPersonWeapon::NodeModel(const std::string& name, glm::mat4& out) const {
    const int n = m_Gun ? m_Gun->NodeIndex(name) : -1;
    return n >= 0 && m_Gun->NodeModelTransform(n, out);
}
