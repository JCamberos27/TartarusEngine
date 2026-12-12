#include "WeaponAssets.h"

#include "Core/Paths.h"
#include "MuzzleFx.h"
#include "WeaponDefinition.h"

namespace WeaponAssets {

bool Collect(const std::string& weaponFile, List& out) {
    WeaponDefinition def;
    std::string error;
    if (!WeaponDefinition::LoadFile(weaponFile, def, error)) return false;
    const auto add = [](std::vector<std::string>& to, const std::string& rel) {
        if (!rel.empty()) to.push_back(ProjectPaths::Resolve(rel));
    };
    add(out.Models, def.WeaponModel);
    add(out.Models, def.ArmsModel);
    if (def.Eject.Enabled) { // ShellCasings::Spawn: the case, its material and the unfired round
        add(out.Models, def.Eject.Model);
        add(out.Models, def.Eject.LiveModel);
        add(out.Materials, def.Eject.Material);
    }
    for (const WeaponAttachment& a : def.Attachments)
        for (const std::string& m : a.Models) add(out.Models, m);
    std::vector<std::string> fxFiles{def.Feel.MuzzleFx};
    for (const WeaponAttachment& a : def.Attachments) fxFiles.push_back(a.MuzzleFx);
    for (const std::string& file : fxFiles) {
        MuzzleFxAsset fx;
        if (!file.empty() && MuzzleFxAsset::LoadFile(ProjectPaths::Resolve(file), fx, nullptr))
            for (const MuzzleFxAsset::Burst& b : fx.Bursts) add(out.DataTextures, b.Texture);
    }
    return true;
}

} // namespace WeaponAssets
