// Command-based undo (Phase 7b): the editor side of UndoCommands.h. A command step is undone and redone by applying
// it to the live World; it never saves the scene, so an edit costs what it touches. The whole-scene snapshot steps
// (EditorLayer_Scene.cpp) stay for every edit not converted yet, on the same stack. Their baseline text
// (m_CurrentUndoScene) is then behind the World by the commands done since (m_BaselineReplay), and is brought up to
// date only when a snapshot step needs it.
#include "EditorLayer.h"
#include "EditorLayerInternal.h"
#include "AssetLibrary.h"
#include "Log.h"
#include "Openable.h" // BakePosed: never an undo step of --bake-gi's posed doors
#include "Profiler.h"
#include "SceneSerializer.h"
#include "World.h"

#include <imgui.h>

void EditorLayer::SetUndoBaseline(std::string text) {
    m_CurrentUndoScene = std::move(text);
    m_BaselineReplay.clear();
}

bool EditorLayer::StaleBaselineDiffers(const std::string& currentJson) const {
    PROFILE_SCOPE("Undo Stale Baseline Check");
    std::unordered_set<int> touched = UndoCmd::TouchedOrders(m_BaselineReplay);
    if (m_OpenValueEdit) {
        std::vector<int> open;
        m_OpenValueEdit->Touched(open);
        touched.insert(open.begin(), open.end());
    }
    return !UndoCmd::SameOutside(UndoCmd::IndexScene(m_CurrentUndoScene), UndoCmd::IndexScene(currentJson), touched);
}

// #15 with commands in the history: the baseline is its text with m_BaselineReplay re-applied, which only loading it
// would turn into text. Compared outside the entities those commands touched instead; anything that differs there
// changed with no step. Pushed as "Unrecorded Change", its state is the old text with the commands re-applied (it
// rebuilds the scene without that change). Inside the commands' entities a change goes unseen: the one blind spot.
bool EditorLayer::RebaseStaleBaseline(const World& world, const std::string& currentJson, bool pushUnrecorded) {
    if (m_BaselineReplay.empty()) return false;
    const bool differs = StaleBaselineDiffers(currentJson);
    bool pushed = false;
    if (differs && pushUnrecorded && !Openable::BakePosed()) {
        std::string before = SceneSerializer::WithLibraryState(m_CurrentUndoScene, currentJson);
        if (!before.empty()) {
            Log::Warn("The scene changed without an undo step; it is undone as its own step, \"Unrecorded Change\".");
            UndoEntry entry;
            entry.Hash = UndoDelta::HashText(before);
            entry.SelectedOrders = CaptureSelectedOrders(world);
            entry.Label = "Unrecorded Change";
            entry.Replay = m_BaselineReplay;
            if (m_SavedUndoDepth >= 0 && !m_RedoStack.empty()) m_SavedUndoDepth = -1;
            ++m_ContentDepth;
            PushHistoryEntry(m_UndoStack, m_UndoBaseJson, std::move(entry), before);
            TrimUndoHistory();
            ClearRedoHistory();
            RefreshDirtyFromHistory();
            m_CommandMergeOpen = false;
            pushed = true;
        }
    }
    SetUndoBaseline(currentJson);
    m_ChangesOutsideUndo = 0;
    return pushed;
}

void EditorLayer::StepCommand(World& world, AssetLibrary& assets, bool redo) {
    std::vector<UndoEntry>& from = redo ? m_RedoStack : m_UndoStack;
    std::vector<UndoEntry>& to = redo ? m_UndoStack : m_RedoStack;
    if (from.empty() || !from.back().IsCommand()) return;
    // #91 - the scene is the Play session's; anything done in Play reverts on Stop anyway.
    if (m_InPlayMode) {
        Log::Info(redo ? "Scene redo requires stopping Play; asset redo remains available."
                       : "Scene undo requires stopping Play; asset undo remains available.");
        return;
    }
    PROFILE_SCOPE(redo ? "Redo Command" : "Undo Command");
    struct Applying { bool& Flag; Applying(bool& f) : Flag(f) { Flag = true; } ~Applying() { Flag = false; } } applying(m_GlobalUndoApplying);
    std::vector<int> selectionNow = CaptureSelectedOrders(world);
    UndoEntry entry = std::move(from.back());
    from.pop_back();
    m_CommandMergeOpen = false;
    if (!entry.Command->Apply(world, &assets, redo)) {
        // The scene no longer has what the step names (changed with no step of its own). Nothing was written; the
        // step goes, and the baseline is taken from the World again (the replay no longer leads to it).
        Log::Error(std::string(redo ? "Redo" : "Undo") + ": \"" + entry.Label +
                   "\" no longer matches the scene, so it was dropped from the history.");
        if (!redo && entry.CountsAsSceneEdit()) --m_ContentDepth;
        if (m_SavedUndoDepth >= 0) m_SavedUndoDepth = -1;
        SetUndoBaseline({});
        EnsureUndoScene(world);
        RefreshDirtyFromHistory();
        return;
    }
    if (!m_CurrentUndoScene.empty()) UndoCmd::NoteReplay(m_BaselineReplay, entry.Command, redo);
    if (entry.CountsAsSceneEdit()) redo ? ++m_ContentDepth : --m_ContentDepth;
    std::vector<int> restore = std::move(entry.SelectedOrders);
    entry.SelectedOrders = std::move(selectionNow); // the other side brings back the selection as it is now
    to.push_back(std::move(entry));
    RestoreSelectionByOrder(world, restore);
    RefreshDirtyFromHistory(); // "*" clears when history returns to the last-saved point (#22 P22)
    ++m_CommandHistorySteps;
}

