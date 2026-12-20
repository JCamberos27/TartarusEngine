// #173 - headless unit tests: `TartarusEngine.exe --unit-tests`.
//
// The runner: every topic registers its tests from its own UnitTests_<Topic>.cpp (declared in
// UnitTestSupport.h); this file holds the CHECK counters, the private temp folder and the run loop.
// Runs before any window, GL context or audio device exists, so it works on a CI runner with no GPU.
// Each CHECK prints on failure; the run returns the number of failed checks (0 = pass).
//
// Deliberately no test framework dependency: a CHECK macro and a list of functions is all this
// needs, and it keeps the engine's third-party surface unchanged.
#include "Core/Env.h"
#include "UnitTests.h"
#include "UnitTestSupport.h"

#include "Components.h"
#include "ComponentRegistry.h"
#include "Renderer.h"
#include "World.h"


#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <set>
#include <string>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h> // GetEnvironmentVariableW / GetCurrentProcessId: the run's private temp folder

namespace UnitTestSupport {

int g_Failures = 0;
int g_Checks = 0;
const char* g_CurrentTest = "";
std::string g_SkipReason;

} // namespace UnitTestSupport

using UnitTestSupport::g_Checks;
using UnitTestSupport::g_CurrentTest;
using UnitTestSupport::g_Failures;

namespace {

// Every test writes under temp_directory_path(), and several runs can go at once (worktrees, CI-style queues): two runs
// sharing %TEMP% wiped each other's fixture folders mid-test (the watcher and asset-identity tests failed "under load").
// Each run gets its own folder under the user's temp folder, removed when the run ends.
struct PrivateTempDir {
    std::filesystem::path Dir;
    std::wstring OldTmp, OldTemp;
    bool HadTmp = false, HadTemp = false;
    static bool Get(const wchar_t* name, std::wstring& out) {
        const DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
        if (n == 0) return false;
        out.resize(n);
        out.resize(GetEnvironmentVariableW(name, out.data(), n));
        return true;
    }
    PrivateTempDir() {
        std::error_code ec;
        Dir = std::filesystem::temp_directory_path(ec) / ("TartarusUnitTests-" + std::to_string(GetCurrentProcessId()));
        std::filesystem::remove_all(Dir, ec);
        if (!std::filesystem::create_directories(Dir, ec) || ec) { Dir.clear(); return; }
        HadTmp = Get(L"TMP", OldTmp);
        HadTemp = Get(L"TEMP", OldTemp);
        SetEnvironmentVariableW(L"TMP", Dir.wstring().c_str());
        SetEnvironmentVariableW(L"TEMP", Dir.wstring().c_str());
    }
    ~PrivateTempDir() {
        if (Dir.empty()) return;
        SetEnvironmentVariableW(L"TMP", HadTmp ? OldTmp.c_str() : nullptr);
        SetEnvironmentVariableW(L"TEMP", HadTemp ? OldTemp.c_str() : nullptr);
        std::error_code ec;
        std::filesystem::remove_all(Dir, ec);
    }
    PrivateTempDir(const PrivateTempDir&) = delete;
    PrivateTempDir& operator=(const PrivateTempDir&) = delete;
};
} // namespace

void UnitTestSupport::EnsureEngineComponents() {
    if (ComponentRegistry::All().empty()) ComponentRegistry::RegisterEngineComponents();
}

