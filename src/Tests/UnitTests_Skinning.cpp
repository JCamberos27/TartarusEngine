// Skinning foundation: pose math (LocalTRS, the affine helpers, clip sampling) and a skinned import end to end - bones,
// weights, the bone map, the bind palette, a posed palette, sockets, posed bounds, the camera hide mask and the cooked
// model cache. The import runs on a small skinned glTF written here (ImportDeferred: no GL).

#include "UnitTestSupport.h"

#include "Animation.h"
#include "AnimPose.h"
#include "Model.h"
#include "ModelCache.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

bool Near(const glm::vec3& a, const glm::vec3& b, float eps = 1e-4f) { return glm::length(a - b) <= eps; }
bool Near(const glm::mat4& a, const glm::mat4& b, float eps = 1e-4f) {
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
            if (std::fabs(a[c][r] - b[c][r]) > eps) return false;
    return true;
}
bool SameRotation(const glm::quat& a, const glm::quat& b, float eps = 1e-4f) { return std::fabs(std::fabs(glm::dot(a, b)) - 1.0f) <= eps; }

// --- Pose math -------------------------------------------------------------------------------------------------------

void TestLocalTrsRoundTrip() {
    LocalTRS t;
    t.T = glm::vec3(0.5f, -2.0f, 3.25f);
    t.R = glm::normalize(glm::angleAxis(0.7f, glm::normalize(glm::vec3(1.0f, 2.0f, -0.5f))));
    t.S = glm::vec3(1.5f, 0.75f, 2.0f);
    const glm::mat4 m = t.ToMatrix();
    const glm::mat4 ref = glm::translate(glm::mat4(1.0f), t.T) * glm::mat4_cast(t.R) * glm::scale(glm::mat4(1.0f), t.S);
    CHECK(Near(m, ref, 1e-5f));
    const LocalTRS back = LocalTRS::FromMatrix(m);
    CHECK(Near(back.T, t.T, 1e-5f));
    CHECK(Near(back.S, t.S, 1e-4f));
    CHECK(SameRotation(back.R, t.R));
    // A mirrored basis keeps a proper rotation and puts the flip on one scale axis.
    const glm::mat4 mirrored = glm::scale(glm::mat4(1.0f), glm::vec3(-1.0f, 1.0f, 1.0f)) * glm::mat4_cast(t.R);
    const LocalTRS mb = LocalTRS::FromMatrix(mirrored);
    CHECK(Near(mb.ToMatrix(), mirrored, 1e-4f));
    // Degenerate: the identity transform, translation kept.
    glm::mat4 flat(0.0f);
    flat[3] = glm::vec4(1.0f, 2.0f, 3.0f, 1.0f);
    const LocalTRS fb = LocalTRS::FromMatrix(flat);
    CHECK(Near(fb.T, glm::vec3(1.0f, 2.0f, 3.0f)) && Near(fb.S, glm::vec3(1.0f)) && SameRotation(fb.R, glm::quat(1, 0, 0, 0)));
}

void TestAffineHelpers() {
    LocalTRS a, b;
    a.T = glm::vec3(1.0f, 2.0f, 3.0f);
    a.R = glm::angleAxis(0.4f, glm::vec3(0.0f, 1.0f, 0.0f));
    a.S = glm::vec3(2.0f);
    b.T = glm::vec3(-0.5f, 0.25f, 4.0f);
    b.R = glm::angleAxis(-1.1f, glm::normalize(glm::vec3(1.0f, 0.0f, 1.0f)));
    const glm::mat4 ma = a.ToMatrix(), mb = b.ToMatrix();
    CHECK(Near(AffineMul(ma, mb), ma * mb, 1e-5f));
    CHECK(Near(AffineMul(ma, AffineInverse(ma)), glm::mat4(1.0f), 1e-5f));
    CHECK(Near(AffineInverse(ma), glm::inverse(ma), 1e-5f));
}

