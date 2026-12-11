// Phase 7b: command-based undo (src/Editor/UndoCommands.h, EditorLayer_Commands.cpp). Each command's do / undo /
// redo / merge on a World, the stale-baseline index, the commands mixed with the whole-scene snapshot steps through
// the real EditorLayer, and one measurement on a large world: an Inspector-style edit and a gizmo drag as the
// snapshot step they were before, then as the command step they are now.
#include "UnitTestSupport.h"
#include "UndoCommands.h"
#include "EditorLayer.h"
#include "World.h"
#include "AssetLibrary.h"
#include "SceneSerializer.h"
#include "Components.h"
#include "AtomicFile.h"
#include "Profiler.h"

#include <imgui.h>
#include <chrono>
#include <functional>
#include <iostream>

struct UndoCommandTestAccess {
    static void Begin(EditorLayer& e, World& w, AssetLibrary& a) { e.m_AssetsPtr = &a; e.BeginGlobalUndoFrame(w); }
    static void Finish(EditorLayer& e, World& w) { e.FinishGlobalUndo(w, true); AtomicFile::SetChangeObserver({}); }
    static void Snapshot(EditorLayer& e, World& w, const char* label) { e.PushUndo(w, label); }
    static size_t Count(const EditorLayer& e) { return e.m_UndoStack.size(); }
    static size_t RedoCount(const EditorLayer& e) { return e.m_RedoStack.size(); }
    static bool TopIsCommand(const EditorLayer& e) { return !e.m_UndoStack.empty() && e.m_UndoStack.back().IsCommand(); }
    static std::string TopLabel(const EditorLayer& e) { return e.m_UndoStack.empty() ? std::string() : e.m_UndoStack.back().Label; }
    static size_t TopReplay(const EditorLayer& e) { return e.m_UndoStack.empty() ? 0 : e.m_UndoStack.back().Replay.size(); }
    static size_t TopCommandBytes(const EditorLayer& e) {
        return TopIsCommand(e) ? e.m_UndoStack.back().Command->Bytes() : 0;
    }
    static size_t BelowTopDeltaBytes(EditorLayer& e) {
        // The snapshot step's lasting cost: the patch the entry under the top now holds (waits for its diff).
        for (size_t i = e.m_UndoStack.size(); i-- > 0;)
            if (e.m_UndoStack[i].InChain() && i + 1 < e.m_UndoStack.size()) return e.m_UndoStack[i].Delta.Text().size();
        return 0;
    }
    static size_t BaselineReplay(const EditorLayer& e) { return e.m_BaselineReplay.size(); }
    static const std::string& Baseline(const EditorLayer& e) { return e.m_CurrentUndoScene; }
    static void Undo(EditorLayer& e, World& w, AssetLibrary& a) { e.Undo(w, a); }
    static void Redo(EditorLayer& e, World& w, AssetLibrary& a) { e.Redo(w, a); }
    static bool Journal(EditorLayer& e, World& w) {
        return e.JournalUnrecordedChange(w, SceneSerializer::SaveToString(w, *e.m_AssetsPtr));
    }
    static entt::entity Selected(const EditorLayer& e) { return e.m_Selected; }
    static void Select(EditorLayer& e, entt::entity x) { e.m_Selected = x; e.m_ExtraSelection.clear(); }
    static void Delete(EditorLayer& e, World& w) { e.DeleteSelection(w); }
    static int CommandSteps(const EditorLayer& e) { return e.m_CommandHistorySteps; }
    static std::vector<int> Selection(EditorLayer& e, const World& w) { return e.CaptureSelectedOrders(w); }
};

