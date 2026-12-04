#include "AnimationSystem.h"
#include "Model.h"
#include "AssetLibrary.h"
#include "Core/Paths.h"
#include <filesystem>
#include <algorithm>
#include <chrono>
#include <cctype>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include "World.h"
#include "RotationMath.h"
#include "Components.h"
#include "PhysicsWorld.h"
#include "GameModuleAPI.h" // BodyState

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <cmath>

void ApplyRootMotion(World& world, entt::entity entity, RootMotionOptions& opts, const RootMotionDelta& motion, float dt) {
    opts.DeltaPosition = glm::vec3(0.0f);
    opts.DeltaYaw = 0.0f;
    auto* transform = world.Registry.try_get<TransformComponent>(entity);
    if (!transform || opts.Mode == (int)RootMotionMode::Off || opts.ResolvedBone < 0) {
        opts.Speed = opts.TurnRate = 0.0f;
        return;
    }
    // The motion is in the model's space; the object's own rotation and scale take it to its
    // parent's space, and the parent's world matrix on to world space for the readout.
    const glm::vec3 parentDelta = transform->Rotation * (transform->Scale * motion.Translation);
    glm::mat3 parentWorld(1.0f);
    if (const auto* h = world.Registry.try_get<HierarchyComponent>(entity); h && world.Registry.valid(h->Parent))
        parentWorld = glm::mat3(world.GetCachedWorldTransform(h->Parent));
    const glm::vec3 worldDelta = parentWorld * parentDelta;
    opts.DeltaPosition = worldDelta;
    opts.DeltaYaw = glm::degrees(motion.Yaw);
    if (dt > 0.0f) {
        // Smoothed a little: per-frame travel steps with the clip's keys.
        const float k = 1.0f - std::exp(-dt * 12.0f);
        opts.Speed += (glm::length(glm::vec2(worldDelta.x, worldDelta.z)) / dt - opts.Speed) * k;
        opts.TurnRate += (opts.DeltaYaw / dt - opts.TurnRate) * k;
    }
    if (opts.Mode != (int)RootMotionMode::Apply) return;
    // The player's controller owns its own movement.
    if (world.Registry.all_of<FirstPersonControllerComponent>(entity)) return;

    const glm::quat turned = transform->Rotation * glm::angleAxis(motion.Yaw, glm::vec3(0.0f, 1.0f, 0.0f));
    const auto* body = world.Registry.try_get<RigidbodyComponent>(entity);
    BodyState state;
    const unsigned id = (unsigned)entt::to_integral(entity);
    if (body && !body->IsKinematic && dt > 0.0f && PhysicsWorld::GetBodyState(id, state) && state.Valid) {
        // A simulated body is steered, not teleported: the travel becomes its velocity (gravity
        // keeps the vertical unless Vertical is on), so walls and slopes still stop it. Set every
        // frame, zero included, so the body stops when the clip does instead of sliding on.
        glm::vec3 v = worldDelta / dt;
        if (!opts.Vertical) v.y = state.Velocity[1];
        const float vv[3] = {v.x, v.y, v.z};
        PhysicsWorld::SetLinearVelocity(id, vv);
        if (motion.Yaw != 0.0f) {
            transform->SetRotationQuaternion(turned);
            const TransformComponent w = world.WorldSpaceTransform(entity);
            const float p[3] = {w.Position.x, w.Position.y, w.Position.z};
            const float q[4] = {w.Rotation.x, w.Rotation.y, w.Rotation.z, w.Rotation.w};
            PhysicsWorld::SetActorPose(id, p, q, false);
        }
        return;
    }
    // Everything else (a kinematic body follows its transform on the next physics step).
    if (motion.IsZero()) return;
    transform->Position += parentDelta;
    if (motion.Yaw != 0.0f) transform->SetRotationQuaternion(turned);
}

std::string AnimationClipRef(const Model& source, int sourceClip) {
    std::string ref = ProjectPaths::Relativize(source.Path());
    if (source.OwnAnimationCount() > 1) ref += "#" + source.AnimationName(sourceClip);
    return ref;
}

