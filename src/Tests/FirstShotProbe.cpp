#include "Tests/FirstShotProbe.h"

#include "Game/Weapons/FirstPersonWeapon.h"
#include "Env.h"
#include "FrameLoads.h"
#include "Player.h"
#include "CascadedShadowMap.h"
#include "Profiler.h"

#include <algorithm>
#include <cctype>
#include <cmath>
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

FirstShotProbe::Kind FirstShotProbe::KindOf(int frame) const {
    if (frame < kSettleFrames - 60) return Other;
    for (const Shot& s : m_Shots) {
        if (frame >= s.Press && frame < s.Press + kLitFrames) return Lit;
        if (frame >= s.Press && frame < s.Press + 60) return Other; // the rest of the shot (the bolt, the case, a pump)
    }
    if (frame >= SwitchFrame() && frame < SwitchFrame() + kSwitchSettle - 30) return Other; // the other gun coming up
    // The sun's far cascades take turns every FarRefresh() frames, and the presses are a multiple of that apart: every
    // shot frame lands on the same turn. Quiet frames on another turn would make it look dearer (or cheaper) than it is.
    const int period = CascadedShadowMap::FarRefresh();
    if (((frame - PressFrame(0, 0)) % period + period) % period != 0) return Other;
    return Quiet;
}

void FirstShotProbe::Report() const {
    const auto table = [](const char* what, const Sums& quiet, const Sums& lit) {
        if (!quiet.Frames || !lit.Frames) {
            std::cout << "[FirstShot] " << what << ": no frames to compare" << std::endl;
            return;
        }
        char buf[200];
        std::snprintf(buf, sizeof(buf), "[FirstShot] %s per shot frame: %.2f ms vs %.2f quiet (+%.2f; %d shot frames, %d quiet)", what,
                      lit.FrameMs / lit.Frames, quiet.FrameMs / quiet.Frames, lit.FrameMs / lit.Frames - quiet.FrameMs / quiet.Frames,
                      lit.Frames, quiet.Frames);
        std::cout << buf << std::endl;
        std::vector<std::pair<double, std::string>> grew;
        std::map<std::string, double> names;
        for (const auto& [n, v] : quiet.Scopes) names[n] = 0.0;
        for (const auto& [n, v] : lit.Scopes) names[n] = 0.0;
        for (const auto& [n, v] : names) {
            const auto q = quiet.Scopes.find(n);
            const auto l = lit.Scopes.find(n);
            const double qm = q == quiet.Scopes.end() ? 0.0 : q->second / quiet.Frames;
            const double lm = l == lit.Scopes.end() ? 0.0 : l->second / lit.Frames;
            if (std::abs(lm - qm) >= 0.1) grew.emplace_back(lm - qm, n + " " + std::to_string(qm).substr(0, 5) + " -> " + std::to_string(lm).substr(0, 5));
        }
        std::sort(grew.begin(), grew.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        for (const auto& [d, line] : grew) {
            std::snprintf(buf, sizeof(buf), "[FirstShot]   %+.2f %s", d, line.c_str());
            std::cout << buf << std::endl;
        }
    };
    table("cpu", m_Cpu[Quiet], m_Cpu[Lit]);
    table("gpu", m_Gpu[Quiet], m_Gpu[Lit]);
}

FirstShotProbe::FirstShotProbe()
    : m_On(Env::Int(Env::Var::FirstShotProbe, 0) != 0), m_CaptureDir(Env::Str(Env::Var::FirstShotCaptures)) {}

int FirstShotProbe::FramesNeeded() { return PressFrame(1, kShotsPerGun - 1) + kWindow + 2; }

void FirstShotProbe::Reset() {
    m_Frame = 0;
    for (Sums* s : {&m_Cpu[0], &m_Cpu[1], &m_Gpu[0], &m_Gpu[1]}) *s = Sums{};
    m_GpuKinds.clear();
    m_GpuSeen = Profiler::FrameSerial();
    m_Reported = false;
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

void FirstShotProbe::AfterFrame(FirstPersonWeapon* w, const std::function<bool(const std::string&, const std::string&)>& capture) {
    if (!m_On || Done()) return;
    const auto now = std::chrono::steady_clock::now();
    const double ms = m_HaveLast ? std::chrono::duration<double, std::milli>(now - m_Last).count() : 0.0;
    m_Last = now;
    m_HaveLast = true;
    std::vector<FrameLoads::Event> loads;
    FrameLoads::Take(loads);
    const int frame = m_Frame++;
    if (!m_CaptureDir.empty() && capture)
        for (std::size_t i = 0; i < m_Shots.size(); ++i)
            if (m_Shots[i].Press == frame) {
                std::string name = m_Shots[i].Gun + "_shot" + std::to_string(i % kShotsPerGun + 1);
                for (char& c : name) if (!std::isalnum((unsigned char)c) && c != '_') c = '_';
                if (!capture(m_CaptureDir, name)) std::cout << "[FirstShot] couldn't capture " << name << std::endl;
            }
    // The profiler's last frame is the one before this; the GPU's land a few frames late, by serial.
    const auto add = [](Sums& sums, const std::vector<Profiler::Entry>& entries, double frameMs) {
        for (const Profiler::Entry& e : entries)
            if (e.Name != "Swap Buffers") sums.Scopes[(e.Nested ? "  " : "") + e.Name] += e.Milliseconds;
        sums.FrameMs += frameMs;
        ++sums.Frames;
    };
    if (const Kind k = KindOf(frame - 1); k != Other) add(m_Cpu[k], Profiler::GetLastFrame(), Profiler::LastFrameWallMs());
    m_GpuKinds[Profiler::FrameSerial()] = KindOf(frame);
    Profiler::ForEachGpuFrameAfter(m_GpuSeen, [&](const Profiler::GpuFrameResult& r) {
        m_GpuSeen = r.Serial;
        const auto it = m_GpuKinds.find(r.Serial);
        if (it == m_GpuKinds.end()) return;
        if (it->second != Other && r.Scopes && r.FrameMs >= 0.0f) add(m_Gpu[it->second], *r.Scopes, r.FrameMs);
        m_GpuKinds.erase(m_GpuKinds.begin(), std::next(it));
    });
    if (Done() && !m_Reported) {
        m_Reported = true;
        Report();
    }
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
