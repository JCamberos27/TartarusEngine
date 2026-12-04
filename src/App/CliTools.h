#pragma once

#include <string>

struct LaunchOptions;

// The command-line tools that run and exit before the editor starts: no window, no GL context.

// The tools that run before anything else is set up: --unit-tests, --bake-impostors and --bake-motion. Returns the
// run's exit code when opt.mode is one of them, or -1 otherwise.
int RunEarlyCliTool(const LaunchOptions& opt, const char* argv0);

// What the scene-loading tools set up before they load anything: the engine and project paths, the layers, the
// AssetDatabase scan (GUIDs), the project settings and the shader library (engine:// refs).
void InitProjectForTool(const char* argv0);
