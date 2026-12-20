#include "LightProfiles.h"
#include "IesProfile.h"
#include "TextureUnits.h"
#include "Log.h"
#include "Core/Paths.h"
#include "gl.h"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <unordered_map>
#include <vector>

namespace LightProfiles {
namespace {

struct State {
    std::unordered_map<std::string, std::unique_ptr<Info>> ByPath; // nullptr entry: failed, logged once
    std::vector<float> Texels;  // every layer's baked values, kWidth * kHeight each, in layer order
    int Layers = 0;
    unsigned int Texture = 0;
    int TextureLayers = 0;      // layers the texture was allocated for
    int UploadedLayers = 0;     // layers already in it
};
State& S() { static State s; return s; }

std::string ResolvePath(const std::string& path) {
    const std::filesystem::path p(path);
    return p.is_absolute() ? path : ProjectPaths::Resolve(path);
}

void Allocate(int layers) {
    State& s = S();
    if (s.Texture) glDeleteTextures(1, &s.Texture);
    glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, &s.Texture);
    glTextureStorage3D(s.Texture, 1, GL_R16F, kWidth, kHeight, layers);
    glTextureParameteri(s.Texture, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTextureParameteri(s.Texture, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTextureParameteri(s.Texture, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); // vertical: 0 and 180 are the poles
    glTextureParameteri(s.Texture, GL_TEXTURE_WRAP_T, GL_REPEAT);        // horizontal: 360 wraps to 0
    s.TextureLayers = layers;
    s.UploadedLayers = 0;
}

} // namespace

const Info* Get(const std::string& path) {
    if (path.empty()) return nullptr;
    State& s = S();
    if (auto it = s.ByPath.find(path); it != s.ByPath.end()) return it->second.get();

    std::unique_ptr<Info>& slot = s.ByPath[path];
    if (s.Layers >= kMaxLayers) {
        Log::Warn("Light profiles: more than " + std::to_string(kMaxLayers) + " .ies files in use; '" + path + "' left out.");
        return nullptr;
    }
    IesProfile ies;
    std::string error;
    if (!ies.Load(ResolvePath(path), error)) {
        Log::Warn("Light profiles: '" + path + "' - " + error + ". The light shines without it.");
        return nullptr;
    }
    auto info = std::make_unique<Info>();
    info->Layer = s.Layers++;
    info->PeakCandela = ies.PeakCandela;
    info->Lumens = ies.Lumens;
    info->CutoffDeg = ies.CutoffDeg;
    info->SourceRadius = ies.SourceRadius;
    info->Symmetric = ies.Symmetric;
    info->Description = ies.Manufacturer;
    if (!ies.Luminaire.empty()) info->Description += (info->Description.empty() ? "" : " - ") + ies.Luminaire;
    if (!ies.CatalogNumber.empty()) info->Description += " (" + ies.CatalogNumber + ")";
    const std::vector<float> baked = ies.Bake(kWidth, kHeight);
    s.Texels.insert(s.Texels.end(), baked.begin(), baked.end());
    slot = std::move(info);
    return slot.get();
}

void Bind() {
    State& s = S();
    if (!s.Texture || s.TextureLayers < std::max(s.Layers, 1)) {
        int want = 8;
        while (want < s.Layers) want *= 2;
        Allocate(want);
        if (s.Layers == 0) { // a flat profile, so the sampler is always complete
            const std::vector<float> one((size_t)kWidth * kHeight, 1.0f);
            glTextureSubImage3D(s.Texture, 0, 0, 0, 0, kWidth, kHeight, 1, GL_RED, GL_FLOAT, one.data());
        }
    }
    if (s.UploadedLayers < s.Layers) {
        const int first = s.UploadedLayers, count = s.Layers - first;
        glTextureSubImage3D(s.Texture, 0, 0, 0, first, kWidth, kHeight, count, GL_RED, GL_FLOAT,
                            s.Texels.data() + (size_t)first * kWidth * kHeight);
        s.UploadedLayers = s.Layers;
    }
    glBindTextureUnit(TextureUnits::LightProfiles, s.Texture);
}

void Reset() {
    State& s = S();
    if (s.Texture) glDeleteTextures(1, &s.Texture);
    s = State{};
}

} // namespace LightProfiles
