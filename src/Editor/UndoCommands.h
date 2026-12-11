#pragma once
#include "Components.h"
#include "World.h"

#include <glm/glm.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

class AssetLibrary;

// Command-based undo (Phase 7b). A step that knows what it changed: the fields it set, the entities it created
// or deleted, the parents it changed. Doing or undoing one costs what it touches, never the size of the scene;
// the whole-scene snapshot steps (UndoDeltaChain.h) stay for everything not converted yet, on the same stack.
// Entities are named the way the history names them everywhere (OrderComponent value, or a prefab instance's
// root order and member index), so a step still finds its entities after a snapshot step reloaded the scene.
namespace UndoCmd {

// An entity as the history names it. Orders survive save/load; entt handles don't.
struct EntityRef {
    int Order = -1; // the entity's OrderComponent value, or (Local >= 0) its prefab instance root's
    int Local = -1; // >= 0: the member at this prefab-local index of the instance rooted at Order
    bool operator==(const EntityRef& o) const { return Order == o.Order && Local == o.Local; }
    bool operator!=(const EntityRef& o) const { return !(*this == o); }
};
// False when `e` can't be named (no OrderComponent: then the edit takes the snapshot path).
bool RefOf(const World& world, entt::entity e, EntityRef& out);
// The live entities `refs` name (entt::null for one that isn't there): one pass over the orders for any count.
void Resolve(const World& world, const EntityRef* refs, size_t count, entt::entity* out);
entt::entity Resolve(const World& world, const EntityRef& ref);

// Which value of an entity a slot holds.
enum class FieldKind : std::uint8_t {
    Transform, // the whole (local) TransformComponent
    Name,      // NameComponent::Name
    Parent,    // the parent and the local transform under it (a reparent changes both)
    Reflected, // one reflected field of a registered component (ComponentRegistry::All())
};
struct FieldId {
    FieldKind Kind = FieldKind::Transform;
    std::int16_t Component = -1; // Reflected: index into ComponentRegistry::All()
    std::int16_t Field = -1;     // Reflected: index into that component's Meta.Fields
    bool operator==(const FieldId& o) const { return Kind == o.Kind && Component == o.Component && Field == o.Field; }
    static FieldId Transform() { return {FieldKind::Transform, -1, -1}; }
    static FieldId Name() { return {FieldKind::Name, -1, -1}; }
    static FieldId Parent() { return {FieldKind::Parent, -1, -1}; }
    static FieldId Reflected(int component, int field) {
        return {FieldKind::Reflected, static_cast<std::int16_t>(component), static_cast<std::int16_t>(field)};
    }
};
// A reflected field by component and field name; Kind stays Transform (and `ok` false) when there is no such field.
FieldId ReflectedField(const char* component, const char* field, bool* ok = nullptr);

struct ParentLink {
    bool Has = false;          // false: a root
    EntityRef Parent;          // when Has
    TransformComponent Local;  // the entity's TransformComponent under that parent
};
using Value = std::variant<std::monostate, bool, int, float, glm::vec3, std::string, TransformComponent, ParentLink>;
bool SameValue(const Value& a, const Value& b); // exact (a transform's Euler hint too)
bool ReadField(const World& world, entt::entity e, const FieldId& field, Value& out);
// Writes `v`; a reflected field's OnChanged runs as the Inspector runs it. False when the entity lacks the field.
bool WriteField(World& world, entt::entity e, const FieldId& field, const Value& v);

// One undoable step.
class Command {
public:
    virtual ~Command() = default;
    // Puts the World in the step's after-state (`after`) or before-state. All or nothing: false, World untouched,
    // when an entity it names isn't there. `assets` is needed to bring deleted entities back.
    virtual bool Apply(World& world, AssetLibrary* assets, bool after) const = 0;
    // Folds `next`, a later step over the same things, into this one: this keeps its before-state and takes
    // next's after-state (a drag recorded frame by frame is one step). False when they don't belong together.
    virtual bool Merge(const Command& next) { (void)next; return false; }
    // False when the before- and after-states are the same (an edit that ended where it began).
    virtual bool Changes() const = 0;
    // The order of every saved entity whose saved form the step may change (a prefab member's: its root's).
    virtual void Touched(std::vector<int>& orders) const = 0;
    // Bytes the step keeps (tests and the measurement).
    virtual size_t Bytes() const = 0;
};

// Sets fields of one or more entities: an Inspector edit, a gizmo drag, a reparent, a multi-object edit.
class ValueCommand final : public Command {
public:
    struct Slot {
        EntityRef Entity;
        FieldId Field;
        Value Before, After;
    };
    std::vector<Slot> Slots;

