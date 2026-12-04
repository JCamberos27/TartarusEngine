#pragma once

// What the FirstPersonPresentation*.cpp files share among themselves (not the interface: FirstPersonPresentation.h).

#include "AnimatorController.h"

#include <algorithm>
#include <filesystem>
#include <string>

namespace FirstPersonPresentationDetail {

inline std::string TrackOr(const AnimatorController& ctrl, const char* wanted, int fallback) {
    for (const auto& t : ctrl.Tracks) if (t == wanted) return t;
    return ctrl.Tracks[std::clamp(fallback, 0, (int)ctrl.Tracks.size() - 1)];
}

} // namespace FirstPersonPresentationDetail
