#include "App/LaunchOptions.h"

#include "Core/Env.h"
#include "Core/Paths.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include <filesystem>
#include <iostream>

namespace {

enum class Arity {
    None,     // --flag
    Optional, // --flag [value]: the next argument, unless it starts with '-'
    Required, // --flag <value>
    Many,     // --flag <value>...: every following argument that doesn't start with '-'
};

constexpr unsigned Bit(LaunchMode m) { return 1u << (unsigned)m; }
constexpr unsigned kGuiModes = Bit(LaunchMode::Editor) | Bit(LaunchMode::SmokeTest) | Bit(LaunchMode::PerfBench) |
                               Bit(LaunchMode::EditorTests) | Bit(LaunchMode::EditorShot) |
                               Bit(LaunchMode::BakeGI);
constexpr unsigned kAnyMode = ~0u;

using Apply = void (*)(LaunchOptions&, const std::string&);

struct FlagDef {
    const char* Name;
    Arity Takes;
    const char* Value; // shown in --help
    bool IsMode;       // true: `Mode` is the run's mode; false: a modifier allowed in `Modes`
    LaunchMode Mode;
    unsigned Modes;
    Apply Set;
    const char* Help;
};

constexpr LaunchMode kNoMode = LaunchMode::Editor;

// clang-format off
const FlagDef kFlags[] = {
    // Modes: at most one per run.
    {"--smoke-test", Arity::Optional, "dir", true, LaunchMode::SmokeTest, 0,
     [](LaunchOptions& o, const std::string& v) { o.smokeScenesDirArg = v; },
     "render every scene in dir (default: the engine's test scenes) and fail on GL errors"},
    {"--perf-bench", Arity::Optional, "dir|scene.json", true, LaunchMode::PerfBench, 0,
     [](LaunchOptions& o, const std::string& v) { o.smokeScenesDirArg = v; },
     "time each scene: edit mode, docked Play, maximized Play; CPU/GPU breakdown"},
    {"--editor-tests", Arity::Optional, "filter", true, LaunchMode::EditorTests, 0,
     [](LaunchOptions& o, const std::string& v) { o.editorTestsFilter = v; },
     "end-to-end editor UI tests in a hidden window and a scratch user folder"},
    {"--editor-shot", Arity::Required, "dir", true, LaunchMode::EditorShot, 0,
     [](LaunchOptions& o, const std::string& v) { o.editorShotDir = v; },
     "save PNGs of fixed editor views (on a copy of your prefs), then exit"},
    {"--unit-tests", Arity::Optional, "filter", true, LaunchMode::UnitTests, 0,
     [](LaunchOptions& o, const std::string& v) { o.unitTestsFilter = v; },
     "run the C++ unit tests (no window or GL); exit 1 on any failure"},
    {"--bake-impostors", Arity::Many, "scene.json", true, LaunchMode::BakeImpostors, 0,
     [](LaunchOptions& o, const std::string& v) { o.inputs.push_back(v); },
     "bake octahedral impostor atlases for the scene's matching LOD groups (needs --out)"},
    {"--bake-gi", Arity::Required, "scene.json", true, LaunchMode::BakeGI, 0,
     [](LaunchOptions& o, const std::string& v) { o.bakeGiScene = v; },
     "bake the scene's GI Volumes (bounce light per circuit) into their .gi files, then exit"},
    {"--bake-anims", Arity::Required, "config.json|file.fbx", true, LaunchMode::BakeAnims, 0,
     [](LaunchOptions& o, const std::string& v) { o.bakeAnimsConfig = v; },
     "bake the config's animation packs onto the target skeleton (clips + manifest); an .fbx prints its skeleton"},
    {"--upgrade-assets", Arity::None, "", true, LaunchMode::UpgradeAssets, 0,
     [](LaunchOptions&, const std::string&) {},
     "re-save every scene and prefab of the project (see --project) in the current file format, then exit with the counts"},
    {"--help", Arity::None, "", true, LaunchMode::Help, 0,
     [](LaunchOptions&, const std::string&) {},
     "this list"},

    // Modifiers.
    {"--project", Arity::Required, "dir", false, kNoMode, kAnyMode,
     [](LaunchOptions& o, const std::string& v) { o.projectDir = v; },
     "open this project folder instead of the one next to the exe"},
    {"--smoke-shots", Arity::Required, "dir", false, kNoMode, Bit(LaunchMode::SmokeTest),
     [](LaunchOptions& o, const std::string& v) { o.smokeShotsDir = v; },
     "with TARTARUS_SHOT_CAMERAS: save a Scene-view PNG of each scene from each camera (tools/scenes/house_shots.py)"},
    {"--gi-only", Arity::Required, "name", false, kNoMode, Bit(LaunchMode::BakeGI),
     [](LaunchOptions& o, const std::string& v) { o.bakeGiOnly = v; },
     "bake only the GI Volumes whose name contains this"},
    {"--bake-gi-doors", Arity::Required, "start|open|shut|hidden", false, kNoMode, Bit(LaunchMode::BakeGI),
     [](LaunchOptions& o, const std::string& v) { o.bakeGiDoors = v; },
     "the doors in the GI captures: as Play starts them (default), all open, all shut as authored, or the interior "
     "door leaves hidden (the rest shut)"},
    {"--perf-res", Arity::Required, "WxH", false, kNoMode,
     Bit(LaunchMode::PerfBench) | Bit(LaunchMode::EditorShot) | Bit(LaunchMode::EditorTests),
     [](LaunchOptions& o, const std::string& v) {
#pragma warning(suppress : 4996)
         if (std::sscanf(v.c_str(), "%dx%d", &o.perfResW, &o.perfResH) != 2 || o.perfResW <= 0 || o.perfResH <= 0)
             o.perfResW = o.perfResH = -1; // reported after the parse
     },
     "window size, for repeatable runs"},
    {"--out", Arity::Required, "dir", false, kNoMode,
     Bit(LaunchMode::BakeImpostors) | Bit(LaunchMode::BakeAnims),
     [](LaunchOptions& o, const std::string& v) { o.outPath = v; },
     "output folder (bake-anims: where the spot-check report goes)"},
    {"--match", Arity::Required, "text", false, kNoMode, Bit(LaunchMode::BakeImpostors) | Bit(LaunchMode::BakeAnims),
     [](LaunchOptions& o, const std::string& v) { o.bakeMatch = v; },
     "bake the LOD groups whose LOD 0 draws a model path containing this (default Cedrus_Tree_mesh); bake-anims: only "
     "the clips whose source name contains this"},
    {"--dry-run", Arity::None, "", false, kNoMode, Bit(LaunchMode::UpgradeAssets),
     [](LaunchOptions& o, const std::string&) { o.dryRun = true; },
     "count the files that would be upgraded without writing any"},
    {"--spot-check", Arity::None, "", false, kNoMode, Bit(LaunchMode::BakeAnims),
     [](LaunchOptions& o, const std::string&) { o.spotCheck = true; },
     "bake only the config's spot-check clips and write their quality report"},
    {"--restore-state", Arity::Required, "file", false, kNoMode, Bit(LaunchMode::Editor),
     [](LaunchOptions& o, const std::string& v) { o.restoreStateFile = v; },
     "Rebuild & Restart: pick up the scene, unsaved edits, selection and Play from this file"},
    {"--restore-check", Arity::Required, "report", false, kNoMode, Bit(LaunchMode::Editor),
     [](LaunchOptions& o, const std::string& v) { o.restoreCheckReport = v; },
     "test --restore-state: hidden, in a scratch user folder (needs TARTARUS_EDITOR_TEST_INSTANCE); writes what was "
     "restored to this JSON file, then quits"},
    {"--wait-pid", Arity::Required, "pid", false, kNoMode, Bit(LaunchMode::Editor),
     [](LaunchOptions& o, const std::string& v) {
         const bool digits = !v.empty() && v.size() <= 10 && v.find_first_not_of("0123456789") == std::string::npos;
         const unsigned long long pid = digits ? std::strtoull(v.c_str(), nullptr, 10) : 0;
         o.waitPid = pid > 0 && pid < LaunchOptions::kBadWaitPid ? (unsigned long)pid : LaunchOptions::kBadWaitPid; // reported after the parse
     },
     "Rebuild & Restart: wait for this editor process to exit before starting"},
};
// clang-format on

const FlagDef* Find(const std::string& name) {
    for (const FlagDef& f : kFlags)
        if (name == f.Name) return &f;
    return nullptr;
}

const char* ModeFlagName(LaunchMode m) {
    if (m == LaunchMode::Editor) return "the editor";
    for (const FlagDef& f : kFlags)
        if (f.IsMode && f.Mode == m) return f.Name;
    return "?";
}

// "--perf-bench, --editor-shot or the editor"
std::string ModeList(unsigned modes) {
    std::vector<std::string> names;
    for (unsigned m = 0; m <= (unsigned)LaunchMode::Help; ++m)
        if (modes & (1u << m)) names.push_back(ModeFlagName((LaunchMode)m));
    std::string out;
    for (size_t i = 0; i < names.size(); ++i)
        out += (i == 0 ? "" : i + 1 == names.size() ? " or " : ", ") + names[i];
    return out;
}

bool IsValue(const char* a) { return a[0] != '-'; }

} // namespace

