#pragma once
#include <string>

// The scene's IES light profiles (Light > Profile) on the GPU: one R16F texture array, a layer per .ies file,
// bound at TextureUnits::LightProfiles whenever the light buffer is (LightBuffer::Bind), and read by every shader
// that shades point / spot lights through LightBuffer.glsl's LightProfileAtten.
//
// A layer is kWidth vertical angles (0 = nadir .. 180 = zenith) by kHeight horizontal ones (0 .. 360 from the
// C0 plane), normalised so the brightest direction is 1 (IesProfile::Bake). The light's packed colour carries
// the absolute brightness. Files load on first use and stay for the session; a file that fails to load is
// logged once and the light falls back to no profile.
namespace LightProfiles {

constexpr int kWidth = 256;   // vertical: 0.7 degrees a texel, fine enough for a narrow torch beam
constexpr int kHeight = 64;   // horizontal: 5.6 degrees; asymmetric fixtures (wall packs, linear) need some
constexpr int kMaxLayers = 64;

struct Info {
    int Layer = -1;
    float PeakCandela = 0.0f;
    float Lumens = 0.0f;
    float CutoffDeg = 180.0f;  // widest lit vertical angle: a spot's cone, and whether a point can cull as one
    float SourceRadius = 0.0f; // metres, from the file's luminous opening
    bool Symmetric = true;
    std::string Description;   // "Manufacturer - Luminaire (catalog)" for the Inspector
};

// The profile for `path` (project-relative or absolute), loading it on first use. nullptr when it can't be read.
// GL thread only (it may queue a texture rebuild).
const Info* Get(const std::string& path);

// Binds the profile array (a 1-layer flat dummy until a profile loads) to TextureUnits::LightProfiles, uploading
// any layers added since the last bind.
void Bind();

// Forgets every profile (and the texture), so edited .ies files load again. The editor's Reload Profiles.
void Reset();

// The near-field softening every point / spot light shares (LightBuffer.glsl LightDistanceAtten): a light without
// a profile keeps the engine's original 1 / (1 + d^2) (a 1 m source), a profiled one the physical inverse square
// past its luminous opening, 1 / (d^2 + r^2), r at least kMinSourceRadius so a bare point stays finite.
constexpr float kLegacySourceRadius = 1.0f;
constexpr float kMinSourceRadius = 0.03f;

} // namespace LightProfiles
