#include "DebugLineGather.h"

#include "World.h"
#include "Components.h"
#include "Model.h"
#include "PhysicsWorld.h"

#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/euler_angles.hpp> // eulerAngleYXZ — must match World::ComposeTransform's order

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_set>

namespace {

constexpr int kCircleSegs = 28;

const glm::vec3 kSolidColor   (0.35f, 0.90f, 0.35f); // green
const glm::vec3 kTriggerColor (0.90f, 0.85f, 0.25f); // yellow
const glm::vec3 kOccupiedColor(1.00f, 0.55f, 0.15f); // orange — trigger with something inside

// Same axis-aligned box the physics' auto-sized collider uses (Physics/PhysicsActors.cpp's AutoBoxWorld): render
// bounds scaled by the transform, or a unit box for a mesh-less entity.
void AutoBoxWorld(const entt::registry& reg, entt::entity e, const TransformComponent& t,
                  glm::vec3& outCenter, glm::vec3& outHalf) {
    const auto* r = reg.try_get<RenderableComponent>(e);
    if (const Model* m = r ? RenderAssetsOf(reg).Get(r->ModelId) : nullptr) {
        glm::vec3 a = t.Position + m->BoundsMin() * t.Scale;
        glm::vec3 b = t.Position + m->BoundsMax() * t.Scale;
        outCenter = 0.5f * (a + b);
        outHalf   = 0.5f * glm::abs(b - a);
    } else {
        outCenter = t.Position;
        outHalf   = 0.5f * glm::abs(t.Scale);
    }
}

} // namespace

void DebugLineGather::GatherPlayerStandIn(const glm::vec3& feet, float radius, float cylHalfHeight, float facingYawDeg,
                                          std::vector<float>& out) {
    if (!(radius > 0.0f)) return;
    const glm::vec3 col(0.80f, 0.86f, 0.92f); // pale steel: not a collider colour
    auto seg = [&](const glm::vec3& a, const glm::vec3& b) {
        out.insert(out.end(), { a.x, a.y, a.z, col.r, col.g, col.b, 1.0f,
                                b.x, b.y, b.z, col.r, col.g, col.b, 1.0f });
    };
    auto curve = [&](const glm::vec3& c, const glm::vec3& u, const glm::vec3& v, int segs, float turn) {
        glm::vec3 prev = c + u;
        for (int i = 1; i <= segs; ++i) {
            const float a = (float)i / segs * turn;
            const glm::vec3 p = c + std::cos(a) * u + std::sin(a) * v;
            seg(prev, p);
            prev = p;
        }
    };
    const float yaw = glm::radians(facingYawDeg);
    const glm::vec3 fwd(std::cos(yaw), 0.0f, std::sin(yaw)), side(-std::sin(yaw), 0.0f, std::cos(yaw)), up(0, 1, 0);
    const glm::vec3 X = side * radius, Z = fwd * radius, UR = up * radius, Y = up * std::max(0.0f, cylHalfHeight);
    const glm::vec3 c = feet + up * (radius + std::max(0.0f, cylHalfHeight));
    const glm::vec3 top = c + Y, bot = c - Y;
    constexpr float kTau = 6.28318530718f, kPi = 3.14159265359f;
    for (float h : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) curve(bot + (top - bot) * h, X, Z, kCircleSegs, kTau);
    for (glm::vec3 d : { X, -X, Z, -Z }) seg(top + d, bot + d);
    curve(top, X, UR, kCircleSegs / 2, kPi);
    curve(top, Z, UR, kCircleSegs / 2, kPi);
    curve(bot, X, -UR, kCircleSegs / 2, kPi);
    curve(bot, Z, -UR, kCircleSegs / 2, kPi);
    // The facing: an arrow out of the chest, and a nose on the head.
    const glm::vec3 chest = bot + (top - bot) * 0.8f, tip = chest + fwd * (radius + 0.35f);
    seg(chest + Z, tip);
    seg(tip, tip - fwd * 0.12f + side * 0.07f);
    seg(tip, tip - fwd * 0.12f - side * 0.07f);
    const glm::vec3 nose = top + up * (radius * 0.4f);
    seg(nose + Z * 0.8f, nose + fwd * (radius + 0.12f));
}