void TestLocalTrsBlend() {
    LocalTRS a, b;
    a.T = glm::vec3(0.0f);
    b.T = glm::vec3(2.0f, 0.0f, 0.0f);
    a.R = glm::quat(1, 0, 0, 0);
    b.R = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    b.S = glm::vec3(3.0f);
    const LocalTRS mid = LocalTRS::Blend(a, b, 0.5f);
    CHECK(Near(mid.T, glm::vec3(1.0f, 0.0f, 0.0f)));
    CHECK(Near(mid.S, glm::vec3(2.0f)));
    CHECK(SameRotation(mid.R, glm::angleAxis(glm::radians(45.0f), glm::vec3(0.0f, 0.0f, 1.0f))));
    CHECK(SameRotation(LocalTRS::Blend(a, b, 0.0f).R, a.R) && SameRotation(LocalTRS::Blend(a, b, 1.0f).R, b.R));
    // The shorter arc: -q is the same rotation, and blending toward it must not swing the long way round.
    LocalTRS c = b;
    c.R = -b.R;
    CHECK(SameRotation(LocalTRS::Blend(a, c, 0.5f).R, mid.R));
}

void TestChannelSampling() {
    BoneAnimChannel ch;
    ch.BoneName = "upperarm_l";
    for (int k = 0; k <= 4; ++k) {
        const float t = 10.0f * (float)k; // evenly spaced keys
        ch.Positions.push_back({glm::vec3((float)k, 0.0f, 0.0f), t});
        ch.Rotations.push_back({glm::angleAxis(glm::radians(22.5f * (float)k), glm::vec3(0.0f, 0.0f, 1.0f)), t});
    }
    ch.Scales.push_back({glm::vec3(2.0f), 0.0f}); // one key: constant
    LocalTRS bind;
    bind.T = glm::vec3(9.0f);
    // Unfinalized: the general search.
    const LocalTRS slow = ch.Sample(15.0f, bind);
    CHECK(Near(slow.T, glm::vec3(1.5f, 0.0f, 0.0f)));
    CHECK(SameRotation(slow.R, glm::angleAxis(glm::radians(33.75f), glm::vec3(0.0f, 0.0f, 1.0f))));
    CHECK(Near(slow.S, glm::vec3(2.0f)));
    ch.Finalize();
    CHECK(ch.PositionInfo.Uniform && !ch.PositionInfo.Constant && ch.ScaleInfo.Constant);
    // The fast paths land where the search does, at keys, between them and past both ends.
    bool same = true;
    for (float t = -5.0f; t <= 45.0f; t += 0.37f) {
        BoneAnimChannel plain = ch;
        plain.PositionInfo = plain.RotationInfo = plain.ScaleInfo = BoneAnimChannel::TrackInfo{};
        const LocalTRS f = ch.Sample(t, bind), g = plain.Sample(t, bind);
        same = same && Near(f.T, g.T, 1e-5f) && SameRotation(f.R, g.R, 1e-5f) && Near(f.S, g.S, 1e-6f);
    }
    CHECK(same);
    CHECK(Near(ch.Sample(-1.0f, bind).T, glm::vec3(0.0f)) && Near(ch.Sample(99.0f, bind).T, glm::vec3(4.0f, 0.0f, 0.0f)));
    // A track with no keys keeps the bind value.
    BoneAnimChannel rotOnly;
    rotOnly.Rotations.push_back({glm::quat(1, 0, 0, 0), 0.0f});
    rotOnly.Finalize();
    CHECK(Near(rotOnly.Sample(3.0f, bind).T, bind.T) && Near(rotOnly.Sample(3.0f, bind).S, bind.S));
}

void TestClipWrap() {
    AnimationClip clip;
    clip.DurationTicks = 100.0f;
    clip.TicksPerSecond = 50.0f; // a 2 s take
    CHECK(std::fabs(clip.LengthSeconds() - 2.0f) < 1e-5f);
    CHECK(std::fabs(WrappedClipTicks(clip, 0.5f, AnimationWrapMode::Loop) - 25.0f) < 1e-4f);
    CHECK(std::fabs(WrappedClipTicks(clip, 2.5f, AnimationWrapMode::Loop) - 25.0f) < 1e-3f);
    CHECK(std::fabs(WrappedClipTicks(clip, -0.5f, AnimationWrapMode::Loop) - 75.0f) < 1e-3f);
    CHECK(std::fabs(WrappedClipTicks(clip, 3.0f, AnimationWrapMode::PingPong) - 50.0f) < 1e-3f);
    CHECK(std::fabs(WrappedClipTicks(clip, 9.0f, AnimationWrapMode::ClampForever) - 100.0f) < 1e-4f);
    CHECK(std::fabs(WrappedClipTicks(clip, 9.0f, AnimationWrapMode::Once) - 100.0f) < 1e-4f);
    CHECK(std::fabs(WrappedClipTicks(clip, -1.0f, AnimationWrapMode::Once)) < 1e-4f);
}

