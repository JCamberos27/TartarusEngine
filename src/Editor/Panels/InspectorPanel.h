#pragma once
// The Inspector: the selected entity's components, the multi-edit fields, the asset import / material / shader editors and
// their previews. Owns the state those keep between frames; the shared editor state comes from m_Ed.
#include "EditorLayer.h"

class InspectorPanel {
public:
    explicit InspectorPanel(EditorLayer& ed) : m_Ed(ed) {}
    InspectorPanel(const InspectorPanel&) = delete;
    InspectorPanel& operator=(const InspectorPanel&) = delete;

    EditorLayer& m_Ed; // the shared editor state (selection, scene, undo) and the services every panel uses


    // The pickers' filtered rows, rebuilt only when the popup opens, the search text changes or the
    // library's list changes size (they were re-filtered, and every row's texture looked up, each frame).
    struct PickerRow { std::string Path, Name; };
    struct PickerRowCache {
        std::vector<PickerRow> Rows;
        std::string Needle;
        size_t SourceCount = (size_t)-1;
    };
    struct MaterialEdits; // how a material edit is recorded: scene undo, or saving the .mat
    // #302: editor-only custom controls a reflection-registered component wants inside its
    // otherwise auto-generated Inspector section — e.g. Camera's "Align to View" or Light's
    // colour / Kelvin control, which need editor state the module-drawn Inspector can't see. Called once
    // per reflected section at each phase: Top (before the generic field widgets) and Bottom
    // (after them). A no-op for components with nothing extra.
    enum class ReflectExtraPhase { Top, Bottom };

    // Inspector padlock, driven from the panel's title bar (#236 R2). Toggle captures the live
    // selection snapshot; call it before DrawInspectorBody() runs this frame.
    void ToggleInspectorLock();

    // #8 item 8 — in-editor asset picker for *assignment* operations (texture/material slots),
    // replacing the raw OS file dialog there. Call ImGui::OpenPopup(popupId) on the assigning
    // button's click, then call this every frame right after — it owns BeginPopup/EndPopup and
    // returns true (with outPath set) on the frame something is picked, either from the project's
    // already-imported assets or via the "Import from disk..." escape hatch (still the OS dialog,
    // since that's a genuine import from outside the project, not an assignment). EditorLayer_Inspector.cpp.
    bool TexturePickerPopup(const char* popupId, AssetLibrary& assets, std::string& outPath);
    bool MaterialPickerPopup(const char* popupId, AssetLibrary& assets, std::string& outPath);
    static void RefreshPickerRows(PickerRowCache& cache, const std::vector<std::string>& source, const std::string& needle,
                                  const std::function<std::string(const std::string&)>& nameOf);
    void DrawInspectorBody(World& world, AssetLibrary& assets);                  // EditorLayer_Inspector.cpp
    void DrawGroupSelectionBody(World& world, AssetLibrary& assets); // DrawInspectorBody's multi-selection branch
    // #302 Part B — body of the prefab-override right-click menu (caller Begins the popup).
    // Public because file-local Inspector helpers (DrawVec3Row) invoke it. Revert is undoable;
    // Apply mutates the .prefab on disk.
    void PrefabFieldMenu(World& world, entt::entity entity, const char* component, const char* field);
    // #315 — multi-select counterpart. Marker shows when ANY selected entity has (component,
    // field) overridden; Revert reverts it on every overridden entity in one undo step, Apply
    // writes each overridden instance's own value into its .prefab. Public for the same reason.
    bool AnyPrefabFieldOverridden(World& world, const std::vector<entt::entity>& sel,
                                  const char* component, const char* field);
    void PrefabFieldMenuMulti(World& world, const std::vector<entt::entity>& sel,
                              const char* component, const char* field);
    void PrefabOverrideLabelMulti(World& world, const std::vector<entt::entity>& sel,
                                  const char* component, const char* field,
                                  const char* label, const char* tooltip);
    void DrawAssetImportInspector(World& world, AssetLibrary& assets, const std::string& key);
    void DrawShaderPreviewInspector(AssetLibrary& assets, const std::string& key);