bool KeepsWindowHidden(const LaunchOptions& o) {
    if (!(kGuiModes & Bit(o.mode))) return false;
    if (o.mode == LaunchMode::Editor && o.restoreCheckReport.empty()) return false; // --restore-check runs hidden
    return !Env::Flag(Env::Var::Show) && !Env::Flag(Env::Var::EditorTestShow);
}

bool ParseLaunchOptions(int argc, char** argv, LaunchOptions& out, std::string& error) {
    LaunchOptions o;
    const FlagDef* modeFlag = nullptr;
    std::vector<const FlagDef*> modifiers;
    std::vector<std::string> stray;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "-h" || a == "/?") a = "--help";
        if (a.rfind("--", 0) != 0 || a.size() == 2) {
            stray.push_back(a);
            continue;
        }
        const FlagDef* f = Find(a);
        if (!f) {
            error = "unknown option '" + a + "'";
            return false;
        }
        if (f->IsMode) {
            if (modeFlag) {
                error = modeFlag == f ? "'" + a + "' is given twice"
                                      : "'" + std::string(modeFlag->Name) + "' and '" + a + "' can't run together; pick one";
                return false;
            }
            modeFlag = f;
        } else {
            modifiers.push_back(f);
        }
        switch (f->Takes) {
            case Arity::None: f->Set(o, {}); break;
            case Arity::Optional:
                f->Set(o, i + 1 < argc && IsValue(argv[i + 1]) ? argv[++i] : std::string());
                break;
            case Arity::Required:
                if (i + 1 >= argc || argv[i + 1][0] == 0 || std::string(argv[i + 1]).rfind("--", 0) == 0) { // "" is no value either
                    error = "'" + a + "' needs a value: " + a + " <" + f->Value + ">";
                    return false;
                }
                f->Set(o, argv[++i]);
                break;
            case Arity::Many:
                while (i + 1 < argc && IsValue(argv[i + 1])) f->Set(o, argv[++i]);
                break;
        }
    }

    o.mode = modeFlag ? modeFlag->Mode : LaunchMode::Editor;
    if (o.mode == LaunchMode::Help) {
        out = o;
        return true;
    }
    for (const FlagDef* f : modifiers) {
        if (f->Modes & Bit(o.mode)) continue;
        error = "'" + std::string(f->Name) + "' only works with " + ModeList(f->Modes) + ", not with " +
                ModeFlagName(o.mode);
        return false;
    }
    if (o.perfResW < 0) {
        error = "'--perf-res' needs a size like 1920x1080";
        return false;
    }
    if (o.waitPid == LaunchOptions::kBadWaitPid) {
        error = "'--wait-pid' needs a process id (a whole number above 0)";
        return false;
    }
    if (!o.restoreCheckReport.empty() && o.restoreStateFile.empty()) {
        error = "'--restore-check' needs '--restore-state <file>'";
        return false;
    }

    // Loose words after a list mode (--bake-impostors a.json --out d b.json) are more of its inputs; anywhere else
    // (a file dragged onto the exe) they're ignored.
    const bool takesList = modeFlag && modeFlag->Takes == Arity::Many;
    for (const std::string& s : stray) {
        if (takesList) o.inputs.push_back(s);
        else std::cerr << "Ignoring the argument '" << s << "'." << std::endl;
    }

    if (o.bakeGiDoors != "start" && o.bakeGiDoors != "open" && o.bakeGiDoors != "shut" &&
        o.bakeGiDoors != "hidden") {
        error = "'--bake-gi-doors' takes start, open, shut or hidden";
        return false;
    }
    o.smokeTestMode = o.mode == LaunchMode::SmokeTest || o.mode == LaunchMode::PerfBench;
    o.perfBenchMode = o.mode == LaunchMode::PerfBench;
    o.editorTestsMode = o.mode == LaunchMode::EditorTests;

    if (!o.projectDir.empty()) {
        std::error_code ec;
        const std::filesystem::path dir = std::filesystem::absolute(o.projectDir, ec);
        if (ec || !std::filesystem::is_directory(dir, ec)) {
            error = "--project: '" + o.projectDir + "' is not a folder";
            return false;
        }
        ProjectPaths::SetRootOverride(dir.lexically_normal().string());
    }
    out = std::move(o);
    return true;
}

std::string LaunchHelpText() {
    const auto usage = [](const FlagDef& f) {
        std::string s = std::string("  ") + f.Name;
        switch (f.Takes) {
            case Arity::None: break;
            case Arity::Optional: s += std::string(" [") + f.Value + "]"; break;
            case Arity::Required: s += std::string(" <") + f.Value + ">"; break;
            case Arity::Many: s += std::string(" <") + f.Value + ">..."; break;
        }
        if (s.size() < 44) s.append(44 - s.size(), ' ');
        else s += ' ';
        return s;
    };
    std::string out = "Usage: TartarusEngine [mode] [options]\n\nModes (at most one; none opens the editor):\n";
    for (const FlagDef& f : kFlags)
        if (f.IsMode) out += usage(f) + f.Help + "\n";
    out += "\nOptions:\n";
    for (const FlagDef& f : kFlags) {
        if (f.IsMode) continue;
        out += usage(f) + f.Help;
        if (f.Modes != kAnyMode) out += " (with " + ModeList(f.Modes) + ")";
        out += "\n";
    }
    out += "\n" + Env::HelpText();
    return out;
}