void TestStaticVertexUnchanged() {
    // A static mesh's vertex is exactly what it was before skinning came back: the bones are a second stream.
    CHECK(sizeof(ModelVertex) == 64);
    CHECK(sizeof(SkinInfluence) == 48);
}

// --- A skinned glTF --------------------------------------------------------------------------------------------------
// Body (mesh 0, skin 0) beside root -> upperarm_l (at y = 1). Vertices: (0,0,0) and (1,0,0) on root, (0,2,0) on
// upperarm_l, (1,2,0) half on each. Inverse bind matrices: identity, translate(0,-1,0).
void WriteSkinnedGlb(const std::filesystem::path& file) {
    const std::string json =
        R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0,1]}],)"
        R"("nodes":[{"name":"Body","mesh":0,"skin":0},{"name":"root","children":[2]},{"name":"upperarm_l","translation":[0,1,0]}],)"
        R"("skins":[{"joints":[1,2],"inverseBindMatrices":4}],)"
        R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"JOINTS_0":1,"WEIGHTS_0":2},"indices":3}]}],)"
        R"("accessors":[{"bufferView":0,"componentType":5126,"count":4,"type":"VEC3","min":[0,0,0],"max":[1,2,0]},)"
        R"({"bufferView":1,"componentType":5121,"count":4,"type":"VEC4"},)"
        R"({"bufferView":2,"componentType":5126,"count":4,"type":"VEC4"},)"
        R"({"bufferView":3,"componentType":5125,"count":6,"type":"SCALAR"},)"
        R"({"bufferView":4,"componentType":5126,"count":2,"type":"MAT4"}],)"
        R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":48},{"buffer":0,"byteOffset":48,"byteLength":16},)"
        R"({"buffer":0,"byteOffset":64,"byteLength":64},{"buffer":0,"byteOffset":128,"byteLength":24},)"
        R"({"buffer":0,"byteOffset":152,"byteLength":128}],)"
        R"("buffers":[{"byteLength":280}]})";
    std::string jsonChunk = json;
    while (jsonChunk.size() % 4) jsonChunk += ' ';
    const float pos[12] = {0, 0, 0, 1, 0, 0, 0, 2, 0, 1, 2, 0};
    const std::uint8_t joints[16] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0};
    const float weights[16] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0.5f, 0.5f, 0, 0};
    const std::uint32_t idx[6] = {0, 1, 2, 1, 3, 2};
    const glm::mat4 ibm[2] = {glm::mat4(1.0f), glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -1.0f, 0.0f))};
    std::string bin(280, '\0');
    std::memcpy(bin.data(), pos, 48);
    std::memcpy(bin.data() + 48, joints, 16);
    std::memcpy(bin.data() + 64, weights, 64);
    std::memcpy(bin.data() + 128, idx, 24);
    std::memcpy(bin.data() + 152, ibm, 128); // glm is column-major, as glTF
    auto u32 = [](std::string& out, std::uint32_t v) { out.append(reinterpret_cast<const char*>(&v), 4); };
    std::string glb;
    u32(glb, 0x46546C67u); // "glTF"
    u32(glb, 2);
    u32(glb, (std::uint32_t)(12 + 8 + jsonChunk.size() + 8 + bin.size()));
    u32(glb, (std::uint32_t)jsonChunk.size());
    u32(glb, 0x4E4F534Au); // JSON
    glb += jsonChunk;
    u32(glb, (std::uint32_t)bin.size());
    u32(glb, 0x004E4942u); // BIN
    glb += bin;
    std::ofstream(file, std::ios::binary | std::ios::trunc) << glb;
}

std::filesystem::path SkinnedFile() {
    const std::filesystem::path file = UnitTestSupport::TempDir("skinning") / "arm.glb";
    WriteSkinnedGlb(file);
    return file;
}