namespace {
using UndoCmd::FieldId;

struct ImGuiScope {
    ImGuiContext* Previous = nullptr;
    ImGuiContext* Context = nullptr;
    ImGuiScope() {
        Previous = ImGui::GetCurrentContext();
        Context = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = {800, 600};
        io.DeltaTime = 1.0f / 60;
        io.IniFilename = nullptr;
        unsigned char* pixels; int w, h;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
    }
    ~ImGuiScope() { ImGui::DestroyContext(Context); ImGui::SetCurrentContext(Previous); }
};

bool SameScene(const std::string& a, const std::string& b) {
    // Restored entities are new entt handles, so the file's own ids and array order may differ: compared as
    // the stale-baseline net compares (per order, with the parent's order), nothing ignored.
    const UndoCmd::SceneIndex ia = UndoCmd::IndexScene(a), ib = UndoCmd::IndexScene(b);
    return ia.Ok && ib.Ok && UndoCmd::SameOutside(ia, ib, {});
}

entt::entity ByName(const World& world, const std::string& name) {
    for (auto e : world.Registry.view<const NameComponent>())
        if (world.Registry.get<NameComponent>(e).Name == name) return e;
    return entt::null;
}

void TestValueCommandDoUndoRedoMerge() {
    UnitTestSupport::EnsureEngineComponents();
    World world;
    const entt::entity a = world.CreateEmptyEntity({1, 2, 3}, {0, 10, 0}, {1, 1, 1}, "A");
    const entt::entity b = world.CreateEmptyEntity({4, 5, 6}, {}, {2, 2, 2}, "B");
    const entt::entity light = world.CreateEmptyEntity({}, {}, {1, 1, 1}, "Lamp");
    world.Registry.emplace<LightComponent>(light).Intensity = 3.0f;

    // Transform on two entities: one step.
    auto cmd = UndoCmd::ValueCommand::Capture(world, {a, b}, {FieldId::Transform()});
    CHECK(cmd && cmd->Slots.size() == 2 && !cmd->Changes());
    world.Registry.get<TransformComponent>(a).Position.x = 10.0f;
    world.Registry.get<TransformComponent>(b).Scale = {3, 3, 3};
    CHECK(cmd->CaptureAfter(world) && cmd->Changes());
    CHECK(cmd->Bytes() > 0 && cmd->Bytes() < 1024);
    CHECK(cmd->Apply(world, nullptr, false));
    CHECK(world.Registry.get<TransformComponent>(a).Position.x == 1.0f);
    CHECK(world.Registry.get<TransformComponent>(b).Scale == glm::vec3(2.0f));
    CHECK(cmd->Apply(world, nullptr, true));
    CHECK(world.Registry.get<TransformComponent>(a).Position.x == 10.0f);
    CHECK(world.Registry.get<TransformComponent>(b).Scale == glm::vec3(3.0f));

    // Merge: the next drag frame's step continues this one; one that comes back to the start is no change.
    auto next = UndoCmd::ValueCommand::Capture(world, {a, b}, {FieldId::Transform()});
    world.Registry.get<TransformComponent>(a).Position.x = 20.0f;
    CHECK(next->CaptureAfter(world));
    CHECK(cmd->Merge(*next));
    CHECK(cmd->Apply(world, nullptr, false) && world.Registry.get<TransformComponent>(a).Position.x == 1.0f);
    CHECK(cmd->Apply(world, nullptr, true) && world.Registry.get<TransformComponent>(a).Position.x == 20.0f);
    auto back = UndoCmd::ValueCommand::Capture(world, {a, b}, {FieldId::Transform()});
    world.Registry.get<TransformComponent>(a).Position.x = 1.0f;
    world.Registry.get<TransformComponent>(b).Scale = {2, 2, 2};
    CHECK(back->CaptureAfter(world) && cmd->Merge(*back) && !cmd->Changes());
    auto other = UndoCmd::ValueCommand::Capture(world, {a}, {FieldId::Transform()}); // a different set: no merge
    CHECK(other && !cmd->Merge(*other));

    // Name and a reflected field (the Light's Intensity, its OnChanged runs on apply).
    bool found = false;
    const FieldId intensity = UndoCmd::ReflectedField("Light", "Intensity", &found);
    CHECK(found);
    auto edit = UndoCmd::ValueCommand::Capture(world, {light}, {FieldId::Name(), intensity});
    CHECK(edit && edit->Slots.size() == 2);
    world.Registry.get<NameComponent>(light).Name = "Lantern";
    world.Registry.get<LightComponent>(light).Intensity = 7.5f;
    CHECK(edit->CaptureAfter(world));
    CHECK(edit->Apply(world, nullptr, false));
    CHECK(world.Registry.get<NameComponent>(light).Name == "Lamp" && world.Registry.get<LightComponent>(light).Intensity == 3.0f);
    CHECK(edit->Apply(world, nullptr, true));
    CHECK(world.Registry.get<NameComponent>(light).Name == "Lantern" && world.Registry.get<LightComponent>(light).Intensity == 7.5f);

    // An entity without the component: no command (the caller takes the snapshot step).
    CHECK(!UndoCmd::ValueCommand::Capture(world, {a}, {intensity}));

    // An entity gone: nothing is written, not even the slots that still resolve.
    auto both = UndoCmd::ValueCommand::Capture(world, {a, b}, {FieldId::Transform()});
    world.Registry.get<TransformComponent>(a).Position.y = 9.0f;
    world.Registry.get<TransformComponent>(b).Position.y = 9.0f;
    CHECK(both->CaptureAfter(world));
    world.DestroyEntityAndChildren(b);
    CHECK(!both->Apply(world, nullptr, false));
    CHECK(world.Registry.get<TransformComponent>(a).Position.y == 9.0f);
}

void TestReparentCommand() {
    UnitTestSupport::EnsureEngineComponents();
    World world;
    AssetLibrary assets;
    const entt::entity parent = world.CreateEmptyEntity({10, 0, 0}, {0, 90, 0}, {2, 2, 2}, "Parent");
    const entt::entity child = world.CreateEmptyEntity({1, 1, 1}, {0, 0, 0}, {1, 1, 1}, "Child");
    const entt::entity other = world.CreateEmptyEntity({}, {}, {1, 1, 1}, "Other");
    const std::string before = SceneSerializer::SaveToString(world, assets);

    auto cmd = UndoCmd::ValueCommand::Capture(world, {child, other}, {FieldId::Parent()});
    CHECK(cmd != nullptr);
    CHECK(world.SetParent(child, parent));
    CHECK(world.SetParent(other, parent));
    CHECK(cmd->CaptureAfter(world) && cmd->Changes());
    const std::string after = SceneSerializer::SaveToString(world, assets);

    CHECK(cmd->Apply(world, nullptr, false));
    CHECK(world.Registry.get<HierarchyComponent>(child).Parent == entt::null);
    CHECK(SceneSerializer::SaveToString(world, assets) == before); // the exact local transform comes back
    CHECK(cmd->Apply(world, nullptr, true));
    CHECK(world.Registry.get<HierarchyComponent>(child).Parent == parent);
    CHECK(SceneSerializer::SaveToString(world, assets) == after);
    std::vector<int> touched;
    cmd->Touched(touched);
    CHECK(touched.size() == 2);
}

void TestEntitiesCommandDeleteCreate() {
    UnitTestSupport::EnsureEngineComponents();
    World world;
    AssetLibrary assets;
    const entt::entity root = world.CreateEmptyEntity({}, {}, {1, 1, 1}, "Root");
    const entt::entity group = world.CreateEmptyEntity({5, 0, 0}, {0, 45, 0}, {1, 1, 1}, "Group");
    const entt::entity kid1 = world.CreateEmptyEntity({1, 0, 0}, {}, {1, 1, 1}, "Kid1");
    const entt::entity kid2 = world.CreateEmptyEntity({0, 1, 0}, {}, {1, 1, 1}, "Kid2");
    world.Registry.emplace<LightComponent>(kid2).Intensity = 4.0f;
    world.CreateEmptyEntity({}, {}, {1, 1, 1}, "Bystander");
    CHECK(world.SetParent(group, root) && world.SetParent(kid1, group) && world.SetParent(kid2, group));
    const int groupOrder = world.Registry.get<OrderComponent>(group).Value;
    const std::string before = SceneSerializer::SaveToString(world, assets);

    // Delete: the subtree (and only it) is held; undo brings it back with its orders, under its parent.
    auto del = UndoCmd::EntitiesCommand::Capture(world, {kid1, group}, /*presentAfter=*/false); // kid1 rides along
    CHECK(del && del->RootCount() == 1);
    std::vector<int> touched;
    del->Touched(touched);
    CHECK(touched.size() == 3);
    world.DestroyEntityAndChildren(group);
    const std::string deleted = SceneSerializer::SaveToString(world, assets);
    CHECK(del->Bytes() < before.size());
    CHECK(del->Apply(world, &assets, false));
    CHECK(SameScene(SceneSerializer::SaveToString(world, assets), before));
    const entt::entity restored = ByName(world, "Group");
    CHECK(restored != entt::null && world.Registry.get<OrderComponent>(restored).Value == groupOrder);
    CHECK(world.Registry.get<HierarchyComponent>(restored).Parent == ByName(world, "Root"));
    CHECK(world.Registry.get<LightComponent>(ByName(world, "Kid2")).Intensity == 4.0f);
    CHECK(del->Apply(world, &assets, true));
    CHECK(SameScene(SceneSerializer::SaveToString(world, assets), deleted));
    CHECK(del->Apply(world, &assets, false));
    CHECK(!del->Apply(world, &assets, false)); // its orders are taken: refused, nothing duplicated
    CHECK(SameScene(SceneSerializer::SaveToString(world, assets), before));

    // Create: undo removes it, redo brings it back as it was (the same order, under the same parent).
    const std::string noLamp = SceneSerializer::SaveToString(world, assets);
    const entt::entity lamp = world.CreateEmptyEntity({}, {}, {1, 1, 1}, "Lamp");
    world.Registry.emplace<LightComponent>(lamp);
    CHECK(world.SetParent(lamp, ByName(world, "Root")));
    const int lampOrder = world.Registry.get<OrderComponent>(lamp).Value;
    const std::string withLamp = SceneSerializer::SaveToString(world, assets);
    auto create = UndoCmd::EntitiesCommand::Capture(world, {lamp}, /*presentAfter=*/true);
    CHECK(create && create->PresentAfter());
    CHECK(create->Apply(world, &assets, false));
    CHECK(SameScene(SceneSerializer::SaveToString(world, assets), noLamp));
    CHECK(create->Apply(world, &assets, true));
    CHECK(SameScene(SceneSerializer::SaveToString(world, assets), withLamp));
    CHECK(world.Registry.get<OrderComponent>(ByName(world, "Lamp")).Value == lampOrder);
}

void TestSceneIndexSameOutside() {
    UnitTestSupport::EnsureEngineComponents();
    World world;
    AssetLibrary assets;
    const entt::entity a = world.CreateEmptyEntity({}, {}, {1, 1, 1}, "A");
    const entt::entity b = world.CreateEmptyEntity({}, {}, {1, 1, 1}, "B");
    const std::string s0 = SceneSerializer::SaveToString(world, assets);
    const int orderA = world.Registry.get<OrderComponent>(a).Value;
    world.Registry.get<NameComponent>(a).Name = "A2";
    const std::string s1 = SceneSerializer::SaveToString(world, assets);
    const auto i0 = UndoCmd::IndexScene(s0), i1 = UndoCmd::IndexScene(s1);
    CHECK(i0.Ok && i1.Ok && i0.Entities.size() == 2);
    CHECK(!UndoCmd::SameOutside(i0, i1, {}));
    CHECK(UndoCmd::SameOutside(i0, i1, {orderA}));
    world.SetParent(b, a); // a parent change shows on the child
    CHECK(!UndoCmd::SameOutside(i1, UndoCmd::IndexScene(SceneSerializer::SaveToString(world, assets)), {orderA}));
    world.SetParent(b, entt::null);
    world.Render.ExposureEV += 1.0f; // a scene setting
    CHECK(!UndoCmd::SameOutside(i1, UndoCmd::IndexScene(SceneSerializer::SaveToString(world, assets)), {orderA}));
    CHECK(!UndoCmd::IndexScene("{not json").Ok);
}

// The commands on the EditorLayer's history, mixed with snapshot steps.
void TestCommandsMixWithSnapshots() {
    UnitTestSupport::EnsureEngineComponents();
    ImGuiScope imgui;
    World world;
    AssetLibrary assets;
    for (int i = 0; i < 50; ++i) world.CreateEmptyEntity({(float)i, 0, 0}, {}, {1, 1, 1}, "Mix " + std::to_string(i));
    // A snapshot step's undo reloads the scene (new handles): entities are looked up by name each time.
    auto A = [&] { return ByName(world, "Mix 1"); };
    auto B = [&] { return ByName(world, "Mix 2"); };
    auto C = [&] { return ByName(world, "Mix 3"); };
    using T = UndoCommandTestAccess;
    EditorLayer editor;
    auto frame = [&](const std::function<void()>& body) {
        ImGui::NewFrame();
        T::Begin(editor, world, assets);
        body();
        T::Finish(editor, world);
        ImGui::Render();
    };
    frame([] {});
    const std::string s0 = SceneSerializer::SaveToString(world, assets);
    CHECK(T::Baseline(editor) == s0);

    // 1. A command step: no scene save at all (not when made, not on undo / redo).
    Profiler::BeginFrame();
    frame([&] {
        editor.BeginValueEdit(world, "Move", {A()}, {FieldId::Transform()});
        world.Registry.get<TransformComponent>(A()).Position.y = 5.0f;
    });
    Profiler::BeginFrame();
    for (const auto& sample : Profiler::GetLastFrame()) CHECK(sample.Name != std::string("Undo Scene Snapshot"));
    CHECK(T::Count(editor) == 1 && T::TopIsCommand(editor) && T::TopLabel(editor) == "Move");
    CHECK(T::BaselineReplay(editor) == 1);
    const std::string s1 = SceneSerializer::SaveToString(world, assets);

    // 2. A snapshot step after it (a control that writes, then asks for undo): the baseline is brought up to date.
    frame([&] {
        world.Render.ExposureEV += 1.0f;
        T::Snapshot(editor, world, "Edit Exposure");
    });
    // The control wrote before asking: that write is outside the command's entity, so the step's state is the
    // old text with the command re-applied (exact), not a save that would already hold the write.
    CHECK(T::Count(editor) == 2 && !T::TopIsCommand(editor) && T::TopReplay(editor) == 1);
    CHECK(T::BaselineReplay(editor) == 0);
    const std::string s2 = SceneSerializer::SaveToString(world, assets);
    CHECK(T::Baseline(editor) == s2);

    // 3. Another command, a reparent.
    frame([&] {
        editor.BeginValueEdit(world, "Reparent", {B()}, {FieldId::Parent()});
        world.SetParent(B(), C());
        editor.EndValueEdit(world);
    });
    CHECK(T::Count(editor) == 3 && T::TopIsCommand(editor));
    const std::string s3 = SceneSerializer::SaveToString(world, assets);

    // Undo all the way, then redo all the way: every state comes back.
    const int stepsBefore = T::CommandSteps(editor);
    T::Undo(editor, world, assets); CHECK(SceneSerializer::SaveToString(world, assets) == s2);
    T::Undo(editor, world, assets); CHECK(SceneSerializer::SaveToString(world, assets) == s1);
    T::Undo(editor, world, assets); CHECK(SceneSerializer::SaveToString(world, assets) == s0);
    CHECK(T::Count(editor) == 0 && T::RedoCount(editor) == 3);
    T::Redo(editor, world, assets); CHECK(SceneSerializer::SaveToString(world, assets) == s1);
    T::Redo(editor, world, assets); CHECK(SceneSerializer::SaveToString(world, assets) == s2);
    T::Redo(editor, world, assets); CHECK(SceneSerializer::SaveToString(world, assets) == s3);
    CHECK(T::CommandSteps(editor) == stepsBefore + 4);

    // 4. Merge: a slider's steps with one key are one step; back where it began, no step.
    const size_t count = T::Count(editor);
    for (int i = 1; i <= 3; ++i) {
        auto cmd = UndoCmd::ValueCommand::Capture(world, {C()}, {FieldId::Transform()});
        world.Registry.get<TransformComponent>(C()).Position.z = (float)i;
        cmd->CaptureAfter(world);
        editor.RecordCommand(cmd, "Slide", T::Selection(editor, world), 42);
    }
    CHECK(T::Count(editor) == count + 1);
    T::Undo(editor, world, assets);
    CHECK(SceneSerializer::SaveToString(world, assets) == s3);
    T::Redo(editor, world, assets);
    CHECK(world.Registry.get<TransformComponent>(C()).Position.z == 3.0f);
    {
        auto cmd = UndoCmd::ValueCommand::Capture(world, {C()}, {FieldId::Transform()});
        world.Registry.get<TransformComponent>(C()).Position.z = 4.0f;
        cmd->CaptureAfter(world);
        editor.RecordCommand(cmd, "Slide", {}, 7);
        auto undoIt = UndoCmd::ValueCommand::Capture(world, {C()}, {FieldId::Transform()});
        world.Registry.get<TransformComponent>(C()).Position.z = 3.0f;
        undoIt->CaptureAfter(world);
        editor.RecordCommand(undoIt, "Slide", {}, 7);
        CHECK(T::Count(editor) == count + 1); // pushed, then merged back to nothing and dropped
    }

    // 5. The stale-baseline net: a change with no step, made while commands are ahead of the baseline, is its own
    //    "Unrecorded Change" step, and undoing it keeps the commands' effect.
    frame([&] {
        editor.BeginValueEdit(world, "Move", {A()}, {FieldId::Transform()});
        world.Registry.get<TransformComponent>(A()).Position.y = 8.0f;
    });
    CHECK(T::BaselineReplay(editor) > 0);
    const std::string beforeSneak = SceneSerializer::SaveToString(world, assets);
    world.Registry.get<NameComponent>(ByName(world, "Mix 10")).Name = "Sneaky";
    CHECK(T::Journal(editor, world));
    CHECK(T::TopLabel(editor) == "Unrecorded Change" && T::TopReplay(editor) > 0);
    T::Undo(editor, world, assets);
    CHECK(SameScene(SceneSerializer::SaveToString(world, assets), beforeSneak));
    CHECK(world.Registry.get<TransformComponent>(ByName(world, "Mix 1")).Position.y == 8.0f);
    T::Undo(editor, world, assets); // the command under it
    CHECK(world.Registry.get<TransformComponent>(ByName(world, "Mix 1")).Position.y == 5.0f);
    T::Redo(editor, world, assets);
    T::Redo(editor, world, assets);
    CHECK(ByName(world, "Sneaky") != entt::null);

    // 6. The same through a snapshot step that starts while commands are ahead (a checkbox writes first): its
    //    undo takes back the stray change too, and the command's effect stays.
    frame([&] {
        editor.BeginValueEdit(world, "Move", {ByName(world, "Mix 1")}, {FieldId::Transform()});
        world.Registry.get<TransformComponent>(ByName(world, "Mix 1")).Position.y = 11.0f;
    });
    const std::string afterMove = SceneSerializer::SaveToString(world, assets);
    world.Registry.get<NameComponent>(ByName(world, "Mix 11")).Name = "Stray";
    frame([&] {
        world.Render.ExposureEV += 1.0f;
        T::Snapshot(editor, world, "Edit Exposure");
    });
    CHECK(!T::TopIsCommand(editor) && T::TopReplay(editor) > 0);
    T::Undo(editor, world, assets);
    CHECK(SameScene(SceneSerializer::SaveToString(world, assets), afterMove));
    T::Redo(editor, world, assets);
    CHECK(ByName(world, "Stray") != entt::null);

    // 7. Delete through the editor: a command step, undo restores the subtree.
    const std::string beforeDelete = SceneSerializer::SaveToString(world, assets);
    T::Select(editor, ByName(world, "Mix 3")); // Mix 2 is its child
    T::Delete(editor, world);
    CHECK(T::TopIsCommand(editor) && T::TopLabel(editor) == "Delete");
    CHECK(ByName(world, "Mix 2") == entt::null && ByName(world, "Mix 3") == entt::null);
    const std::string deleted = SceneSerializer::SaveToString(world, assets);
    T::Undo(editor, world, assets);
    CHECK(SameScene(SceneSerializer::SaveToString(world, assets), beforeDelete));
    CHECK(T::Selected(editor) == ByName(world, "Mix 3")); // the selection comes back with it
    T::Redo(editor, world, assets);
    CHECK(SameScene(SceneSerializer::SaveToString(world, assets), deleted));
    // A snapshot step on top of the delete, undone and redone across it.
    frame([&] {
        world.Render.ExposureEV += 1.0f;
        T::Snapshot(editor, world, "Edit Exposure");
    });
    T::Undo(editor, world, assets);
    T::Undo(editor, world, assets);
    CHECK(SameScene(SceneSerializer::SaveToString(world, assets), beforeDelete));
}

// Before / after on a large world (the Forest scene needs project assets, not in every checkout): one Inspector
// edit (a field changed once) and one gizmo drag (ten frames of moving, then release), first as the snapshot step
// (PushUndo: what they were before Phase 7b), then as the command step.
void TestUndoCommandCostOnLargeWorld() {
    UnitTestSupport::EnsureEngineComponents();
    ImGuiScope imgui;
    World world;
    AssetLibrary assets;
    constexpr int kEntities = 20000;
    for (int i = 0; i < kEntities; ++i) {
        const entt::entity e = world.CreateEmptyEntity({(float)(i % 200), 0, (float)(i / 200)}, {0, (float)(i % 360), 0},
                                                       {1, 1, 1}, "Tree " + std::to_string(i));
        if (i % 10 == 0) world.Registry.emplace<LightComponent>(e);
    }
    // A snapshot step's undo reloads the scene (new handles): looked up again before each measurement. Every
    // tenth one has a Light; this one does.
    entt::entity target = entt::null;
    using T = UndoCommandTestAccess;
    using Clock = std::chrono::steady_clock;
    auto ms = [](Clock::time_point t0) { return std::chrono::duration<double, std::milli>(Clock::now() - t0).count(); };
    EditorLayer editor;
    ImGui::NewFrame(); T::Begin(editor, world, assets); T::Finish(editor, world); ImGui::Render();
    const size_t sceneBytes = T::Baseline(editor).size();
    // One step already in the history, so each measured snapshot step leaves a patch under it (its lasting cost).
    ImGui::NewFrame(); T::Begin(editor, world, assets);
    world.Render.ExposureEV += 1.0f; T::Snapshot(editor, world, "Edit Exposure");
    T::Finish(editor, world); ImGui::Render();

    struct Cost { double EditMs = 0, UndoMs = 0, RedoMs = 0; size_t Bytes = 0; };
    auto inspectorEdit = [&](bool command) {
        Cost cost;
        target = ByName(world, "Tree 4320");
        auto t0 = Clock::now();
        ImGui::NewFrame(); T::Begin(editor, world, assets);
        if (command) editor.BeginValueEdit(world, "Edit Light", {target}, {UndoCmd::ReflectedField("Light", "Intensity")});
        world.Registry.get<LightComponent>(target).Intensity += 1.0f;
        if (command) editor.EndValueEdit(world);
        else T::Snapshot(editor, world, "Edit Light");
        T::Finish(editor, world); ImGui::Render();
        cost.EditMs = ms(t0);
        cost.Bytes = command ? T::TopCommandBytes(editor) : T::BelowTopDeltaBytes(editor);
        t0 = Clock::now(); T::Undo(editor, world, assets); cost.UndoMs = ms(t0);
        t0 = Clock::now(); T::Redo(editor, world, assets); cost.RedoMs = ms(t0);
        return cost;
    };
    auto gizmoDrag = [&](bool command) {
        Cost cost;
        target = ByName(world, "Tree 4320");
        auto t0 = Clock::now();
        for (int f = 0; f < 10; ++f) {
            ImGui::NewFrame(); T::Begin(editor, world, assets);
            if (f == 0) {
                if (command) editor.BeginValueEdit(world, "Move", {target}, {FieldId::Transform()});
                else T::Snapshot(editor, world, "Move");
            }
            world.Registry.get<TransformComponent>(target).Position.x += 0.1f;
            if (f == 9) T::Finish(editor, world); // released
            ImGui::Render();
        }
        cost.EditMs = ms(t0);
        cost.Bytes = command ? T::TopCommandBytes(editor) : T::BelowTopDeltaBytes(editor);
        t0 = Clock::now(); T::Undo(editor, world, assets); cost.UndoMs = ms(t0);
        t0 = Clock::now(); T::Redo(editor, world, assets); cost.RedoMs = ms(t0);
        return cost;
    };
    const Cost oldEdit = inspectorEdit(false), oldDrag = gizmoDrag(false);
    const size_t snapshotSteps = T::Count(editor);
    const Cost newEdit = inspectorEdit(true), newDrag = gizmoDrag(true);
    CHECK(T::Count(editor) == snapshotSteps + 2 && T::TopIsCommand(editor));
    CHECK(newEdit.Bytes > 0 && newEdit.Bytes < 1024 && newDrag.Bytes > 0 && newDrag.Bytes < 1024);
    CHECK(newEdit.EditMs < oldEdit.EditMs && newDrag.EditMs < oldDrag.EditMs);
    auto line = [](const char* what, const Cost& c) {
        std::cout << "[UndoCost]   " << what << ": step " << c.EditMs << " ms, undo " << c.UndoMs << " ms, redo " << c.RedoMs
                  << " ms, kept " << c.Bytes << " bytes\n";
    };
    std::cout << "[UndoCost] " << kEntities << " entities, scene text " << sceneBytes << " bytes (held once as the baseline)\n";
    line("inspector edit, snapshot", oldEdit);
    line("inspector edit, command ", newEdit);
    line("gizmo drag,     snapshot", oldDrag);
    line("gizmo drag,     command ", newDrag);
}
} // namespace

void RegisterUndoCommandTests(UnitTestSupport::TestList& tests) {
    tests.emplace_back("Undo commands: value edits do / undo / redo / merge, refused when an entity is gone", TestValueCommandDoUndoRedoMerge);
    tests.emplace_back("Undo commands: reparent restores the parent and the exact local transform", TestReparentCommand);
    tests.emplace_back("Undo commands: delete and create hold the subtree, orders and parent", TestEntitiesCommandDeleteCreate);
    tests.emplace_back("Undo commands: the scene index compares outside the commands' entities", TestSceneIndexSameOutside);
    tests.emplace_back("Undo commands mixed with snapshot steps: undo / redo, merge, the Unrecorded Change net, delete", TestCommandsMixWithSnapshots);
    tests.emplace_back("Undo commands: an inspector edit and a gizmo drag on 20k entities, snapshot vs command", TestUndoCommandCostOnLargeWorld);
}
