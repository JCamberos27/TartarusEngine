#pragma once
// The Asset Browser: folder tree, asset grid / list / details, thumbnails, import and the project asset scan, and the state
// they keep between frames. Shared editor state (selection, scene, undo) comes from m_Ed.
#include "EditorLayer.h"

class AssetBrowserPanel {
public:
    explicit AssetBrowserPanel(EditorLayer& ed) : m_Ed(ed) {}
    AssetBrowserPanel(const AssetBrowserPanel&) = delete;
    AssetBrowserPanel& operator=(const AssetBrowserPanel&) = delete;

    EditorLayer& m_Ed; // the shared editor state (selection, scene, undo) and the services every panel uses


    // AssetGridFrameBegin's parts and DrawAssetCell's / HandleAssetGridBackground's, all in EditorLayer_AssetBrowser.cpp.
    struct AssetCellLook; // what one tile shows (thumbnail, glyph, selected / renaming)

    struct ThumbReadback { unsigned int Pbo = 0; void* Fence = nullptr; std::string Path; std::uint64_t Key = 0; };


    // #107 - Asset Browser material thumbnails: the material on a sphere, from the same
    // MaterialPreviewRenderer as the Inspector. Each entry remembers the ContentKey it was
    // rendered from, so any change (Inspector edit, undo, a texture reimport, a .mat edited
    // outside the editor) re-renders it on the next frame with budget. Persisted through
    // ThumbnailCache like model thumbnails. Same LRU bound.
    struct MaterialThumb {
        unsigned int Tex = 0;
        std::uint64_t ContentKey = 0;
        std::uint64_t DiskKey = 0; // ThumbnailCache key the persisted PNG was saved with
    };

    // Phase 6 item 4 (API v27) — the Console's click-to-navigate. Same "jump the Asset Browser
    // to this reference" move as the Inspector's AssetRef ping button (EditorLayer_Inspector.cpp),
    // generalised to a path that isn't necessarily a registered AssetLibrary entry: also resolves
    // raw scenes/ and screenshots/ files, the two categories the Asset Browser lists straight off
    // disk rather than through the library. False (no navigation) if the path doesn't exist.
    bool PingAssetPath(AssetLibrary& assets, const std::string& path);
    void  SetAssetTreeWidthPx(float px, bool commit);   // clamps; persists on commit — EditorLayer_AssetBrowser.cpp
    // Undoable AssetLibrary folder commands (PushUndo + the mutation) — EditorLayer_AssetBrowser.cpp.
    void  AssetBrowserCreateFolder(World& world, AssetLibrary& assets, const std::string& path);
    void  AssetBrowserRenameFolder(World& world, AssetLibrary& assets, const std::string& oldPath, const std::string& newPath);
    void  AssetBrowserMoveAssetToFolder(World& world, AssetLibrary& assets, const std::string& assetKey, const std::string& folder);
    void  AssetBrowserImportViaDialog(World& world, AssetLibrary& assets, int kind, const std::string& intoFolder); // EditorLayer_AssetBrowser.cpp

    // Per-frame tree prep: virtual folders, listing-cache refresh, ancestor-expand on folder
    // change; returns the folder to scroll into view this frame ("" = none).
    std::string AssetBrowserTreeFrameSetup(AssetLibrary& assets);                // EditorLayer_AssetBrowser.cpp

    // Asset grid (#229 minimal slice): the module owns the ##AssetList child, the ImGuiListClipper
    // row loop + per-row SameLine wrapping, and the footer child; the host fills each cell and the
    // background through these. All in EditorLayer_AssetBrowser.cpp unless inline.
    void  AssetGridFrameBegin(World& world, AssetLibrary& assets); // rebuilds m_AssetGridCells + Ctrl+A select-all
    void  DrawAssetCell(World& world, AssetLibrary& assets, int index, float cellW, float cellH, bool gridMode);
    void  HandleAssetGridBackground(World& world, AssetLibrary& assets);
    void  GetAssetSelectionSummary(AssetLibrary& assets, char* out, int n) const;
    void  SetAssetIconSize(float px, bool commit);                              // clamps; persists on commit
    void  ToggleAssetViewMode();                                                // cycles Grid -> List -> Details (Phase 5 item 3/4)
    int   GetAssetViewMode() const;                                             // 0 Grid, 1 List, 2 Details (Phase 5 item 4)
    void DrawAssetLibraryPanel(World& world, AssetLibrary& assets); // EditorLayer_AssetLibraryPanel.cpp
    void ReleaseAssetLibraryPanelPreviews(); // its preview textures, while the GL context lives

