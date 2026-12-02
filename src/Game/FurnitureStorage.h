#pragma once

#include <glm/glm.hpp>
#include <entt/entt.hpp>
#include <string>
#include <vector>

class World;
struct StorageItem;

// Storage for furniture (StorageContainerComponent, in ComponentsGameplay.h): a drawer, door or lid that holds
// items, on the same object as its Openable. Openable does the opening; this does the holding. While the part
// stands open, Interact (E) on it takes one item out; on an empty open part, Interact puts one of the player's
// items in; on an empty part with the player empty-handed, the press falls through to Openable and just shuts
// it. What the player carries lives in a PlayerInventoryComponent on the First Person Controller object,
// attached the first time Play needs it. Play -> Stop reloads the authored scene, so contents and carrying all
// reset. Every transfer is written to the Console log, which is how a take or a put shows itself for now.
namespace FurnitureStorage {

// The authored contents string ("bandage=2; medkit=1") as stacks: stacks split by ';', each an item id with an
// optional "=count" (no count = 1). Blank stacks, empty ids and counts under 1 are dropped; a repeated id adds
// to its stack.
std::vector<StorageItem> ParseContents(const std::string& contents);

// The stacks as one line for the Console ("bandage x2, medkit x1"); an empty list reads "empty".
std::string Describe(const std::vector<StorageItem>& items);

// How many items the stacks hold in total.
int TotalCount(const std::vector<StorageItem>& items);

// The nearest open storage part under the crosshair within Openable::kReach and not behind a wall, where a
// transfer can happen (it holds something, or the player is carrying something to put in), or null. A shut part
// is never picked: Interact on it is Openable's, and opens it. Its distance in `outDist`.
entt::entity Pick(World& world, const glm::vec3& eye, const glm::vec3& forward, float* outDist = nullptr);

// One Play frame: every container starts (its authored contents parsed, once). With `interact` (PlayFrame gives
// the press to whichever of Openable / LightSwitch / FurnitureStorage is nearest), the part under the crosshair
// gives the player one item, or takes one in when it stands empty.
void Update(World& world, const glm::vec3& eye, const glm::vec3& forward, bool interact);

// Moves one item (one unit of the container's first stack) from `container` to the player's inventory. False
// when the container is empty or the scene has no First Person Controller to carry it. The moved item's id in
// `outItem` when given. Does not check the part is open: Pick/Update enforce that; this is the transfer itself.
bool TakeOne(World& world, entt::entity container, std::string* outItem = nullptr);

// Moves one item (one unit of the player's first stack) from the player's inventory into `container`. False
// when the player carries nothing, the container is already at its Capacity (0 = no limit), or there is no
// controller. The moved item's id in `outItem` when given.
bool PutOne(World& world, entt::entity container, std::string* outItem = nullptr);

// The container's current contents as one line (Describe of its stacks; "empty" when it holds nothing or
// isn't a container).
std::string ContentsText(World& world, entt::entity container);

// What the player is carrying as one line ("empty" when carrying nothing or there is no controller).
std::string CarryingText(World& world);

} // namespace FurnitureStorage
