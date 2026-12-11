#pragma once
// The Scene Hierarchy: the entity tree (rows, drag-and-drop reparenting, filters, context menus) and the state it keeps
// between frames. Shared editor state (selection, scene, undo) comes from m_Ed.
#include "EditorLayer.h"

class HierarchyPanel {
public:
    explicit HierarchyPanel(EditorLayer& ed) : m_Ed(ed) {}
    HierarchyPanel(const HierarchyPanel&) = delete;
    HierarchyPanel& operator=(const HierarchyPanel&) = delete;

    EditorLayer& m_Ed; // the shared editor state (selection, scene, undo) and the services every panel uses


    // The reorder / reparent marker of a row drag: the hovered row records it, the tree draws it
    // once after the rows.
    struct HierarchyDropMarker {
        int   Frame = -1;
        float X0 = 0, X1 = 0, Y0 = 0, Y1 = 0; // content space (screen y + scroll - window y)
        bool  Parent = false;                 // a parent box, or an insert line at Edge
        float Edge = 0;
    } m_HierarchyDropMarker;

    // Defect #45 — one row, flattened out of the tree structure (Depth replaces the old nested
    // Indent()/recursion) so ImGuiListClipper can skip drawing rows scrolled off-screen. Populated
    // by FlattenHierarchyRows before the clipped draw loop runs.
    struct HierarchyFlatRow { entt::entity Entity; int Depth; };

    // What m_HierFlatRows was flattened from (DrawHierarchyTreeBody keeps it while this matches).
    struct HierarchyFlatKey {
        const World* Owner = nullptr;
        ImGuiID Window = 0;
        std::uint64_t Order = 0, Hierarchy = 0, Open = 0;
        // Filtered / sorted views: the view settings and a fingerprint of what they read
        // (HierarchyContentFingerprint); 0 / empty in the default view.
        std::uint64_t Content = 0;
        int Sort = 0, TypeMask = 0;
        bool Desc = false;
        std::string Filter; // compared with m_HierarchyFilter directly (no per-frame copy)
        entt::entity Renaming = entt::null;
        bool Valid = false;
        bool operator==(const HierarchyFlatKey& o) const {
            return Owner == o.Owner && Window == o.Window && Order == o.Order && Hierarchy == o.Hierarchy &&
                   Open == o.Open && Content == o.Content && Sort == o.Sort && TypeMask == o.TypeMask &&
                   Desc == o.Desc && Renaming == o.Renaming && Valid == o.Valid; // Filter: checked apart
        }
    };

    // Every named entity in creation order (OrderComponent, entity handle as the tiebreak) - the
    // Hierarchy's root list, the "Object 7" ordinals and the scene-root siblings all read it.
    // Each call re-reads the (order, entity) pairs (one linear pass) and re-sorts only when they
    // changed, so it is always current; the sorted list and the ordinal index are kept between
    // frames instead of being rebuilt (the Forest's 37k entities: a sort plus a 37k-entry hash map
    // a frame). The reference stays valid until the next call.
    struct HierarchyOrderCache {
        std::vector<std::pair<int, entt::entity>> Keyed, Scratch; // last input / this call's input
        std::vector<entt::entity> Sorted;
        std::vector<int> Ordinal; // by entt::to_entity(e): 1-based position in Sorted, 0 = none
        int CheckedFrame = -1;    // HierarchyCreationOrdinal re-checks the pairs once per ImGui frame
        std::uint64_t Generation = 0; // changes whenever Sorted is rebuilt
    };

    // Also the module's Add menu (via the host glue); still used by Shift+A quick-add and the
    // Hierarchy context menu, which are host-side.
    void DrawAddEntityItems(World& world, AssetLibrary& assets, Camera& editorCamera);
    // #178 - Search in Scene: while the Hierarchy search (text or type chips) is active, the Scene
    // view greys out every object that doesn't match it.
    bool SceneSearchActive() const;
    void HierarchyExpandAll(World& world, bool open);                            // EditorLayer_Hierarchy.cpp
    void DrawHierarchyTreeBody(World& world, AssetLibrary& assets);              // EditorLayer_Hierarchy.cpp
    // Arrow / Home / End / type-to-select keyboard navigation of the tree (#236), gated the same
    // way Ctrl+A is (panel focused, no text field capturing keys). Runs once per frame after the
    // rows are drawn, off the published m_HierarchyVisibleOrder.
    void HandleHierarchyKeyboardNav(World& world);