    // Every (entity, field) pair's current value as its Before (and After). Null when an entity can't be named or
    // lacks the field: the caller takes the snapshot path then.
    static std::shared_ptr<ValueCommand> Capture(const World& world, const std::vector<entt::entity>& entities,
                                                 const std::vector<FieldId>& fields);
    // Each slot's After from the World now. False when an entity is gone or lost the field.
    bool CaptureAfter(const World& world);
    bool Apply(World& world, AssetLibrary* assets, bool after) const override;
    bool Merge(const Command& next) override;
    bool Changes() const override;
    void Touched(std::vector<int>& orders) const override;
    size_t Bytes() const override;
};

// Entities with their whole subtrees, components and parents: created by the step (undo removes them, redo
// brings them back) or deleted by it (the other way round). Captured while they exist: a scene fragment of the
// roots (the clipboard's format; descendants come along), each root's parent and exact local transform, and
// every entity's order, so they come back as the same entities to every other step.
class EntitiesCommand final : public Command {
public:
    // Null when a root can't be named or is a prefab instance member (the snapshot path covers those).
    // `presentAfter`: true for a step that created them, false for one about to delete them.
    static std::shared_ptr<EntitiesCommand> Capture(const World& world, const std::vector<entt::entity>& roots,
                                                    bool presentAfter);
    bool Apply(World& world, AssetLibrary* assets, bool after) const override;
    bool Changes() const override { return true; }
    void Touched(std::vector<int>& orders) const override;
    size_t Bytes() const override;
    bool PresentAfter() const { return m_PresentAfter; }
    size_t RootCount() const { return m_Roots.size(); }

private:
    bool Remove(World& world) const;
    bool Restore(World& world, AssetLibrary& assets) const;
    struct Root {
        EntityRef Self;
        ParentLink Parent;
    };
    std::string m_Fragment;
    std::vector<Root> m_Roots;
    std::vector<int> m_Orders; // every saved entity of the subtrees
    bool m_PresentAfter = true;
};

// A command done (After) or undone since a snapshot of the scene was taken: the snapshot with these re-applied in
// order is the scene they lead to.
struct ReplayOp {
    std::shared_ptr<Command> Cmd;
    bool After = true;
};
// Notes that `cmd` was just done (`after`) or undone; doing what the last op undid cancels it out.
void NoteReplay(std::vector<ReplayOp>& replay, const std::shared_ptr<Command>& cmd, bool after);
// Re-applies `replay`; the number of ops that didn't apply (each logged).
int ApplyReplay(World& world, AssetLibrary* assets, const std::vector<ReplayOp>& replay);
// Every entity order the ops may have changed.
std::unordered_set<int> TouchedOrders(const std::vector<ReplayOp>& replay);

// A scene snapshot (SceneSerializer::SaveToString text) indexed per entity without parsing it, for comparing two
// snapshots outside some entities: the "Unrecorded Change" net once commands moved the World past the baseline
// text. An entity's hash covers its saved object except its file-local "id" / "parentId", plus its parent's order
// (an entity added or removed renumbers every id after it, which says nothing about the others).
struct SceneIndex {
    bool Ok = false;
    std::unordered_map<int, std::uint64_t> Entities;               // order -> hash
    std::vector<std::pair<std::string, std::uint64_t>> Settings;   // other top-level members, the library left out
    std::uint64_t Unordered = 0;                                   // entities saved without an order, together
};
SceneIndex IndexScene(std::string_view text);
// True when the two hold the same scene apart from the entities in `ignore` (and the AssetLibrary half).
bool SameOutside(const SceneIndex& a, const SceneIndex& b, const std::unordered_set<int>& ignore);

} // namespace UndoCmd
