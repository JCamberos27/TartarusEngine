#pragma once

// What the scene-loading tools set up before they load anything: the engine and project paths, the layers, the
// AssetDatabase scan (GUIDs), the project settings and the shader library (engine:// refs).
void InitProjectForTool(const char* argv0);
