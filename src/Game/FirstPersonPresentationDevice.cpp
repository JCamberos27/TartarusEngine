#include "FirstPersonPresentation.h"
#include "FirstPersonPresentationInternal.h"

#include "Audio/WeaponAudio.h"
#include "AnimationSystem.h"
#include "AnimatorController.h"
#include "Components.h"
#include "GameModuleAPI.h"
#include "Log.h"
#include "Model.h"
#include "PhysicsWorld.h"
#include "World.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <string>

// FirstPersonPresentation: the weapon's attachments while it is in hand - picking them in Play (CycleAttachment),
// the stock parts they hide, and a mounted laser-light module (Device Mode, its laser and its light).

using namespace FirstPersonPresentationDetail;
namespace K = FirstPersonAnimatorContract;

namespace {
const char* KindName(Gameplay::AttachmentKind kind) {
    return kind == Gameplay::AttachmentKind::Muzzle ? "Muzzle" : kind == Gameplay::AttachmentKind::Grip ? "Handguard" : "Optic";
}
const char* ModeName(Gameplay::DeviceMode m) {
    switch (m) {
    case Gameplay::DeviceMode::Laser: return "laser";
    case Gameplay::DeviceMode::Light: return "light";
    case Gameplay::DeviceMode::Both: return "laser + light";
    default: return "off";
    }
}
bool HasLaser(Gameplay::DeviceMode m) { return m == Gameplay::DeviceMode::Laser || m == Gameplay::DeviceMode::Both; }
bool HasLight(Gameplay::DeviceMode m) { return m == Gameplay::DeviceMode::Light || m == Gameplay::DeviceMode::Both; }

// A ray for the laser: the first surface down it within range. A start inside the player's own capsule (the module
// sits on the handguard, close to the body) reports a hit at the start: that one is stepped past.
bool LaserRay(const glm::vec3& from, const glm::vec3& dir, float range, float& distance, glm::vec3& normal) {
    QueryFilter filter;
    filter.HitTriggers = 0;
    const bool recording = PhysicsWorld::GetQueryRecording();
    PhysicsWorld::SetQueryRecording(false); // plumbing, not a gameplay query (kept off the physics overlay)
    float skip = 0.0f;
    bool struck = false;
    for (int attempt = 0; attempt < 2; ++attempt) {
        const glm::vec3 o3 = from + dir * skip;
        const float o[3] = {o3.x, o3.y, o3.z}, d[3] = {dir.x, dir.y, dir.z};
        RaycastHit hit;
        struck = PhysicsWorld::RaycastFiltered(o, d, range - skip, filter, hit) && hit.Hit;
        if (struck && hit.Distance < 1e-3f && attempt == 0) { skip = 0.35f; continue; }
        if (struck) { distance = skip + hit.Distance; normal = glm::vec3(hit.Normal[0], hit.Normal[1], hit.Normal[2]); }
        break;
    }
    PhysicsWorld::SetQueryRecording(recording);
    return struck;
}
constexpr float kLaserRange = 300.0f;
} // namespace

void FirstPersonPresentation::RefreshAttachmentState() {
    m_AttachmentHidden.clear();
    if (m_WeaponModel)
        for (const std::string& name : m_Attachments.HiddenWeaponNodes()) {
            const int n = m_WeaponModel->NodeIndex(name);
            if (n >= 0) m_AttachmentHidden.push_back(n);
            else Log::Warn("Weapon attachment: the gun has no '" + name + "' bone to hide (Hide Weapon Nodes).");
        }
    // A different device (or none) starts in its own Default Mode; the same one keeps the player's pick.
    const auto* device = m_Attachments.Device();
    const entt::entity e = device && m_World ? device->Device : entt::null;
    if (e != m_DeviceEntity) {
        m_DeviceEntity = e;
        const auto* d = e != entt::null ? m_World->Registry.try_get<TacticalDeviceComponent>(e) : nullptr;
        m_DeviceMode = d ? (Gameplay::DeviceMode)std::clamp(d->DefaultMode, 0, 3) : Gameplay::DeviceMode::Off;
    }
    m_DeviceLaserValid = false;
}

void FirstPersonPresentation::CycleAttachment(Gameplay::AttachmentKind kind) {
    if (!IsActive() || !m_Equipped || !m_World || m_Slot < 0 || m_Slot >= (int)m_SlotAttachmentSelections.size()) return;
    const int k = (int)kind, n = m_Attachments.Count(kind);
    if (n < 2) return;
    std::array<int, 3> pick = m_Attachments.Indices();
    pick[k] = (std::max(pick[k], 0) + 1) % n;
    m_Attachments.Load(*m_World, m_WeaponParticles, pick);
    m_SlotAttachmentSelections[m_Slot] = m_Attachments.Indices();
    m_WorldAttachments.Load(*m_World, m_WorldWeaponParticles, m_Attachments.Indices());
    ApplyMuzzleAttachment();
    RefreshAttachmentState();
    WeaponSound(m_SetFile, "firemode"); // the click of a part going on (no attach take of its own yet)
    const auto* a = m_Attachments.Selected(kind);
    const auto* name = a && m_World->Registry.valid(a->Entity) ? m_World->Registry.try_get<NameComponent>(a->Entity) : nullptr;
    Log::Info(std::string(KindName(kind)) + ": " + (name ? name->Name : std::string("?")));
}

