#pragma once
#include "Components.h" // TransformComponent (kept by value)

#include <string>
#include <vector>

class World;
class AssetLibrary;

// Keep Changes After Play: values read off the Play world before Stop reloads the snapshot, then
// written back onto the restored scene by OrderComponent value. Registry components go through
// SceneSerializer's preset JSON (ComponentToPresetJson / ApplyComponentPresetJson); Transform is
// kept by value. Undo is the caller's.
namespace KeepAfterPlay {

inline constexpr const char* kTransform = "Transform";

struct Request {
    int Order = -1;
    std::string Component; // ComponentRegistry name, or kTransform
    bool operator==(const Request& o) const { return Order == o.Order && Component == o.Component; }
};

struct KeptValue {
    int Order = -1;
    std::string Component;
    std::string Preset;            // registry components
    TransformComponent Transform;  // kTransform
};

// Reads each requested component off the Play world. Requests whose object or component is gone
// are dropped.
std::vector<KeptValue> Capture(const World& playWorld, const std::vector<Request>& keeps);
// Writes captured values onto the restored world. Returns the number of values written.
int Apply(World& world, const std::vector<KeptValue>& kept);

} // namespace KeepAfterPlay
