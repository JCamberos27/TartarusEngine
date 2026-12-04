#pragma once

#include <string>
#include <entt/entt.hpp>

class World;
class Model;
class AssetLibrary;
struct RootMotionOptions;
struct RootMotionDelta;

// Root motion (RootMotion.h) for one object: records `motion` (model space) in `opts`' readouts
// and, in Apply mode, moves the object by it - its Transform, or a simulated Rigidbody's velocity
// so collisions still stop it. The first-person player is never moved. `opts.ResolvedBone` must
// be set (< 0 = nothing to do).
void ApplyRootMotion(World& world, entt::entity entity, RootMotionOptions& opts, const RootMotionDelta& motion, float dt);

// #175 — a clip reference -> a clip index on `model`, or -1:
//   ""                     the model's first clip
//   "Run"                  the model's own clip named Run
//   "assets/walking.fbx"   the (first) clip of another model file, retargeted onto this model
//   "assets/pack.fbx#Run"  a named clip of another model file
// Another file's clip is loaded through `assets` and attached to this instance on first use.
int ResolveAnimationClip(Model& model, const std::string& clipRef, AssetLibrary& assets);
// The reference AND picker label for clip `sourceClip` of the model file at `absPath`.
std::string AnimationClipRef(const Model& source, int sourceClip);
std::string AnimationClipLabel(const Model& source, int sourceClip);
