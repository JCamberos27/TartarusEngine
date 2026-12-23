#include "Tools/AnimBake.h"
#include "Jobs.h"

#include "AnimClipPack.h"
#include "AnimRetarget.h"
#include "Animation.h"
#include "ClipAnalysis.h"
#include "MotionMath.h"
#include "RootMotion.h"
#include "Core/Env.h"
#include "Core/Paths.h"

#include <assimp/Importer.hpp>
#include <assimp/postprocess.h>
#include <assimp/scene.h>

#include <glm/gtc/matrix_transform.hpp>
#include <json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <unordered_map>

namespace fs = std::filesystem;
using nlohmann::json;

namespace AnimBake {

namespace {

std::mutex g_Print;
void Say(const std::string& s) {
    std::lock_guard<std::mutex> lk(g_Print);
    std::cout << s << std::endl;
}

std::string Lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

std::string ReadText(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

bool WriteText(const fs::path& p, const std::string& text) {
    std::error_code ec;
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    return (bool)f.write(text.data(), (std::streamsize)text.size());
}

// Rounded for the manifest: millimetres and milliseconds are plenty, and the file stays readable.
// `v` rounded to `step` (a power of ten below 1), as the double nearest the decimal (1.13, not 1.1300000000000001).
double R(double v, double step = 1e-4) {
    const double per = std::round(1.0 / step);
    return std::round(v * per) / per;
}

glm::mat4 AiToGlm(const aiMatrix4x4& m) {
    return glm::mat4(m.a1, m.b1, m.c1, m.d1, m.a2, m.b2, m.c2, m.d2, m.a3, m.b3, m.c3, m.d3, m.a4, m.b4, m.c4, m.d4);
}

glm::vec3 Pos(const glm::mat4& m) { return glm::vec3(m[3]); }

glm::quat RotOf(const glm::mat4& m) {
    glm::mat3 r(m);
    for (int c = 0; c < 3; ++c) {
        const float len = glm::length(r[c]);
        if (len > 1e-8f) r[c] /= len;
    }
    return glm::normalize(glm::quat_cast(r));
}

// ---- FBX loading -----------------------------------------------------------------------------------------------

struct MeshBox {
    std::string Node;
    glm::vec3 Min{1e30f}, Max{-1e30f};
    unsigned Vertices = 0;
};

struct FbxData {
    std::vector<AnimNode> Nodes;
    std::unordered_map<std::string, int> Lookup;
    std::vector<AnimationClip> Clips;
    std::vector<MeshBox> Meshes; // probe only: bind-pose vertex bounds per mesh, in its top-level node's frame
    int Find(const std::string& name) const {
        const auto it = Lookup.find(name);
        return it != Lookup.end() ? it->second : -1;
    }
};

void ReadNodes(const aiNode* node, int parent, FbxData& out) {
    AnimNode n;
    n.Name = node->mName.C_Str();
    n.Parent = parent;
    n.BindLocal = AiToGlm(node->mTransformation);
    n.BindTRS = LocalTRS::FromMatrix(n.BindLocal);
    const int self = (int)out.Nodes.size();
    out.Lookup.emplace(n.Name, self);
    out.Nodes.push_back(std::move(n));
    for (unsigned i = 0; i < node->mNumChildren; ++i) ReadNodes(node->mChildren[i], self, out);
}

// The same import the engine's Model runs for a skeleton (units to meters, FBX pivots folded into the nodes), so node
// trees and clips line up with what a placed model poses.
bool LoadFbx(const std::string& path, FbxData& out, bool meshes, std::string& error) {
    Assimp::Importer importer;
    importer.SetPropertyFloat(AI_CONFIG_GLOBAL_SCALE_FACTOR_KEY, 1.0f);
    importer.SetPropertyBool(AI_CONFIG_IMPORT_FBX_PRESERVE_PIVOTS, false);
    importer.SetPropertyBool(AI_CONFIG_IMPORT_FBX_READ_MATERIALS, false);
    importer.SetPropertyBool(AI_CONFIG_IMPORT_FBX_READ_TEXTURES, false);
    const aiScene* scene = importer.ReadFile(path, aiProcess_GlobalScale);
    if (!scene || !scene->mRootNode) {
        error = importer.GetErrorString();
        return false;
    }
    out = FbxData();
    ReadNodes(scene->mRootNode, -1, out);
    for (unsigned a = 0; a < scene->mNumAnimations; ++a) {
        const aiAnimation* anim = scene->mAnimations[a];
        AnimationClip clip;
        clip.Name = anim->mName.length ? anim->mName.C_Str() : "Animation_" + std::to_string(a);
        clip.DurationTicks = (float)anim->mDuration;
        clip.TicksPerSecond = anim->mTicksPerSecond != 0 ? (float)anim->mTicksPerSecond : 25.0f;
        for (unsigned c = 0; c < anim->mNumChannels; ++c) {
            const aiNodeAnim* ch = anim->mChannels[c];
            BoneAnimChannel b;
            b.BoneName = ch->mNodeName.C_Str();
            for (unsigned k = 0; k < ch->mNumPositionKeys; ++k) {
                const aiVector3D& v = ch->mPositionKeys[k].mValue;
                b.Positions.push_back({glm::vec3(v.x, v.y, v.z), (float)ch->mPositionKeys[k].mTime});
            }
            for (unsigned k = 0; k < ch->mNumRotationKeys; ++k) {
                const aiQuaternion& q = ch->mRotationKeys[k].mValue;
                b.Rotations.push_back({glm::quat(q.w, q.x, q.y, q.z), (float)ch->mRotationKeys[k].mTime});
            }
            for (unsigned k = 0; k < ch->mNumScalingKeys; ++k) {
                const aiVector3D& v = ch->mScalingKeys[k].mValue;
                b.Scales.push_back({glm::vec3(v.x, v.y, v.z), (float)ch->mScalingKeys[k].mTime});
            }
            b.Finalize();
            clip.Channels.push_back(std::move(b));
        }
        clip.NodeChannel.assign(out.Nodes.size(), -1);
        for (int c = 0; c < (int)clip.Channels.size(); ++c)
            if (const int n = out.Find(clip.Channels[(size_t)c].BoneName); n >= 0) clip.NodeChannel[(size_t)n] = c;
        out.Clips.push_back(std::move(clip));
    }
    if (meshes) {
        const std::vector<glm::mat4> g = AnimRestGlobals(out.Nodes);
        std::function<void(const aiNode*)> walk = [&](const aiNode* node) {
            const int ni = out.Find(node->mName.C_Str());
            for (unsigned m = 0; m < node->mNumMeshes && ni >= 0; ++m) {
                const aiMesh* mesh = scene->mMeshes[node->mMeshes[m]];
                // The frame of the node's top-level ancestor (the child of the scene root): a prop's own frame.
                int top = ni;
                while (top >= 0 && out.Nodes[(size_t)top].Parent > 0) top = out.Nodes[(size_t)top].Parent;
                const glm::mat4 toTop = AffineInverse(g[(size_t)top]) * g[(size_t)ni];
                MeshBox box;
                box.Node = out.Nodes[(size_t)top].Name + "/" + node->mName.C_Str();
                box.Vertices = mesh->mNumVertices;
                for (unsigned v = 0; v < mesh->mNumVertices; ++v) {
                    const glm::vec3 p = glm::vec3(toTop * glm::vec4(mesh->mVertices[v].x, mesh->mVertices[v].y, mesh->mVertices[v].z, 1.0f));
                    box.Min = glm::min(box.Min, p);
                    box.Max = glm::max(box.Max, p);
                }
                out.Meshes.push_back(box);
            }
            for (unsigned c = 0; c < node->mNumChildren; ++c) walk(node->mChildren[c]);
        };
        walk(scene->mRootNode);
    }
    return true;
}

// The clip a file is about: the one with the most keyed channels (stacks named "Take 001" next to the real one).
int MainClip(const FbxData& f) {
    int best = -1;
    size_t bestKeys = 0;
    for (int i = 0; i < (int)f.Clips.size(); ++i) {
        size_t keys = 0;
        for (const BoneAnimChannel& ch : f.Clips[(size_t)i].Channels) keys += ch.Rotations.size() + ch.Positions.size();
        if (best < 0 || keys > bestKeys) { best = i; bestKeys = keys; }
    }
    return best;
}

// Key rate of a clip: the densest rotation track's keys over its length, rounded to a whole rate.
float ClipKeyRate(const AnimationClip& c) {
    size_t keys = 0;
    for (const BoneAnimChannel& ch : c.Channels) keys = std::max(keys, ch.Rotations.size());
    const float len = c.LengthSeconds();
    if (keys < 2 || !(len > 1e-4f)) return 30.0f;
    return std::max(1.0f, std::round(float(keys - 1) / len));
}

void SampleGlobals(const FbxData& f, const AnimationClip& c, float seconds, std::vector<glm::mat4>& g) {
    g.resize(f.Nodes.size());
    const float ticks = std::clamp(seconds * c.TicksPerSecond, 0.0f, c.DurationTicks);
    for (size_t i = 0; i < f.Nodes.size(); ++i) {
        const AnimNode& n = f.Nodes[i];
        const int ch = i < c.NodeChannel.size() ? c.NodeChannel[i] : -1;
        const glm::mat4 local = ch >= 0 ? c.Channels[(size_t)ch].Sample(ticks, n.BindTRS).ToMatrix() : n.BindLocal;
        g[i] = n.Parent >= 0 ? AffineMul(g[(size_t)n.Parent], local) : local;
    }
}

void PrintProbe(const std::string& path) {
    FbxData f;
    std::string err;
    if (!LoadFbx(path, f, true, err)) {
        Say("probe: cannot load " + path + ": " + err);
        return;
    }
    const std::vector<glm::mat4> g = AnimRestGlobals(f.Nodes);
    std::ostringstream o;
    o << "probe: " << path << "\n" << f.Nodes.size() << " nodes\n";
    for (size_t i = 0; i < f.Nodes.size(); ++i) {
        int depth = 0;
        for (int p = f.Nodes[i].Parent; p >= 0; p = f.Nodes[(size_t)p].Parent) ++depth;
        const glm::vec3 p = Pos(g[i]);
        const LocalTRS& t = f.Nodes[i].BindTRS;
        char buf[256];
        std::snprintf(buf, sizeof buf, "  [%3zu] %*s%s  world(%.3f %.3f %.3f) localT(%.3f %.3f %.3f) localR(%.3f %.3f %.3f %.3f) S(%.3f)",
                      i, depth * 2, "", f.Nodes[i].Name.c_str(), p.x, p.y, p.z, t.T.x, t.T.y, t.T.z, t.R.w, t.R.x, t.R.y,
                      t.R.z, t.S.x);
        o << buf << "\n";
    }
    for (const AnimationClip& c : f.Clips) {
        size_t maxR = 0;
        for (const BoneAnimChannel& ch : c.Channels) maxR = std::max(maxR, ch.Rotations.size());
        o << "clip '" << c.Name << "': " << c.LengthSeconds() << " s, " << c.DurationTicks << " ticks @ " << c.TicksPerSecond
          << ", " << c.Channels.size() << " channels, densest " << maxR << " keys, rate " << ClipKeyRate(c) << "\n";
    }
    for (const MeshBox& m : f.Meshes) {
        char buf[256];
        std::snprintf(buf, sizeof buf, "mesh %s: %u verts, min(%.3f %.3f %.3f) max(%.3f %.3f %.3f)", m.Node.c_str(), m.Vertices,
                      m.Min.x, m.Min.y, m.Min.z, m.Max.x, m.Max.y, m.Max.z);
        o << buf << "\n";
    }
    Say(o.str());
}

// ---- config ----------------------------------------------------------------------------------------------------

struct Pack {
    std::string Name, Title, Root, BoneMapPath, Rest, DefaultMode = "Relaxed";
    std::vector<std::string> Include, Exclude, PrefixTokens, DropTokens, LoopTokens, NonLoopTokens;
    std::vector<std::string> TwinFolders;
    // The in-place variant's marker ("_IPC", "_No_Rm"; at the end of the name or before a last token such as
    // "_Mirror"): its root-motion twin is the same name without it, and a file that has an in-place variant in the
    // pack is not baked itself.
    std::string InPlaceSuffix;
    bool AllInPlace = false; // every clip is in place whatever its name (a pack without root-motion takes)
    // Takes told apart by a name token or a folder rather than by what they do (another performer, a mirrored take, a
    // second recording session): the token is left out of the parse and its label added to the kind.
    std::vector<std::pair<std::string, std::string>> VariantTokens, VariantFolders;
    // Repairs to a source take's own faults ("repairs": [{ "source": file stem, "bone": subtree root, "pops": [frame,
    // ...], "window": frames, "holdFirst": frames }]): `holdFirst` replaces the first frames with the one after them
    // (a take that snaps out of a stray first pose); each pop (the frame a one-frame jump lands on, found within 2
    // frames of the one given) is split over `window` frames either side in the bone's subtree, as a loop seam is.
    struct Repair {
        std::string Source, Bone;
        std::vector<int> Pops;
        int Window = 4, HoldFirst = 0;
    };
    std::vector<Repair> Repairs;
    BoneMap Map;
};

// `lowerStem` with the in-place marker `lowerSuffix` taken out ("" when it has none). The marker ends the name or a
// token: "x_no_rm" and "x_no_rm_mirror" both have it.
std::string WithoutInPlace(const std::string& lowerStem, const std::string& lowerSuffix) {
    if (lowerSuffix.empty()) return "";
    for (size_t at = lowerStem.find(lowerSuffix); at != std::string::npos; at = lowerStem.find(lowerSuffix, at + 1)) {
        const size_t end = at + lowerSuffix.size();
        if (at > 0 && (end == lowerStem.size() || lowerStem[end] == '_')) return lowerStem.substr(0, at) + lowerStem.substr(end);
    }
    return "";
}

struct SpotCheck {
    std::string Pack, Source;
};

struct Gates {
    float PlantSlideMeanCmS = 2.0f, ContactHeightCm = 1.5f, LoopSeamCm = 1.0f;
};

struct Config {
    std::string Target, Output, Manifest, SourceRoot;
    std::vector<std::string> CoreBones;
    std::vector<std::pair<std::string, std::string>> IkCopies; // (ik bone, bone it copies)
    float CurveRate = 30.0f;
    std::vector<Pack> Packs;
    std::vector<SpotCheck> Spot;
    Gates Gate;
};

std::string ResolveProjectPath(const std::string& p) {
    if (p.empty()) return p;
    const fs::path path = fs::u8path(p);
    return path.is_absolute() ? p : ProjectPaths::Resolve(p);
}

std::string ResolveSourcePath(const Config& c, const std::string& p) {
    const fs::path path = fs::u8path(p);
    if (path.is_absolute() || c.SourceRoot.empty()) return p;
    return (fs::u8path(c.SourceRoot) / path).lexically_normal().u8string();
}

std::vector<std::string> Strings(const json& j, const char* key) {
    std::vector<std::string> out;
    if (j.contains(key) && j[key].is_array())
        for (const json& v : j[key])
            if (v.is_string()) out.push_back(v.get<std::string>());
    return out;
}

bool LoadConfig(const std::string& path, Config& c, std::string& error) {
    json j;
    try {
        j = json::parse(ReadText(fs::u8path(path)));
    } catch (const std::exception& e) {
        error = std::string("config: ") + e.what();
        return false;
    }
    c.Target = ResolveProjectPath(j.value("target", ""));
    c.Output = ResolveProjectPath(j.value("output", "assets/Animations/Library"));
    c.Manifest = ResolveProjectPath(j.value("manifest", ""));
    c.CurveRate = j.value("curveRate", 30.0f);
    c.CoreBones = Strings(j, "coreBones");
    if (j.contains("ikCopies") && j["ikCopies"].is_object())
        for (auto it = j["ikCopies"].begin(); it != j["ikCopies"].end(); ++it)
            if (it.value().is_string()) c.IkCopies.emplace_back(it.key(), it.value().get<std::string>());
    c.SourceRoot = Env::Str(Env::Var::AnimSource, j.value("sourceRoot", ""));
    if (j.contains("gates") && j["gates"].is_object()) {
        c.Gate.PlantSlideMeanCmS = j["gates"].value("plantSlideMeanCmPerS", c.Gate.PlantSlideMeanCmS);
        c.Gate.ContactHeightCm = j["gates"].value("contactHeightCm", c.Gate.ContactHeightCm);
        c.Gate.LoopSeamCm = j["gates"].value("loopSeamCm", c.Gate.LoopSeamCm);
    }
    if (c.Target.empty() || c.CoreBones.empty() || !j.contains("packs")) {
        error = "config: needs target, coreBones and packs";
        return false;
    }
    for (const json& pj : j["packs"]) {
        Pack p;
        p.Name = pj.value("name", "");
        p.Title = pj.value("title", p.Name);
        // "root": the folder the pack's clips sit in (relative to the source folder, or "project:" + a project path).
        const std::string root = pj.value("root", "");
        p.Root = root.rfind("project:", 0) == 0 ? ProjectPaths::Resolve(root.substr(8)) : ResolveSourcePath(c, root);
        // "rest": the rig whose pose the pack's clips retarget from (relative to the source folder, or "project:" + a
        // project path); absent, each clip file's own stored pose is the rest.
        const std::string rest = pj.value("rest", "");
        p.Rest = rest.rfind("project:", 0) == 0 ? ProjectPaths::Resolve(rest.substr(8)) : rest.empty() ? rest : ResolveSourcePath(c, rest);
        p.BoneMapPath = ResolveProjectPath(pj.value("boneMap", ""));
        p.DefaultMode = pj.value("defaultMode", p.DefaultMode);
        p.Include = Strings(pj, "include");
        p.Exclude = Strings(pj, "exclude");
        p.PrefixTokens = Strings(pj, "prefixTokens");
        p.DropTokens = Strings(pj, "dropTokens");
        p.LoopTokens = Strings(pj, "loopTokens");
        p.NonLoopTokens = Strings(pj, "nonLoopTokens");
        p.TwinFolders = Strings(pj, "rootMotionFolders");
        p.InPlaceSuffix = pj.value("inPlaceSuffix", "");
        p.AllInPlace = pj.value("inPlace", false);
        for (const json& rj : pj.value("repairs", json::array())) {
            Pack::Repair r;
            r.Source = rj.value("source", "");
            r.Bone = rj.value("bone", "");
            r.Window = std::max(1, rj.value("window", 4));
            r.HoldFirst = std::max(0, rj.value("holdFirst", 0));
            for (const json& f : rj.value("pops", json::array()))
                if (f.is_number_integer()) r.Pops.push_back(f.get<int>());
            if (r.Source.empty() || (!r.Pops.empty() && r.Bone.empty())) {
                error = "config: pack '" + p.Name + "': a repair needs source, and bone with pops";
                return false;
            }
            p.Repairs.push_back(r);
        }
        for (const char* key : {"variantTokens", "variantFolders"})
            if (pj.contains(key) && pj[key].is_object())
                for (auto it = pj[key].begin(); it != pj[key].end(); ++it)
                    if (it.value().is_string())
                        (key[7] == 'T' ? p.VariantTokens : p.VariantFolders).emplace_back(it.key(), it.value().get<std::string>());
        if (p.Name.empty() || p.Root.empty() || p.BoneMapPath.empty() || p.Include.empty()) {
            error = "config: a pack needs name, root, boneMap and include";
            return false;
        }
        if (!LoadBoneMap(p.BoneMapPath, p.Map, error)) {
            error = p.BoneMapPath + ": " + error;
            return false;
        }
        c.Packs.push_back(std::move(p));
    }
    if (j.contains("spotCheck"))
        for (const json& s : j["spotCheck"]) c.Spot.push_back({s.value("pack", ""), s.value("source", "")});
    return true;
}

// ---- per pack: the source rest skeleton and retargeters --------------------------------------------------------

// The sole points a foot stands on: the ground point under the ankle (heel) and under the ball (toe) at the rest pose,
// carried by the foot and ball bones. Their height is the foot's height above the ground whatever its pitch (the
// joints themselves sit 1-14 cm up and move up and down as the foot rolls).
struct SolePoints {
    int Foot[2] = {-1, -1}, Ball[2] = {-1, -1};
    glm::vec3 HeelLocal[2], ToeLocal[2];
};

SolePoints SolesOf(const std::vector<glm::mat4>& rest, const int foot[2], const int ball[2], const glm::mat3& toTarget) {
    SolePoints s;
    for (int k = 0; k < 2; ++k) {
        s.Foot[k] = foot[k];
        s.Ball[k] = ball[k];
        // Ground points in the target-aligned frame (Y up, ground at 0), back into each bone's own frame.
        const glm::mat3 back = glm::transpose(toTarget);
        glm::vec3 h = toTarget * Pos(rest[(size_t)foot[k]]), t = toTarget * Pos(rest[(size_t)ball[k]]);
        h.y = 0.0f;
        t.y = 0.0f;
        s.HeelLocal[k] = glm::vec3(AffineInverse(rest[(size_t)foot[k]]) * glm::vec4(back * h, 1.0f));
        s.ToeLocal[k] = glm::vec3(AffineInverse(rest[(size_t)ball[k]]) * glm::vec4(back * t, 1.0f));
    }
    return s;
}

struct FootTracks {
    std::vector<glm::vec3> Heel[2], Toe[2];
    void Add(const std::vector<glm::mat4>& g, const SolePoints& s, const glm::mat3& toTarget) {
        for (int k = 0; k < 2; ++k) {
            Heel[k].push_back(toTarget * glm::vec3(g[(size_t)s.Foot[k]] * glm::vec4(s.HeelLocal[k], 1.0f)));
            Toe[k].push_back(toTarget * glm::vec3(g[(size_t)s.Ball[k]] * glm::vec4(s.ToeLocal[k], 1.0f)));
        }
    }
};

struct Target {
    FbxData Skel;
    std::vector<glm::mat4> Rest;
    std::vector<int> Core;      // node per core bone
    std::vector<int> CoreParent; // node of each core bone's parent
    SolePoints Soles;
    int Root = -1, Pelvis = -1, FootL = -1, FootR = -1, BallL = -1, BallR = -1, HandR = -1, HandL = -1, Head = -1,
        ThighL = -1, ThighR = -1, Gun = -1;
    std::vector<std::pair<int, int>> IkCopies; // (ik node, node it copies)
    glm::vec3 Forward{0, 0, 1}, Right{-1, 0, 0};
};

struct Rig {
    // Built per distinct source node list (most of a pack's files share one).
    FbxData RestSkel;          // the clip file's nodes with the pack's rest pose locals
    AnimRetargeter Retarget;
    std::vector<int> Match;
    int PropBone = -1;
    glm::mat4 PropRest{1.0f};
    std::vector<std::string> Missing;
    std::string Error;
};

struct PackState {
    const Pack* P = nullptr;
    FbxData RestFile; // the pack's rest rig file (empty: each clip file's own nodes are the rest)
    std::mutex Lock;
    std::map<std::string, std::shared_ptr<Rig>> Rigs;
};

std::string NodeSignature(const FbxData& f) {
    std::string s;
    for (const AnimNode& n : f.Nodes) s += n.Name + "|" + std::to_string(n.Parent) + ";";
    return s;
}

std::shared_ptr<Rig> RigFor(PackState& ps, const Target& t, const FbxData& file) {
    const std::string sig = NodeSignature(file);
    std::lock_guard<std::mutex> lk(ps.Lock);
    if (auto it = ps.Rigs.find(sig); it != ps.Rigs.end()) return it->second;
    auto rig = std::make_shared<Rig>();
    rig->RestSkel.Nodes = file.Nodes;
    rig->RestSkel.Lookup = file.Lookup;
    // The rest pose: the rig file's locals for every node it has (the scene root aside: each file keeps its own axis
    // conversion), so a clip file whose stored pose is its first frame still retargets from a true rest.
    if (!ps.RestFile.Nodes.empty())
        for (size_t i = 1; i < rig->RestSkel.Nodes.size(); ++i)
            if (const int r = ps.RestFile.Find(rig->RestSkel.Nodes[i].Name); r > 0) {
                rig->RestSkel.Nodes[i].BindLocal = ps.RestFile.Nodes[(size_t)r].BindLocal;
                rig->RestSkel.Nodes[i].BindTRS = ps.RestFile.Nodes[(size_t)r].BindTRS;
            }
    rig->Match = RetargetMatchByMap(rig->RestSkel.Nodes, t.Skel.Nodes, ps.P->Map.Bones, &rig->Missing);
    if (!rig->Retarget.Init(rig->RestSkel.Nodes, t.Skel.Nodes, rig->Match, rig->Error, ps.P->Map.RestRelative)) {
        ps.Rigs[sig] = rig;
        return rig;
    }
    const PropDef& prop = ps.P->Map.Prop;
    if (prop.Present) {
        rig->PropBone = rig->RestSkel.Find(prop.SourceBone);
        if (rig->PropBone >= 0) {
            const std::vector<glm::mat4> rest = AnimRestGlobals(rig->RestSkel.Nodes);
            rig->PropRest = rest[(size_t)rig->PropBone] * (prop.Offset ? prop.Local : glm::mat4(1.0f));
        }
    }
    ps.Rigs[sig] = rig;
    return rig;
}

// ---- one clip ----------------------------------------------------------------------------------------------------

struct Motion {
    // Retargeted, per frame, in the target's model space.
    float Fps = 30.0f;
    int Frames = 0;
    std::vector<std::vector<glm::mat4>> G; // frames x target nodes
    bool HasProp = false;
};

bool Retarget(const FbxData& file, const AnimationClip& clip, const Rig& rig, const Target& t, const PackState& ps, float fps,
              Motion& out) {
    const float len = clip.LengthSeconds();
    out.Fps = fps;
    out.Frames = std::max(1, (int)std::lround(len * fps) + 1);
    out.G.assign((size_t)out.Frames, {});
    out.HasProp = rig.PropBone >= 0;
    const PropDef& prop = ps.P->Map.Prop;
    std::vector<glm::mat4> src;
    for (int f = 0; f < out.Frames; ++f) {
        SampleGlobals(file, clip, std::min((float)f / fps, len), src);
        std::vector<glm::mat4>& g = out.G[(size_t)f];
        rig.Retarget.Apply(src, g);
        if (t.Gun >= 0) {
            if (rig.PropBone >= 0) {
                const glm::mat4 frame = src[(size_t)rig.PropBone] * (prop.Offset ? prop.Local : glm::mat4(1.0f));
                g[(size_t)t.Gun] = rig.Retarget.AttachedFrame(t.HandR, frame, rig.PropRest, t.Rest[(size_t)t.Gun], src, g);
            } else if (t.HandR >= 0) {
                // No prop in the source: the gun bone keeps its rest offset from the right hand.
                g[(size_t)t.Gun] = g[(size_t)t.HandR] * AffineInverse(t.Rest[(size_t)t.HandR]) * t.Rest[(size_t)t.Gun];
            }
        }
        for (const auto& [ik, from] : t.IkCopies) {
            glm::mat4 m = g[(size_t)from];
            g[(size_t)ik] = m;
        }
        // Nodes under a moved ik bone (ik_hand_r / ik_hand_l under ik_hand_gun) were placed from its old transform;
        // their own transforms above are what counts, everything else under them follows.
    }
    return true;
}

FootTracks FeetOf(const Motion& m, const SolePoints& soles) {
    FootTracks f;
    for (int i = 0; i < m.Frames; ++i) f.Add(m.G[(size_t)i], soles, glm::mat3(1.0f));
    return f;
}

// The character's ground frame per frame: the root bone when it moves, else the pelvis on the ground with its heading,
// smoothed over about a step so the hips' sway doesn't read as travel.
struct Trajectory {
    std::vector<glm::vec2> P;  // ground position (x, z)
    std::vector<float> Yaw;    // facing, radians, unwrapped
    bool FromRoot = false;
};

float FacingYaw(const std::vector<glm::mat4>& g, const Target& t) {
    // Facing from the hips: right = thigh_l -> thigh_r on the ground plane, forward = up x right.
    glm::vec3 right = Pos(g[(size_t)t.ThighR]) - Pos(g[(size_t)t.ThighL]);
    right.y = 0.0f;
    if (glm::length(right) < 1e-5f) return 0.0f;
    const glm::vec3 fwd = glm::cross(glm::vec3(0, 1, 0), glm::normalize(right));
    return MotionMath::YawOf(fwd);
}

Trajectory TrajectoryOf(const Motion& m, const Target& t) {
    Trajectory tr;
    const int n = m.Frames;
    tr.P.resize((size_t)n);
    tr.Yaw.resize((size_t)n);
    float rootTravel = 0.0f, rootTurn = 0.0f;
    for (int i = 0; i < n; ++i) {
        const glm::mat4& r = m.G[(size_t)i][(size_t)t.Root];
        rootTravel = std::max(rootTravel, glm::length(glm::vec2(r[3].x, r[3].z) - glm::vec2(m.G[0][(size_t)t.Root][3].x, m.G[0][(size_t)t.Root][3].z)));
        rootTurn = std::max(rootTurn, std::fabs(MotionMath::WrapPi(RootMotionYaw(RotOf(r)) - RootMotionYaw(RotOf(m.G[0][(size_t)t.Root])))));
    }
    tr.FromRoot = rootTravel > 0.01f || rootTurn > glm::radians(1.0f);
    const float yaw0 = FacingYaw(m.G[0], t);
    for (int i = 0; i < n; ++i) {
        const std::vector<glm::mat4>& g = m.G[(size_t)i];
        if (tr.FromRoot) {
            const glm::mat4& r = g[(size_t)t.Root];
            tr.P[(size_t)i] = glm::vec2(r[3].x, r[3].z);
            tr.Yaw[(size_t)i] = yaw0 + RootMotionYaw(RotOf(r)) - RootMotionYaw(RotOf(m.G[0][(size_t)t.Root]));
        } else {
            const glm::vec3 p = Pos(g[(size_t)t.Pelvis]);
            tr.P[(size_t)i] = glm::vec2(p.x, p.z);
            tr.Yaw[(size_t)i] = FacingYaw(g, t);
        }
    }
    MotionMath::Unwrap(tr.Yaw);
    if (!tr.FromRoot) {
        const float sigma = std::max(1.0f, 0.15f * m.Fps);
        tr.P = MotionMath::GaussianSmooth(tr.P, sigma, (long)m.Fps);
        tr.Yaw = MotionMath::GaussianSmooth(tr.Yaw, sigma, (long)m.Fps);
    }
    return tr;
}

struct VelocityCurve {
    float Rate = 30.0f;
    std::vector<float> Forward, Lateral, YawRate;
};

VelocityCurve VelocityOf(const Trajectory& tr, float fps, float rate) {
    VelocityCurve c;
    c.Rate = rate;
    const int n = (int)tr.P.size();
    if (n < 2) return c;
    const float len = float(n - 1) / fps;
    const int samples = std::max(2, (int)std::lround(len * rate) + 1);
    auto at = [&](float t, glm::vec2& p, float& yaw) {
        const float f = std::clamp(t * fps, 0.0f, float(n - 1));
        const int i = std::min((int)f, n - 2);
        const float a = f - (float)i;
        p = glm::mix(tr.P[(size_t)i], tr.P[(size_t)i + 1], a);
        yaw = glm::mix(tr.Yaw[(size_t)i], tr.Yaw[(size_t)i + 1], a);
    };
    const float h = 0.5f / rate;
    for (int k = 0; k < samples; ++k) {
        const float t = std::min((float)k / rate, len);
        const float t0 = std::max(0.0f, t - h), t1 = std::min(len, t + h);
        glm::vec2 p0, p1, p;
        float y0, y1, y;
        at(t0, p0, y0);
        at(t1, p1, y1);
        at(t, p, y);
        const float dt = std::max(t1 - t0, 1e-4f);
        const glm::vec2 v = (p1 - p0) / dt;
        const glm::vec3 fwd = MotionMath::YawDir(y);
        const glm::vec2 f2(fwd.x, fwd.z), r2(-fwd.z, fwd.x); // right = forward turned -90 degrees about +Y
        c.Forward.push_back(glm::dot(v, f2));
        c.Lateral.push_back(-glm::dot(v, r2));
        c.YawRate.push_back((y1 - y0) / dt);
    }
    return c;
}

struct FootReport {
    std::vector<ClipAnalysis::Window> Windows;
    std::vector<ClipAnalysis::PlantStats> Plants;
    float SlideMean = 0.0f, SlideMax = 0.0f, HeightMean = 0.0f, HeightMax = 0.0f;
};

struct Measured {
    FootReport Feet[2];
    float SlideMean = 0.0f, SlideMax = 0.0f, HeightMean = 0.0f, HeightMax = 0.0f; // over every plant of both feet
    int Plants = 0;
    std::vector<std::pair<float, int>> Steps; // (time, foot 0 = l / 1 = r)
    float Speed = 0.0f, Cadence = 0.0f, Stride = 0.0f;
    std::string SpeedSource = "none";
    float TurnDeg = 0.0f;
};

// Contacts, plants and gait. Contacts come from `contact` (the clip as it plays: its sole heights, wrapping when it
// loops); the slide is measured on `travel` - the root-motion twin's feet when there is one with the same frames
// (`travelWraps` false: its last frame is a stride from its first), else the clip's own (an in-place clip with
// `treadmill`: the ground under it is taken to move at the planted feet's mean speed, its own travel, and the slide is
// what is left over).
Measured MeasureFeet(const FootTracks& contact, FootTracks travel, bool travelWraps, float fps, bool loop, bool treadmill, float len) {
    Measured m;
    const int n = (int)contact.Heel[0].size();
    if (n < 2 || (int)travel.Heel[0].size() != n) return m;
    ClipAnalysis::ContactParams cp;
    cp.Loop = loop;
    cp.MinRun = std::max(1, (int)std::lround(fps * 0.1f)); // a contact or a gap of 0.1 s or less is flicker
    std::vector<char> down[2];
    for (int s = 0; s < 2; ++s) down[s] = ClipAnalysis::DetectContacts(ClipAnalysis::FootHeights(contact.Heel[s], contact.Toe[s], 0.0f, 0.0f), cp);
    if (!treadmill) {
        // Where travel is the real ground (a root-motion take), a foot skimming low on its swing is not a contact: no
        // frame whose sole moves faster than 1 m/s over the ground counts (fifty times the slide gate, so a sliding
        // plant still counts and is measured).
        for (int s = 0; s < 2; ++s) {
            bool changed = false;
            for (int i = 0; i < n; ++i) {
                if (!down[s][(size_t)i]) continue;
                const int a = std::max(i - 1, 0), b = std::min(i + 1, n - 1);
                const bool heel = travel.Heel[s][(size_t)i].y <= travel.Toe[s][(size_t)i].y;
                const std::vector<glm::vec3>& p = heel ? travel.Heel[s] : travel.Toe[s];
                const glm::vec3 d = p[(size_t)b] - p[(size_t)a];
                if (b > a && std::sqrt(d.x * d.x + d.z * d.z) * fps / float(b - a) > 1.0f) {
                    down[s][(size_t)i] = 0;
                    changed = true;
                }
            }
            if (changed) ClipAnalysis::Debounce(down[s], cp.MinRun, loop);
        }
    }
    if (treadmill) {
        glm::vec2 sum(0.0f);
        int count = 0;
        for (int s = 0; s < 2; ++s)
            for (int i = 0; i + 1 < n; ++i)
                if (down[s][(size_t)i] && down[s][(size_t)i + 1]) {
                    const bool heel = travel.Heel[s][(size_t)i].y <= travel.Toe[s][(size_t)i].y;
                    const std::vector<glm::vec3>& p = heel ? travel.Heel[s] : travel.Toe[s];
                    sum += glm::vec2(p[(size_t)i + 1].x - p[(size_t)i].x, p[(size_t)i + 1].z - p[(size_t)i].z) * fps;
                    ++count;
                }
        const glm::vec2 v = count ? sum / (float)count : glm::vec2(0.0f);
        // Carry every point along with the ground, so a foot moving with it is still. The clip still wraps: a loop's
        // positions are continuous across its end only before this shift, so it is measured as not wrapping.
        for (int s = 0; s < 2; ++s)
            for (int i = 0; i < n; ++i) {
                const glm::vec3 d(-v.x * (float)i / fps, 0.0f, -v.y * (float)i / fps);
                travel.Heel[s][(size_t)i] += d;
                travel.Toe[s][(size_t)i] += d;
            }
        travelWraps = false;
        m.Speed = glm::length(v);
        m.SpeedSource = "treadmill";
    }
    double slideSum = 0.0, heightSum = 0.0;
    for (int s = 0; s < 2; ++s) {
        FootReport& fr = m.Feet[s];
        fr.Windows = ClipAnalysis::ContactWindows(down[s], loop);
        for (const ClipAnalysis::Window& w : fr.Windows) {
            ClipAnalysis::PlantStats ps = ClipAnalysis::MeasurePlant(travel.Heel[s], travel.Toe[s], 0.0f, 0.0f, w, fps, travelWraps);
            // Heights from the clip as it plays (the twin's are the same take; an in-place clip's are its own).
            const ClipAnalysis::PlantStats hs = ClipAnalysis::MeasurePlant(contact.Heel[s], contact.Toe[s], 0.0f, 0.0f, w, fps, loop);
            ps.MeanHeight = hs.MeanHeight;
            ps.MaxHeight = hs.MaxHeight;
            fr.Plants.push_back(ps);
            slideSum += ps.MeanSlide;
            heightSum += ps.MeanHeight;
            m.SlideMax = std::max(m.SlideMax, ps.MaxSlide);
            m.HeightMax = std::max(m.HeightMax, ps.MaxHeight);
            ++m.Plants;
            // A footstep is a touch-down: not a foot planted through the whole clip, nor (unless the clip loops) one
            // already down when it starts.
            const bool whole = ClipAnalysis::WindowLength(w, n) >= n;
            if (!whole && (loop || w.Start > 0)) m.Steps.push_back({(float)w.Start / fps, s});
        }
    }
    if (m.Plants) {
        m.SlideMean = (float)(slideSum / m.Plants);
        m.HeightMean = (float)(heightSum / m.Plants);
    }
    std::sort(m.Steps.begin(), m.Steps.end());
    if (len > 1e-3f) m.Cadence = (float)m.Steps.size() / len * 60.0f;
    return m;
}

// The quality meters of a measured clip against the gates.
json MeterJson(const Measured& m) {
    json j;
    j["plants"] = m.Plants;
    j["plantSlideMeanCmPerS"] = R(m.SlideMean * 100.0, 0.01);
    j["plantSlideMaxCmPerS"] = R(m.SlideMax * 100.0, 0.01);
    j["contactHeightMeanCm"] = R(m.HeightMean * 100.0, 0.01);
    j["contactHeightMaxCm"] = R(m.HeightMax * 100.0, 0.01);
    json perPlant = json::array();
    for (int s = 0; s < 2; ++s)
        for (size_t k = 0; k < m.Feet[s].Plants.size(); ++k) {
            const auto& p = m.Feet[s].Plants[k];
            const auto& w = m.Feet[s].Windows[k];
            perPlant.push_back({{"foot", s ? "r" : "l"}, {"startFrame", w.Start}, {"endFrame", w.End}, {"frames", p.Frames},
                                {"slideMeanCmPerS", R(p.MeanSlide * 100.0, 0.01)}, {"slideMaxCmPerS", R(p.MaxSlide * 100.0, 0.01)},
                                {"heightMeanCm", R(p.MeanHeight * 100.0, 0.01)}, {"heightMaxCm", R(p.MaxHeight * 100.0, 0.01)}});
        }
    j["perPlant"] = perPlant;
    return j;
}

bool HasToken(const std::vector<std::string>& tokens, const std::vector<std::string>& any) {
    for (const std::string& t : tokens)
        for (const std::string& a : any)
            if (Lower(t) == Lower(a)) return true;
    return false;
}

std::vector<std::string> Tokens(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == '_' || c == ' ' || c == '-') {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

struct Job {
    PackState* PS = nullptr;
    fs::path File;
    std::string Rel; // relative to the pack root, '/'-separated
    std::string Twin; // the root-motion twin's path ("" none)
    bool Spot = false;
    std::string Id;   // the library id, made unique across the library before the bake
};

// The clip's library name and whether it loops, from its file name (`rel` its path in the pack) and the pack's naming
// rules.
ClipName NameOf(const Pack& pack, const std::string& stem, const std::string& rel, bool& loop) {
    const std::vector<std::string> tokens = Tokens(stem);
    loop = HasToken(tokens, pack.LoopTokens) && !HasToken(tokens, pack.NonLoopTokens);
    // Variant tokens out of the parse, their labels kept for the kind (in the pack's order).
    std::string parsed, variants;
    for (const std::string& t : tokens) {
        bool variant = false;
        for (const auto& [tok, label] : pack.VariantTokens) variant = variant || Lower(t) == Lower(tok);
        if (!variant) parsed += (parsed.empty() ? "" : "_") + t;
    }
    for (const auto& [tok, label] : pack.VariantTokens)
        if (HasToken(tokens, {tok})) variants += label;
    for (const auto& [folder, label] : pack.VariantFolders) {
        const std::string f = Lower(folder) + "/";
        if (Lower(rel).compare(0, f.size(), f) == 0 || Lower(rel).find("/" + f) != std::string::npos) variants += label;
    }
    ClipName name = ParseClipName(pack.Name, parsed, pack.DefaultMode, pack.PrefixTokens, pack.DropTokens, loop);
    name.InPlace = name.InPlace || pack.AllInPlace || !WithoutInPlace(Lower(stem), Lower(pack.InPlaceSuffix)).empty();
    if (!variants.empty()) {
        name.Kind += variants;
        name.Id = pack.Name + "_" + name.Stance + "_" + name.Gait + "_" + name.Dir + "_" + name.Kind;
    }
    return name;
}

struct Result {
    bool Ok = false;
    std::string Error;
    json Manifest;  // the clip's manifest entry
    json Report;    // spot-check details
    double Ms = 0.0;
};

// Source-side meters for the report: the source skeleton's own feet, turned into the target's frame (no retarget), so
// a meter that fails can be told apart as the take's own or the retarget's. `twin` (may be null): the source's
// root-motion take, for the slide.
Measured MeasureSource(const FbxData& file, const AnimationClip& clip, const FbxData* twin, const AnimationClip* twinClip,
                       const Rig& rig, const Target& t, float fps, bool loop, bool treadmill) {
    const int foot[2] = {rig.Match[(size_t)t.FootL], rig.Match[(size_t)t.FootR]};
    const int ball[2] = {rig.Match[(size_t)t.BallL], rig.Match[(size_t)t.BallR]};
    for (int s = 0; s < 2; ++s)
        if (foot[s] < 0 || ball[s] < 0) return {};
    const glm::mat3 F = rig.Retarget.SourceToTarget();
    const SolePoints soles = SolesOf(AnimRestGlobals(rig.RestSkel.Nodes), foot, ball, F);
    auto track = [&](const FbxData& f, const AnimationClip& c, const SolePoints& sp, int frames) {
        FootTracks ft;
        std::vector<glm::mat4> g;
        const float len = c.LengthSeconds();
        for (int i = 0; i < frames; ++i) {
            SampleGlobals(f, c, std::min((float)i / fps, len), g);
            ft.Add(g, sp, F);
        }
        return ft;
    };
    const float len = clip.LengthSeconds();
    const int frames = std::max(1, (int)std::lround(len * fps) + 1);
    const FootTracks own = track(file, clip, soles, frames);
    // The twin is the same rig: the same sole points, on its own node indices.
    if (twin && twinClip && std::max(1, (int)std::lround(twinClip->LengthSeconds() * fps) + 1) == frames) {
        SolePoints ts = soles;
        bool ok = true;
        for (int s = 0; s < 2; ++s) {
            ts.Foot[s] = twin->Find(rig.RestSkel.Nodes[(size_t)foot[s]].Name);
            ts.Ball[s] = twin->Find(rig.RestSkel.Nodes[(size_t)ball[s]].Name);
            ok = ok && ts.Foot[s] >= 0 && ts.Ball[s] >= 0;
        }
        if (ok) return MeasureFeet(own, track(*twin, *twinClip, ts, frames), false, fps, loop, false, len);
    }
    return MeasureFeet(own, own, loop && treadmill, fps, loop, treadmill, len);
}

// The tracks a loop seam is measured on: pelvis, head, hands, feet and balls relative to the root, per frame.
const char* const kSeamNames[] = {"pelvis", "head", "hand_l", "hand_r", "foot_l", "foot_r", "ball_l", "ball_r"};
std::vector<std::vector<glm::vec3>> SeamTracksOf(const Motion& m, const Target& t) {
    std::vector<std::vector<glm::vec3>> tracks;
    const int seamNodes[] = {t.Pelvis, t.Head, t.HandL, t.HandR, t.FootL, t.FootR, t.BallL, t.BallR};
    for (int node : seamNodes) {
        std::vector<glm::vec3> tr;
        for (int f = 0; f < m.Frames; ++f)
            tr.push_back(glm::vec3(AffineInverse(m.G[(size_t)f][(size_t)t.Root]) * glm::vec4(Pos(m.G[(size_t)f][(size_t)node]), 1.0f)));
        tracks.push_back(std::move(tr));
    }
    return tracks;
}

// A loop's seam as the take has it, whichever reading (closed: the last frame repeats the first; open) joins up better.
float LoopSeamOf(const std::vector<std::vector<glm::vec3>>& tracks, bool& closed, int* worst = nullptr) {
    int worstClosed = -1, worstOpen = -1;
    const float eClosed = ClipAnalysis::LoopSeamError(tracks, true, &worstClosed);
    const float eOpen = ClipAnalysis::LoopSeamError(tracks, false, &worstOpen);
    closed = ClipAnalysis::ClosesOnItself(tracks, 0.01f) && eClosed <= eOpen;
    if (worst) *worst = closed ? worstClosed : worstOpen;
    return closed ? eClosed : eOpen;
}

// Closes a looping take's seam (CloseLoop) on its retargeted motion, in local space: the root left alone, the pelvis
// without its horizontal travel, the gun bone kept where it sits in the right hand and the ik bones copied again
// afterwards. A few blend windows and both jump readings are tried; the one leaving the smallest seam is kept, and
// the take is left as it was when none beats it. Returns the seam before (m).
// The pack's repairs for this take (see Pack::Repair), on the retargeted motion. Returns what was done, for the
// manifest ("" nothing).
std::string RepairMotion(Motion& m, const Target& t, const Pack::Repair& r) {
    std::string done;
    const size_t nodes = t.Skel.Nodes.size();
    if (r.HoldFirst > 0 && r.HoldFirst < m.Frames) {
        for (int f = 0; f < r.HoldFirst; ++f) m.G[(size_t)f] = m.G[(size_t)r.HoldFirst];
        done += "held the first " + std::to_string(r.HoldFirst) + " frame(s) on frame " + std::to_string(r.HoldFirst) + "; ";
    }
    const int root = r.Bone.empty() ? -1 : t.Skel.Find(r.Bone);
    if (r.Pops.empty() || root < 0) return done;
    std::vector<bool> in(nodes, false);
    for (size_t n = 0; n < nodes; ++n)
        for (int p = (int)n; p >= 0 && !in[n]; p = t.Skel.Nodes[(size_t)p].Parent) in[n] = p == root;
    for (const auto& c : t.IkCopies) in[(size_t)c.first] = false; // re-copied below
    if (t.Gun >= 0) in[(size_t)t.Gun] = false;
    auto pos = [](const glm::mat4& g) { return glm::vec3(g[3]); };
    const int w = r.Window;
    for (int given : r.Pops) {
        // The frame the jump lands on: the biggest one-frame step of the subtree within 2 frames of the one given.
        int k = -1;
        float worst = 0.0f;
        for (int f = std::max(1, given - 2); f <= std::min(m.Frames - 1, given + 2); ++f)
            for (size_t n = 0; n < nodes; ++n)
                if (in[n]) {
                    const float d = glm::length(pos(m.G[(size_t)f][n]) - pos(m.G[(size_t)f - 1][n]));
                    if (d > worst) worst = d, k = f;
                }
        if (k < 0 || k - w - 1 < 0 || k + w + 1 >= m.Frames) continue;
        // As a loop seam: frames k .. k+w+1 then k-w-1 .. k-1, the wrap between them the jump.
        std::vector<int> order;
        for (int f = k; f <= k + w + 1; ++f) order.push_back(f);
        for (int f = k - w - 1; f <= k - 1; ++f) order.push_back(f);
        std::vector<std::vector<LocalTRS>> locals(order.size(), std::vector<LocalTRS>(nodes));
        std::vector<glm::mat4> gunInHand(order.size(), glm::mat4(1.0f));
        for (size_t i = 0; i < order.size(); ++i) {
            const std::vector<glm::mat4>& g = m.G[(size_t)order[i]];
            for (size_t n = 0; n < nodes; ++n) {
                const int p = t.Skel.Nodes[n].Parent;
                locals[i][n] = LocalTRS::FromMatrix(p >= 0 ? AffineInverse(g[(size_t)p]) * g[n] : g[n]);
            }
            if (t.Gun >= 0 && t.HandR >= 0) gunInHand[i] = AffineInverse(g[(size_t)t.HandR]) * g[(size_t)t.Gun];
        }
        std::vector<LoopCloseMode> modes(nodes, LoopCloseMode::Skip);
        for (size_t n = 0; n < nodes; ++n)
            if (in[n]) modes[n] = LoopCloseMode::Full;
        CloseLoop(locals, modes, w);
        for (size_t i = 0; i < order.size(); ++i) {
            std::vector<glm::mat4>& g = m.G[(size_t)order[i]];
            for (size_t n = 0; n < nodes; ++n) {
                if (!in[n]) {
                    // Untouched, but under a moved bone it goes where its parent went.
                    const int p = t.Skel.Nodes[n].Parent;
                    if (p >= 0 && in[(size_t)p]) g[n] = g[(size_t)p] * locals[i][n].ToMatrix();
                    continue;
                }
                const int p = t.Skel.Nodes[n].Parent;
                const glm::mat4 l = locals[i][n].ToMatrix();
                g[n] = p >= 0 ? g[(size_t)p] * l : l;
            }
            if (t.Gun >= 0 && t.HandR >= 0 && in[(size_t)t.HandR]) g[(size_t)t.Gun] = g[(size_t)t.HandR] * gunInHand[i];
            for (const auto& [ik, from] : t.IkCopies) g[(size_t)ik] = g[(size_t)from];
        }
        char buf[96];
        std::snprintf(buf, sizeof buf, "%s pop at frame %d (%.1f cm) split over %d frames; ", r.Bone.c_str(), k,
                      worst * 100.0f, 2 * w);
        done += buf;
    }
    return done;
}

float CloseMotionLoop(Motion& m, const Target& t) {
    bool closed = false;
    const float before = LoopSeamOf(SeamTracksOf(m, t), closed);
    const int unique = closed ? m.Frames - 1 : m.Frames;
    const size_t nodes = t.Skel.Nodes.size();
    if (unique < 8 || before <= 0.0f) return before;
    std::vector<LoopCloseMode> modes(nodes, LoopCloseMode::Full);
    if (t.Root >= 0) modes[(size_t)t.Root] = LoopCloseMode::Skip;
    if (t.Pelvis >= 0) modes[(size_t)t.Pelvis] = LoopCloseMode::KeepHorizontal;
    if (t.Gun >= 0) modes[(size_t)t.Gun] = LoopCloseMode::Skip;
    for (const auto& c : t.IkCopies) modes[(size_t)c.first] = LoopCloseMode::Skip;
    std::vector<std::vector<LocalTRS>> locals((size_t)unique, std::vector<LocalTRS>(nodes));
    std::vector<glm::mat4> gunInHand((size_t)unique, glm::mat4(1.0f));
    for (int f = 0; f < unique; ++f) {
        const std::vector<glm::mat4>& g = m.G[(size_t)f];
        for (size_t n = 0; n < nodes; ++n) {
            const int p = t.Skel.Nodes[n].Parent;
            locals[(size_t)f][n] = LocalTRS::FromMatrix(p >= 0 ? AffineInverse(g[(size_t)p]) * g[n] : g[n]);
        }
        if (t.Gun >= 0 && t.HandR >= 0) gunInHand[(size_t)f] = AffineInverse(g[(size_t)t.HandR]) * g[(size_t)t.Gun];
    }
    auto compose = [&](const std::vector<std::vector<LocalTRS>>& ls, Motion& out) {
        for (int f = 0; f < unique; ++f) {
            std::vector<glm::mat4>& g = out.G[(size_t)f];
            for (size_t n = 0; n < nodes; ++n) {
                const int p = t.Skel.Nodes[n].Parent;
                const glm::mat4 l = ls[(size_t)f][n].ToMatrix();
                g[n] = p >= 0 ? g[(size_t)p] * l : l;
            }
            if (t.Gun >= 0 && t.HandR >= 0) g[(size_t)t.Gun] = g[(size_t)t.HandR] * gunInHand[(size_t)f];
            for (const auto& [ik, from] : t.IkCopies) g[(size_t)ik] = g[(size_t)from];
        }
        if (closed) out.G[(size_t)out.Frames - 1] = out.G[0];
    };
    // Bone groups closed on their own (a limb's jump is its own; one that joins up already is better left alone):
    // the trunk, each thigh + calf, foot, clavicle + arm and hand (each group the subtree of its root, less deeper ones).
    const int groupRoots[] = {t.ThighL, t.FootL, t.ThighR, t.FootR, t.Skel.Find("clavicle_l"), t.HandL,
                              t.Skel.Find("clavicle_r"), t.HandR, t.Pelvis};
    constexpr int kGroups = 1 + (int)(sizeof(groupRoots) / sizeof(groupRoots[0]));
    std::vector<int> group(nodes, 0);
    for (size_t n = 0; n < nodes; ++n)
        for (int p = (int)n; p >= 0 && group[n] == 0; p = t.Skel.Nodes[(size_t)p].Parent)
            for (int gi = 0; gi < kGroups - 1; ++gi)
                if (groupRoots[gi] >= 0 && groupRoots[gi] == p) group[n] = 1 + gi;
    // The pelvis alone is the last group (its subtree belongs to the others).
    for (size_t n = 0; n < nodes; ++n)
        if (group[n] == kGroups - 1 && (int)n != t.Pelvis) group[n] = 0;
    // An in-place take's pelvis sways about the root and must join up horizontally too; one carrying the travel
    // (root-motion takes moved on the pelvis) keeps its horizontal path.
    bool pelvisInPlace = false;
    if (t.Pelvis >= 0) {
        glm::vec2 lo(1e9f), hi(-1e9f);
        for (int f = 0; f < unique; ++f) {
            const glm::vec3 pp = glm::vec3(AffineInverse(m.G[(size_t)f][(size_t)t.Root]) * glm::vec4(Pos(m.G[(size_t)f][(size_t)t.Pelvis]), 1.0f));
            lo = glm::min(lo, glm::vec2(pp.x, pp.z));
            hi = glm::max(hi, glm::vec2(pp.x, pp.z));
        }
        pelvisInPlace = glm::length(hi - lo) < 0.3f;
    }
    // A setting per group: -1 none, else (jump, window) packed as jump * 100 + window.
    const int maxWindow = std::max(2, (int)std::lround(0.25f * m.Fps));
    std::vector<int> settings{-1};
    for (int jump = 0; jump < 2; ++jump)
        for (int window = 2; window <= maxWindow; ++window) {
            settings.push_back(jump * 100 + window);
            if (pelvisInPlace) settings.push_back(1000 + jump * 100 + window); // 1000: the pelvis horizontal too
        }
    int chosen[kGroups];
    std::fill(chosen, chosen + kGroups, -1);
    Motion out = m;
    auto apply = [&](const int (&pick)[kGroups]) {
        std::vector<std::vector<LocalTRS>> trial = locals;
        for (int gi = 0; gi < kGroups; ++gi) {
            if (pick[gi] < 0) continue;
            std::vector<LoopCloseMode> gm = modes;
            for (size_t n = 0; n < nodes; ++n)
                if (group[n] != gi) gm[n] = LoopCloseMode::Skip;
                else if ((int)n == t.Pelvis && pick[gi] >= 1000) gm[n] = LoopCloseMode::Full;
            CloseLoop(trial, gm, pick[gi] % 100, (pick[gi] % 1000) >= 100 ? LoopJump::Extrapolated : LoopJump::Central);
        }
        compose(trial, out);
        // Scored on the worst seam track plus the sum over them (the worst alone hides a group's gain while another
        // track is worse).
        float sum = 0.0f, worst = 0.0f;
        for (const auto& tr : SeamTracksOf(out, t)) {
            const float e = ClipAnalysis::LoopSeamError({tr}, closed);
            sum += e;
            worst = std::max(worst, e);
        }
        return sum + 4.0f * worst;
    };
    float bestScore = apply(chosen);
    for (int pass = 0; pass < 2; ++pass)
        for (int gi = 0; gi < kGroups; ++gi)
            for (int setting : settings) {
                if (setting == chosen[gi] || (setting >= 1000 && gi != kGroups - 1)) continue;
                int pick[kGroups];
                std::copy(chosen, chosen + kGroups, pick);
                pick[gi] = setting;
                const float score = apply(pick);
                if (score < bestScore - 1e-5f) {
                    bestScore = score;
                    chosen[gi] = setting;
                }
            }
    apply(chosen);
    bool c = false;
    if (LoopSeamOf(SeamTracksOf(out, t), c) < before) m = std::move(out);
    return before;
}

Result BakeOne(const Job& job, const Config& cfg, const Target& t) {
    const auto started = std::chrono::steady_clock::now();
    Result res;
    const Pack& pack = *job.PS->P;
    const std::string stem = job.File.stem().u8string();
    FbxData file;
    std::string err;
    if (!LoadFbx(job.File.u8string(), file, false, err)) {
        res.Error = "cannot load: " + err;
        return res;
    }
    const int ci = MainClip(file);
    if (ci < 0) {
        res.Error = "no animation in the file";
        return res;
    }
    const AnimationClip& clip = file.Clips[(size_t)ci];
    if (!(clip.LengthSeconds() > 0.0f)) {
        res.Error = "zero-length clip";
        return res;
    }
    const std::shared_ptr<Rig> rig = RigFor(*job.PS, t, file);
    if (!rig->Error.empty()) {
        res.Error = "retarget: " + rig->Error;
        return res;
    }
    const float fps = ClipKeyRate(clip);
    Motion m;
    Retarget(file, clip, *rig, t, *job.PS, fps, m);
    std::string repaired;
    for (const Pack::Repair& r : pack.Repairs)
        if (Lower(r.Source) == Lower(stem)) repaired += RepairMotion(m, t, r);

    const std::vector<std::string> tokens = Tokens(stem);
    bool loop = false;
    ClipName name = NameOf(pack, stem, job.Rel, loop);
    if (!job.Id.empty()) name.Id = job.Id;
    const bool jump = HasToken(tokens, {"Jump", "Hop"});

    // Root-motion twin, retargeted the same way: the travel the in-place clip leaves out.
    Motion twin;
    bool hasTwin = false;
    FbxData twinFile;
    if (!job.Twin.empty() && LoadFbx(job.Twin, twinFile, false, err)) {
        const int tci = MainClip(twinFile);
        if (tci >= 0) {
            const std::shared_ptr<Rig> trig = RigFor(*job.PS, t, twinFile);
            if (trig->Error.empty()) {
                Retarget(twinFile, twinFile.Clips[(size_t)tci], *trig, t, *job.PS, ClipKeyRate(twinFile.Clips[(size_t)tci]), twin);
                hasTwin = twin.Frames >= 2;
            }
        }
    }

    // Loop seam, on the in-place clip relative to the root: closed first (CloseMotionLoop), then measured as it ships.
    float seamBefore = -1.0f;
    if (loop && m.Frames >= 4) seamBefore = CloseMotionLoop(m, t);
    const std::vector<std::vector<glm::vec3>> seamTracks = SeamTracksOf(m, t);
    const char* const* seamNames = kSeamNames;
    bool closed = false;
    float seamErr = 0.0f, seamGap = 0.0f;
    int seamWorst = -1, gapWorst = -1;
    if (loop && m.Frames >= 4) {
        // Closed (the last frame repeats the first) or open: the source doesn't say, and a closed loop's repeat is
        // only as exact as its export (a few mm off). Whichever reading joins up better is the clip's.
        seamErr = LoopSeamOf(seamTracks, closed, &seamWorst);
        seamGap = ClipAnalysis::LoopSeamGap(seamTracks, &gapWorst);
    }

    // In-place check: how far root and pelvis wander on the ground over the clip.
    float rootDrift = 0.0f, pelvisDrift = 0.0f;
    for (int f = 0; f < m.Frames; ++f) {
        const glm::vec3 r = Pos(m.G[(size_t)f][(size_t)t.Root]) - Pos(m.G[0][(size_t)t.Root]);
        const glm::vec3 p = Pos(m.G[(size_t)f][(size_t)t.Pelvis]) - Pos(m.G[0][(size_t)t.Pelvis]);
        rootDrift = std::max(rootDrift, std::sqrt(r.x * r.x + r.z * r.z));
        pelvisDrift = std::max(pelvisDrift, std::sqrt(p.x * p.x + p.z * p.z));
    }

    // Feet: contacts on the clip as it plays; the slide on the twin when there is one with the same frames (the ground
    // truth of travel), else on the clip itself (treadmill when it is in place).
    const bool twinFeet = hasTwin && twin.Frames == m.Frames;
    // An in-place clip that travels (a gait in a direction) runs on a treadmill; one that stands (idles, turns on the
    // spot, a jump straight up) stands on still ground.
    static const std::set<std::string> kTravel = {"F", "B", "L", "R", "FL", "FR", "BL", "BR"};
    const bool treadmill = name.InPlace && kTravel.count(name.Dir) && name.Gait != "Idle" && name.Gait != "Static";
    const float len = float(m.Frames - 1) / fps;
    const FootTracks ownFeet = FeetOf(m, t.Soles);
    Measured me = twinFeet ? MeasureFeet(ownFeet, FeetOf(twin, t.Soles), false, fps, loop, false, len)
                           : MeasureFeet(ownFeet, ownFeet, loop && name.InPlace, fps, loop, treadmill, len);
    const Motion& meas = hasTwin ? twin : m;
    const float measLen = float(meas.Frames - 1) / meas.Fps;
    Trajectory traj = TrajectoryOf(meas, t);
    if (hasTwin) {
        const glm::vec2 d = traj.P.back() - traj.P.front();
        me.Speed = measLen > 1e-3f ? glm::length(d) / measLen : 0.0f;
        me.SpeedSource = traj.FromRoot ? "rootMotionTwin.root" : "rootMotionTwin.pelvis";
    }
    me.Stride = ClipAnalysis::GaitStride(me.Speed, me.Cadence);
    {
        // Turn: the facing change over the clip (the twin's when there is one, so a root-driven turn counts).
        const Trajectory own = hasTwin ? traj : TrajectoryOf(m, t);
        me.TurnDeg = glm::degrees(own.Yaw.back() - own.Yaw.front());
    }

    // ik_hand_gun against hand_r: how much the prop frame moves in the hand (should be ~constant while held).
    float gunDriftMm = 0.0f, gunDriftDeg = 0.0f;
    if (t.Gun >= 0 && t.HandR >= 0) {
        std::vector<glm::mat4> rel((size_t)m.Frames);
        glm::vec3 mean(0.0f);
        for (int f = 0; f < m.Frames; ++f) {
            rel[(size_t)f] = AffineInverse(m.G[(size_t)f][(size_t)t.HandR]) * m.G[(size_t)f][(size_t)t.Gun];
            mean += Pos(rel[(size_t)f]) / (float)m.Frames;
        }
        const glm::quat q0 = RotOf(rel[0]);
        for (int f = 0; f < m.Frames; ++f) {
            gunDriftMm = std::max(gunDriftMm, glm::length(Pos(rel[(size_t)f]) - mean) * 1000.0f);
            gunDriftDeg = std::max(gunDriftDeg, glm::degrees(MotionMath::QuatAngle(q0, RotOf(rel[(size_t)f]))));
        }
    }

    // The same drift on the source (its prop frame against its own right hand): the take's own, before the retarget.
    float srcGunDriftMm = -1.0f, srcGunDriftDeg = -1.0f;
    if (rig->PropBone >= 0 && t.HandR >= 0 && rig->Match[(size_t)t.HandR] >= 0) {
        const int sh = rig->Match[(size_t)t.HandR];
        const PropDef& prop = pack.Map.Prop;
        std::vector<glm::mat4> g, rel;
        glm::vec3 mean(0.0f);
        for (int f = 0; f < m.Frames; ++f) {
            SampleGlobals(file, clip, std::min((float)f / fps, clip.LengthSeconds()), g);
            rel.push_back(AffineInverse(g[(size_t)sh]) * g[(size_t)rig->PropBone] * (prop.Offset ? prop.Local : glm::mat4(1.0f)));
            mean += Pos(rel.back()) / (float)m.Frames;
        }
        srcGunDriftMm = srcGunDriftDeg = 0.0f;
        for (const glm::mat4& x : rel) {
            srcGunDriftMm = std::max(srcGunDriftMm, glm::length(Pos(x) - mean) * 1000.0f);
            srcGunDriftDeg = std::max(srcGunDriftDeg, glm::degrees(MotionMath::QuatAngle(RotOf(rel[0]), RotOf(x))));
        }
    }

    // The packed clip: core bones' locals, translation where the bake moves them.
    BakedClip bc;
    bc.Name = name.Id;
    bc.Fps = fps;
    bc.Loop = loop;
    std::vector<std::string> boneNames;
    for (int node : t.Core) boneNames.push_back(t.Skel.Nodes[(size_t)node].Name);
    const bool appendClosing = loop && !closed && m.Frames >= 4;
    const int outFrames = m.Frames + (appendClosing ? 1 : 0);
    bc.Resize(outFrames, boneNames);
    for (size_t b = 0; b < t.Core.size(); ++b) {
        const int node = t.Core[b];
        bool ik = false;
        for (const auto& c : t.IkCopies) ik = ik || c.first == node;
        bc.HasTranslation[b] = rig->Retarget.Moves(node) || node == t.Gun || ik;
    }
    for (int f = 0; f < outFrames; ++f) {
        const std::vector<glm::mat4>& g = m.G[(size_t)(f < m.Frames ? f : 0)];
        for (size_t b = 0; b < t.Core.size(); ++b) {
            const int node = t.Core[b], parent = t.CoreParent[b];
            const glm::mat4 local = parent >= 0 ? AffineInverse(g[(size_t)parent]) * g[(size_t)node] : g[(size_t)node];
            const LocalTRS trs = LocalTRS::FromMatrix(local);
            bc.Rot(f, (int)b) = trs.R;
            if (bc.HasTranslation[b]) bc.Pos(f, (int)b) = trs.T;
        }
    }
    const std::string relOut = pack.Name + "/" + name.Id + ".tanim";
    if (!WriteBakedClip((fs::u8path(cfg.Output) / fs::u8path(relOut)).u8string(), bc, err)) {
        res.Error = "write: " + err;
        return res;
    }

    // Manifest entry.
    json e;
    e["id"] = name.Id;
    e["file"] = relOut;
    e["pack"] = pack.Name;
    e["source"] = job.Rel;
    e["sourceClip"] = clip.Name;
    e["rootMotionTwin"] = job.Twin.empty() ? json(nullptr) : json(fs::relative(fs::u8path(job.Twin), fs::u8path(pack.Root)).generic_u8string());
    e["stance"] = name.Stance;
    e["gait"] = name.Gait;
    e["dir"] = name.Dir;
    e["kind"] = name.Kind;
    e["fps"] = fps;
    e["frames"] = outFrames;
    e["length"] = R(bc.LengthSeconds());
    e["loop"] = loop;
    if (loop) {
        e["loopClosingFrameAdded"] = appendClosing;
        e["loopSeamCm"] = R(seamErr * 100.0, 0.01);
        e["loopSeamBeforeCloseCm"] = R(std::max(0.0f, seamBefore) * 100.0, 0.01);
        e["loopSeamGapCm"] = R(seamGap * 100.0, 0.01);
        e["loopSeamBone"] = seamWorst >= 0 ? seamNames[seamWorst] : "";
    }
    e["inPlace"] = name.InPlace;
    if (!repaired.empty()) e["repaired"] = repaired.substr(0, repaired.size() - 2);
    e["rootDriftCm"] = R(rootDrift * 100.0, 0.01);
    e["pelvisDriftCm"] = R(pelvisDrift * 100.0, 0.01);
    json contacts = json::object();
    for (int s = 0; s < 2; ++s) {
        json w = json::array();
        for (const auto& win : me.Feet[s].Windows)
            w.push_back({R((double)win.Start / fps, 1e-3), R((double)win.End / fps, 1e-3)});
        contacts[s ? "r" : "l"] = w;
    }
    e["contacts"] = contacts;
    e["slideMeasuredOn"] = twinFeet ? "rootMotionTwin" : (treadmill ? "clip (treadmill)" : "clip");
    json steps = json::array();
    for (const auto& [time, foot] : me.Steps) steps.push_back({{"t", R(time, 1e-3)}, {"foot", foot ? "r" : "l"}});
    e["footsteps"] = steps;
    e["speed"] = R(me.Speed, 1e-3);
    e["speedSource"] = me.SpeedSource;
    e["cadenceStepsPerMin"] = R(me.Cadence, 0.1);
    e["strideLength"] = R(me.Stride, 1e-3);
    e["turnDeg"] = R(me.TurnDeg, 0.1);
    // The same meters on the source skeleton (its own proportions, no retarget): what the take itself does, so a
    // meter that fails can be told apart as the take's or the retarget's.
    const int twinClipIndex = hasTwin ? MainClip(twinFile) : -1;
    const json sourceMeters = MeterJson(MeasureSource(file, clip, twinClipIndex >= 0 ? &twinFile : nullptr,
                                                      twinClipIndex >= 0 ? &twinFile.Clips[(size_t)twinClipIndex] : nullptr, *rig,
                                                      t, fps, loop, treadmill));
    e["quality"] = MeterJson(me);
    e["quality"].erase("perPlant");
    e["quality"]["source"] = {{"plantSlideMeanCmPerS", sourceMeters["plantSlideMeanCmPerS"]},
                              {"contactHeightMeanCm", sourceMeters["contactHeightMeanCm"]}};
    const bool transition = !loop && hasTwin;
    if (transition) {
        const VelocityCurve vc = VelocityOf(traj, twin.Fps, cfg.CurveRate);
        json rv;
        rv["rate"] = vc.Rate;
        rv["from"] = traj.FromRoot ? "root" : "pelvis";
        auto arr = [](const std::vector<float>& v) {
            json a = json::array();
            for (float x : v) a.push_back(R(x, 1e-3));
            return a;
        };
        rv["forward"] = arr(vc.Forward);
        rv["lateral"] = arr(vc.Lateral);
        rv["yawRate"] = arr(vc.YawRate);
        e["rootVelocity"] = rv;
    }
    if (jump) {
        // Jumps keep the pelvis as authored in this slice: record its height for the controller.
        json ph = json::array();
        const int step = std::max(1, (int)std::lround(fps / cfg.CurveRate));
        for (int f = 0; f < m.Frames; f += step) ph.push_back(R(Pos(m.G[(size_t)f][(size_t)t.Pelvis]).y - Pos(t.Rest[(size_t)t.Pelvis]).y, 1e-3));
        e["pelvisHeight"] = {{"rate", fps / (float)step}, {"offsetFromRest", ph}};
    }
    const float lhw = LeftHandIkWeight(stem);
    e["leftHandIk"] = json::array({{0.0, lhw}, {R(bc.LengthSeconds()), lhw}});
    e["weaponEvents"] = json::array();
    if (m.HasProp || t.Gun >= 0) {
        e["ikHandGun"] = {{"frame", m.HasProp ? pack.Map.Prop.Frame : "rest offset from hand_r (no prop in the source)"},
                          {"driftMm", R(gunDriftMm, 0.1)}, {"driftDeg", R(gunDriftDeg, 0.01)}};
        if (srcGunDriftMm >= 0.0f) {
            e["ikHandGun"]["sourceDriftMm"] = R(srcGunDriftMm, 0.1);
            e["ikHandGun"]["sourceDriftDeg"] = R(srcGunDriftDeg, 0.01);
        }
    }
    json flags = json::array();
    if (jump) flags.push_back("jump: pelvis kept as authored");
    if (name.InPlace && (rootDrift > 0.02f)) flags.push_back("in-place clip moves its root");
    if (!job.Twin.empty() && !hasTwin) flags.push_back("root-motion twin unreadable");
    if (name.InPlace && job.Twin.empty() && !pack.TwinFolders.empty()) flags.push_back("no root-motion twin");
    if (!rig->Missing.empty()) flags.push_back("bone map entries missing in source: " + std::to_string(rig->Missing.size()));
    e["flags"] = flags;
    res.Manifest = e;

    if (job.Spot) {
        json r;
        r["id"] = name.Id;
        r["source"] = pack.Name + ":" + job.Rel;
        r["fps"] = fps;
        r["frames"] = m.Frames;
        r["loop"] = loop;
        r["legRatio"] = R(rig->Retarget.LegRatio());
        r["sourceLegLength"] = R(rig->Retarget.SourceLegLength());
        r["targetLegLength"] = R(t.Skel.Nodes.empty() ? 0.0 : rig->Retarget.TargetLegLength());
        r["measuredOn"] = twinFeet ? "retargeted root-motion twin" : (treadmill ? "retargeted clip (treadmill)" : "retargeted clip");
        r["retargeted"] = MeterJson(me);
        // The same meters on the source skeleton itself (its own proportions), for telling a take's slide from the
        // retarget's.
        r["sourceMeters"] = sourceMeters;
        // Per-frame sole heights (cm) and contacts, for reading the meters.
        json fh = json::object();
        for (int sd = 0; sd < 2; ++sd) {
            const std::vector<float> h = ClipAnalysis::FootHeights(ownFeet.Heel[sd], ownFeet.Toe[sd], 0.0f, 0.0f);
            json a = json::array();
            for (float x : h) a.push_back(R(x * 100.0, 0.01));
            fh[sd ? "r" : "l"] = a;
        }
        r["soleHeightCm"] = fh;
        r["loopSeamCm"] = R(seamErr * 100.0, 0.01);
        r["loopSeamBeforeCloseCm"] = R(std::max(0.0f, seamBefore) * 100.0, 0.01);
        r["loopSeamGapCm"] = R(seamGap * 100.0, 0.01);
        r["loopClosed"] = closed;
        r["speed"] = R(me.Speed, 1e-3);
        r["speedSource"] = me.SpeedSource;
        r["cadenceStepsPerMin"] = R(me.Cadence, 0.1);
        r["strideLength"] = R(me.Stride, 1e-3);
        r["rootDriftCm"] = R(rootDrift * 100.0, 0.01);
        r["pelvisDriftCm"] = R(pelvisDrift * 100.0, 0.01);
        r["gunDriftMm"] = R(gunDriftMm, 0.1);
        r["gunDriftDeg"] = R(gunDriftDeg, 0.01);
        if (srcGunDriftMm >= 0.0f) {
            r["sourceGunDriftMm"] = R(srcGunDriftMm, 0.1);
            r["sourceGunDriftDeg"] = R(srcGunDriftDeg, 0.01);
        }
        r["missingBones"] = rig->Missing;
        res.Report = r;
    }
    res.Ok = true;
    res.Ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    return res;
}

bool LoadTarget(const Config& cfg, Target& t, std::string& error) {
    if (!LoadFbx(cfg.Target, t.Skel, false, error)) {
        error = "target " + cfg.Target + ": " + error;
        return false;
    }
    t.Rest = AnimRestGlobals(t.Skel.Nodes);
    for (const std::string& b : cfg.CoreBones) {
        const int n = t.Skel.Find(b);
        if (n < 0) {
            error = "target has no core bone '" + b + "'";
            return false;
        }
        t.Core.push_back(n);
        t.CoreParent.push_back(t.Skel.Nodes[(size_t)n].Parent);
    }
    auto need = [&](const char* name, int& out) {
        out = t.Skel.Find(name);
        if (out < 0) error = std::string("target has no '") + name + "'";
        return out >= 0;
    };
    if (!need("root", t.Root) || !need("pelvis", t.Pelvis) || !need("foot_l", t.FootL) || !need("foot_r", t.FootR) ||
        !need("ball_l", t.BallL) || !need("ball_r", t.BallR) || !need("hand_r", t.HandR) || !need("hand_l", t.HandL) ||
        !need("head", t.Head) || !need("thigh_l", t.ThighL) || !need("thigh_r", t.ThighR))
        return false;
    t.Gun = t.Skel.Find("ik_hand_gun");
    const int feet[2] = {t.FootL, t.FootR}, balls[2] = {t.BallL, t.BallR};
    t.Soles = SolesOf(t.Rest, feet, balls, glm::mat3(1.0f));
    for (const auto& [ik, from] : cfg.IkCopies) {
        const int a = t.Skel.Find(ik), b = t.Skel.Find(from);
        if (a < 0 || b < 0) {
            error = "ikCopies: no '" + ik + "' or '" + from + "' in the target";
            return false;
        }
        t.IkCopies.emplace_back(a, b);
    }
    // Copies run in node order, so an ik bone under another (ik_hand_r under ik_hand_gun) reads its final parent.
    std::sort(t.IkCopies.begin(), t.IkCopies.end());
    return true;
}

std::vector<Job> CollectJobs(PackState& ps, const std::string& match, const std::vector<SpotCheck>& spot, bool spotOnly,
                             std::vector<std::string>& gaps) {
    std::vector<Job> jobs;
    const Pack& p = *ps.P;
    std::error_code ec;
    const fs::path root = fs::u8path(p.Root);
    if (!fs::is_directory(root, ec)) {
        gaps.push_back(p.Name + ": source folder missing (" + p.Root + ")");
        return jobs;
    }
    // Root-motion twins by file stem, from the twin folders (a stem can repeat across folders: Locomotion and
    // Locomotion_V2 hold different takes under the same names).
    std::unordered_map<std::string, std::vector<fs::path>> twins;
    for (const std::string& folder : p.TwinFolders)
        for (auto it = fs::recursive_directory_iterator(root / fs::u8path(folder), ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
            if (it->is_regular_file() && Lower(it->path().extension().u8string()) == ".fbx")
                twins[Lower(it->path().stem().u8string())].push_back(it->path());
    // Of several, the twin sharing the most folder names with the clip (IPC/Walk <-> Root_Motion/Walk).
    auto twinOf = [&](const fs::path& clip, const std::vector<fs::path>& cands) {
        std::set<std::string> dirs;
        for (const fs::path& d : fs::relative(clip.parent_path(), root, ec)) dirs.insert(Lower(d.u8string()));
        int best = -1;
        std::string out;
        for (const fs::path& c : cands) {
            int score = 0;
            for (const fs::path& d : fs::relative(c.parent_path(), root, ec)) score += (int)dirs.count(Lower(d.u8string()));
            if (score > best) {
                best = score;
                out = c.u8string();
            }
        }
        return out;
    };
    struct Found {
        fs::path Path;
        std::string Rel, Stem;
    };
    std::vector<Found> files;
    std::set<std::string> stems;
    for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file() || Lower(it->path().extension().u8string()) != ".fbx") continue;
        const std::string rel = fs::relative(it->path(), root, ec).generic_u8string();
        bool in = false;
        for (const std::string& g : p.Include) in = in || GlobMatch(g, rel);
        for (const std::string& g : p.Exclude) in = in && !GlobMatch(g, rel);
        if (!in) continue;
        files.push_back({it->path(), rel, it->path().stem().u8string()});
        stems.insert(Lower(files.back().Stem));
    }
    const std::string suffix = Lower(p.InPlaceSuffix);
    std::set<std::string> hasInPlace; // stems an in-place variant names as its twin
    for (const std::string& st : stems)
        if (std::string t = WithoutInPlace(st, suffix); !t.empty()) hasInPlace.insert(t);
    int skippedForInPlace = 0;
    for (const Found& f : files) {
        const std::string lo = Lower(f.Stem);
        // A clip that has an in-place variant in the pack is that variant's root-motion twin, not a clip of its own.
        if (hasInPlace.count(lo)) { ++skippedForInPlace; continue; }
        Job j;
        j.PS = &ps;
        j.File = f.Path;
        j.Rel = f.Rel;
        for (const SpotCheck& s : spot) j.Spot = j.Spot || (s.Pack == p.Name && Lower(s.Source) == lo);
        if (spotOnly && !j.Spot) continue;
        if (!match.empty() && lo.find(Lower(match)) == std::string::npos) continue;
        if (const std::string key = WithoutInPlace(lo, suffix); !key.empty())
            if (auto tw = twins.find(key); tw != twins.end()) j.Twin = twinOf(f.Path, tw->second);
        jobs.push_back(std::move(j));
    }
    if (skippedForInPlace) gaps.push_back(p.Name + ": " + std::to_string(skippedForInPlace) + " file(s) left out for their in-place variant");
    std::sort(jobs.begin(), jobs.end(), [](const Job& a, const Job& b) { return a.Rel < b.Rel; });
    return jobs;
}

std::string MarkdownReport(const json& report, const Gates& gate) {
    std::ostringstream o;
    o << "# Animation bake spot-check\n\n";
    o << "Gates: walk-loop plant slide < " << gate.PlantSlideMeanCmS << " cm/s mean, contact height error < " << gate.ContactHeightCm
      << " cm, loop seam < " << gate.LoopSeamCm << " cm.\n\n";
    o << "| Clip | Measured on | Slide mean / max (cm/s) | Contact height mean / max (cm) | Source slide / height | Loop seam / gap (cm) | "
         "Speed (m/s) | Stride (m) | Cadence (steps/min) | Gun drift (mm / deg) | Leg ratio |\n|---|---|---|---|---|---|---|---|---|---|---|\n";
    for (const json& r : report["clips"]) {
        const json& q = r["retargeted"];
        const json& s = r["sourceMeters"];
        char buf[1024];
        std::snprintf(buf, sizeof buf, "| %s<br>%s | %s | %.2f / %.2f | %.2f / %.2f | %.2f / %.2f | %s | %.3f | %.3f | %.1f | %.1f / %.2f | %.3f |\n",
                      r.value("id", "").c_str(), r.value("source", "").c_str(), r.value("measuredOn", "").c_str(),
                      q.value("plantSlideMeanCmPerS", 0.0), q.value("plantSlideMaxCmPerS", 0.0), q.value("contactHeightMeanCm", 0.0),
                      q.value("contactHeightMaxCm", 0.0), s.value("plantSlideMeanCmPerS", 0.0), s.value("contactHeightMeanCm", 0.0),
                      r.value("loop", false) ? (std::to_string(r.value("loopSeamCm", 0.0)).substr(0, 5) + " / " +
                                                std::to_string(r.value("loopSeamGapCm", 0.0)).substr(0, 5)).c_str()
                                             : "-",
                      r.value("speed", 0.0), r.value("strideLength", 0.0), r.value("cadenceStepsPerMin", 0.0), r.value("gunDriftMm", 0.0),
                      r.value("gunDriftDeg", 0.0), r.value("legRatio", 0.0));
        o << buf;
    }
    o << "\nPer plant (retargeted):\n\n";
    for (const json& r : report["clips"]) {
        o << "- " << r.value("id", "") << ":";
        for (const json& p : r["retargeted"]["perPlant"]) {
            char buf[200];
            std::snprintf(buf, sizeof buf, " %s[%d-%d] %.2f/%.2f cm/s h %.2f cm;", p.value("foot", "").c_str(), p.value("startFrame", 0),
                          p.value("endFrame", 0), p.value("slideMeanCmPerS", 0.0), p.value("slideMaxCmPerS", 0.0), p.value("heightMeanCm", 0.0));
            o << buf;
        }
        o << "\n";
    }
    if (report.contains("notFound") && !report["notFound"].empty()) {
        o << "\nSpot-check clips not found:";
        for (const json& n : report["notFound"]) o << " " << n.get<std::string>();
        o << "\n";
    }
    return o.str();
}

} // namespace

// ---- public helpers ----------------------------------------------------------------------------------------------

bool ParseBoneMap(const std::string& text, BoneMap& out, std::string& error) {
    out = BoneMap();
    json j;
    try {
        j = json::parse(text);
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
    if (!j.is_object() || !j.contains("bones") || !j["bones"].is_object() || j["bones"].empty()) {
        error = "a bone map needs a non-empty \"bones\" object (target bone -> source bone)";
        return false;
    }
    out.Family = j.value("family", "");
    for (auto it = j["bones"].begin(); it != j["bones"].end(); ++it) {
        if (!it.value().is_string()) {
            error = "bone '" + it.key() + "': the source must be a bone name";
            return false;
        }
        out.Bones.emplace_back(it.key(), it.value().get<std::string>());
    }
    if (j.contains("restRelative")) {
        if (!j["restRelative"].is_array()) {
            error = "bone map: restRelative must be an array of target bone names";
            return false;
        }
        for (const json& b : j["restRelative"]) {
            if (!b.is_string()) {
                error = "bone map: restRelative must be an array of target bone names";
                return false;
            }
            out.RestRelative.push_back(b.get<std::string>());
        }
    }
    if (j.contains("prop") && j["prop"].is_object()) {
        const json& p = j["prop"];
        PropDef& d = out.Prop;
        d.Present = true;
        d.Target = p.value("target", d.Target);
        d.Anchor = p.value("anchor", d.Anchor);
        d.Frame = p.value("frame", "");
        if (p.contains("bone")) {
            d.SourceBone = p.value("bone", "");
        } else if (p.contains("parent")) {
            d.SourceBone = p.value("parent", "");
            d.Offset = true;
            const auto v3 = [&](const char* k) {
                glm::vec3 v(0.0f);
                if (p.contains(k) && p[k].is_array() && p[k].size() == 3)
                    for (int i = 0; i < 3; ++i) v[i] = p[k][(size_t)i].get<float>();
                return v;
            };
            d.Local = MayaLocal(v3("translateCm"), v3("rotateDeg"), p.value("rotateOrder", "xyz"));
        }
        if (d.SourceBone.empty()) {
            error = "prop: needs \"bone\" (its own bone) or \"parent\" with an offset";
            return false;
        }
    }
    return true;
}

bool LoadBoneMap(const std::string& path, BoneMap& out, std::string& error) {
    std::error_code ec;
    if (!fs::exists(fs::u8path(path), ec)) {
        error = "missing";
        return false;
    }
    return ParseBoneMap(ReadText(fs::u8path(path)), out, error);
}

glm::mat4 MayaLocal(const glm::vec3& tCm, const glm::vec3& rDeg, const std::string& order) {
    glm::mat4 r(1.0f);
    // "xyz": X applied first, so the matrix is Rz * Ry * Rx; each letter in `order` is applied in turn.
    for (char c : Lower(order)) {
        const int axis = c - 'x';
        if (axis < 0 || axis > 2) continue;
        glm::vec3 a(0.0f);
        a[axis] = 1.0f;
        r = glm::rotate(glm::mat4(1.0f), glm::radians(rDeg[axis]), a) * r;
    }
    return glm::translate(glm::mat4(1.0f), tCm * 0.01f) * r;
}

ClipName ParseClipName(const std::string& pack, const std::string& stem, const std::string& defaultMode,
                       const std::vector<std::string>& prefixTokens, const std::vector<std::string>& dropTokens, bool loop) {
    ClipName n;
    std::vector<std::string> tok = Tokens(stem);
    for (auto it = tok.begin(); it != tok.end();) {
        bool drop = Lower(*it) == "ipc";
        n.InPlace = n.InPlace || drop;
        for (const std::string& d : dropTokens) drop = drop || Lower(*it) == Lower(d);
        if (drop) it = tok.erase(it);
        else ++it;
    }
    while (!tok.empty()) {
        bool prefix = false;
        for (const std::string& p : prefixTokens) prefix = prefix || Lower(tok.front()) == Lower(p);
        if (!prefix) break;
        tok.erase(tok.begin());
    }
    static const std::map<std::string, std::string> postures = {{"stand", "Stand"}, {"crouch", "Crouch"}};
    static const std::map<std::string, std::string> modes = {{"relaxed", "Relaxed"}, {"rlx", "Relaxed"}, {"aim", "Aim"},
                                                             {"fgt", "Fight"}, {"fight", "Fight"}, {"hip", "Hip"},
                                                             {"ironsights", "Ironsights"}};
    static const std::map<std::string, std::string> gaits = {{"idle", "Idle"}, {"walk", "Walk"}, {"jog", "Jog"}, {"run", "Run"},
                                                             {"sprint", "Sprint"}, {"jump", "Jump"}, {"hop", "Hop"}};
    static const std::map<std::string, std::string> dirs = {
        {"f", "F"}, {"b", "B"}, {"l", "L"}, {"r", "R"}, {"fl", "FL"}, {"fr", "FR"}, {"bl", "BL"}, {"br", "BR"},
        {"fwd", "F"}, {"bwd", "B"}, {"lt", "L"}, {"rt", "R"}, {"forward", "F"}, {"backward", "B"}, {"left", "L"}, {"right", "R"}};
    auto isAngle = [](const std::string& s) { return s == "45" || s == "90" || s == "135" || s == "180"; };
    std::string posture, mode, gait, dir;
    std::string kind;
    bool afterTo = false;
    for (size_t i = 0; i < tok.size(); ++i) {
        const std::string t = tok[i], lo = Lower(t);
        if (lo == "to") afterTo = true;
        if (!afterTo) {
            if (lo == "crouchwalk") {
                if (posture.empty()) posture = "Crouch";
                if (gait.empty()) { gait = "Walk"; continue; }
            }
            if (auto p = postures.find(lo); p != postures.end() && posture.empty()) { posture = p->second; continue; }
            if (auto m = modes.find(lo); m != modes.end() && mode.empty()) { mode = m->second; continue; }
            if (auto g = gaits.find(lo); g != gaits.end() && gait.empty()) { gait = g->second; continue; }
            if (dir.empty()) {
                if (auto d = dirs.find(lo); d != dirs.end()) {
                    dir = d->second;
                    if ((dir == "L" || dir == "R") && i + 1 < tok.size() && isAngle(tok[i + 1])) dir += tok[++i];
                    // A diagonal: forward / backward then left / right ("Fwd_Left" -> FL).
                    if ((dir == "F" || dir == "B") && i + 1 < tok.size())
                        if (auto side = dirs.find(Lower(tok[i + 1])); side != dirs.end() && (side->second == "L" || side->second == "R")) {
                            dir += side->second;
                            ++i;
                        }
                    continue;
                }
                if (lo.size() >= 3 && (lo[0] == 'l' || lo[0] == 'r') && isAngle(lo.substr(1))) {
                    dir = std::string(1, (char)std::toupper((unsigned char)lo[0])) + lo.substr(1);
                    continue;
                }
            }
        }
        std::string part = t;
        part[0] = (char)std::toupper((unsigned char)part[0]);
        kind += part;
    }
    if (posture.empty()) posture = "Stand";
    if (mode.empty()) mode = defaultMode;
    n.Stance = posture + mode;
    n.Gait = gait.empty() ? "Static" : gait;
    n.Dir = dir.empty() ? "N" : dir;
    if (kind.empty()) kind = dir.size() > 1 && std::isdigit((unsigned char)dir.back()) ? "Turn" : loop ? "Loop" : "Pose";
    n.Kind = kind;
    n.Id = pack + "_" + n.Stance + "_" + n.Gait + "_" + n.Dir + "_" + n.Kind;
    return n;
}

bool GlobMatch(const std::string& pattern, const std::string& path) {
    // Recursive match with "**" spanning folders and '*' / '?' staying within one.
    std::function<bool(size_t, size_t)> m = [&](size_t pi, size_t si) -> bool {
        while (pi < pattern.size()) {
            if (pattern.compare(pi, 2, "**") == 0) {
                size_t next = pi + 2;
                if (next < pattern.size() && pattern[next] == '/') ++next;
                if (next >= pattern.size()) return true; // a trailing "**": everything below
                // Whole folders only: "**/" resumes at the start of a folder name.
                for (size_t k = si; k <= path.size(); ++k)
                    if ((k == si || path[k - 1] == '/') && m(next, k)) return true;
                return false;
            }
            const char pc = pattern[pi];
            if (pc == '*') {
                for (size_t k = si; k <= path.size(); ++k) {
                    if (m(pi + 1, k)) return true;
                    if (k < path.size() && path[k] == '/') break;
                }
                return false;
            }
            if (si >= path.size()) return false;
            if (pc == '?') {
                if (path[si] == '/') return false;
            } else if (std::tolower((unsigned char)pc) != std::tolower((unsigned char)path[si])) {
                return false;
            }
            ++pi;
            ++si;
        }
        return si == path.size();
    };
    return m(0, 0);
}

float LeftHandIkWeight(const std::string& sourceName) {
    for (const std::string& t : Tokens(sourceName)) {
        const std::string lo = Lower(t);
        if (lo == "reload" || lo == "holster" || lo == "unholster" || lo == "equip" || lo == "unjam" || lo == "swap") return 0.0f;
    }
    return 1.0f;
}

void CloseLoop(std::vector<std::vector<LocalTRS>>& frames, const std::vector<LoopCloseMode>& modes, int window,
               LoopJump jump) {
    const int n = (int)frames.size();
    if (n < 4) return;
    const int k = std::clamp(window, 1, n / 2 - 1);
    const size_t bones = frames[0].size();
    auto smooth = [](float x) {
        x = std::clamp(x, 0.0f, 1.0f);
        return x * x * (3.0f - 2.0f * x);
    };
    auto hemi = [](glm::quat q) { return q.w < 0.0f ? -q : q; };
    for (size_t b = 0; b < bones && b < modes.size(); ++b) {
        if (modes[b] == LoopCloseMode::Skip) continue;
        const LocalTRS& a = frames[(size_t)n - 2][b];
        const LocalTRS& z = frames[(size_t)n - 1][b];
        const LocalTRS& first = frames[0][b];
        const LocalTRS& second = frames[1][b];
        glm::quat dR;
        glm::vec3 dT;
        if (jump == LoopJump::Extrapolated) {
            // From where the last two frames head (the next frame extrapolated) to the first frame.
            const glm::quat predR = glm::normalize(z.R * hemi(glm::inverse(a.R) * z.R));
            dR = hemi(glm::inverse(predR) * first.R);
            dT = first.T - (2.0f * z.T - a.T);
        } else {
            // The step across the wrap less the step the motion makes there anyway (the mean of the steps either
            // side), so the curve a fast limb follows isn't taken for a jump.
            const glm::quat across = hemi(glm::inverse(z.R) * first.R);
            const glm::quat expected =
                glm::slerp(hemi(glm::inverse(a.R) * z.R), hemi(glm::inverse(first.R) * second.R), 0.5f);
            dR = hemi(glm::inverse(expected) * across);
            dT = (first.T - z.T) - 0.5f * ((z.T - a.T) + (second.T - first.T));
        }
        if (modes[b] == LoopCloseMode::KeepHorizontal) dT.x = dT.z = 0.0f;
        const glm::quat id(1.0f, 0.0f, 0.0f, 0.0f);
        const glm::quat dInv = glm::inverse(dR);
        // The tail: weight 1 at the (virtual) frame after the last, 0 at frame n - 1 - k.
        for (int i = 0; i < k; ++i) {
            const int f = n - 1 - i;
            const float w = 0.5f * smooth((float)(k - i) / (float)(k + 1));
            LocalTRS& l = frames[(size_t)f][b];
            l.R = glm::normalize(l.R * glm::slerp(id, dR, w));
            l.T += dT * w;
        }
        // The head: weight 1 at frame 0, 0 at frame k + 1.
        for (int f = 0; f < k; ++f) {
            const float w = 0.5f * smooth(1.0f - (float)f / (float)(k + 1));
            LocalTRS& l = frames[(size_t)f][b];
            l.R = glm::normalize(l.R * glm::slerp(id, dInv, w));
            l.T -= dT * w;
        }
    }
}

int Run(const std::string& configArg, const std::string& outDir, const std::string& match, bool spotCheck, const char*) {
    if (Lower(fs::u8path(configArg).extension().u8string()) == ".fbx") {
        PrintProbe(configArg);
        return 0;
    }
    std::error_code ec;
    const std::string configPath = fs::exists(fs::u8path(configArg), ec) ? configArg : ProjectPaths::Resolve(configArg);
    Config cfg;
    std::string err;
    if (!LoadConfig(configPath, cfg, err)) {
        Say("bake-anims: " + err);
        return 2;
    }
    Target target;
    if (!LoadTarget(cfg, target, err)) {
        Say("bake-anims: " + err);
        return 2;
    }
    Say("bake-anims: target " + cfg.Target + ": " + std::to_string(target.Skel.Nodes.size()) + " nodes, " +
        std::to_string(target.Core.size()) + " core bones baked");

    std::vector<std::unique_ptr<PackState>> packs;
    std::vector<Job> jobs;
    std::vector<std::string> gaps;
    for (const Pack& p : cfg.Packs) {
        auto ps = std::make_unique<PackState>();
        ps->P = &p;
        if (!p.Rest.empty() && !LoadFbx(p.Rest, ps->RestFile, false, err)) {
            gaps.push_back(p.Name + ": rest rig unreadable (" + p.Rest + "): " + err + "; using each file's own pose");
            ps->RestFile = FbxData();
        }
        std::vector<Job> pj = CollectJobs(*ps, match, cfg.Spot, spotCheck, gaps);
        Say("bake-anims: " + p.Name + ": " + std::to_string(pj.size()) + " clip(s) from " + p.Root);
        jobs.insert(jobs.end(), pj.begin(), pj.end());
        packs.push_back(std::move(ps));
    }

    // Ids must be unique across the library: a repeat (the same take in two folders) gets a numbered suffix, in the
    // jobs' (sorted) order so the names are stable from run to run.
    std::set<std::string> ids;
    for (Job& j : jobs) {
        bool loop = false;
        std::string id = NameOf(*j.PS->P, j.File.stem().u8string(), j.Rel, loop).Id;
        if (ids.count(id)) {
            int n = 2;
            while (ids.count(id + "_" + std::to_string(n))) ++n;
            gaps.push_back("id clash: " + id + " (" + j.PS->P->Name + ":" + j.Rel + ") named " + id + "_" + std::to_string(n));
            id += "_" + std::to_string(n);
        }
        ids.insert(id);
        j.Id = id;
    }

    std::vector<Result> results(jobs.size());
    std::atomic<size_t> next{0};
    std::atomic<int> done{0};
    // At most 16 imports at once (each holds a whole FBX), on the job system's workers: one lane each.
    const unsigned threads = std::max(1u, std::min(Jobs::ThreadCount(), 16u));
    const auto started = std::chrono::steady_clock::now();
    Jobs::ParallelFor(threads, [&](size_t) { // Core/Jobs
        for (size_t k; (k = next++) < jobs.size();) {
            try {
                results[k] = BakeOne(jobs[k], cfg, target);
            } catch (const std::exception& e) {
                results[k].Error = std::string("threw ") + e.what();
            }
            const int d = ++done;
            if (!results[k].Ok) Say("bake-anims: FAIL " + jobs[k].PS->P->Name + ":" + jobs[k].Rel + ": " + results[k].Error);
            if (d % 100 == 0) Say("bake-anims: " + std::to_string(d) + " / " + std::to_string(jobs.size()));
        }
    });
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();

    std::map<std::string, int> perPackOk, perPackFail;
    json clips = json::array(), failures = json::array(), report;
    report["clips"] = json::array();
    for (size_t k = 0; k < jobs.size(); ++k) {
        Result& r = results[k];
        const std::string& pack = jobs[k].PS->P->Name;
        if (!r.Ok) {
            ++perPackFail[pack];
            failures.push_back({{"pack", pack}, {"source", jobs[k].Rel}, {"error", r.Error}});
            continue;
        }
        ++perPackOk[pack];
        clips.push_back(r.Manifest);
        if (!r.Report.is_null()) report["clips"].push_back(r.Report);
    }

    json packsJson = json::array();
    for (const Pack& p : cfg.Packs)
        packsJson.push_back({{"name", p.Name}, {"title", p.Title}, {"family", p.Map.Family},
                             {"boneMap", ProjectPaths::Relativize(p.BoneMapPath)}, {"baked", perPackOk[p.Name]},
                             {"failed", perPackFail[p.Name]},
                             {"weaponFrame", p.Map.Prop.Present ? p.Map.Prop.Frame : "none (no prop in this pack)"}});

    std::ostringstream summary;
    summary << "bake-anims: " << clips.size() << " baked, " << failures.size() << " failed in " << (int)secs << " s (" << threads
            << " threads)";
    for (const Pack& p : cfg.Packs) summary << "; " << p.Name << " " << perPackOk[p.Name] << "/" << (perPackOk[p.Name] + perPackFail[p.Name]);
    Say(summary.str());
    for (const std::string& g : gaps) Say("bake-anims: note: " + g);

    if (!spotCheck && match.empty() && !cfg.Manifest.empty()) {
        json manifest;
        manifest["schema"] = 1;
        manifest["note"] = "Generated by TartarusEngine --bake-anims from the config named below; measured on the retargeted clips "
                           "(Quantum core skeleton). Units: meters, seconds, degrees; speed m/s; cadence steps per minute.";
        manifest["config"] = ProjectPaths::Relativize(configPath);
        manifest["target"] = ProjectPaths::Relativize(cfg.Target);
        manifest["output"] = ProjectPaths::Relativize(cfg.Output);
        manifest["coreBones"] = cfg.CoreBones;
        manifest["packs"] = packsJson;
        manifest["clips"] = clips;
        manifest["failed"] = failures;
        manifest["notes"] = gaps;
        if (!WriteText(fs::u8path(cfg.Manifest), manifest.dump(1) + "\n")) {
            Say("bake-anims: could not write " + cfg.Manifest);
            return 1;
        }
        Say("bake-anims: manifest " + cfg.Manifest);
    }
    if (spotCheck || !outDir.empty()) {
        json notFound = json::array();
        for (const SpotCheck& s : cfg.Spot) {
            bool found = false;
            for (const Job& j : jobs) found = found || (j.PS->P->Name == s.Pack && Lower(j.File.stem().u8string()) == Lower(s.Source));
            if (!found) notFound.push_back(s.Pack + ":" + s.Source);
        }
        report["notFound"] = notFound;
        report["failed"] = failures;
        report["gates"] = {{"plantSlideMeanCmPerS", cfg.Gate.PlantSlideMeanCmS}, {"contactHeightCm", cfg.Gate.ContactHeightCm},
                           {"loopSeamCm", cfg.Gate.LoopSeamCm}};
        const fs::path dir = outDir.empty() ? fs::temp_directory_path(ec) / "TartarusAnimBake" : fs::u8path(outDir);
        WriteText(dir / "anim_bake_report.json", report.dump(1) + "\n");
        WriteText(dir / "anim_bake_report.md", MarkdownReport(report, cfg.Gate));
        Say("bake-anims: report " + (dir / "anim_bake_report.md").u8string());
    }
    return failures.empty() ? 0 : 1;
}

} // namespace AnimBake
