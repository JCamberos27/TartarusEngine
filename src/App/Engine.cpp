#include "App/Engine.h"

#include "AssetDatabase.h"
#include "AudioEngine.h"
#include "Bindless.h"
#include "GLDebug.h"
#include "FrameUniforms.h"
#include "GpuScene.h"
#include "Input.h"
#include "Log.h"
#include "MaterialTable.h"
#include "Core/Paths.h"
#include "PhysicsWorld.h"
#include "Renderer.h"
#include "ShaderLibrary.h"
#include "ThumbnailCache.h"

Engine::GraphicsInit::GraphicsInit(Window& window) {
    GLDebug::Init(); // the GL context and loader are live now; a no-op unless enabled
    Bindless::Init();
    Input::Init(window.Handle());
}

// Everything above the Engine (the renderer, the assets) has released its textures by now; the context is still current.
Engine::GraphicsInit::~GraphicsInit() { Bindless::Shutdown(); }

Engine::PhysicsCore::~PhysicsCore() { PhysicsWorld::Shutdown(); }

Engine::Audio::Audio() { AudioEngine::Init(); }
Engine::Audio::~Audio() { AudioEngine::Shutdown(); }

Engine::Shaders::Shaders() {
    ShaderLibrary::Init(EnginePaths::Resolve("assets/shaders"));
    GpuScene::InitSlotStateSupport(); // before any model program compiles: may add _NO_SLOT_STATE
    MaterialTable::Init(); // likewise: may add _MATERIAL_TABLE_AVAILABLE
    FrameUniforms::Init(); // likewise: may add _FRAME_UBO_AVAILABLE
}

Engine::Shaders::~Shaders() {
    FrameUniforms::Shutdown();
    MaterialTable::Shutdown();
}

Engine::Engine(const EngineOptions& options)
    : m_Window(options.Width, options.Height, options.Title), m_Graphics(m_Window), m_Renderer(std::make_unique<Renderer>()) {}

Engine::~Engine() = default;

ProcessGuard::~ProcessGuard() {
    AssetDatabase::ShutdownScan();
    ThumbnailCache::Shutdown();
    Log::Flush();
}