    // Standalone material-asset editor: shown instead of DrawAssetImportInspector when a .mat
    // file is selected directly in the Asset Browser (no scene entity involved). Lets a material
    // be authored before it's ever assigned to an object. Edits save straight to the .mat file —
    // asset edits aren't part of scene Undo/Redo, same as a rename or a texture re-import.
    void DrawMaterialAssetEditor(World& world, AssetLibrary& assets, const std::string& matPath);
    void DrawMaterialAssetFields(World& world, AssetLibrary& assets, const std::shared_ptr<MaterialAsset>& ma,
                                 const std::string& matPath);
    void DrawMaterialProperties(AssetLibrary& assets, const std::vector<Material*>& mats,
                                const std::vector<MaterialAsset*>& matAssets, const ShaderAsset* shader,
                                const MaterialEdits& edits);
    void DrawShaderPropertyRows(AssetLibrary& assets, const std::vector<Material*>& mats, const ShaderAsset& sa,
                                const MaterialEdits& edits);

    // #107 - Unity's material preview: the material on a sphere (or cube / cylinder / torus /
    // plane) at the bottom of the Inspector, drag to orbit. Re-rendered only when the material,
    // shape, view or size changes. Shared by the .mat asset editor and the object's material slots.
    // slotCount > 1 adds a slot picker (m_MaterialPreviewSlot) for a multi-material object.
    void DrawMaterialPreview(const std::shared_ptr<MaterialAsset>& ma, int slotCount = 0);
    // The material Shader dropdown's list: engine://Standard.shader, the engine's own shaders, then the
    // project's under shaders/ and assets/ from the Asset Browser index (a disk walk only before the
    // first scan lands; the walk over assets/ took ~80 ms on every open).
    std::vector<std::string> ShaderChoices(AssetLibrary& assets);
    // The generic reflected-component field body (groups, VisibleIf, managed inspector, extras).
    void DrawReflectedComponentFields(World& world, AssetLibrary& assets, const RegisteredComponent& rc, entt::entity entity);

    // --- Inspector: Add / Remove Component -------------------------------------------------
    void DrawAddComponentMenu(World& world, AssetLibrary& assets, entt::entity entity);