// The vertex as the GPU skins it (Skin.glsl): the weighted palette blend, the identity for an unweighted vertex.
glm::vec3 SkinVertex(const std::vector<glm::mat4>& palette, const SkinInfluence& s, const glm::vec3& p) {
    glm::mat4 m(0.0f);
    float total = 0.0f;
    for (int k = 0; k < MAX_BONE_INFLUENCE; ++k)
        if (s.Weights[k] > 0.0f && s.Bones[k] < palette.size()) {
            m += palette[s.Bones[k]] * s.Weights[k];
            total += s.Weights[k];
        }
    if (total <= 1e-4f) m = glm::mat4(1.0f);
    return glm::vec3(m * glm::vec4(p, 1.0f));
}

// Mesh 0's vertices skinned under the model's current palette, from its bind-pose vertices (bind palette identity).
std::vector<glm::vec3> Posed(const Model& m) {
    std::vector<glm::vec3> out;
    const auto& bind = m.Mesh(0).LocalPositions();
    const auto& skin = m.Mesh(0).Skin();
    for (size_t i = 0; i < bind.size() && i < skin.size(); ++i) out.push_back(SkinVertex(m.SkinPalette(), skin[i], bind[i]));
    return out;
}

// The index of the vertex at `p` in mesh 0 (meshes are re-ordered for the cache), -1 when none.
int VertexAt(const Model& m, const glm::vec3& p) {
    const auto& v = m.Mesh(0).LocalPositions();
    for (size_t i = 0; i < v.size(); ++i)
        if (Near(v[i], p)) return (int)i;
    return -1;
}

struct CacheBypass {
    CacheBypass() { ModelCache::SetBypass(true); }
    ~CacheBypass() { ModelCache::SetBypass(false); }
};

void TestSkinnedImport() {
    CacheBypass bypass;
    const auto model = Model::ImportDeferred(SkinnedFile().string(), ModelImportSettings{});
    CHECK(model && model->MeshCount() == 1);
    if (!model || model->MeshCount() != 1) return;
    CHECK(model->IsSkinned());
    CHECK(model->BoneCount() == 2);
    const int root = model->BoneId("root"), arm = model->BoneId("upperarm_l");
    CHECK(root >= 0 && arm >= 0 && root != arm);
    CHECK(model->BoneId("Body") == -1);
    const int armNode = model->NodeIndex("upperarm_l");
    CHECK(armNode >= 0 && model->BoneNode(arm) == armNode && model->NodeBoneId(armNode) == arm);
    CHECK(model->NodeParent(armNode) == model->NodeIndex("root"));
    for (int i = 0; i < model->NodeCount(); ++i) CHECK(model->NodeParent(i) < i); // parents first
    CHECK(Near(model->InverseBindMatrix(arm), glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -1.0f, 0.0f))));
    // Weights as authored, renormalized, and the skin stream on the mesh.
    CHECK(model->Mesh(0).Skinned() && model->Mesh(0).Skin().size() == model->Mesh(0).LocalPositions().size());
    const int half = VertexAt(*model, glm::vec3(1.0f, 2.0f, 0.0f));
    CHECK(half >= 0);
    if (half >= 0) {
        const SkinInfluence& s = model->Mesh(0).Skin()[(size_t)half];
        float total = 0.0f, onArm = 0.0f;
        for (int k = 0; k < MAX_BONE_INFLUENCE; ++k) {
            total += s.Weights[k];
            if (s.Bones[k] == arm) onArm += s.Weights[k];
        }
        CHECK(std::fabs(total - 1.0f) < 1e-5f && std::fabs(onArm - 0.5f) < 1e-5f);
    }
    // The bind pose: an identity palette, the vertices where the file put them, the bounds around them.
    const auto& palette = model->SkinPalette();
    CHECK(palette.size() == 2);
    bool identity = true;
    for (const glm::mat4& m : palette) identity = identity && Near(m, glm::mat4(1.0f));
    CHECK(identity);
    CHECK(VertexAt(*model, glm::vec3(0.0f, 2.0f, 0.0f)) >= 0);
    CHECK(Near(model->BoundsMin(), glm::vec3(0.0f)) && Near(model->BoundsMax(), glm::vec3(1.0f, 2.0f, 0.0f)));
    glm::vec3 lo, hi;
    model->PosedBounds(lo, hi);
    CHECK(Near(lo, model->BoundsMin()) && Near(hi, model->BoundsMax()));
    std::vector<LocalTRS> bindPose;
    model->BindLocalPose(bindPose);
    CHECK((int)bindPose.size() == model->NodeCount() && Near(bindPose[(size_t)armNode].T, glm::vec3(0.0f, 1.0f, 0.0f)));
}

