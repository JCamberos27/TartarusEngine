#pragma once
#include "Panels/InspectorPanel.h"

// How a material property edit is recorded. Scene objects' materials (Save empty): a drag or
// typed edit is one staged scene undo step, a one-click change pushes one first. A .mat file
// (Save set): saved after each finished edit, which records its own file undo step.
struct InspectorPanel::MaterialEdits {
    EditorLayer& Layer;
    World& W;
    std::function<void()> Save;
    void Begin() const { if (!Save) Layer.StageUndo(W); }
    void Commit() const { if (Save) Save(); else Layer.CommitStagedUndo(W, "Edit Material"); }
    template <class F> void Instant(const std::string& label, F&& apply) const {
        if (!Save) Layer.PushUndo(W, label);
        apply();
        if (Save) Save();
    }
};
