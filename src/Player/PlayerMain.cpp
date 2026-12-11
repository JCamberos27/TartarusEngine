// TartarusGame.exe: the game without the editor. Built from the runtime (App and every module below it) and this
// folder alone; tools/check_layering.py keeps the editor, the test harnesses and Host out of it.
#include "Player/PlayerSession.h"

#include "App/Engine.h"
#include "AssetDatabase.h"
#include "Core/Paths.h"
#include "Core/Profiler.h"
#include "CrashHandler.h"
#include "Log.h"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h> // DWORD

// The discrete GPU on a multi-adapter machine (see main.cpp).
extern "C" {
    __declspec(dllexport) DWORD NvOptimusEnablement = 1;
    __declspec(dllexport) int   AmdPowerXpressRequestHighPerformance = 1;
}

namespace {
const char* kUsage =
    "TartarusGame [scene] [--project <dir>] [--windowed] [--render-height <lines>] [--fps <limit>] [--frames <n> [--shot <png>]]\n"
    "  scene             a scene file, absolute or project-relative (default: the project's startup scene)\n"
    "  --project <dir>   the project folder (default: the nearest 'project' folder beside the exe)\n"
    "  --windowed        a maximized window instead of fullscreen (F11 toggles)\n"
    "  --render-height   the 3D resolution's height, upscaled to the window (default: native)\n"
    "  --fps <limit>     cap the frame rate (default: VSync only)\n"
    "  --frames-ahead <n> most frames the CPU queues ahead of the GPU, 1-4 (0: the driver's own queue)\n"
    "  --frames <n>      run n frames, print their timing and quit (a check run: windowed, VSync off)\n"
    "  --shot <png>      with --frames: save the last frame\n";
} // namespace

int main(int argc, char** argv) {
    CrashHandler::Install();
    TARTARUS_TRACY_THREAD("Main");

    PlayerOptions opt;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&](const char* name) -> const char* {
            if (i + 1 >= argc) {
                std::cerr << "TartarusGame: " << name << " needs a value\n" << kUsage;
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--help" || a == "-h") { std::cout << kUsage; return 0; }
        else if (a == "--windowed") opt.windowed = true;
        else if (a == "--render-height") opt.renderHeight = std::atoi(value("--render-height"));
        else if (a == "--fps") opt.fpsLimit = std::atoi(value("--fps"));
        else if (a == "--frames-ahead") opt.framesAhead = std::atoi(value("--frames-ahead"));
        else if (a == "--shot") opt.shot = value("--shot");
        else if (a == "--frames") { opt.frames = std::atoi(value("--frames")); opt.windowed = true; }
        else if (a == "--project") {
            std::error_code ec;
            const std::filesystem::path dir = std::filesystem::absolute(value("--project"), ec);
            if (ec || !std::filesystem::is_directory(dir, ec)) {
                std::cerr << "TartarusGame: --project: '" << argv[i] << "' is not a folder\n";
                return 2;
            }
            ProjectPaths::SetRootOverride(dir.string());
        } else if (!a.empty() && a[0] == '-') {
            std::cerr << "TartarusGame: unknown option " << a << "\n" << kUsage;
            return 2;
        } else opt.scene = a;
    }

    EnginePaths::Init(argv[0]); // shaders and fonts beside the exe, whatever the working directory
    ProcessGuard process; // joins the process-wide workers (the scan below) as main returns
    AssetDatabase::BeginScanProject(); // the project's GUIDs, on a worker while the window comes up
    const std::string logPath = Log::OpenFile("Player.log");
    CrashHandler::SetReportLocation(UserPaths::Root(), logPath.empty() ? std::string("Player.log") : logPath);
    return RunPlayer(opt);
}