    // Shift+Click on `target`: select every row between m_SelectionAnchor and `target`
    // inclusive along m_HierarchyVisibleOrder. `additive` (Ctrl+Shift) keeps the existing
    // selection and adds the range; otherwise the range replaces it. `target` becomes primary.
    void SelectHierarchyRange(World& world, entt::entity target, bool additive);
    // Right-click context menu shared by the Hierarchy's rows and its empty space; `entity` is
    // entt::null for the empty-space case (only the create/paste items apply then).
    void DrawHierarchyContextMenu(World& world, AssetLibrary& assets, entt::entity entity);

    // Depth-first walk of the currently-expanded, currently-filtered tree — no drawing, just the
    // row list. Reads each node's open/closed flag via the same PushID(entity)/"##node" nesting
    // DrawHierarchyRowBody uses when it actually draws that row, so both sides agree on IDs.
    void FlattenHierarchyRows(World& world, entt::entity entity, int depth, std::vector<HierarchyFlatRow>& out);

    // Hash of the names / tags / kinds the current filter and sort read, over every entity in
    // `order` (names and components have no change counter, so a filtered or sorted view checks
    // them this way: one pass of hashing instead of the filter match, sorts and flatten).
    std::uint64_t HierarchyContentFingerprint(const World& world, const std::vector<entt::entity>& order) const;
    const std::vector<entt::entity>& HierarchyCreationOrder(const World& world) const;
    // HierarchyOrderCache::Generation, the pairs re-checked at most once per ImGui frame (as HierarchyCreationOrdinal):
    // with World::HierarchyVersion, what a cached tree of the scene is keyed on.
    std::uint64_t HierarchyOrderGeneration(const World& world) const;
    // "Object 7" for an unnamed entity: its 1-based place in HierarchyCreationOrder (0 = not named).
    int HierarchyCreationOrdinal(const World& world, entt::entity e) const;
    // One Hierarchy row's body — selection, rename, drag/drop, context menu. No recursion; the
    // caller (DrawHierarchyTreeBody) has already expanded this row's place in the flat list and
    // pushed its full ancestor-to-self ID chain, matching what the old recursive DrawHierarchyNode
    // left on the ID stack at the equivalent point.
    void DrawHierarchyRowBody(World& world, AssetLibrary& assets, entt::entity entity, bool isFirstRow);
    void DrawEntityRenameField(World& world, NameComponent& name); // DrawHierarchyRowBody's inline rename
    void DrawRowToggles(World& world, entt::entity entity, bool selected, bool inactive, bool selfDeactivated,
                        bool rowHovered, ImVec2 rowMin, ImVec2 rowMax); // its right-hand eye / lock / active column
    // Alt-clicking a parent's foldout arrow expands/collapses every descendant, not just its
    // immediate children (Unity's Hierarchy gesture) — ImGui tracks each TreeNodeEx's open state
    // itself, keyed by ID, so this walks the same PushID(entity)/"##node" nesting DrawHierarchyRowBody
    // uses and pokes that stored state directly rather than keeping a second, parallel expanded-set
    // the way the Asset Browser's folder tree does. Must be called from inside the same ID stack
    // position the target entity's own row would be drawn at (i.e. from within its parent's
    // PushID scope), so the computed IDs line up with the ones TreeNodeEx will look up next frame.
    void SetHierarchyExpandedRecursive(World& world, entt::entity entity, bool open);
    bool MatchesHierarchyFilter(const World& world, entt::entity entity) const;
    void BeginRenameEntity(entt::entity entity);
    // Spawns a Transform+Name entity at the given spot and selects it (Unity's Create Empty),
    // optionally with a LightComponent already attached.
    entt::entity CreateEmptyAt(World& world, Camera* editorCamera, const char* name, bool asLight);
    void CreateEmptyParentForSelection(World& world); // Hierarchy right-click "Group into Empty Parent" (#71)
    // Hierarchy right-click "Unparent" (#220) — moves the whole selection to the scene root, the
    // same operation the drag-to-empty-space gesture performs, but always reachable even once the
    // tree fills the panel and that drop zone collapses to nothing.
    void UnparentSelection(World& world);
    // Sibling reordering (#236) — moves `moving` to sit immediately before/after `anchor` within
    // `anchor`'s parent (the scene-root list when `anchor` has no parent), reparenting first if
    // they weren't already siblings. Rewrites the affected group's OrderComponent values to a
    // clean 0..N-1 run — the number the Hierarchy sorts siblings by. One undo entry.
    void ReorderHierarchySiblings(World& world, const std::vector<entt::entity>& moving,
                                  entt::entity anchor, bool after, bool recordUndo = true);
    // Children of `parent` (or the scene roots when `parent == entt::null`) in Hierarchy display
    // order: OrderComponent ascending, entity handle as the stable tiebreak.
    std::vector<entt::entity> HierarchySiblingsInOrder(const World& world, entt::entity parent) const;
    // Phase 5 item 6 — re-sorts `rows` in place for display only (Name / Type), per the toolbar's
    // sort control. A no-op for mode 0 (Creation order), since callers already pass rows in that
    // order. Never touches OrderComponent, so drag-drop / ReorderHierarchySiblings are unaffected.
    void ApplyHierarchyDisplaySort(const World& world, std::vector<entt::entity>& rows) const;
    // Instantiate a model/prefab dragged from the Asset Browser onto the Hierarchy (#236). Pass
    // exactly one of the two payload strings; `parent` nests it under a row, or entt::null drops
    // it at the scene root. Models land at the origin, prefabs keep their authored transform.
    // Returns the new, already-selected entity (entt::null on failure).
    entt::entity InstantiateAssetDropInHierarchy(World& world, AssetLibrary& assets,
                                                 const char* modelPath, const char* prefabPath,
                                                 entt::entity parent);

