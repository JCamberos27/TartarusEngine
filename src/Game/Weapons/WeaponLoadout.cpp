#include "WeaponLoadout.h"

#include "WeaponActionTimeline.h"

void WeaponLoadout::Reset(int count, int active) {
    m_Count = count > 0 ? count : 0;
    m_Active = active >= 0 && active < m_Count ? active : 0;
    m_Pending = -1;
}

void WeaponLoadout::Select(int slot) {
    if (slot < 0 || slot >= m_Count) return;
    if (slot == m_Active && m_Pending < 0) return;
    m_Pending = slot;
}

void WeaponLoadout::Cycle(int dir) {
    if (m_Count < 2 || dir == 0) return;
    const int from = m_Pending >= 0 ? m_Pending : m_Active;
    Select(((from + (dir > 0 ? 1 : -1)) % m_Count + m_Count) % m_Count);
}

WeaponLoadout::Do WeaponLoadout::Step(const WeaponController& inHand) {
    if (m_Pending < 0) return Do::Nothing;
    if (inHand.Holstered()) {
        m_Active = m_Pending;
        m_Pending = -1;
        return Do::Swap;
    }
    return inHand.Timeline().Is("holster") ? Do::Nothing : Do::Holster;
}
