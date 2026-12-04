#include "App/CliTools.h"

#include "App/ImpostorBake.h"
#include "App/LaunchOptions.h"

#include "CrashHandler.h"
#include "Core/Paths.h"
#include "Game/MotionMatching/MotionBake.h"
#include "AssetDatabase.h"
#include "LayerRegistry.h"
#include "ProjectSettings.h"
#include "ShaderLibrary.h"
#include "Tests/UnitTests.h"

void InitProjectForTool(const char* argv0) {
    EnginePaths::Init(argv0);
    LayerRegistry::Load();
    AssetDatabase::ScanProject();
    ProjectSettings::Load();
    ShaderLibrary::Init(EnginePaths::Resolve("assets/shaders")); // materials resolve engine:// shader refs
}

int RunEarlyCliTool(const LaunchOptions& opt, const char* argv0) {
    switch (opt.mode) {
        // #173 - pure C++ tests, run before any window / GL / PhysX exists so they work on a GPU-less CI
        // runner. Exit code = failed checks (0 = pass).
        case LaunchMode::UnitTests:
            CrashHandler::SetInteractive(false);
            EnginePaths::Init(argv0); // shipped assets (fonts, shaders) resolve next to the exe, not the cwd
            return RunUnitTests(opt.unitTestsFilter.empty() ? nullptr : opt.unitTestsFilter.c_str()) == 0 ? 0 : 1;
        case LaunchMode::BakeImpostors:
            CrashHandler::SetInteractive(false);
            return BakeImpostors(opt.inputs, opt.outPath, opt.bakeMatch, argv0);
        // The motion matching bake (CPU only: the takes' clip-only imports, no GL).
        case LaunchMode::BakeMotion:
            CrashHandler::SetInteractive(false);
            EnginePaths::Init(argv0); // ProjectPaths (the .mmconfig's paths) finds project/ from the exe
            return MotionBake::Run(opt.bakeMotionConfig, opt.bakeMatch, opt.outPath);
        default: return -1;
    }
}