void DebugLineGather::Gather(const World& world, bool drawShapes, const std::function<bool(entt::entity)>* only,
                             std::vector<float>& out) {
    out.clear();
    auto& V = out;
    glm::vec3 col = kSolidColor;
    auto seg = [&](const glm::vec3& a, const glm::vec3& b) {
        V.insert(V.end(), { a.x, a.y, a.z, col.r, col.g, col.b, 1.0f,
                            b.x, b.y, b.z, col.r, col.g, col.b, 1.0f });
    };

    auto ring = [&](const glm::vec3& c, const glm::vec3& u, const glm::vec3& v, int segs) {
        glm::vec3 prev = c + u;
        for (int i = 1; i <= segs; ++i) {
            float a = (float)i / segs * 6.28318530718f;
            glm::vec3 p = c + std::cos(a) * u + std::sin(a) * v;
            seg(prev, p);
            prev = p;
        }
    };
    auto arc = [&](const glm::vec3& c, const glm::vec3& u, const glm::vec3& v, int segs) {
        glm::vec3 prev = c + u;
        for (int i = 1; i <= segs; ++i) {
            float a = (float)i / segs * 3.14159265359f;
            glm::vec3 p = c + std::cos(a) * u + std::sin(a) * v;
            seg(prev, p);
            prev = p;
        }
    };
    auto box = [&](const glm::vec3& c, const glm::vec3& half, const glm::mat3& R) {
        glm::vec3 x = R[0] * half.x, y = R[1] * half.y, z = R[2] * half.z;
        glm::vec3 k[8];
        for (int i = 0; i < 8; ++i)
            k[i] = c + ((i & 1) ? x : -x) + ((i & 2) ? y : -y) + ((i & 4) ? z : -z);
        const int e[12][2] = {{0,1},{2,3},{4,5},{6,7},{0,2},{1,3},{4,6},{5,7},{0,4},{1,5},{2,6},{3,7}};
        for (auto& pr : e) seg(k[pr[0]], k[pr[1]]);
    };

    auto vw = world.Registry.view<const TransformComponent, const ColliderComponent>(entt::exclude<InactiveTag>);
    for (entt::entity e : vw) {
      if (!drawShapes) break;
        if (only && !(*only)(e)) continue;
        // #114 — draw in world space; a child entity's collider used to be drawn at its local
        // offset from the world origin.
        const TransformComponent t = world.WorldSpaceTransform(e);
        const auto& c = vw.get<const ColliderComponent>(e);

        col = !c.IsTrigger ? kSolidColor
            : (PhysicsWorld::IsTriggerOccupied(entt::to_integral(e)) ? kOccupiedColor : kTriggerColor);

        const bool meshKind = (c.Kind == ColliderComponent::Shape::ConvexHull ||
                               c.Kind == ColliderComponent::Shape::Mesh);

        if (meshKind) {
            // Draw the actual cooked collision geometry (the same mesh PhysicsWorld hands PhysX)
            // as triangle edges in the entity's world frame. The model-space UNIQUE-edge list is
            // built once per Model and cached; each frame just transforms it. A too-dense mesh
            // caches an empty list and falls back to a bounds box.
            const auto* rc = world.Registry.try_get<const RenderableComponent>(e);
            Model* const mkey = rc ? world.ModelOf(*rc) : nullptr;
            if (!mkey) continue;

            MeshEdges& cached = m_MeshEdgeCache[mkey->ImportId()];
            if (cached.Stamp != mkey->ImportStamp()) {
                std::vector<glm::vec3> mv; std::vector<unsigned int> mi;
                mkey->CollisionGeometry(mv, mi);
                std::vector<glm::vec3> edges;
                const size_t tris = mi.size() / 3;
                if (tris > 0 && tris <= 20000) {
                    std::unordered_set<std::uint64_t> seen;
                    seen.reserve(mi.size());
                    auto add = [&](unsigned a, unsigned b) {
                        const std::uint64_t key = a < b ? ((std::uint64_t)a << 32 | b)
                                                        : ((std::uint64_t)b << 32 | a);
                        if (seen.insert(key).second) { edges.push_back(mv[a]); edges.push_back(mv[b]); }
                    };
                    for (size_t k = 0; k + 2 < mi.size(); k += 3) {
                        add(mi[k], mi[k+1]); add(mi[k+1], mi[k+2]); add(mi[k+2], mi[k]);
                    }
                }
                cached.Stamp = mkey->ImportStamp();
                cached.Edges = std::move(edges);
            }

            const std::vector<glm::vec3>& edges = cached.Edges;
            if (!edges.empty()) {
                const glm::mat4 M = ComposeTransform(t);
                for (size_t k = 0; k + 1 < edges.size(); k += 2)
                    seg(glm::vec3(M * glm::vec4(edges[k], 1.0f)),
                        glm::vec3(M * glm::vec4(edges[k+1], 1.0f)));
            } else {
                glm::vec3 center, half;
                AutoBoxWorld(world.Registry, e, t, center, half);
                if (half.x > 0.0f && half.y > 0.0f && half.z > 0.0f) box(center, half, glm::mat3(1.0f));
            }
            continue;
        }

        // Use the authoritative quaternion so a tumbling body's wireframe tracks its true
        // orientation without an Euler decomposition/recomposition step (#123).
        const glm::mat3 R = glm::mat3_cast(NormalizeRotation(t.Rotation));
        const glm::vec3 s = glm::abs(t.Scale);

        if (c.HalfExtents == glm::vec3(0.0f)) {
            // Auto-fit box: an ORIENTED box that rotates with the entity, for simulated bodies and
            // (#115) statics alike — matches BuildActors.
            glm::vec3 halfL, offL(0.0f);
            const auto* rr = world.Registry.try_get<const RenderableComponent>(e);
            if (const Model* rm = rr ? world.ModelOf(*rr) : nullptr) {
                const glm::vec3 lo = rm->BoundsMin() * t.Scale;
                const glm::vec3 hi = rm->BoundsMax() * t.Scale;
                halfL = 0.5f * glm::abs(hi - lo);
                offL  = 0.5f * (lo + hi);
            } else {
                halfL = 0.5f * s;
            }
            if (halfL.x > 0.0f && halfL.y > 0.0f && halfL.z > 0.0f) {
                box(t.Position + R * offL, halfL, R);
            }
            continue;
        }

        const glm::vec3 centerW = t.Position + R * c.Center;

        switch (c.Kind) {
            case ColliderComponent::Shape::Box: {
                glm::vec3 h = c.HalfExtents * s;
                if (h.x > 0.0f && h.y > 0.0f && h.z > 0.0f) box(centerW, h, R);
                break;
            }
            case ColliderComponent::Shape::Sphere: {
                float r = c.HalfExtents.x * std::max({s.x, s.y, s.z});
                if (r > 0.0f) {
                    ring(centerW, R[0] * r, R[1] * r, kCircleSegs);
                    ring(centerW, R[1] * r, R[2] * r, kCircleSegs);
                    ring(centerW, R[2] * r, R[0] * r, kCircleSegs);
                }
                break;
            }
            case ColliderComponent::Shape::Capsule: {
                float r  = c.HalfExtents.x * std::max(s.x, s.z);
                float hh = c.HalfExtents.y * s.y;
                if (r <= 0.0f || hh <= 0.0f) break;
                glm::vec3 up = R[1] * hh, xr = R[0] * r, zr = R[2] * r, ur = R[1] * r;
                glm::vec3 top = centerW + up, bot = centerW - up;
                ring(top, xr, zr, kCircleSegs);
                ring(bot, xr, zr, kCircleSegs);
                for (glm::vec3 d : {xr, -xr, zr, -zr}) seg(top + d, bot + d);
                arc(top,  xr, ur, kCircleSegs / 2);
                arc(top,  zr, ur, kCircleSegs / 2);
                arc(bot,  xr, -ur, kCircleSegs / 2);
                arc(bot,  zr, -ur, kCircleSegs / 2);
                break;
            }
            default: break; // ConvexHull / Mesh drawn as their render-bounds box above
        }
    }

    // The Player's capsule (#185): it's the mover's kinematic capsule, not an ECS entity with a
    // ColliderComponent, so the loop above never draws it. Same green as a solid collider.
    if (drawShapes) {
        float foot[3], r = 0.0f, hh = 0.0f;
        if (PhysicsWorld::GetCharacterCapsule(foot, &r, &hh) && r > 0.0f) {
            col = kSolidColor;
            const glm::vec3 c(foot[0], foot[1] + r + hh, foot[2]); // foot -> capsule centre
            const glm::vec3 X(r, 0, 0), Z(0, 0, r), UR(0, r, 0), Y(0, hh, 0);
            const glm::vec3 top = c + Y, bot = c - Y;
            ring(top, X, Z, kCircleSegs);
            ring(bot, X, Z, kCircleSegs);
            for (glm::vec3 d : { X, -X, Z, -Z }) seg(top + d, bot + d);
            arc(top, X,  UR, kCircleSegs / 2);
            arc(top, Z,  UR, kCircleSegs / 2);
            arc(bot, X, -UR, kCircleSegs / 2);
            arc(bot, Z, -UR, kCircleSegs / 2);
        }
    }

    // Physics visual debugger (#185): fading contact sparks, raycasts, velocity + sleep markers,
    // pre-coloured with alpha carrying the fade. 7 floats per vertex (pos.xyz, rgba); 14/line.
    if (PhysicsWorld::GetDebugDrawFlags() != 0u) {
        const int probe = PhysicsWorld::CopyDebugLines(nullptr, 0);
        if (probe > 0) {
            const size_t base = V.size();
            V.resize(base + (size_t)probe * 14);
            const int n = PhysicsWorld::CopyDebugLines(V.data() + base, probe);
            V.resize(base + (size_t)n * 14);
        }
    }
}
