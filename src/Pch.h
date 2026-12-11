// The engine's precompiled header (CMakeLists.txt: target_precompile_headers), forced into every engine source of
// every target. Only stable third-party headers belong here: the standard library, GLM, EnTT and nlohmann::json, parsed once per
// target instead of once per source. Never an engine header, which would rebuild everything on each edit, and never
// <windows.h> (its macros: the files that need it define NOMINMAX and include it themselves).
//
// A header here does not replace a source's own #include of it: every file still includes what it uses, so it builds
// the same without the PCH (TARTARUS_PCH=OFF).
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glm/gtx/euler_angles.hpp>
#include <glm/gtx/quaternion.hpp>

#include <entt/entt.hpp>

#include <json.hpp> // nlohmann::json: about a third of the sources use it, the scene and asset files through their headers
