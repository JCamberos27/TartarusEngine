#pragma once
// What a thing struck is made of (Core/PhysicalSurface.h), for the impacts and the footsteps.
//   1. the materials' authored surface (Material::Surface): the one slot's, or, on a model whose slots are of different
//      surfaces, the slot of the triangle under the point (a ray along the round's flight through the model);
//   2. else a guess from the entity's tag, name, model and material names (the old keyword table).
// A collider without a model of its own (a prefab's collider child) asks its parent. SurfaceCache memoizes the per-entity
// part (the name scan builds strings): once per thing struck, not per round.
#include "Core/PhysicalSurface.h"

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <string>

class World;

namespace SurfaceQuery {
// The keyword guess on a lowercase-insensitive name (metal, steel, ... ; Default when nothing matches).
PhysicalSurface FromName(const std::string& name);
// The whole entity's surface: its one authored surface, Default when its slots disagree (see At), or the name guess.
// `mixed` (optional): its slots carry more than one authored surface.
PhysicalSurface OfEntity(const World& world, std::uint32_t entity, bool* mixed = nullptr);
// The surface at `point` on `entity`, struck flying along `dir`.
PhysicalSurface At(const World& world, std::uint32_t entity, const glm::vec3& point, const glm::vec3& dir);
} // namespace SurfaceQuery

class SurfaceCache {
public:
    PhysicalSurface At(const World& world, std::uint32_t entity, const glm::vec3& point, const glm::vec3& dir);
    void Clear() { m_Memo = {}; m_Next = 0; }

private:
    struct Memo {
        std::uint32_t Entity = 0xFFFFFFFFu;
        PhysicalSurface Surface = PhysicalSurface::Default;
        bool Mixed = false;
    };
    std::array<Memo, 32> m_Memo{};
    std::size_t m_Next = 0;
};