    void CollectAssetGridCells(AssetLibrary& assets, const EditorSearch::ParsedAssetSearch& search);
    void AssetGridFrameEdges(); // Ctrl+A select-all
    void BuildAssetCellLook(const AssetGridCell& cell, AssetCellLook& look);
    bool DrawAssetTile(World& world, AssetLibrary& assets, const AssetGridCell& cell, const AssetCellLook& look, float cellW, float cellH);
    bool DrawAssetRow(World& world, AssetLibrary& assets, const AssetGridCell& cell, const AssetCellLook& look);
    void DrawAssetRenameField(World& world, AssetLibrary& assets, float width);
    void ClickAssetCell(const AssetGridCell& cell, size_t cellIndex, bool isFolder);
    void HandleAssetCellOpen(World& world, AssetLibrary& assets, const AssetGridCell& cell);
    void HandleAssetCellDragDrop(World& world, AssetLibrary& assets, const AssetGridCell& cell, bool isFolder);
    void DrawAssetCellContextMenu(World& world, AssetLibrary& assets, const AssetGridCell& cell, bool isFolder);
    void DrawSceneCellMenu(World& world, AssetLibrary& assets, const AssetGridCell& cell);
    void DrawShaderCellMenu(World& world, AssetLibrary& assets, const AssetGridCell& cell);
    void DrawAssetItemMenu(World& world, AssetLibrary& assets, const AssetGridCell& cell, bool isFolder);
    void SelectForAssetContextMenu(const std::string& key, bool isFolder);
    void CopyAssetPathMenuItem(const std::string& key);
    void EditAssetLabelsMenuItem(World& world, AssetLibrary& assets, const std::string& key);
    void SelectSceneReferences(World& world, const AssetGridCell& cell);
    void DrawAssetGridCreateMenu(World& world, AssetLibrary& assets);
    // Whether the Asset Browser's list and folder summaries are reused between frames during Play (above, and
    // RebuildFolderSummariesIfNeeded). TARTARUS_NO_UI_THROTTLE=1 turns it off for A/B benches.
    static bool PlayUiThrottle();
    // The folder tree moved into EditorModuleAssetBrowser.cpp (#229). Expansion state stays here
    // (host-side) so the Left/Right-arrow tree shortcuts keep working and it survives a reload;
    // the module reaches it through EditorModuleHostAPI::{Is,Set}AssetFolderExpanded.
    void SetFolderExpandedRecursive(AssetLibrary& assets, const std::string& folderPath, bool expand, bool recursive);
    void PumpModelThumbnails(); // once a frame: probe results uploaded, finished readbacks saved
    void FreeModelThumbnailReadbacks();
    void FreeRetiredThumbnailTextures();
    unsigned int ModelThumbnail(Model& model); // cached GL texture, or 0 while over this frame's budget
    unsigned int MaterialThumbnail(const std::shared_ptr<MaterialAsset>& ma); // 0 = none yet (use the glyph)
    void ClearMaterialThumbnails();
    // Copies a `size`-square preview render into `dst` (allocated here when 0) through the
    // thumbnail blit FBO, optionally reading the pixels back for the persistent cache.
    // pixelsOut: read back now (stalls). packPbo: read into that pixel-pack buffer instead, collected later.
    void CopyPreviewTexture(unsigned int src, unsigned int& dst, int size, std::vector<unsigned char>* pixelsOut, unsigned int packPbo = 0);
    void InvalidateModelThumbnail(const std::string& path = ""); // empty = clear all (e.g. a freed Model could be reallocated at the same address)
    void RefreshScenesListingIfNeeded();
    // The "Asset Library" root (AssetLibraryView): files every placeable in m_ProjectAssetIndex into
    // "Asset Library/<Category>[/<Sub>]/<Pack>" by asset_library.json. Rebuilt when the index changes.
    void RefreshLibraryView();
    void RefreshShadersListingIfNeeded();
    void RefreshProjectAssetIndexIfNeeded(AssetLibrary& assets);

    std::vector<EditorLayer::AssetRefChoice> AssetRefChoices(AssetLibrary& assets, ReflectAssetKind kind);
    // Project-relative folder a newly created asset goes in: the Asset Browser folder being viewed
    // when it's a real folder under the project (like Unity), else `fallback`.
    std::string NewAssetFolder(const std::string& fallback) const;
    static EditorLayer::ProjectAssetScan ScanProjectAssetFiles(const std::string& root, const AssetLibraryIndex& library); // worker thread
    static bool IsLibraryKind(const EditorLayer::ProjectAssetFile& f); // placeable: listed under the Library view
    static void LibraryGroupOf(const AssetLibraryIndex& library, EditorLayer::ProjectAssetFile& f); // fills LibraryCategory/Pack
    static bool ProjectAssetKindOf(EditorLayer::ProjectAssetFile& f); // sets f.Kind from its extension; false = not an asset
    // An unloaded tile the user is acting on (click, drag, right-click): load it into the library
    // so the rest of the cell code sees a normal asset. False if it failed to load.
    bool LoadUnloadedAsset(AssetLibrary& assets, AssetGridCell& cell);

