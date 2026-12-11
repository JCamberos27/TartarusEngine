#include "App/Engine.h"

#include "AssetDatabase.h"
#include "AudioEngine.h"
#include "GLDebug.h"
#include "GpuScene.h"
#include "Input.h"
#include "Log.h"
#include "Core/Paths.h"
#include "PhysicsWorld.h"
#include "ShaderLibrary.h"
#include "ThumbnailCache.h"

Engine::GraphicsInit::GraphicsInit(Window& window) {
    GLDebug::Init(); // the GL context and loader are live now; a no-op unless enabled
    Input::Init(window.Handle());
}

Engine::PhysicsCore::~PhysicsCore() { PhysicsWorld::Shutdown(); }

Engine::Audio::Audio() { AudioEngine::Init(); }
Engine::Audio::~Audio() { AudioEngine::Shutdown(); }

Engine::Shaders::Shaders() {
    ShaderLibrary::Init(EnginePaths::Resolve("assets/shaders"));
    GpuScene::InitSlotStateSupport(); // before any model program compiles: may add _NO_SLOT_STATE
}

Engine::Engine(const EngineOptions& options)
    : m_Window(options.Width, options.Height, options.Title), m_Graphics(m_Window) {}

Engine::~Engine() = default;

ProcessGuard::~ProcessGuard() {
    AssetDatabase::ShutdownScan();
    ThumbnailCache::Shutdown();
    Log::Flush();
}