int RunUnitTests(const char* filter) {
    const PrivateTempDir privateTemp;
    Renderer renderer; // the context the gathers, the GPU scene mirror and the effect queue run on: no GL until a pass draws
    UnitTestSupport::TestList tests;
    RegisterLaunchOptionsTests(tests);
    RegisterEditorTests(tests);
    RegisterUndoCommandTests(tests);
    RegisterRenderTests(tests); // UnitTests_Render.cpp
    RegisterVoxelGITests(tests); // UnitTests_VoxelGI.cpp
    RegisterGrassTests(tests); // UnitTests_Grass.cpp
    RegisterTerrainTests(tests); // UnitTests_Terrain.cpp
    RegisterOpenableTests(tests); // UnitTests_Openable.cpp
    RegisterLightSwitchTests(tests); // UnitTests_LightSwitch.cpp
    RegisterAmmoBoxTests(tests); // UnitTests_AmmoBox.cpp
    RegisterCharacterMoverTests(tests); // UnitTests_CharacterMover.cpp
    RegisterPlayerCameraTests(tests); // UnitTests_PlayerCamera.cpp
    RegisterEngineTests(tests);
    RegisterGameplayTests(tests);
    RegisterDecalRenderTests(tests); // UnitTests_DecalRender.cpp
    RegisterDecalAssetTests(tests); // UnitTests_DecalAssets.cpp
    RegisterGizmoIconTests(tests); // UnitTests_GizmoIcons.cpp
    RegisterAssetLibraryTests(tests); // UnitTests_AssetLibrary.cpp
    RegisterSkinningTests(tests); // UnitTests_Skinning.cpp
    RegisterAnimRuntimeTests(tests); // UnitTests_AnimRuntime.cpp
    RegisterAssetsTests(tests); // UnitTests_Assets.cpp
    RegisterSceneMigrationTests(tests); // UnitTests_SceneMigration.cpp
    RegisterAnimBakeTests(tests); // UnitTests_AnimBake.cpp
    RegisterLocomotionTests(tests); // UnitTests_Locomotion.cpp
    RegisterAudioTests(tests); // UnitTests_Audio.cpp
    RegisterCoreTests(tests); // UnitTests_Core.cpp
    RegisterWeaponsTests(tests); // UnitTests_Weapons.cpp
    RegisterRifleTests(tests); // UnitTests_Rifle.cpp
    RegisterShotgunTests(tests); // UnitTests_Shotgun.cpp
    RegisterGunFeelTests(tests); // UnitTests_GunFeel.cpp
    {
        std::set<std::string> names;
        for (const auto& t : tests)
            if (!names.insert(t.first).second) {
                std::cout << "[UnitTest] FAIL two tests are both named \"" << t.first << "\"\n";
                ++g_Failures;
            }
    }
    int ran = 0, skipped = 0;
    const bool requireAssets = Env::Flag(Env::Var::RequireAssets);
    for (const auto& [name, fn] : tests) {
        if(filter && std::string(name).find(filter)==std::string::npos) continue;
        ++ran;
        g_CurrentTest = name;
        // Named before it runs, with both streams flushed (tests and the engine also print through printf and the
        // log), so a test that hangs until a CI timeout is the last line in the log.
        std::cout << "[UnitTest] RUN  " << name << std::endl;
        std::fflush(stdout);
        UnitTestSupport::g_SkipReason.clear();
        const int before = g_Failures, checksBefore = g_Checks;
        const auto started = std::chrono::steady_clock::now();
        try {
            fn();
        } catch (const std::exception& e) {
            ++g_Failures;
            std::cout << "[UnitTest] FAIL " << name << ": threw " << e.what() << "\n";
        } catch (...) {
            ++g_Failures;
            std::cout << "[UnitTest] FAIL " << name << ": threw a non-std exception\n";
        }
        const std::string& skip = UnitTestSupport::g_SkipReason;
        const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
        const std::string took = " (" + std::to_string(ms) + " ms)";
        if (g_Failures != before) std::cout << "[UnitTest] FAIL " << name << took << "\n";
        else if (!skip.empty() && requireAssets) { ++g_Failures; std::cout << "[UnitTest] FAIL " << name << ": skipped with TARTARUS_REQUIRE_ASSETS set: " << skip << took << "\n"; }
        else if (!skip.empty() && g_Checks == checksBefore) { ++skipped; std::cout << "[UnitTest] SKIP " << name << ": " << skip << took << "\n"; }
        else if (!skip.empty()) std::cout << "[UnitTest] PASS " << name << " (partly skipped: " << skip << ")" << took << "\n";
        else std::cout << "[UnitTest] PASS " << name << took << "\n";
        std::cout.flush();
        std::fflush(stdout);
    }
    // A filter that matches nothing is a typo, not a pass.
    if (filter && ran == 0) {
        std::cout << "[UnitTest] FAIL no test name contains \"" << filter << "\"\n";
        ++g_Failures;
    }
    std::cout << "[UnitTest] " << g_Checks << " checks, " << g_Failures << " failure(s), " << ran << " test(s) run, " << skipped
              << " skipped\n";
    std::cout.flush();
    return g_Failures;
}