    // #236 G — Refresh / Reimport All (Ctrl+R): bust every Asset Browser cache so the next frame
    // re-scans the scenes/ and screenshots/ folders and re-renders thumbnails from disk.
    void RefreshAssetBrowser();
    void BeginRenameAsset(const std::string& key, bool isFolder, const std::string& currentName);
    // Inline error for the flash above (#38 B12) - both rename layouts call it right after their
    // InputText, passing that field's screen rect (ImGui::GetItemRectMin/Max) so the tooltip is
    // anchored just below the field itself, not wherever the mouse happens to be (this can fire
    // right after an Enter-key submit, with the cursor nowhere near the field).
    void DrawRenameRejectedTooltip(ImVec2 fieldMin, ImVec2 fieldMax);

    std::vector<EditorLayer::AssetKeyRef> AssetSelectionForAction() const; // everything selected, primary first (EditorLayer_AssetBrowser.cpp)
    void AddExtraAssetSelection(const std::string& key, bool isFolder);
    void ClearExtraAssetSelection();
    bool IsAssetSelected(const std::string& key, bool isFolder) const;
    void ClearAssetSelection(); // clears BOTH the primary and every extra selection
    // Ctrl-click toggle: adds the item if it's not part of the selection, removes it if it is
    // (promoting an extra to primary if the primary itself gets removed) — same shape as the
    // scene-entity toggle-select this mirrors.
    void ToggleAssetSelection(const std::string& key, bool isFolder);

    // Every Asset Browser delete path (Delete key, right-click Delete Folder/Remove from
    // Library) funnels through these, matching Unity's own "Delete" (with a confirmation dialog)
    // vs. Shift+"Delete" (skip it) split. Folders now delete recursively — everything nested
    // under one goes with it — which is exactly why the dialog exists; a single asset is arguably
    // safe enough not to need it, but confirming both keeps the behavior predictable rather than
    // "sometimes asks, sometimes doesn't." Deleting with multiple assets selected deletes all of
    // them behind one confirmation, listing the count.
    void RequestDeleteAssets(World& world, AssetLibrary& assets, const std::vector<EditorLayer::AssetKeyRef>& items, bool skipDialog);
    // The actual removal of one item, called either directly (skipDialog) or from the
    // confirmation popup's Delete button, once per pending item. No-op for a key that isn't a
    // recognized AssetLibrary entry (e.g. a Scene).
    // Returns false and fills m_DeleteError with a human-readable reason when the item can't be
    // removed (e.g. a scene file that's write-protected or currently open).
    bool PerformAssetDelete(World& world, AssetLibrary& assets, const std::string& key, bool isFolder);
    // Drawn once at the Asset Browser's top level (not nested under any per-cell PushID) so it's
    // reachable by name regardless of which cell's context menu requested it.
    void DrawDeleteConfirmPopup(World& world, AssetLibrary& assets);

    // Copies every selected asset's file on disk (Model/Texture/Sound/Prefab only - not a Scene
    // or a folder; non-duplicable entries in the selection are silently skipped) to a numbered
    // sibling each and registers it in the library the same way importing it fresh would -
    // Ctrl+D's Asset Browser meaning, distinct from DuplicateSelection (which duplicates a placed
    // scene entity instead).
    void DuplicateSelectedAsset(World& world, AssetLibrary& assets);

    void CommitRename(World& world, AssetLibrary& assets);

    // Dropping an Asset Browser item onto an object (EditorLayer_AssetDrop.cpp): a material onto
    // the slot under the cursor, a texture as its albedo, a sound as its Audio Source (or a new
    // one at `dropPosition` when `target` is null), a
    // script onto its component, an .hdr as the sky. `payloadType` is the ImGui drag type.
    // AssetDropHint is what it would do (""= nothing), for the hover text.
    std::string AssetDropHint(World& world, entt::entity target, const std::string& payloadType,
                              const std::string& path, int slot) const;
    bool ApplyAssetDrop(World& world, AssetLibrary& assets, entt::entity target, const std::string& payloadType,
                        const std::string& path, int slot, const glm::vec3& dropPosition);

