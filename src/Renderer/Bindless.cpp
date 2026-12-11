#include "Bindless.h"

#include "Core/Env.h"
#include "Log.h"
#include "gl.h"

#include <cstring>
#include <deque>
#include <unordered_map>

namespace Bindless {
namespace {
struct Retiring {
    unsigned Texture = 0;
    std::uint64_t Handle = 0;
    std::uint64_t DeleteAt = 0; // g_Frame
};
bool g_Probed = false;
bool g_Supported = false;
const char* g_Status = "not probed";
std::unordered_map<unsigned, std::uint64_t> g_Handles; // GL name -> resident handle
std::deque<Retiring> g_Retiring;
std::uint64_t g_Frame = 0;

bool ExtensionListed(const char* name) {
    GLint n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; ++i) {
        const char* e = (const char*)glGetStringi(GL_EXTENSIONS, (GLuint)i);
        if (e && std::strcmp(e, name) == 0) return true;
    }
    return false;
}

void Drop(unsigned texture, std::uint64_t handle) {
    if (handle && glIsTextureHandleResidentARB(handle)) glMakeTextureHandleNonResidentARB(handle);
    glDeleteTextures(1, &texture);
}
} // namespace

void Init() {
    if (g_Probed) return;
    g_Probed = true;
    if (Env::Flag(Env::Var::NoBindless)) g_Status = "off (TARTARUS_NO_BINDLESS)";
    else if (!ExtensionListed("GL_ARB_bindless_texture")) g_Status = "no GL_ARB_bindless_texture";
    else if (!glGetTextureHandleARB || !glMakeTextureHandleResidentARB || !glMakeTextureHandleNonResidentARB ||
             !glIsTextureHandleResidentARB)
        g_Status = "GL_ARB_bindless_texture listed without its entry points";
    else {
        g_Supported = true;
        g_Status = "";
        // Proven on this driver before anything relies on it: a 1x1 texture's handle made resident, then retired.
        unsigned probe = 0;
        glCreateTextures(GL_TEXTURE_2D, 1, &probe);
        glTextureStorage2D(probe, 1, GL_RGBA8, 1, 1);
        const std::uint64_t handle = HandleFor(probe);
        if (!handle || !glIsTextureHandleResidentARB(handle)) {
            g_Supported = false;
            g_Status = "a handle could not be made resident";
            if (handle) g_Handles.erase(probe);
            glDeleteTextures(1, &probe);
        } else {
            Retire(probe);
        }
    }
    Log::Info(std::string("Bindless textures: ") + (g_Supported ? "yes" : g_Status));
}

bool Supported() { return g_Supported; }
const char* Status() { return g_Status; }

std::uint64_t HandleFor(unsigned texture) {
    if (!g_Supported || !texture) return 0;
    const auto it = g_Handles.find(texture);
    if (it != g_Handles.end()) return it->second;
    const std::uint64_t handle = glGetTextureHandleARB(texture);
    if (!handle) return 0; // an incomplete texture has none (GL_INVALID_OPERATION): the caller keeps its fallback
    glMakeTextureHandleResidentARB(handle);
    g_Handles.emplace(texture, handle);
    return handle;
}

bool HasHandle(unsigned texture) { return texture && g_Handles.count(texture) != 0; }

void Retire(unsigned& texture) {
    if (!texture) return;
    const auto it = g_Handles.find(texture);
    if (it == g_Handles.end()) {
        glDeleteTextures(1, &texture);
    } else {
        g_Retiring.push_back({texture, it->second, g_Frame + kRetireFrames});
        g_Handles.erase(it);
    }
    texture = 0;
}

void EndFrame() {
    ++g_Frame;
    while (!g_Retiring.empty() && g_Retiring.front().DeleteAt <= g_Frame) {
        Drop(g_Retiring.front().Texture, g_Retiring.front().Handle);
        g_Retiring.pop_front();
    }
}

void Shutdown() {
    for (const Retiring& r : g_Retiring) Drop(r.Texture, r.Handle);
    g_Retiring.clear();
    for (const auto& [texture, handle] : g_Handles)
        if (glIsTextureHandleResidentARB(handle)) glMakeTextureHandleNonResidentARB(handle);
    g_Handles.clear();
}

Stats GetStats() { return Stats{(int)g_Handles.size(), (int)g_Retiring.size()}; }

} // namespace Bindless