    void DrawReflectedComponentExtra(const char* componentName, World& world, entt::entity entity,
                                     ReflectExtraPhase phase);
    // Its handlers, one per component (EditorLayer_Inspector.cpp's name -> handler table).
    void DrawRigidbodyExtra(World& world, entt::entity entity, ReflectExtraPhase phase);
    void DrawReflectionProbeExtra(World& world, entt::entity entity, ReflectExtraPhase phase);
    void DrawLightExtra(World& world, entt::entity entity, ReflectExtraPhase phase);
    void DrawColliderExtra(World& world, entt::entity entity, ReflectExtraPhase phase);
    // Multi-select counterpart: `sel` is every selected entity that has this component.
    void DrawReflectedComponentExtraMulti(const char* componentName, World& world,
                                          const std::vector<entt::entity>& sel, ReflectExtraPhase phase);
    void DrawRigidbodyExtraMulti(World& world, const std::vector<entt::entity>& sel, ReflectExtraPhase phase);
    void DrawLightExtraMulti(World& world, const std::vector<entt::entity>& sel, ReflectExtraPhase phase);
    // #6 Defect #44/#54 — the ReflectFieldType switch, shared by the single-select (`sel` of size
    // 1, no mixed-value branch ever taken) and multi-select Inspector loops so a new field type or
    // widget improvement is written once instead of drifting between two independent copies. Draws
    // one field's row: label (with prefab-override tint/menu), widget, undo staging. `sel` must be
    // non-empty and every entity in it must have `rc`'s component.
    void DrawReflectedField(World& world, AssetLibrary& assets, const RegisteredComponent& rc,
                            const ReflectField& f, const std::vector<entt::entity>& sel);
    // Draws one removable component section with a header and a trailing "x" — returns true if
    // the body should be drawn (i.e. the header is expanded and the component wasn't removed),
    // in which case the caller MUST call EndComponentSection() after drawing the body (it
    // indents on open; Begin/End keeps that indent balanced). `defaultOpen` lets a
    // frequently-tweaked component (Transform) start expanded while a set-and-forget one
    // (Audio Source) starts collapsed, so a component-heavy Inspector doesn't open as one long
    // wall of fields.
    // Used by both the single-select and multi-select Inspector paths (#155) so they share one
    // heading language — hence no entity argument. Collapse state is keyed by `label`.
    bool BeginComponentSection(const char* icon, const char* label,
        bool removable, bool& removedOut, const char* tooltip = nullptr,
        bool* resetOut = nullptr, bool* copyOut = nullptr, bool* pasteOut = nullptr,
        // #315 B4b — when non-null, the header's right-click menu gains "Revert to Prefab" /
        // "Apply to Prefab" for a component this instance added on top of its .prefab.
        bool* prefabRevertOut = nullptr, bool* prefabApplyOut = nullptr,
        // #178 Preset assets. savePresetOut: "Save Preset" was chosen. applyPresetOut: receives
        // the chosen .preset file's path. Both only appear when the caller passes them, i.e. for
        // generically-serialised components - a preset of a hand-coded component can't round-trip.
        bool* savePresetOut = nullptr, std::string* applyPresetOut = nullptr,
        // vInspector: the inspected object, on the single-select path only. With it, a section
        // naming a ComponentRegistry component gains Open in Window / Alt+drag out, Ctrl+click
        // picking for the multi-component clipboard, Keep Changes After Play, and the A / X
        // hover keys.
        entt::entity entity = entt::null);

    // #178 - every .preset under the project whose "component" matches `component`, as
    // {display name, path}. Rescanned when the menu opens; presets are few and this is not a
    // per-frame path.
    std::vector<std::pair<std::string, std::string>> PresetsForComponent(const std::string& component) const;
    // #178 - writes `entity`'s `component` to project/presets as a new .preset file. Returns the
    // path written, or "" on failure (reported to the Console).
    std::string SaveComponentPreset(const World& world, entt::entity entity, const char* component);
    void EndComponentSection();
    bool IsKeptAfterPlay(int order, const char* component) const;
    void ToggleKeepAfterPlay(int order, const char* component);
    void PasteComponentFromClip(World& world, entt::entity entity); // EditorLayer_Inspector.cpp

    // PBR + texture-map editing for one or more selected entities, with a mixed-value dash for
    // fields the selected materials disagree on (single selection never shows one — `sel` of
    // size 1 can't disagree with itself). Only meaningful when every entity in `sel` has a mesh;
    // the caller checks that (single-select callers pass a one-element `sel`).
    void DrawMaterialEditor(World& world, AssetLibrary& assets,
                            const std::vector<entt::entity>& sel);

    PickerRowCache m_TexturePickerRows, m_MaterialPickerRows;
    entt::entity m_InspLockSelected = entt::null;
    std::vector<entt::entity> m_InspLockExtra;
    std::string m_LastSelectedName; // last valid scene selection, shown in the Inspector empty state

    // Inspector Tag field: dropdown of known tags with an inline "New tag..." entry mode.
    bool m_TagAdding = false;
    bool m_TagAddingJustOpened = false;
    char m_TagAddBuf[64] = "";

    // Import Settings panel state (see DrawAssetImportInspector): a local, edited-but-not-yet-
    // applied copy of whichever texture/model's settings are currently shown, plus which asset
    // key it belongs to — so switching the Asset Browser selection reloads a fresh copy from
    // AssetLibrary instead of carrying over a stale edit onto the next asset.
    std::string m_ImportInspectorKey;
    TextureImportSettings m_PendingTextureSettings;
    ModelImportSettings m_PendingModelSettings;
    bool m_ImportSettingsDirty = false;