void EditorLayer::BeginValueEdit(const World& world, const std::string& label, const std::vector<entt::entity>& entities,
                                 const std::vector<UndoCmd::FieldId>& fields) {
    static const std::vector<UndoCmd::Value> kNone;
    BeginValueEdit(world, label, entities, fields, kNone);
}

void EditorLayer::BeginValueEdit(const World& world, const std::string& label, const std::vector<entt::entity>& entities,
                                 const std::vector<UndoCmd::FieldId>& fields, const std::vector<UndoCmd::Value>& before) {
    if (m_OpenValueEdit || m_GlobalUndoApplying) return;
    if (m_InPlayMode || !m_AssetsPtr || (m_GlobalUndoActive && m_GlobalUndoHasScene)) {
        BeginSceneUndo(world, label); // Play records nothing; an open snapshot step takes the edit in
        if (m_GlobalUndoActive) m_GlobalUndoLabel = label;
        return;
    }
    std::shared_ptr<UndoCmd::ValueCommand> cmd = UndoCmd::ValueCommand::Capture(world, entities, fields);
    if (cmd && !before.empty()) {
        if (before.size() != cmd->Slots.size()) cmd.reset();
        else
            for (size_t i = 0; i < before.size(); ++i) cmd->Slots[i].Before = before[i];
    }
    if (!cmd) {
        // Not something a command can name: the snapshot step, as before Phase 7b.
        BeginSceneUndo(world, label);
        m_GlobalUndoLabel = label;
        return;
    }
    m_OpenValueEdit = std::move(cmd);
    m_OpenValueEditLabel = label;
    m_OpenValueEditSelection = CaptureSelectedOrders(world);
}

void EditorLayer::CommitValueEdit(const World& world) {
    std::shared_ptr<UndoCmd::ValueCommand> cmd = std::move(m_OpenValueEdit);
    m_OpenValueEdit.reset();
    if (!cmd) return;
    PROFILE_SCOPE("Undo Command Commit");
    if (!cmd->CaptureAfter(world)) {
        // An entity went away mid-edit (a delete in the same interaction): nothing a command can hold. The change
        // is left to the snapshot path's net (the next step that saves the scene sees it).
        NoteChangeOutsideUndo();
        return;
    }
    RecordCommand(std::move(cmd), m_OpenValueEditLabel, std::move(m_OpenValueEditSelection));
    m_OpenValueEditSelection.clear();
}

void EditorLayer::RecordCommand(std::shared_ptr<UndoCmd::Command> cmd, const std::string& label, std::vector<int> selection,
                                std::uint64_t mergeKey) {
    if (!cmd || m_GlobalUndoApplying || m_InPlayMode) return;
    // A snapshot step open around it takes it in: its state was taken before this change.
    if (m_GlobalUndoActive && m_GlobalUndoHasScene) return;
    m_BaselineFromStop = false; // P-55c
    if (mergeKey != 0 && m_CommandMergeOpen && m_CommandMergeKey == mergeKey && !m_UndoStack.empty() &&
        m_UndoStack.back().IsCommand() && m_UndoStack.back().Label == label && m_UndoStack.back().Command->Merge(*cmd)) {
        // The step on top now ends where this one does (the replay holds the same object, so it follows). One that
        // came back to where it began is no step at all.
        if (!m_UndoStack.back().Command->Changes()) {
            const std::shared_ptr<UndoCmd::Command> gone = m_UndoStack.back().Command;
            m_UndoStack.pop_back();
            --m_ContentDepth;
            if (!m_BaselineReplay.empty() && m_BaselineReplay.back().Cmd == gone) m_BaselineReplay.pop_back();
            m_CommandMergeOpen = false;
        }
        RefreshDirtyFromHistory();
        m_EditPushedThisFrame = true;
        return;
    }
    if (!cmd->Changes()) return;
    UndoEntry entry;
    entry.Command = cmd;
    entry.Label = label;
    entry.SelectedOrders = std::move(selection);
    // Branching off a mid-history position discards the redo entries - the saved state may be among them (#22 P22).
    if (m_SavedUndoDepth >= 0 && !m_RedoStack.empty()) m_SavedUndoDepth = -1;
    m_UndoStack.push_back(std::move(entry));
    ++m_ContentDepth;
    TrimUndoHistory();
    ClearRedoHistory();
    RefreshDirtyFromHistory();
    m_EditPushedThisFrame = true; // not also a "Select" entry
    // No baseline yet: the next one is taken from the World, which already has this.
    if (!m_CurrentUndoScene.empty()) UndoCmd::NoteReplay(m_BaselineReplay, cmd, true);
    m_CommandMergeOpen = mergeKey != 0;
    m_CommandMergeKey = mergeKey;
}

void EditorLayer::RecordCreated(const World& world, const std::vector<entt::entity>& created, const std::string& label,
                                std::vector<int> selection) {
    if (created.empty()) return;
    std::shared_ptr<UndoCmd::EntitiesCommand> cmd;
    if (CommandsRecordable()) {
        if (m_OpenValueEdit) CommitValueEdit(world);
        PROFILE_SCOPE("Undo Command Capture");
        cmd = UndoCmd::EntitiesCommand::Capture(world, created, /*presentAfter=*/true);
    }
    if (cmd) RecordCommand(std::move(cmd), label, std::move(selection));
    else PushUndo(world, label);
}