    // --- GameObject-menu parity (#236) ---------------------------------------------------
    // A fresh Empty parented under `parent`, placed at the parent's origin and selected.
    entt::entity CreateEmptyChild(World& world, entt::entity parent);
    // Move `entity` to the front or back of its sibling list (Unity's Set as First/Last Sibling).
    void SetHierarchySiblingExtreme(World& world, entt::entity entity, bool first);
    // Move the selection ~5 units in front of the editor camera (Unity's Move To View). Keeps
    // each object's rotation; re-expresses into parent space so parented objects land right.
    void MoveSelectionToView(World& world);
    // Toggle InactiveTag across the whole selection (Unity's Alt+Shift+A). If the selection is
    // mixed, everything goes active.
    void ToggleSelectionActive(World& world);

    // The selection the Hierarchy last opened the parents of (DrawHierarchyTreeBody): rows start
    // collapsed, so a new selection made elsewhere gets its ancestors opened once.
    entt::entity m_HierarchyRevealed = entt::null;
    // Type-to-select: accumulated prefix and the time of the last keystroke (buffer resets after
    // a short idle gap, matching every OS file list).
    std::string m_HierarchyTypeAhead;
    double m_HierarchyTypeAheadAt = 0.0;
    // #236 B — spring-loaded folders: the collapsed row the drag cursor is dwelling on, and when
    // that dwell began. Reset when the cursor leaves it or a drag ends.
    entt::entity m_HierarchySpringRow = entt::null;
    double m_HierarchySpringSince = 0.0;

    // The Hierarchy row usage hint is helpful once and noise forever — show it only until the
    // user has actually clicked a row, then never again this session (audit #70).
    bool m_HierarchyRowHintDone = false;
    bool m_EntityRenameJustStarted = false;
    // Set when a blank name was refused: Enter already deactivated the field, so the next frame
    // gives it keyboard focus back (keeping the typed text) instead of leaving it dead.
    bool m_EntityRenameRefocus = false;
    char m_EntityRenameBuffer[128] = {};
    // Mirrors m_RenameRejectedFlash for the Asset Browser (#38 B12): seconds left to show the
    // "name can't be blank" inline error when a Hierarchy rename sanitizes down to nothing.
    float m_EntityRenameRejectedFlash = 0.0f;
    // The flattened rows and the per-row ancestor chain used to be fresh vectors every frame
    // (one heap allocation per visible row for the chain); both are reused now.
    std::vector<HierarchyFlatRow> m_HierFlatRows;
    HierarchyFlatKey m_HierFlatKey;
    std::uint64_t m_HierOpenGen = 0; // bumped by every write of a Hierarchy row's open/closed flag
    std::vector<entt::entity> m_HierRootScratch; // DrawHierarchyTreeBody's top-level rows, reused
    std::vector<entt::entity> m_HierChainScratch;

    mutable HierarchyOrderCache m_HierOrder;
};