bool FirstPersonPresentation::CycleDeviceMode() {
    if (!IsActive() || !m_Equipped || !m_Attachments.Device()) return false;
    m_DeviceMode = (Gameplay::DeviceMode)(((int)m_DeviceMode + 1) % 4);
    WeaponAudio& wa = WeaponAudio::Get();
    if (wa.Active())
        wa.PlayEvent(m_DeviceMode == Gameplay::DeviceMode::Off ? "snd.foley.weapon.flashlight_off" : "snd.foley.weapon.flashlight_on",
                     "", glm::vec3(0.0f), true);
    Log::Info(std::string("Laser-light module: ") + ModeName(m_DeviceMode));
    return true;
}

// Called from the final placement (PlaceRigs) with the gun as drawn (`seen`: the view model's stretch) once the bore's
// aim is measured: the module's laser from its own aperture, converging on the weapon's zero.
void FirstPersonPresentation::MeasureDeviceLaser(const glm::mat4& seen) {
    m_DeviceLaserValid = false;
    const auto* device = m_Attachments.Device();
    if (!device || !HasLaser(m_DeviceMode) || !m_World) return;
    glm::mat4 pose(1.0f);
    if (!m_Attachments.EmitterPose(*m_World, m_WeaponParticles, device->Laser, pose)) return;
    const glm::mat4 local = m_ParticleBindInverse * pose;
    const glm::vec3 from = glm::vec3(seen * local[3]);
    glm::vec3 dir = glm::normalize(glm::mat3(seen) * glm::mat3(local) * glm::vec3(0.0f, 0.0f, -1.0f));
    if (m_HaveZeroPoint && glm::length(m_ZeroPoint - from) > 1.0f) dir = glm::normalize(m_ZeroPoint - from);
    float distance = kLaserRange;
    glm::vec3 normal(0.0f, 1.0f, 0.0f);
    m_DeviceLaserHit = LaserRay(from, dir, kLaserRange, distance, normal);
    m_DeviceLaserFrom = from;
    m_DeviceLaserTo = from + dir * distance;
    m_DeviceLaserNormal = normal;
    m_DeviceLaserValid = true;
}

namespace {
bool LaserVisible(const AnimatorControllerComponent* ac, bool equipped, float sinceUnhidden) {
    // A draw starts with the gun low: its beam would curl across the bottom of the view.
    return ac && equipped && !ac->HasTag(K::kTagHidden) && sinceUnhidden >= 0.35f;
}
}

bool FirstPersonPresentation::WorldLaserBeam(Laser& out) const {
    const auto* device = m_WorldAttachments.Device();
    if (!device || !HasLaser(m_DeviceMode) || !m_World || !LaserVisible(Animator(), m_Equipped, m_SinceUnhidden)) return false;
    const auto& reg = m_World->Registry;
    if (!reg.valid(device->Laser) || !reg.valid(m_WorldWeapon) || reg.any_of<InactiveTag, DeactivatedTag>(m_WorldWeapon)) return false;
    const auto* d = reg.try_get<TacticalDeviceComponent>(device->Device);
    if (!d) return false;
    const glm::mat4 e = m_World->ComposeWorldTransform(device->Laser);
    const glm::vec3 from = glm::vec3(e[3]);
    glm::vec3 dir = glm::normalize(glm::mat3(e) * glm::vec3(0.0f, 0.0f, -1.0f));
    // The world gun's own zero: the first-person zero point moved with it (the two guns share the zeroed line).
    if (m_HaveZeroPoint) {
        const glm::vec3 z = glm::vec3(m_WorldWeaponDelta * glm::vec4(m_ZeroPoint, 1.0f));
        if (glm::length(z - from) > 1.0f) dir = glm::normalize(z - from);
    }
    float distance = kLaserRange;
    glm::vec3 normal(0.0f, 1.0f, 0.0f);
    out.Hit = LaserRay(from, dir, kLaserRange, distance, normal);
    out.From = from;
    out.To = from + dir * distance;
    out.Normal = normal;
    out.BeamColor = d->LaserColor * d->BeamBrightness;
    out.SpotColor = d->LaserColor * d->SpotBrightness;
    return true;
}

bool FirstPersonPresentation::WeaponLightOn(WeaponLight& out) const {
    if (!HasLight(m_DeviceMode) || !m_World || !IsActive() || !m_Equipped) return false;
    const auto* ac = Animator();
    if (!ac || ac->HasTag(K::kTagHidden)) return false;
    const auto& reg = m_World->Registry;
    // The world gun's lens (the gun every view's light comes from); the first-person one without a body.
    const Gameplay::WeaponAttachment* device = m_WorldAttachments.Device();
    bool world = device && reg.valid(device->Light);
    if (!world) device = m_Attachments.Device();
    if (!device || !reg.valid(device->Light)) return false;
    const auto* d = reg.try_get<TacticalDeviceComponent>(device->Device);
    if (!d) return false;
    const glm::mat4 e = m_World->ComposeWorldTransform(device->Light);
    out.Position = glm::vec3(e[3]);
    out.Aim = glm::normalize(glm::mat3(e) * glm::vec3(0.0f, 0.0f, -1.0f));
    out.Color = d->LightColor;
    out.HotIntensity = d->LightIntensity; out.HotRange = d->LightRange;
    out.HotOuterDeg = d->LightOuterDeg; out.HotInnerDeg = std::min(d->LightInnerDeg, d->LightOuterDeg);
    out.SpillIntensity = d->SpillIntensity; out.SpillRange = d->SpillRange;
    out.SpillOuterDeg = d->SpillOuterDeg; out.SpillInnerDeg = std::min(d->SpillInnerDeg, d->SpillOuterDeg);
    return true;
}

