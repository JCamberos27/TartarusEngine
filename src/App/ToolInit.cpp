#include "App/ToolInit.h"

#include "Core/Paths.h"
#include "AssetDatabase.h"
#include "LayerRegistry.h"
#include "ProjectSettings.h"
#include "ShaderLibrary.h"

void InitProjectForTool(const char* argv0) {
    EnginePaths::Init(argv0);
    LayerRegistry::Load();
    AssetDatabase::ScanProject();
    ProjectSettings::Load();
    ShaderLibrary::Init(EnginePaths::Resolve("assets/shaders")); // materials resolve engine:// shader refs
}
