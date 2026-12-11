#include "Host/CliTools.h"
#include "Jobs.h"

#include "Tools/AnimBake.h"
#include "App/Engine.h"
#include "App/ImpostorBake.h"
#include "App/LaunchOptions.h"

#include "CrashHandler.h"
#include "Core/Paths.h"
#include "Tests/UnitTests.h"
#include "SceneMigration.h"

#include <iostream>

int RunEarlyCliTool(const LaunchOptions& opt, const char* argv0) {
    switch (opt.mode) {
        // #173 - pure C++ tests, run before any window / GL / PhysX exists so they work on a GPU-less CI
        // runner. Exit code = failed checks (0 = pass).
        case LaunchMode::UnitTests:
            CrashHandler::SetInteractive(false);
            EnginePaths::Init(argv0); // shipped assets (fonts, shaders) resolve next to the exe, not the cwd
            {
                ProcessGuard process; // the tests' scans and thumbnail writes are joined before the exit, not by statics
                Jobs::Guard jobs; // the parallel loops under test run on the workers, as in the engine
                return RunUnitTests(opt.unitTestsFilter.empty() ? nullptr : opt.unitTestsFilter.c_str()) == 0 ? 0 : 1;
            }
        case LaunchMode::BakeImpostors:
            CrashHandler::SetInteractive(false);
            {
                ProcessGuard process;
                Jobs::Guard jobs;
                return BakeImpostors(opt.inputs, opt.outPath, opt.bakeMatch, argv0);
            }
        case LaunchMode::BakeAnims:
            // No window or GL: Assimp imports, the retarget and the analysis run on the CPU.
            CrashHandler::SetInteractive(false);
            EnginePaths::Init(argv0);
            {
                ProcessGuard process;
                Jobs::Guard jobs; // the bake's imports run on the workers
                return AnimBake::Run(opt.bakeAnimsConfig, opt.outPath, opt.bakeMatch, opt.spotCheck, argv0);
            }
        case LaunchMode::UpgradeAssets: {
            // No window or GL: the files are read and rewritten as JSON.
            CrashHandler::SetInteractive(false);
            EnginePaths::Init(argv0);
            const SceneMigration::UpgradeReport r = SceneMigration::UpgradeProject(ProjectPaths::Root(), opt.dryRun);
            std::cout << "upgrade-assets" << (opt.dryRun ? " (dry run)" : "") << ": " << r.Scanned << " scenes and prefabs scanned, "
                      << r.Upgraded << (opt.dryRun ? " would be upgraded, " : " upgraded, ") << r.AlreadyCurrent
                      << " already current, " << r.TooNew << " newer than this build, " << r.Failed << " failed\n" << std::flush;
            return r.Failed == 0 && r.TooNew == 0 ? 0 : 1;
        }
        default: return -1;
    }
}
