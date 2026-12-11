#pragma once

#include <string>

// What the player was asked to run (PlayerMain.cpp parses the command line).
struct PlayerOptions {
    std::string scene;     // a scene file (absolute, or project-relative); empty: the project's startup scene
    bool windowed = false; // maximized in a window instead of fullscreen
    int renderHeight = 0;  // the 3D resolution's height (upscaled to the window); 0: native
    int fpsLimit = 0;      // 0: no cap beyond VSync
    int framesAhead = -1;  // most frames the CPU may queue ahead of the GPU (FramePacing); 0: the driver's; -1: default
    std::string shot;      // with frames: the last frame, saved as a PNG
    int frames = 0;        // quit after this many frames and print their timing (a check run); 0: play
};

// The game on its own: the window, the scene and the player, the frame loop. No editor, no test harness.
// Returns the process exit code.
int RunPlayer(const PlayerOptions& opt);
