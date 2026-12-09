#pragma once
#include <glm/glm.hpp>

#include <cstdint>
#include <string>

class Player;
class World;

// What a foot lands on, for its sound. Read from what the step's ray hits: its tag, name, materials and model, by keyword
// (FootSurfaceFromName). The sound events are "foot.<surface>.<walk|run|land|scuff>"; a surface without its own falls back to
// concrete's.
enum class FootSurface { Concrete, Wood, Metal, Carpet, Grass, Gravel, Dirt, Sand, Snow, Water };
const char* FootSurfaceName(FootSurface s);
FootSurface FootSurfaceFromName(const std::string& name);
FootSurface FootSurfaceOf(const World& world, std::uint32_t entity);

// The player's own body sounds: footsteps by surface, speed and stance; the clothes and the gear moving with them; a jump, a
// landing by how hard it is, a skid on a sharp stop; crouching and standing; the gun coming up into the aim and down.
//
// Footsteps come from the body's animation (PlayerBody::OnFootstep: a foot planting), everything else from the player's own state
// each frame (Update). Times are game time on GameAudio's clock; nothing here plays when there is no GameAudio.
class PlayerAudio {
public:
    enum class Gait { Walk, Run };

    // A foot planted at `at` (world) during this frame's step (`dt`).
    void OnFootstep(const World& world, const Player& player, const glm::vec3& at, bool armed);
    // After the player's step: jump, landing, skid, crouch and aim changes.
    void Update(const World& world, const Player& player, bool armed, float dt);
    void Reset() { *this = PlayerAudio(); }

    FootSurface LastSurface() const { return m_Surface; }

    // (Pure: tests.)
    static constexpr float kRunFrom = 2.6f;      // m/s: at and above, the run's steps
    static constexpr float kHardLanding = 2.5f;  // m/s falling: below it a landing is just a step
    static constexpr float kSkidFrom = 3.0f, kSkidTo = 0.6f, kSkidWithin = 0.3f;
    static Gait GaitFor(float speed) { return speed >= kRunFrom ? Gait::Run : Gait::Walk; }
    static float StepGainDb(float speed, bool crouched);
    static float LandGainDb(float fallSpeed);
    // The clothes under a step, relative to foley.cloth.step's own level: well under the foot (a walk ~20 dB down).
    static float ClothGainDb(float speed, bool crouched);
    static std::string FootEvent(FootSurface s, const char* what);

private:
    FootSurface SurfaceUnder(const World& world, const glm::vec3& at);
    void PlayFoot(const char* what, const glm::vec3& at, float gainDb);

    FootSurface m_Surface = FootSurface::Concrete;
    bool m_Started = false, m_WasCrouched = false, m_WasAiming = false;
    unsigned m_Steps = 0; // the clothes on every other step, the gear's rattle on the ones between
    float m_SinceFast = 1e9f;   // seconds since the player last moved at kSkidFrom or faster
    float m_SinceSkid = 1e9f;
};
