#include "AudioVoicePool.h"

#include <algorithm>
#include <cmath>

namespace AudioVoicePool {

float DistanceGain(const Info& v, float distance) {
    const float mn = std::max(v.MinDistance, 0.01f);
    const float mx = std::max(v.MaxDistance, mn + 0.01f);
    const float d = std::clamp(distance, mn, mx);
    switch (v.Model) {
        case Falloff::Linear: {
            const float g = 1.0f - v.Rolloff * (d - mn) / (mx - mn);
            return std::clamp(g, 0.0f, 1.0f);
        }
        case Falloff::Exponential: return std::pow(d / mn, -std::max(v.Rolloff, 0.0f));
        case Falloff::Inverse:
        default: return mn / (mn + v.Rolloff * (d - mn));
    }
}

float Audibility(const Info& v, const float listener[3]) {
    if (!v.Spatial) return v.Gain;
    const float dx = v.Position[0] - listener[0], dy = v.Position[1] - listener[1], dz = v.Position[2] - listener[2];
    return v.Gain * DistanceGain(v, std::sqrt(dx * dx + dy * dy + dz * dz));
}

std::uint8_t DefaultPriority(int bus) {
    switch (bus) {
        case 0: return 192; // Weapons
        case 2: return 144; // Ambience
        default: return 96; // Footsteps (and anything else)
    }
}

void Pool::Reset() {
    for (std::uint32_t i = 0; i < kMaxVoices; ++i) {
        m_Slots[i].Used = false;
        m_Slots[i].Generation = 1;
        m_Slots[i].I = Info{};
        m_FreeStack[i] = kMaxVoices - 1 - i; // slot 0 comes off the stack first
    }
    m_FreeCount = kMaxVoices;
    for (std::uint32_t& n : m_PerBus) n = 0;
    m_Active = 0;
    m_Seq = m_Stolen = m_Rejected = 0;
}

void Pool::SetLimits(const Limits& limits) {
    m_Limits = limits;
    m_Limits.Total = std::clamp<std::uint32_t>(limits.Total, 1, kMaxVoices);
}

Pool::Decision Pool::Decide(const Info& incoming, const float listener[3]) const {
    Decision d;
    const int bus = std::clamp<int>(incoming.Bus, 0, kBuses - 1);
    const bool busFull = m_PerBus[bus] >= m_Limits.PerBus[bus];
    const bool totalFull = m_Active >= m_Limits.Total || m_FreeCount == 0;
    if (!busFull && !totalFull) {
        d.V = Verdict::Free;
        d.Slot = m_FreeStack[m_FreeCount - 1];
        return d;
    }
    // Full: a voice has to give way. A full bus gives up one of its own (that frees both caps at once); otherwise any bus will do.
    const float inAud = Audibility(incoming, listener);
    bool found = false;
    std::uint32_t best = 0;
    float bestAud = 0.0f;
    for (std::uint32_t i = 0; i < kMaxVoices; ++i) {
        const Slot& s = m_Slots[i];
        if (!s.Used) continue;
        if (busFull && s.I.Bus != bus) continue;
        const float aud = Audibility(s.I, listener);
        bool better = !found;
        if (found) {
            const Slot& b = m_Slots[best];
            if (s.I.Priority != b.I.Priority) better = s.I.Priority < b.I.Priority;
            else if (aud != bestAud) better = aud < bestAud;
            else better = s.I.Seq < b.I.Seq;
        }
        if (better) {
            found = true;
            best = i;
            bestAud = aud;
        }
    }
    if (!found) return d; // Reject: nothing it may replace (a cap of 0 on its bus)
    const Info& victim = m_Slots[best].I;
    const bool wins = incoming.Priority > victim.Priority || (incoming.Priority == victim.Priority && inAud >= bestAud);
    if (!wins) return d;
    d.V = Verdict::Steal;
    d.Slot = best;
    return d;
}

std::uint16_t Pool::Occupy(std::uint32_t slot, const Info& info) {
    if (slot >= kMaxVoices || m_Slots[slot].Used) return 0;
    // Off the free stack: the top for a slot Decide offered or a stolen one just Released, else found by a scan (rare).
    for (std::uint32_t k = m_FreeCount; k-- > 0;) {
        if (m_FreeStack[k] != slot) continue;
        m_FreeStack[k] = m_FreeStack[--m_FreeCount];
        break;
    }
    Slot& s = m_Slots[slot];
    s.Used = true;
    s.I = info;
    s.I.Bus = (std::uint8_t)std::clamp<int>(info.Bus, 0, kBuses - 1);
    s.I.Seq = ++m_Seq;
    ++m_PerBus[s.I.Bus];
    ++m_Active;
    return s.Generation;
}

void Pool::Release(std::uint32_t slot) {
    if (slot >= kMaxVoices || !m_Slots[slot].Used) return;
    Slot& s = m_Slots[slot];
    s.Used = false;
    s.Generation = s.Generation == 0xFFFF ? 1 : (std::uint16_t)(s.Generation + 1);
    --m_PerBus[s.I.Bus];
    --m_Active;
    m_FreeStack[m_FreeCount++] = slot;
}

} // namespace AudioVoicePool
