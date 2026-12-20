#include "Tests/FirstShotProbe.h"

#include "Game/Weapons/FirstPersonWeapon.h"
#include "Env.h"
#include "FrameLoads.h"
#include "Player.h"
#include "Profiler.h"

#include <algorithm>
#include <cstdio>
#include <iostream>

namespace {
// The probe's timeline, in frames after Play: presses and the switch.
int PressFrame(int gun, int shot) {
    return FirstShotProbe::kSettleFrames + gun * (FirstShotProbe::kShotsPerGun * FirstShotProbe::kShotGap + FirstShotProbe::kSwitchSettle) +
           shot * FirstShotProbe::kShotGap;
}
int SwitchFrame() { return PressFrame(0, FirstShotProbe::kShotsPerGun - 1) + FirstShotProbe::kShotGap; }

std::string TopScopes(const std::vector<Profiler::Entry>& entries) {
    std::vector<std::pair<float, std::string>> scopes;
    for (const Profiler::Entry& e : entries)
        if (e.Name != "Swap Buffers") scopes.emplace_back(e.Milliseconds, (e.Nested ? "  " : "") + e.Name);
    std::sort(scopes.begin(), scopes.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::string s;
    char buf[128];
    for (size_t i = 0; i < scopes.size() && i < 12 && scopes[i].first >= 0.5f; ++i) {
        std::snprintf(buf, sizeof(buf), "%s%s %.1f", s.empty() ? "" : ", ", scopes[i].second.c_str(), scopes[i].first);
        s += buf;
    }
    return s;
}
} // namespace

FirstShotProbe::FirstShotProbe() : m_On(Env::Int(Env::Var::FirstShotProbe, 0) != 0) {}

int FirstShotProbe::FramesNeeded() { return PressFrame(1, kShotsPerGun - 1) + kWindow + 2; }

void FirstShotProbe::Reset() {
    m_Frame = 0;
    m_HaveLast = false;
    m_Recent.clear();
    m_Shots.clear();
    if (m_On) FrameLoads::Enable(true);
}

void FirstShotProbe::BeforeFrame(Player& p, FirstPersonWeapon* w) {
    if (!m_On || Done()) return;
    p.ScriptedMove = true;
    p.ScriptMove = glm::vec2(0.0f);
    p.ScriptToggleView = p.ScriptSwapShoulder = p.ScriptJump = false;
    if (m_Frame == SwitchFrame() && SelectWeapon) {
        SelectWeapon(1 - InitialSlot);
        std::cout << "[FirstShot] switch to slot " << (1 - InitialSlot) << std::endl;
    }
    for (int gun = 0; gun < 2; ++gun)
        for (int shot = 0; shot < kShotsPerGun; ++shot)
            if (m_Frame == PressFrame(gun, shot)) {
                if (!w || !w->Spawned()) {
                    std::cout << "[FirstShot] frame " << m_Frame << ": no gun in hand to fire" << std::endl;
                    continue;
                }
                w->ScriptInput.FirePressed = w->ScriptInput.FireHeld = true;
                Shot s;
                s.Gun = w->Definition().DisplayName;
                s.Press = m_Frame;
                std::vector<double> sorted = m_Recent;
                std::sort(sorted.begin(), sorted.end());
                s.Baseline = sorted.empty() ? 0.0 : sorted[sorted.size() / 2];
                m_Shots.push_back(s);
            }
}

void FirstShotProbe::AfterFrame(FirstPersonWeapon* w) {
    if (!m_On || Done()) return;
    const auto now = std::chrono::steady_clock::now();
    const double ms = m_HaveLast ? std::chrono::duration<double, std::milli>(now - m_Last).count() : 0.0;
    m_Last = now;
    m_HaveLast = true;
    std::vector<FrameLoads::Event> loads;
    FrameLoads::Take(loads);
    const int frame = m_Frame++;
    if (!m_Pending.empty()) {
        char unscoped[64];
        std::snprintf(unscoped, sizeof(unscoped), " (wall %.1f, unscoped %.1f)", Profiler::LastFrameWallMs(), Profiler::LastFrameUnscopedMs());
        std::cout << m_Pending << "\n    cpu: " << TopScopes(Profiler::GetLastFrame()) << unscoped << std::endl;
        m_Pending.clear();
    }
    Shot* in = nullptr; // the shot whose window this frame is in
    for (Shot& s : m_Shots)
        if (frame >= s.Press && frame <= s.Press + kWindow) in = &s;
    if (in) {
        if (in->Fired < 0 && w && w->Spawned() && w->Controller().ShotsThisStep() > 0) in->Fired = frame;
        if (ms > in->Worst) {
            in->Worst = ms;
            in->WorstFrame = frame;
        }
        if (ms > kSlowMs || ms > in->Baseline + 4.0) {
            // Its profiler scopes are read at the next call (Profiler::GetLastFrame is the frame before the one running).
            char line[160];
            std::snprintf(line, sizeof(line), "[FirstShot] %s press+%d: %.1f ms", in->Gun.c_str(), frame - in->Press, ms);
            m_Pending = std::string(line) + "\n    loads: " + (loads.empty() ? "none" : FrameLoads::Summarize(loads));
        }
        if (frame == in->Press + kWindow) {
            int index = 0;
            for (const Shot& s : m_Shots) index += s.Gun == in->Gun ? 1 : 0;
            char line[200];
            std::snprintf(line, sizeof(line), "[FirstShot] %s shot %d: worst %.1f ms at press+%d (fired at +%d); settled %.1f ms", in->Gun.c_str(),
                          index, in->Worst, in->WorstFrame - in->Press, in->Fired < 0 ? -1 : in->Fired - in->Press, in->Baseline);
            std::cout << line << std::endl;
        }
    } else {
        m_Recent.push_back(ms);
        if (m_Recent.size() > 60) m_Recent.erase(m_Recent.begin());
    }
}