std::string AnimationClipLabel(const Model& source, int sourceClip) {
    std::string label = std::filesystem::u8path(source.Path()).stem().u8string();
    if (source.OwnAnimationCount() > 1) label += " / " + source.AnimationName(sourceClip);
    return label;
}

namespace {
int ResolveExternalClip(Model& model, const std::string& clipRef, AssetLibrary& assets) {
    // A ref already resolved for another rig: straight to its source clip (each soldier spawned attaches its gun rigs' whole
    // clip lists - the path work, the asset lookup and the label per clip were most of a respawn's frame). Held weakly: a
    // reimported source is a new model, and the ref resolves again.
    struct Resolved { std::weak_ptr<Model> Source; int Clip = -1; std::string Label; };
    static std::mutex s_ResolvedMutex;
    static std::unordered_map<std::string, Resolved> s_Resolved;
    {
        std::unique_lock<std::mutex> lock(s_ResolvedMutex);
        if (const auto it = s_Resolved.find(clipRef); it != s_Resolved.end()) {
            const Resolved hit = it->second;
            if (const std::shared_ptr<Model> src = hit.Source.lock(); src && src.get() != &model && hit.Clip < src->OwnAnimationCount()) {
                lock.unlock();
                return model.AttachClip(*src, hit.Clip, clipRef, hit.Label);
            }
            s_Resolved.erase(it);
        }
    }
    // "path[#clip]" naming a model file.
    const size_t hash = clipRef.find('#');
    const std::string path = clipRef.substr(0, hash);
    const std::string clipName = hash == std::string::npos ? std::string() : clipRef.substr(hash + 1);
    std::string ext = std::filesystem::u8path(path).extension().u8string();
    for (char& c : ext) c = (char)std::tolower((unsigned char)c);
    if (ext != ".fbx" && ext != ".gltf" && ext != ".glb" && ext != ".dae" && ext != ".obj") return -1;
    const std::string abs = std::filesystem::u8path(path).is_absolute() ? path : ProjectPaths::Resolve(path);
    // Files known to be there aren't stat'ed again (each weapon spawned resolves its whole clip list, a disk stat apiece).
    static std::mutex s_KnownMutex;
    static std::unordered_set<std::string> s_Known;
    {
        std::lock_guard<std::mutex> lock(s_KnownMutex);
        if (!s_Known.count(abs)) {
            std::error_code ec;
            if (!std::filesystem::exists(std::filesystem::u8path(abs), ec)) return -1;
            s_Known.insert(abs);
        }
    }
    // Only its clips are wanted: a clip-only import (no mesh, materials or textures), unless it's loaded whole already.
    std::shared_ptr<Model> src = assets.LoadAnimationSource(abs);
    if (!src || src.get() == &model || src->OwnAnimationCount() == 0) return -1;
    int srcClip = 0;
    if (!clipName.empty()) {
        srcClip = -1;
        for (int i = 0; i < src->OwnAnimationCount(); ++i)
            if (src->AnimationName(i) == clipName) { srcClip = i; break; }
        if (srcClip < 0) return -1;
    }
    const std::string label = AnimationClipLabel(*src, srcClip);
    {
        std::lock_guard<std::mutex> lock(s_ResolvedMutex);
        s_Resolved[clipRef] = Resolved{src, srcClip, label};
    }
    return model.AttachClip(*src, srcClip, clipRef, label);
}
} // namespace

int ResolveAnimationClip(Model& model, const std::string& clipRef, AssetLibrary& assets) {
    if (clipRef.empty()) return model.AnimationCount() > 0 ? 0 : -1;
    if (int i = model.FindAnimation(clipRef); i >= 0) return i; // own clip name, or already attached
    // A ref that didn't resolve is retried once a second (the file may be imported meanwhile),
    // not every frame: each try stats the file and walks the asset cache.
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (model.ClipLookupBackedOff(clipRef, now)) return -1;
    const int i = ResolveExternalClip(model, clipRef, assets);
    if (i < 0) model.BackOffClipLookup(clipRef, now + 1.0);
    return i;
}

