#include "FirstPersonWeaponGameplay.h"
#include "WeaponPrefab.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {
float Bound(float v, float fallback, float low, float high) { return std::clamp(std::isfinite(v) ? v : fallback, low, high); }
bool Fail(std::string& error, const char* why) { error = why; return false; }
}

bool NormalizeWeaponGameplay(FirstPersonWeaponGameplay& w, std::string& error) {
    if (!(w.RoundsPerMinute > 0.0f) || !std::isfinite(w.RoundsPerMinute)) return Fail(error, "'gameplay.rpm' must be a positive number");
    if (!(w.ReloadHoldSeconds > 0.0f)) return Fail(error, "'gameplay.reloadHoldSeconds' must be positive");
    if (w.BurstRounds < 0 || w.BurstRounds > 32) return Fail(error, "gameplay.burstRounds must be an integer from 0 to 32");
    w.Magazine = std::max(1, w.Magazine);
    w.Pellets = std::clamp(w.Pellets, 1, 64);
    w.BulletHoleRadius = Bound(w.BulletHoleRadius, 0.004f, 0.0f, 0.1f);
    w.CycleDelay = Bound(w.CycleDelay, 0.1f, 0.0f, 2.0f);
    w.SpreadHip = Bound(w.SpreadHip, 0.0f, 0.0f, 45.0f);
    w.SpreadAds = Bound(w.SpreadAds, 0.0f, 0.0f, 45.0f);
    w.Damage = Bound(w.Damage, 34.0f, 0.0f, 10000.0f);
    w.HeadMultiplier = Bound(w.HeadMultiplier, 3.0f, 0.0f, 100.0f);
    w.LimbMultiplier = Bound(w.LimbMultiplier, 0.75f, 0.0f, 100.0f);
    w.FalloffStart = Bound(w.FalloffStart, 25.0f, 0.0f, 10000.0f);
    w.FalloffEnd = std::max(w.FalloffStart, Bound(w.FalloffEnd, 60.0f, 0.0f, 10000.0f));
    w.FalloffMin = Bound(w.FalloffMin, 0.6f, 0.0f, 1.0f);
    // Fed to physics and the zeroing every round: a NaN here (a hand-edited prefab) spread into the world.
    w.ImpactImpulse = Bound(w.ImpactImpulse, 0.0f, 0.0f, 100000.0f);
    w.ImpactMaxSpeed = Bound(w.ImpactMaxSpeed, 8.0f, 0.0f, 1000.0f);
    w.ZeroDistance = Bound(w.ZeroDistance, 25.0f, 0.0f, 10000.0f);
    w.RegripMin = Bound(w.RegripMin, 10.0f, 0.0f, 3600.0f);
    w.RegripMax = Bound(w.RegripMax, 20.0f, 0.0f, 3600.0f);
    if (w.RegripMax < w.RegripMin) std::swap(w.RegripMin, w.RegripMax);
    error.clear();
    return true;
}

