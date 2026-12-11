#pragma once

#include <string>

struct LaunchOptions;

// The command-line tools that run and exit before the editor starts: no window, no GL context.

// The tools that run before anything else is set up: --unit-tests and --bake-impostors. Returns the
// run's exit code when opt.mode is one of them, or -1 otherwise.
int RunEarlyCliTool(const LaunchOptions& opt, const char* argv0);
