#pragma once
// The baked animation library as a ClipProvider: the manifest (project/animations/library.manifest.json, written by
// --bake-anims) read into ClipMeta per clip, and each clip's .tanim (Animation/AnimClipPack.h) loaded the first time a
// graph asks for it.
//
// From the manifest, per clip:
//   contacts      -> ClipMeta::Contacts (seconds; a window whose start is past its end wraps a loop's end)
//   footsteps     -> "footstep_l" / "footstep_r" events
//   sync markers  <- the contacts: a foot's window opening is that foot landing (a clip that doesn't loop: not one
//                    already open at 0). A loop measured with one foot's plants missing gets them mirrored half a cycle
//                    from the other's (noted in Problems)
//   leftHandIk    -> ClipMeta::LeftHandIK
//   rootVelocity  -> ClipMeta::RootMotion: forward as is; the manifest's lateral (+ left) and yaw rate (rad/s, + left)
//                    turned to the runtime's + right and degrees/s
//   turnDeg       -> ClipMeta::TurnDeg (+ right: the manifest's + left negated)
//   speed, loop, length
// The clips are in place: the root bone is held at its bind pose (the capsule carries the character).
#include "AnimClip.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Anim {

struct LibraryClipInfo {
    std::string Id, File, Pack, Stance, Gait, Dir, Kind;
    float LoopSeamCm = 0.0f;
    std::vector<std::string> Flags;
    ClipMeta Meta;
};

// Parses a library manifest. Clips with no id or file are skipped. `problems` (optional) gets one line per clip whose
// data had to be filled in. False (with `error`) when the text isn't a manifest.
bool ParseLibraryManifest(const std::string& json, std::vector<LibraryClipInfo>& out, std::string* error = nullptr,
                          std::vector<std::string>* problems = nullptr);

// Sync markers from contact windows (see the top of the file), sorted by time.
std::vector<SyncMarker> MarkersFromContacts(const ClipMeta& meta);

class LibraryClipProvider : public ClipProvider {
public:
    // Reads the manifest; clip files resolve against `libraryDir` (the manifest's "output", made absolute by the
    // caller). `skel` must outlive the provider. False when the manifest can't be read.
    bool Load(const std::string& manifestPath, const std::string& libraryDir, const Skeleton& skel, std::string* error = nullptr);
    const ClipSource* FindClip(const std::string& id) const override;
    const LibraryClipInfo* Info(const std::string& id) const;
    const std::vector<LibraryClipInfo>& Clips() const { return m_Infos; }
    size_t LoadedCount() const { return m_Loaded.size(); }
    bool Loaded(const std::string& id) const { return m_Loaded.count(id) != 0; }
    // Filled-in data and clip files that failed to load.
    const std::vector<std::string>& Problems() const { return m_Problems; }

private:
    const Skeleton* m_Skel = nullptr;
    std::string m_Dir;
    std::vector<LibraryClipInfo> m_Infos;
    std::unordered_map<std::string, size_t> m_Index;
    mutable std::unordered_map<std::string, std::unique_ptr<ClipSource>> m_Loaded;
    mutable std::vector<std::string> m_Problems;
};

// Which way an in-place loop travels, measured from its feet: a planted foot slides back under the body as the body
// moves on, so the travel is against the planted feet's mean velocity in model space (+Z forward, +X left). Degrees
// relative to forward, + right; false when the clip has no contacts or barely moves.
bool MeasureTravelDirection(const ClipSource& clip, const Skeleton& skel, float& degrees, float* speed = nullptr);

} // namespace Anim
