#pragma once

#include "SurfaceLookup.h"
#include "WeaponAudio.h"

#include "../Components.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <unordered_map>

class World;

// Bullet impacts and shell casings on the ground.
// All 3D, all sets from the manifest (snd.impact.<surface>, snd.casing.<rifle|shell>.<surface>), played through the
// weapon audio's SoundPlayer so they get the reverb send, the occlusion low-pass and the voice caps like everything else.
// The surface comes from the struck collider's physics material, tag and name against the Impact Audio component's table.
class ImpactAudio {
public:
    static ImpactAudio& Get();
    void Start(World& world);
    void Stop();
    const ImpactAudioComponent& Tuning() const { return m_T; }
    void SetTuning(const ImpactAudioComponent& t) { m_T = t; }
    void StartForTest(const ImpactAudioComponent& t) { m_T = t; m_Active = true; m_LastImpact.clear(); m_Played = Counts{}; }

    // --- pure rules (unit-tested) ---
    // A case's `contactIndex`-th (0-based) ground contact at `speed` m/s into the surface sounds when it is one of the first
    // CasingMaxContacts and fast enough.
    static bool CasingContactAudible(const ImpactAudioComponent& t, int contactIndex, float speed);
    // Gain of a casing contact: CasingGainMin at the minimum speed up to 1 at CasingFullSpeed, times CasingVolume.
    static float CasingGain(const ImpactAudioComponent& t, float speed);
    // Whether a shell is a shotgun shell (wider than ShellRadius) rather than a rifle case.
    static bool IsShell(const ImpactAudioComponent& t, float caseRadius) { return caseRadius > t.ShellRadius; }

    // --- world-facing ---
    // The surface of an entity's collider (material + tag + name through the table), the default when it has none.
    std::string SurfaceOf(const World& world, std::uint32_t entity) const;
    // A spent case touched the ground at `pos` (its `contactIndex`-th contact, `speed` m/s into the surface).
    bool CasingContact(const World& world, const glm::vec3& pos, float speed, std::uint32_t groundEntity, bool shell, int contactIndex);
    // A round struck `entity` at `pos`: snd.impact.<surface>, 3D.
    bool Impact(const World& world, std::uint32_t entity, const glm::vec3& pos);
    // The flesh hit (a soldier or the player struck): snd.impact.flesh. False when the recordings are off / missing (the caller
    // then plays its placeholder, so there is never both).
    bool Flesh(const glm::vec3& pos, bool at2D, float gain);
    // The wet crunch over it when a round takes a head apart (snd.impact.gore). 3D.
    bool Gore(const glm::vec3& pos, float gain);

    struct Counts { int Casings = 0, Impacts = 0, Flesh = 0; };
    const Counts& Played() const { return m_Played; }

private:
    bool m_Active = false;
    ImpactAudioComponent m_T;
    std::unordered_map<std::string, double> m_LastImpact;
    Counts m_Played;
    SurfaceLookup m_Surfaces;
    SoundSet* ImpactSet(const std::string& surface);
    SoundSet* CasingSet(bool shell, const std::string& surface);
};
