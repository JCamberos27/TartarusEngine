#pragma once

#include "Jobs.h"
#include "Window.h"

#include <memory>
#include <string>

// The engine's services for a session with a window, in the one order every host brings them up: the editor's
// AppSession (Host/Application.cpp) and the game's Session (Player/PlayerSession.cpp) each hold an Engine as their
// first member, and everything they declare after it (the game's audio, the renderer, the world, the editor) is built
// on top and goes down before it. Members are constructed in order and destroyed in reverse:
//
//   1. the job system's workers (Core/Jobs): up before anything runs a parallel loop, down after everything else
//   2. the window, its GL context and the loader
//   3. GL debug output (Debug builds, TARTARUS_GL_DEBUG=1, or GLDebug::ForceEnable before this) and Input
//   4. the PhysX core's teardown (PhysicsWorld::Shutdown): the core comes up lazily, and goes down after every
//      session-level owner of PhysX objects (the world, the player) has released them
//   5. the audio device (AudioEngine): after the PhysX core, down before it, after every voice's owner
//   6. the shader library (ShaderLibrary::Init, GpuScene's slot-state support): before any program compiles
//   7. the renderer context (SceneRender/Renderer.h): the GPU scene, the grass, impostor and effect renderers, the
//      candidate list and the instance rings. No GL of its own until a pass draws, and it frees what it made while the
//      context is still current, first of the services above
//
// What a host needs before the window (EditorSettings, GLDebug::ForceEnable) it does before declaring its Engine.
// The process-wide workers that outlive a session are ProcessGuard's.
class Renderer;

struct EngineOptions {
    int Width = 1280, Height = 720;
    std::string Title = "Tartarus";
};

class Engine {
public:
    explicit Engine(const EngineOptions& options);
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    Window& GetWindow() { return m_Window; }
    Renderer& GetRenderer() { return *m_Renderer; } // also Renderer::Get(), for code with no Engine in reach

private:
    struct GraphicsInit { // GL debug output, the bindless probe, Input; the bindless retire queue drained at the end
        explicit GraphicsInit(Window& window);
        ~GraphicsInit();
    };
    struct PhysicsCore {
        PhysicsCore() = default;
        ~PhysicsCore();
    };
    struct Audio {
        Audio();
        ~Audio();
    };
    struct Shaders { // the shader library, the slot-state and material-table probes; the table's buffer at the end
        Shaders();
        ~Shaders();
    };

    Jobs::Guard m_Jobs;
    Window m_Window;
    GraphicsInit m_Graphics;
    PhysicsCore m_Physics;
    Audio m_Audio;
    Shaders m_Shaders;
    std::unique_ptr<Renderer> m_Renderer;
};

// The process's own teardown, for each host's entry point: declared before anything starts a process-wide worker,
// so that when it goes (as main returns) it joins them while the log, the paths and the CRT are all still up:
// the background asset scan (AssetDatabase::ShutdownScan) and the thumbnail writer (ThumbnailCache::Shutdown), which
// used to be joined by static destructors. Then the log's buffered lines go to the file.
struct ProcessGuard {
    ProcessGuard() = default;
    ~ProcessGuard();
    ProcessGuard(const ProcessGuard&) = delete;
    ProcessGuard& operator=(const ProcessGuard&) = delete;
};