    char m_LabelsEditBuffer[256] = {};  // the per-asset "Edit Labels..." popup's comma-separated text
    // AssetGridFrameBegin's Play-mode reuse of the list: what it was built for, and on which frame.
    bool m_AssetGridCellsValid = false;
    std::uint64_t m_AssetGridCellsKey = 0, m_AssetGridCellsUserKey = 0;
    int m_AssetGridCellsFrame = 0;
    std::uint64_t m_AssetGridCellsContentKey = 0; // Play: what the cells were listed from (0 = not tracked)
    // #157 — the folder tree is the only navigator now (breadcrumb is plain text, no ".." row),
    // so when the current folder changes from anywhere its ancestors are force-opened in the
    // tree and it's scrolled into view. Tracks the folder we last did that for + a one-shot
    // scroll request the tree node consumes.
    std::string m_AssetFolderTreeRevealed;
    // Phase 5 item 3 (remainder): remembers the icon size we were at before an explicit
    // Grid/List toggle collapsed it to kListViewIconSize, so toggling back to Grid restores that
    // zoom instead of resetting to the 64px default. Only written when leaving grid mode.
    float m_AssetGridIconSizeMemory = 64.0f;

    ModelPreviewRenderer m_ThumbnailPreview;
    static constexpr int kModelThumbSize = 128;
    static constexpr size_t kMaxModelThumbnails = 256;
    static constexpr size_t kMaxMaterialThumbnails = 128;
    static constexpr double kThumbnailFrameBudgetMs = 2.0; // model renders stop for the frame past this
    ThumbnailCache::AsyncProbe m_ModelThumbProbe;
    unsigned m_NextModelThumbTicket = 1;

    std::vector<ThumbReadback> m_ThumbReadbacks; // renders whose pixels are on their way to the cache
    std::vector<unsigned int> m_FreeThumbPbos;
    // Thumbnails dropped mid-frame (a Reimport from a tile's menu, an LRU eviction) may already be
    // in this frame's draw lists, so their textures are deleted at the start of the next frame.
    std::vector<unsigned int> m_RetiredThumbnailTextures;

    MaterialPreviewRenderer m_MaterialThumbPreview;
    LruMap<MaterialThumb> m_MaterialThumbs;
    float m_AssetListingRefreshTimer = 0.0f;   // ticks up in DrawAssetBrowser; see kAssetListingRefreshInterval
    bool m_AssetBrowserFocusedLastFrame = false; // edge-detects m_AssetBrowserFocused for "just gained focus"
    std::unordered_map<std::string, std::vector<size_t>> m_LibraryItems; // folder -> m_ProjectAssetIndex.files
    // PathKeys of everything the library lists, rebuilt when its list sizes change.
    std::unordered_set<std::string> m_ListedAssetKeys;
    size_t m_ListedAssetSignature = (size_t)-1;
    // Per list (models, textures, materials, prefabs): how many entries m_ListedAssetKeys holds and the key of the
    // last one, so a list that only grew adds just its new tail (RefreshProjectAssetIndexIfNeeded).
    size_t m_ListedAssetCounts[4] = {};
    unsigned m_ListedAssetsGen = 0; // bumped whenever the listed set changes (the grid's content key)
    unsigned m_ListedMoveGen = 0; // AssetLibrary::FolderMoveGeneration the keys were taken at (a rename re-keys)
    std::string m_ListedAssetTails[4];
    bool m_UnfetchedDragNoted = false; // the "not fetched" note already given for this drag
    bool m_RenamingIsFolder = false;
    bool m_RenamingJustStarted = false; // one-shot: focus + select-all the rename field on the frame it opens
    char m_RenameBuffer[128] = {};
    // Seconds left to show the "invalid name" inline flash after CommitRename rejects an edit
    // that has nothing usable left once illegal characters/reserved names are stripped (#38 B12).
    // The field stays open (not cleared) so the user can fix it instead of losing the edit.
    float m_RenameRejectedFlash = 0.0f;
    // IsAssetSelected's lookup for a big selection: key + a folder/asset tag, rebuilt after a change.
    mutable std::unordered_set<std::string> m_ExtraAssetSelIndex;
    mutable bool m_ExtraAssetSelIndexValid = false;
    // Anchor index (into DrawAssetBrowser's locally-built, currently-visible `cells` list) that a
    // Shift-click range-select extends from. Only meaningful within the same frame/folder view it
    // was set in; a stale value after navigating just produces a harmless one-off range on the
    // next Shift-click, never a crash (always bounds-checked against the live cell count).
    size_t m_AssetSelectionAnchorIndex = 0;
};
