#include "FirstPersonPresentation.h"
#include "FirstPersonPresentationInternal.h"

#include "Components.h"
#include "GameModuleAPI.h"
#include "Log.h"
#include "Model.h"
#include "World.h"

#include <algorithm>
#include <string>

// FirstPersonPresentation: the weapon's attachments while it is in hand - picking them in Play (CycleAttachment) and
// the stock parts they hide.

using namespace FirstPersonPresentationDetail;

namespace {
const char* KindName(Gameplay::AttachmentKind kind) {
    return kind == Gameplay::AttachmentKind::Muzzle ? "Muzzle" : kind == Gameplay::AttachmentKind::Grip ? "Handguard" : "Optic";
}
} // namespace

void FirstPersonPresentation::RefreshAttachmentState() {
    m_AttachmentHidden.clear();
    if (m_WeaponModel)
        for (const std::string& name : m_Attachments.HiddenWeaponNodes()) {
            const int n = m_WeaponModel->NodeIndex(name);
            if (n >= 0) m_AttachmentHidden.push_back(n);
            else Log::Warn("Weapon attachment: the gun has no '" + name + "' bone to hide (Hide Weapon Nodes).");
        }
}

void FirstPersonPresentation::CycleAttachment(Gameplay::AttachmentKind kind) {
    if (!IsActive() || !m_Equipped || !m_World || m_Slot < 0 || m_Slot >= (int)m_SlotAttachmentSelections.size()) return;
    const int k = (int)kind, n = m_Attachments.Count(kind);
    if (n < 2) return;
    std::array<int, 3> pick = m_Attachments.Indices();
    pick[k] = (std::max(pick[k], 0) + 1) % n;
    m_Attachments.Load(*m_World, m_WeaponParticles, pick);
    m_SlotAttachmentSelections[m_Slot] = m_Attachments.Indices();
    m_WorldAttachments.Load(*m_World, m_WorldWeaponParticles, m_Attachments.Indices());
    ApplyMuzzleAttachment();
    RefreshAttachmentState();
    WeaponSound(m_SetFile, "firemode"); // the click of a part going on (no attach take of its own yet)
    const auto* a = m_Attachments.Selected(kind);
    const auto* name = a && m_World->Registry.valid(a->Entity) ? m_World->Registry.try_get<NameComponent>(a->Entity) : nullptr;
    Log::Info(std::string(KindName(kind)) + ": " + (name ? name->Name : std::string("?")));
}
