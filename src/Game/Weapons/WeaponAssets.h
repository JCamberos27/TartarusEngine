#pragma once
// The files a weapon loads when it is spawned (the first-person rig, the gun in third person, its casings, muzzle
// effects and fittings), so a scene open can ask for them ahead of the pickup instead of the pickup loading them
// inside the frame that takes the gun. The same paths the spawn code resolves, as absolute paths.
#include <string>
#include <utility>
#include <vector>

namespace WeaponAssets {

struct List {
    std::vector<std::string> Models;
    std::vector<std::string> Materials;
    // The muzzle effect's masks (loaded as data, not colour, by MuzzleFx::Load).
    std::vector<std::string> DataTextures;
};

// Reads the weapon file (absolute path) and the muzzle effect file it names. False when the weapon file doesn't parse;
// `out` gets what was found. Thread-safe: reads files only.
bool Collect(const std::string& weaponFile, List& out);

} // namespace WeaponAssets