    // Phase 6 item 15 — the .shader preview shown by DrawAssetImportInspector: raw file text plus
    // a one-shot compile attempt (parse + link the key-0 variant) so a broken shader shows its
    // real GL error instead of only surfacing as a Console line the next time something actually
    // renders with it. Re-run only when the selection changes (m_ShaderPreviewKey), not per frame —
    // compiling has real GL cost and side effects.
    std::string m_ShaderPreviewKey;
    std::string m_ShaderPreviewSource;
    bool m_ShaderPreviewOk = false;
    std::string m_ShaderPreviewError;
    int m_MaterialPreviewSlot = 0;
    std::shared_ptr<MaterialAsset> m_ImportedPreviewMat; // stand-in asset for a slot showing its imported material
    MaterialPreviewRenderer m_MaterialPreview;
    MaterialPreviewRenderer::Shape m_MaterialPreviewShape = MaterialPreviewRenderer::Shape::Sphere;
    float m_MaterialPreviewYaw = 0.5f;
    float m_MaterialPreviewPitch = 0.3f;
    bool m_MaterialPreviewDragging = false;
    bool m_MaterialPreviewOpen = true;
    std::uint64_t m_MaterialPreviewRenderedKey = 0; // content key + view of what's in the texture
    unsigned int m_MaterialPreviewTex = 0;

    // R/G/B/A channel-isolation toggle on the texture preview above — -1 shows the texture
    // combined/normal. Rendered lazily: m_ChannelPreviewRenderedKey/Channel track what's
    // CURRENTLY in the offscreen texture, so switching tabs and back without changing anything
    // doesn't re-render every frame for no reason.
    int m_ChannelPreviewChannel = -1;
    std::string m_ChannelPreviewRenderedKey;
    int m_ChannelPreviewRenderedChannel = -2; // never equals a real channel value on frame 1
    ChannelPreviewRenderer m_ChannelPreview;

    // Orbit-camera state for the model preview - reset (angle to a pleasant default, distance
    // auto-framed to the model's own bounds) whenever the inspected model changes, then driven
    // by drag-to-orbit/scroll-to-zoom on the preview image itself.
    float m_ModelPreviewYaw = 0.6f;
    float m_ModelPreviewPitch = 0.35f;
    float m_ModelPreviewDistance = 3.0f;
    bool m_ModelPreviewDragging = false; // press started while hovering the preview image
    ModelPreviewRenderer m_ModelPreview;
    // The import preview re-renders when what it shows changes (model, orbit, size, materials), while a
    // clip plays, and every kModelPreviewRefresh seconds for what the key can't see (textures streaming in).
    std::uint64_t m_ModelPreviewKey = 0;
    unsigned int m_ModelPreviewHandle = 0;
    float m_ModelPreviewAge = 0.0f;
    // The open Inspector asset combo's list: built when the combo opens, reused while it stays open.
    std::vector<EditorLayer::AssetRefChoice> m_AssetRefChoiceCache;
    char m_AddComponentFilter[64] = {};      // type-to-filter text in the Add Component popup (#236)
    bool m_AddComponentFilterFocus = false;  // grab the keyboard for it the frame the popup opens

    // --- Inspector section state (EditorLayer_Inspector.cpp) ---------------------------------
    World* m_InspectorWorld = nullptr; // set at the top of DrawInspectorBody for BeginComponentSection
    bool m_CurSectionAlpha = false;    // a dim alpha was pushed for the body (Enabled off)
    // True while BeginComponentSection opened a bordered card (Bento layout) rather than a plain
    // indent — so EndComponentSection closes the matching child/style stack.
    bool m_ComponentSectionIsCard = false;
};
