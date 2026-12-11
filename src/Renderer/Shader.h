#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <glm/glm.hpp>

class Shader {
public:
    // debugName (optional): tags the linked GL program via glObjectLabel and, when GL debug
    // output is active, logs "program <id> = <name>" at link time — so a driver KHR_debug
    // message that only names a bare program number (e.g. 131218 "vertex shader in program 12
    // is being recompiled") can be mapped back to a concrete shader (audit GL-102 / #367).
    Shader(const std::string& vertexSrc, const std::string& fragmentSrc, const char* debugName = nullptr);
    // Compute-only program (single GL_COMPUTE_SHADER stage) — clustered light culling (#120).
    explicit Shader(const std::string& computeSrc, const char* debugName = nullptr);
    ~Shader();

    // Owns a raw GL program name that ~Shader() glDeleteProgram's, so a copy or move would
    // double-free it (Framebuffer is = delete for the identical reason). Nothing copies a
    // Shader today — ShaderAsset holds it by unique_ptr — but make the mistake a compile error.
    Shader(const Shader&) = delete;
    Shader& operator=(const Shader&) = delete;
    Shader(Shader&&) = delete;
    Shader& operator=(Shader&&) = delete;

    void Bind() const;

    // The raw GL program name. Used as half the key for the material-bind dedup (#192) — a
    // cached "this material is already bound" is only valid while the same program is current.
    unsigned int Program() const { return m_Program; }
    // Unique to this linked program for the life of the process (a GL program name is reused after a delete): a
    // cache of its uniform locations kept outside it is keyed by this.
    std::uint64_t Serial() const { return m_Serial; }
    // Whether the instanced draw path may use this program: its vertex stage reads the per-instance transforms
    // (uInstanced, InstanceBatch.h) and nothing else reads uModel. Set by whoever builds it; off by default.
    bool Instancing() const { return m_Instancing; }
    void SetInstancing(bool on) { m_Instancing = on; }
    // Whether the stages declare the per-frame / per-view uniform blocks (FrameBlock.glsl: the model programs, when
    // FrameUniforms is on). A program with both gets the whole frame state from them; its uniforms of those names do not
    // exist. One with a single stage (an engine vertex stage under a project fragment stage) still needs the uniforms.
    bool HasFrameBlock() const { return m_FrameBlockStages != 0; }
    bool FrameBlockOnly() const { return m_FrameBlockStages == 3; }

    // Dispatches this (compute) program over an x*y*z grid of work groups.
    void DispatchCompute(unsigned int groupsX, unsigned int groupsY, unsigned int groupsZ) const;

    void SetMat4(std::string_view name, const glm::mat4& m) const;
    void SetVec2(std::string_view name, const glm::vec2& v) const;
    void SetVec3(std::string_view name, const glm::vec3& v) const;
    void SetVec4(std::string_view name, const glm::vec4& v) const;
    void SetFloat(std::string_view name, float v) const;
    void SetInt(std::string_view name, int v) const;
    // Uploads `count` consecutive matrices in one driver call — e.g. `SetMat4Array("uShadowMatrices[0]",
    // n, mats)` for a whole GLSL `uniform mat4` array, instead of n separate SetMat4 calls.
    void SetMat4Array(std::string_view name, int count, const glm::mat4* data) const;
    // Same, for `uniform vec3[]` / `uniform float[]` — `data` must point at `count` contiguous
    // elements. One name lookup + one glUniform{3,1}fv instead of a per-index string-built loop
    // (audit PERF-102: the spot/point shadow uniform uploads in the scene pass).
    void SetVec3Array(std::string_view name, int count, const glm::vec3* data) const;
    void SetFloatArray(std::string_view name, int count, const float* data) const;
    void SetIntArray(std::string_view name, int count, const int* data) const;

    // Re-reads vertFile and fragFile via ShaderLibrary, recompiles and relinks the program in
    // place, and clears the uniform location cache. Throws on compile/link failure (the old
    // program remains bound and valid in that case).
    void Reload(const std::string& vertFile, const std::string& fragFile);

    // Resolves (and caches) a uniform's location by name — call this ONCE outside a hot loop,
    // then use the int-location overloads below inside it. Avoids re-constructing and re-hashing
    // the name string on every iteration (#194: per-caster shadow loops, main draw loop).
    int Loc(std::string_view name) const;
    void SetMat4(int loc, const glm::mat4& m) const;
    void SetVec2(int loc, const glm::vec2& v) const;
    void SetVec3(int loc, const glm::vec3& v) const;
    void SetVec4(int loc, const glm::vec4& v) const;
    void SetFloat(int loc, float v) const;
    void SetInt(int loc, int v) const;

    // One caller-owned block of pre-resolved locations per program (ModelDraw.cpp's material
    // uniforms), so a hot path that needs dozens of them doesn't look each one up per draw.
    // Dropped on Reload() along with the name cache, since a relink can move every location.
    void* LocationBlock() const { return m_LocationBlock.get(); }
    void SetLocationBlock(std::shared_ptr<void> block) const { m_LocationBlock = std::move(block); }

private:
    unsigned int m_Program = 0;
    std::uint64_t m_Serial = 0;
    static std::uint64_t NextSerial() { static std::uint64_t n = 0; return ++n; }
    bool m_Instancing = false;
    unsigned char m_FrameBlockStages = 0; // bit 0: vertex stage declares ViewBlock, bit 1: fragment stage
    void NoteFrameBlock(const std::string& vertexSrc, const std::string& fragmentSrc);
    unsigned int Compile(unsigned int type, const std::string& src);
    // glGetUniformLocation hashes the name string in the driver on every call — cheap in
    // isolation, but adds up when called every frame for every uniform of every draw. Cached here
    // since a program's uniform locations never change after linking.
    // Keyed by a hash of the name so a lookup never builds a std::string: most call sites pass a
    // literal, and constructing + hashing a heap string per uniform per draw was measurable.
    // The name is kept to confirm a hit, so a (vanishingly rare) hash collision is never wrong.
    struct CachedUniform { std::string Name; int Loc; };
    mutable std::unordered_map<std::uint64_t, CachedUniform> m_UniformCache;
    // In front of that map: a small table indexed by the name's address. Nearly every call passes
    // the same literal each draw, so a hit costs a pointer hash and a short compare of the stored
    // name (which also makes a reused buffer holding a different name a plain miss).
    struct FastUniform { const char* Ptr = nullptr; std::uint32_t Len = 0; int Loc = -1; char Name[40]; };
    // 256 slots, hashed multiplicatively: the model shader's per-draw setters alone pass ~50 distinct
    // literals, and 64 slots on a shift-xor of the address had them evicting each other every draw.
    static constexpr int kFastUniforms = 256;
    mutable FastUniform m_FastUniforms[kFastUniforms];
    int LocSlow(std::string_view name) const;
    // The last value each scalar / vector uniform was given, by location: a draw loop sets the same
    // few dozen per draw, mostly unchanged since the last, and those skip the driver call. Only a
    // write made while this program is bound is remembered; a write while another is bound (it lands
    // on that one) makes that program forget, so no cache ever holds a value GL no longer has.
    struct UniformValue { std::uint32_t Bits[4]; bool Set; };
    mutable std::vector<UniformValue> m_Values;
    mutable std::uint64_t m_ValuesEpoch = 0;
    bool SameValue(int loc, const void* data, int words) const; // true: skip; else remembers it
    void Forget(int loc, int count) const; // an uncached write (a matrix, an array) over these
    mutable std::shared_ptr<void> m_LocationBlock;
};