void TestPosedPalette() {
    CacheBypass bypass;
    const auto model = Model::ImportDeferred(SkinnedFile().string(), ModelImportSettings{});
    if (!model || !model->IsSkinned()) { CHECK(false); return; }
    const int armNode = model->NodeIndex("upperarm_l"), arm = model->BoneId("upperarm_l");
    const std::uint64_t v0 = model->PoseVersion();
    // upperarm_l turned 90 degrees about Z at its pivot (0,1,0).
    LocalTRS local = model->LocalPose()[(size_t)armNode];
    local.R = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    CHECK(model->SetNodeLocal(armNode, local));
    CHECK(model->PoseVersion() > v0);
    const glm::mat4 expected = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f)) * glm::mat4_cast(local.R) *
                               glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, -1.0f, 0.0f));
    CHECK(Near(model->SkinPalette()[(size_t)arm], expected));
    CHECK(Near(model->SkinPalette()[(size_t)model->BoneId("root")], glm::mat4(1.0f)));
    const std::vector<glm::vec3> posed = Posed(*model);
    const int tip = VertexAt(*model, glm::vec3(0.0f, 2.0f, 0.0f)), half = VertexAt(*model, glm::vec3(1.0f, 2.0f, 0.0f));
    const int foot = VertexAt(*model, glm::vec3(1.0f, 0.0f, 0.0f));
    CHECK(tip >= 0 && half >= 0 && foot >= 0);
    if (tip < 0 || half < 0 || foot < 0) return;
    CHECK(Near(posed[(size_t)tip], glm::vec3(-1.0f, 1.0f, 0.0f)));  // fully on the arm: turned about the pivot
    CHECK(Near(posed[(size_t)half], glm::vec3(0.0f, 2.0f, 0.0f)));  // half: (1,2,0) and (-1,2,0) averaged
    CHECK(Near(posed[(size_t)foot], glm::vec3(1.0f, 0.0f, 0.0f)));  // on root: unmoved
    // The socket: the bone's frame in model space.
    glm::mat4 socket;
    CHECK(model->NodeTransform("upperarm_l", socket));
    CHECK(Near(glm::vec3(socket[3]), glm::vec3(0.0f, 1.0f, 0.0f)));
    CHECK(Near(glm::vec3(socket * glm::vec4(1.0f, 0.0f, 0.0f, 0.0f)), glm::vec3(0.0f, 1.0f, 0.0f))); // its X now points up
    CHECK(!model->NodeTransform("no_such_bone", socket));
    // Posed bounds hold every posed vertex.
    glm::vec3 lo, hi;
    model->PosedBounds(lo, hi);
    bool inside = true;
    for (const glm::vec3& p : posed) inside = inside && glm::all(glm::lessThanEqual(lo, p)) && glm::all(glm::lessThanEqual(p, hi));
    CHECK(inside && lo.x <= -1.0f);
    // A whole pose through SetLocalPose, then back to the bind pose.
    std::vector<LocalTRS> pose = model->LocalPose();
    pose[(size_t)armNode].R = glm::angleAxis(glm::radians(-90.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    model->SetLocalPose(pose);
    CHECK(Near(Posed(*model)[(size_t)tip], glm::vec3(1.0f, 1.0f, 0.0f)));
    model->SetLocalPose(std::vector<LocalTRS>(1)); // wrong size: ignored
    CHECK(Near(Posed(*model)[(size_t)tip], glm::vec3(1.0f, 1.0f, 0.0f)));
    model->ResetPose();
    CHECK(Near(Posed(*model)[(size_t)tip], glm::vec3(0.0f, 2.0f, 0.0f)));
    // Each placed instance has its own pose.
    const auto other = model->CreateInstance();
    CHECK(model->SetNodeLocal(armNode, local));
    CHECK(Near(Posed(*other)[(size_t)tip], glm::vec3(0.0f, 2.0f, 0.0f)));
    CHECK(Near(Posed(*model)[(size_t)tip], glm::vec3(-1.0f, 1.0f, 0.0f)));
}

// The pose the animation runtime hands over with its own forward kinematics (SetLocalPose's second argument) gives the
// palette and sockets a model computing them itself would; a later edit to one node re-evaluates only from that node on
// and still matches a full evaluation of the same pose.
void TestPoseFromRuntimeFk() {
    CacheBypass bypass;
    const auto model = Model::ImportDeferred(SkinnedFile().string(), ModelImportSettings{});
    if (!model || !model->IsSkinned()) { CHECK(false); return; }
    const auto computed = model->CreateInstance(), edited = model->CreateInstance(), full = model->CreateInstance();
    const int armNode = model->NodeIndex("upperarm_l"), rootNode = model->NodeIndex("root");
    const Anim::Skeleton skel = model->MakeSkeleton();
    CHECK(skel.Count() == model->NodeCount() && skel.Find("upperarm_l") == armNode);
    std::vector<LocalTRS> pose = model->LocalPose();
    pose[(size_t)armNode].R = glm::angleAxis(glm::radians(50.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    pose[(size_t)armNode].T += glm::vec3(0.1f, 0.0f, 0.0f);
    std::vector<glm::mat4> fk;
    Anim::LocalToModel(skel, pose, fk);
    model->SetLocalPose(pose, &fk); // the runtime's FK, taken as is
    computed->SetLocalPose(pose);   // its own
    CHECK(model->SkinPalette() == computed->SkinPalette());
    for (int n = 0; n < model->NodeCount(); ++n) {
        glm::mat4 a, b;
        CHECK(model->NodeModelTransform(n, a) && computed->NodeModelTransform(n, b) && a == b);
    }
    // A wrong-sized FK is ignored (the model computes its own).
    std::vector<glm::mat4> shortFk(fk.begin(), fk.end() - 1);
    edited->SetLocalPose(pose, &shortFk);
    CHECK(edited->SkinPalette() == computed->SkinPalette());
    // One node edited after the palette was read: partial re-evaluation = a full one.
    LocalTRS turned = pose[(size_t)armNode];
    turned.R = glm::angleAxis(glm::radians(-70.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    CHECK(edited->SetNodeLocal(armNode, turned));
    std::vector<LocalTRS> pose2 = pose;
    pose2[(size_t)armNode] = turned;
    full->SetLocalPose(pose2);
    CHECK(edited->SkinPalette() == full->SkinPalette());
    // ... and an edit to the root (every node after it) read as a socket first, then as a palette.
    LocalTRS moved = pose2[(size_t)rootNode];
    moved.T += glm::vec3(0.0f, 0.5f, 0.0f);
    CHECK(edited->SetNodeLocal(rootNode, moved));
    glm::mat4 socket;
    CHECK(edited->NodeModelTransform(armNode, socket));
    pose2[(size_t)rootNode] = moved;
    full->SetLocalPose(pose2);
    CHECK(edited->SkinPalette() == full->SkinPalette());
    glm::mat4 fullSocket;
    CHECK(full->NodeModelTransform(armNode, fullSocket) && socket == fullSocket);
    // Back to the bind pose, then one node: the palette (cleared by the reset) is built whole.
    edited->ResetPose();
    CHECK(edited->SetNodeLocal(armNode, turned));
    full->ResetPose();
    pose2 = full->LocalPose();
    pose2[(size_t)armNode] = turned;
    full->SetLocalPose(pose2);
    CHECK(edited->SkinPalette() == full->SkinPalette());
}

// RootNodeInModelSpace: a model whose root carries a frame (here the Z-up correction) poses in the frame its vertices
// were baked in - the posed shape is the root-less one's, turned by that frame.
void TestRootNodeInModelSpace() {
    CacheBypass bypass;
    const std::string file = SkinnedFile().string();
    ModelImportSettings zUp;
    zUp.SourceUpAxis = ModelImportSettings::UpAxis::Z;
    const auto plain = Model::ImportDeferred(file, ModelImportSettings{});
    const auto turned = Model::ImportDeferred(file, zUp);
    if (!plain || !turned || !plain->IsSkinned() || !turned->IsSkinned()) { CHECK(false); return; }
    const glm::mat4 fix = Model::AxisCorrection(2, 1, 1, -1);
    bool identity = true;
    for (const glm::mat4& m : turned->SkinPalette()) identity = identity && Near(m, glm::mat4(1.0f));
    CHECK(identity); // still the identity at bind
    for (const auto& m : {plain, turned}) {
        const int n = m->NodeIndex("upperarm_l");
        LocalTRS l = m->LocalPose()[(size_t)n];
        l.R = glm::angleAxis(glm::radians(60.0f), glm::normalize(glm::vec3(0.3f, 0.2f, 1.0f)));
        m->SetNodeLocal(n, l);
    }
    const std::vector<glm::vec3> a = Posed(*plain), b = Posed(*turned);
    bool matches = a.size() == b.size() && !a.empty();
    for (size_t i = 0; matches && i < a.size(); ++i) {
        // The same vertex in both (the turned one's bind position is the plain one's, turned).
        const glm::vec3 bindA = plain->Mesh(0).LocalPositions()[i];
        const int j = VertexAt(*turned, glm::vec3(fix * glm::vec4(bindA, 1.0f)));
        matches = j >= 0 && Near(b[(size_t)j], glm::vec3(fix * glm::vec4(a[i], 1.0f)));
    }
    CHECK(matches);
    // The socket follows the same frame.
    glm::mat4 sa, sb;
    CHECK(plain->NodeTransform("upperarm_l", sa) && turned->NodeTransform("upperarm_l", sb));
    CHECK(Near(sb, fix * sa));
}

void TestSkeletonImportOff() {
    CacheBypass bypass;
    ModelImportSettings off;
    off.ImportSkeleton = false;
    const auto model = Model::ImportDeferred(SkinnedFile().string(), off);
    CHECK(model && model->MeshCount() == 1);
    if (!model || model->MeshCount() != 1) return;
    CHECK(!model->IsSkinned() && model->BoneCount() == 0 && model->NodeCount() == 0);
    CHECK(!model->Mesh(0).Skinned());
    CHECK(model->SkinPalette().empty() && model->PoseVersion() == 0);
    CHECK(VertexAt(*model, glm::vec3(0.0f, 2.0f, 0.0f)) >= 0); // the bind pose, as a static mesh
    CHECK(ModelCache::HashSettings(off) != ModelCache::HashSettings(ModelImportSettings{}));
    ModelImportSettings rootOff;
    rootOff.RootNodeInModelSpace = false;
    CHECK(ModelCache::HashSettings(rootOff) != ModelCache::HashSettings(ModelImportSettings{}));
}

void TestCameraHideMask() {
    CacheBypass bypass;
    const auto model = Model::ImportDeferred(SkinnedFile().string(), ModelImportSettings{});
    if (!model || !model->IsSkinned()) { CHECK(false); return; }
    CHECK(!model->HasCameraHiddenBones());
    model->SetCameraHiddenBones({"no_such_bone"});
    CHECK(!model->HasCameraHiddenBones());
    model->SetCameraHiddenBones({"upperarm_l"});
    CHECK(model->HasCameraHiddenBones());
    model->SetCameraHiddenBones({});
    CHECK(!model->HasCameraHiddenBones());
    model->SetCameraHiddenBones({"root"}, false);
    CHECK(model->HasCameraHiddenBones());
    // Shadow passes keep every bone (the scope is what the draws read).
    CHECK(!Model::DrawingShadowCasters());
    {
        const Model::ShadowCasterScope scope;
        CHECK(Model::DrawingShadowCasters());
        {
            const Model::ShadowCasterScope nested;
            CHECK(Model::DrawingShadowCasters());
        }
        CHECK(Model::DrawingShadowCasters());
    }
    CHECK(!Model::DrawingShadowCasters());
    // The skeleton overlay's lines: one per bone below the root's frame nodes, at the posed joints.
    std::vector<std::pair<glm::vec3, glm::vec3>> lines;
    model->SkeletonLines(glm::mat4(1.0f), lines);
    bool armLine = false;
    for (const auto& [a, b] : lines) armLine = armLine || Near(b, glm::vec3(0.0f, 1.0f, 0.0f));
    CHECK(armLine);
    CHECK(Model::SkeletonOverlays() == 0);
    model->SetShowSkeleton(true);
    CHECK(Model::SkeletonOverlays() == 1);
    model->SetShowSkeleton(false);
    CHECK(Model::SkeletonOverlays() == 0);
}

// The cooked model cache keeps the skeleton: a cache read poses exactly as a fresh import.
void TestSkinnedCacheRoundTrip() {
    const std::filesystem::path dir = UnitTestSupport::TempDir("skin_cache");
    ModelCache::SetDirectoryForTests((dir / "Library").string());
    ModelCache::Clear();
    struct Restore { ~Restore() { ModelCache::SetBypass(false); ModelCache::SetDirectoryForTests(""); } } restore;
    const std::filesystem::path file = dir / "arm.glb";
    WriteSkinnedGlb(file);
    const ModelImportSettings settings;
    ModelCache::SetBypass(true);
    const auto fresh = Model::ImportDeferred(file.string(), settings);
    ModelCache::SetBypass(false);
    const auto cooked = Model::ImportDeferred(file.string(), settings);
    const ModelCache::Stats before = ModelCache::GetStats();
    const auto read = Model::ImportDeferred(file.string(), settings);
    CHECK(ModelCache::GetStats().Hits == before.Hits + 1);
    CHECK(fresh && cooked && read);
    if (!fresh || !cooked || !read) return;
    CHECK(cooked->ImportDigest() == fresh->ImportDigest());
    CHECK(read->ImportDigest() == fresh->ImportDigest());
    CHECK(read->IsSkinned() && read->BoneCount() == fresh->BoneCount() && read->NodeCount() == fresh->NodeCount());
    CHECK(read->BoneId("upperarm_l") == fresh->BoneId("upperarm_l"));
    for (const auto& m : {fresh, read}) {
        const int n = m->NodeIndex("upperarm_l");
        LocalTRS l = m->LocalPose()[(size_t)n];
        l.R = glm::angleAxis(glm::radians(45.0f), glm::vec3(0.0f, 0.0f, 1.0f));
        m->SetNodeLocal(n, l);
    }
    const auto a = Posed(*fresh), b = Posed(*read);
    bool same = a.size() == b.size();
    for (size_t i = 0; same && i < a.size(); ++i) same = Near(a[i], b[i], 1e-6f);
    CHECK(same);
}

} // namespace

void RegisterSkinningTests(UnitTestSupport::TestList& tests) {
    tests.emplace_back("Skinning: LocalTRS to a matrix and back", TestLocalTrsRoundTrip);
    tests.emplace_back("Skinning: AffineMul / AffineInverse match glm", TestAffineHelpers);
    tests.emplace_back("Skinning: LocalTRS blend (lerp, shortest-arc slerp)", TestLocalTrsBlend);
    tests.emplace_back("Skinning: clip channel sampling, fast paths equal the search", TestChannelSampling);
    tests.emplace_back("Skinning: clip time wraps (loop, ping-pong, clamp)", TestClipWrap);
    tests.emplace_back("Skinning: a static vertex stays 64 bytes, the skin its own stream", TestStaticVertexUnchanged);
    tests.emplace_back("Skinning: skinned glTF import (bones, weights, bone map, identity bind palette)", TestSkinnedImport);
    tests.emplace_back("Skinning: a posed bone's palette, vertices, socket and bounds", TestPosedPalette);
    tests.emplace_back("Skinning: a pose from the runtime's FK, and a one-node edit, match a full evaluation", TestPoseFromRuntimeFk);
    tests.emplace_back("Skinning: Root Node In Model Space poses in the vertices' frame", TestRootNodeInModelSpace);
    tests.emplace_back("Skinning: Import Skeleton off imports the bind pose static", TestSkeletonImportOff);
    tests.emplace_back("Skinning: camera hide mask, shadow scope, skeleton overlay", TestCameraHideMask);
    tests.emplace_back("Skinning: the model cache keeps the skeleton", TestSkinnedCacheRoundTrip);
}
