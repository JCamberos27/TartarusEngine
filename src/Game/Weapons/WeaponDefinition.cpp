#include "WeaponDefinition.h"

#include "RotationMath.h"
#include "WeaponTimeWarp.h"

#include <json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

// Ordered: events at the same time keep the file's order (mag_in before ammo_refill).
using json = nlohmann::ordered_json;

namespace {

bool Finite(const glm::vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// Field readers: each records the first problem in `err` (with the field's path) and leaves the value at its default.
struct Reader {
    std::string err;
    bool Ok() const { return err.empty(); }
    void Fail(const std::string& path, const std::string& why) {
        if (err.empty()) err = path + ": " + why;
    }
    const json* Obj(const json& j, const char* key, const std::string& path, bool required) {
        auto it = j.find(key);
        if (it == j.end()) {
            if (required) Fail(path + key, "missing");
            return nullptr;
        }
        if (!it->is_object()) {
            Fail(path + key, "must be an object");
            return nullptr;
        }
        return &*it;
    }
    void Str(const json& j, const char* key, std::string& out, const std::string& path, bool required) {
        auto it = j.find(key);
        if (it == j.end()) {
            if (required) Fail(path + key, "missing");
            return;
        }
        if (!it->is_string()) return Fail(path + key, "must be a string");
        out = it->get<std::string>();
    }
    void Num(const json& j, const char* key, float& out, const std::string& path, bool required) {
        auto it = j.find(key);
        if (it == j.end()) {
            if (required) Fail(path + key, "missing");
            return;
        }
        if (!it->is_number()) return Fail(path + key, "must be a number");
        out = it->get<float>();
        if (!std::isfinite(out)) Fail(path + key, "must be finite");
    }
    void Int(const json& j, const char* key, int& out, const std::string& path, bool required) {
        auto it = j.find(key);
        if (it == j.end()) {
            if (required) Fail(path + key, "missing");
            return;
        }
        if (!it->is_number_integer()) return Fail(path + key, "must be a whole number");
        out = it->get<int>();
    }
    void Bool(const json& j, const char* key, bool& out, const std::string& path) {
        auto it = j.find(key);
        if (it == j.end()) return;
        if (!it->is_boolean()) return Fail(path + key, "must be true or false");
        out = it->get<bool>();
    }
    // A turn as [w, x, y, z] (normalised; must not be zero).
    bool Quat(const json& v, glm::quat& out, const std::string& path) {
        if (!v.is_array() || v.size() != 4 || !v[0].is_number() || !v[1].is_number() || !v[2].is_number() || !v[3].is_number()) {
            Fail(path, "must be [w, x, y, z]");
            return false;
        }
        const glm::quat q(v[0].get<float>(), v[1].get<float>(), v[2].get<float>(), v[3].get<float>());
        const float len = glm::length(q);
        if (!std::isfinite(len) || len < 1e-6f) {
            Fail(path, "must be a non-zero, finite quaternion");
            return false;
        }
        out = std::abs(len - 1.0f) > 1e-4f ? q / len : q; // (as written when unit: the file reads back as it was saved)
        return true;
    }
    void Vec3(const json& j, const char* key, glm::vec3& out, const std::string& path) {
        auto it = j.find(key);
        if (it == j.end()) return;
        if (!it->is_array() || it->size() != 3 || !(*it)[0].is_number() || !(*it)[1].is_number() || !(*it)[2].is_number())
            return Fail(path + key, "must be [x, y, z]");
        out = glm::vec3((*it)[0].get<float>(), (*it)[1].get<float>(), (*it)[2].get<float>());
        if (!Finite(out)) Fail(path + key, "must be finite");
    }
    void Trs(const json& j, WeaponTRS& out, const std::string& path) {
        Vec3(j, "position", out.Position, path);
        Vec3(j, "rotation", out.Rotation, path);
        Vec3(j, "scale", out.Scale, path);
    }
    void Socket(const json& j, const char* key, WeaponSocket& out, const std::string& path, bool required) {
        const json* o = Obj(j, key, path, required);
        if (!o) return;
        const std::string p = path + key + ".";
        Str(*o, "bone", out.Bone, p, true);
        Trs(*o, out.Offset, p);
    }
    void Events(const json& j, const char* key, std::vector<WeaponEvent>& out, const std::string& path) {
        out.clear();
        auto it = j.find(key);
        if (it == j.end()) return;
        if (!it->is_object()) return Fail(path + key, "must be an object of name: seconds");
        // name: seconds, or name: [seconds, ...] for an event that happens more than once (each round into a cylinder).
        for (auto e = it->begin(); e != it->end(); ++e) {
            const bool list = e.value().is_array();
            if (list && e.value().empty()) return Fail(path + key + "." + e.key(), "must list at least one time");
            for (const json& v : list ? e.value() : json::array({e.value()})) {
                if (!v.is_number()) return Fail(path + key + "." + e.key(), "must be a number (seconds) or a list of them");
                const float t = v.get<float>();
                if (!std::isfinite(t)) return Fail(path + key + "." + e.key(), "must be finite");
                out.push_back({e.key(), t});
            }
        }
        std::stable_sort(out.begin(), out.end(), [](const WeaponEvent& a, const WeaponEvent& b) { return a.Time < b.Time; });
    }
};

template <typename E, std::size_t N>
bool ParseEnum(const std::string& s, const std::pair<const char*, E> (&table)[N], E& out) {
    for (const auto& [name, value] : table)
        if (s == name) {
            out = value;
            return true;
        }
    return false;
}

const std::pair<const char*, WeaponClass> kClasses[] = {
    {"rifle", WeaponClass::Rifle}, {"shotgun", WeaponClass::Shotgun}, {"pistol", WeaponClass::Pistol}};
const std::pair<const char*, WeaponFireMode> kModes[] = {{"semi", WeaponFireMode::Semi}, {"auto", WeaponFireMode::Auto}};
const std::pair<const char*, WeaponHolsterSlot> kSlots[] = {{"back_primary", WeaponHolsterSlot::BackPrimary},
                                                            {"back_secondary", WeaponHolsterSlot::BackSecondary},
                                                            {"hip", WeaponHolsterSlot::Hip}};
const std::pair<const char*, WeaponCycle> kCycles[] = {{"self", WeaponCycle::Self}, {"pump", WeaponCycle::Pump}};

template <typename E, std::size_t N>
const char* EnumName(E v, const std::pair<const char*, E> (&table)[N]) {
    for (const auto& [name, value] : table)
        if (v == value) return name;
    return "?";
}

bool ValidId(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    return true;
}

nlohmann::ordered_json OVec(const glm::vec3& v) { return nlohmann::ordered_json::array({v.x, v.y, v.z}); }
nlohmann::ordered_json OTrs(const WeaponTRS& t, nlohmann::ordered_json o = nlohmann::ordered_json::object()) {
    if (t.Position != glm::vec3(0.0f)) o["position"] = OVec(t.Position);
    if (t.Rotation != glm::vec3(0.0f)) o["rotation"] = OVec(t.Rotation);
    if (t.Scale != glm::vec3(1.0f)) o["scale"] = OVec(t.Scale);
    return o;
}
nlohmann::ordered_json OSocket(const WeaponSocket& s) {
    nlohmann::ordered_json o;
    o["bone"] = s.Bone;
    return OTrs(s.Offset, o);
}
nlohmann::ordered_json OEvents(const std::vector<WeaponEvent>& events) {
    nlohmann::ordered_json o = nlohmann::ordered_json::object();
    for (const WeaponEvent& e : events) {
        if (!o.contains(e.Name)) o[e.Name] = e.Time;
        else if (o[e.Name].is_array()) o[e.Name].push_back(e.Time);
        else o[e.Name] = nlohmann::ordered_json::array({o[e.Name].get<float>(), e.Time});
    }
    return o;
}
} // namespace

const char* WeaponClassName(WeaponClass c) { return EnumName(c, kClasses); }
const char* WeaponFireModeName(WeaponFireMode m) { return EnumName(m, kModes); }
const char* WeaponHolsterSlotName(WeaponHolsterSlot s) { return EnumName(s, kSlots); }
const char* WeaponCycleName(WeaponCycle c) { return EnumName(c, kCycles); }

float WeaponFire::DamageAt(float distance) const {
    if (!(distance > FalloffStart)) return Damage;
    if (!(FalloffEnd > FalloffStart) || distance >= FalloffEnd) return Damage * FalloffMin;
    const float t = (distance - FalloffStart) / (FalloffEnd - FalloffStart);
    return Damage * (1.0f + (FalloffMin - 1.0f) * t);
}

WeaponReloadKind WeaponReloadKindFor(WeaponClass c) {
    return c == WeaponClass::Shotgun ? WeaponReloadKind::PerRound : WeaponReloadKind::Magazine;
}

glm::mat4 WeaponTRS::Matrix() const {
    glm::mat4 m = glm::mat4_cast(QuaternionFromEulerYXZ(Rotation));
    m[0] *= Scale.x;
    m[1] *= Scale.y;
    m[2] *= Scale.z;
    m[3] = glm::vec4(Position, 1.0f);
    return m;
}

const WeaponEvent* WeaponAction::FindEvent(const std::string& name) const {
    for (const WeaponEvent& e : Events)
        if (e.Name == name) return &e;
    return nullptr;
}

const WeaponAction* WeaponDefinition::FindAction(const std::string& id) const {
    for (const WeaponAction& a : Actions)
        if (a.Id == id) return &a;
    return nullptr;
}

std::vector<WeaponActionRequirement> WeaponRequiredActions(WeaponClass c) {
    if (WeaponReloadKindFor(c) == WeaponReloadKind::PerRound)
        return {{"fire", {"shot"}},           {"reload_start", {}}, {"reload_loop", {"round_in"}},
                {"reload_end", {}},           {"draw", {}},         {"holster", {}}};
    return {{"fire", {"shot"}},
            {"tac_reload", {"mag_out", "mag_in", "ammo_refill"}},
            {"empty_reload", {"mag_out", "mag_in", "ammo_refill", "chamber"}},
            {"draw", {}},
            {"holster", {}}};
}

bool WeaponDefinition::FromJsonString(const std::string& text, WeaponDefinition& out, std::string& error) {
    const json root = json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (root.is_discarded()) {
        error = "not valid JSON";
        return false;
    }
    if (!root.is_object()) {
        error = "the file must hold one JSON object";
        return false;
    }
    Reader r;
    WeaponDefinition d;
    r.Int(root, "version", d.Version, "", true);
    if (r.Ok() && d.Version != 1) r.Fail("version", "unsupported (this build reads version 1)");
    r.Str(root, "id", d.Id, "", true);
    r.Str(root, "displayName", d.DisplayName, "", true);
    r.Str(root, "caliber", d.Caliber, "", false);
    std::string cls;
    r.Str(root, "class", cls, "", true);
    if (r.Ok() && !ParseEnum(cls, kClasses, d.Class)) r.Fail("class", "'" + cls + "' is not rifle, shotgun or pistol");
    if (const json* m = r.Obj(root, "models", "", true)) {
        r.Str(*m, "weapon", d.WeaponModel, "models.", true);
        r.Str(*m, "fpArms", d.ArmsModel, "models.", true);
    }
    if (const json* tp = r.Obj(root, "thirdPerson", "", true)) {
        r.Socket(*tp, "attach", d.ThirdPersonAttach, "thirdPerson.", true);
        r.Socket(*tp, "actionAttach", d.ThirdPersonActionAttach, "thirdPerson.", false);
        r.Vec3(*tp, "aimOffset", d.ThirdPersonAimOffset, "thirdPerson.");
        r.Bool(*tp, "cheekWeld", d.ThirdPersonCheekWeld, "thirdPerson.");
        r.Num(*tp, "cheekLift", d.ThirdPersonCheekLift, "thirdPerson.", false);
        r.Num(*tp, "crouchUpright", d.ThirdPersonCrouchUpright, "thirdPerson.", false);
        r.Vec3(*tp, "leftHandShift", d.ThirdPersonLeftHandShift, "thirdPerson.");
        auto hand = [&](const char* key, WeaponDefinition::ThirdPersonHand& h) {
            const json* lh = r.Obj(*tp, key, "thirdPerson.", false);
            if (!lh) return;
            const std::string p = std::string("thirdPerson.") + key + ".";
            h = {};
            h.HasPose = lh->contains("position");
            r.Vec3(*lh, "position", h.Position, p);
            bool ok = true;
            if (auto it = lh->find("rotation"); it != lh->end()) ok = r.Quat(*it, h.Rotation, p + "rotation");
            if (const json* fs = r.Obj(*lh, "fingers", p, false))
                for (auto it = fs->begin(); it != fs->end(); ++it) {
                    glm::quat q(1.0f, 0.0f, 0.0f, 0.0f);
                    if (!r.Quat(it.value(), q, p + "fingers." + it.key())) ok = false;
                    h.Fingers.emplace_back(it.key(), q);
                }
            if (const json* fs = r.Obj(*lh, "aimFingers", p, false))
                for (auto it = fs->begin(); it != fs->end(); ++it) {
                    glm::quat q(1.0f, 0.0f, 0.0f, 0.0f);
                    if (!r.Quat(it.value(), q, p + "aimFingers." + it.key())) ok = false;
                    h.AimFingers.emplace_back(it.key(), q);
                }
            h.Valid = ok;
        };
        hand("leftHand", d.ThirdPersonLeftHand);
        hand("rightHand", d.ThirdPersonRightHand);
        r.Bool(*tp, "levelSights", d.ThirdPersonLevelSights, "thirdPerson.");
        r.Bool(*tp, "holdOnHand", d.ThirdPersonHoldOnHand, "thirdPerson.");
        r.Bool(*tp, "holdOnGrip", d.ThirdPersonHoldOnGrip, "thirdPerson.");
        r.Bool(*tp, "drawLeftEase", d.ThirdPersonDrawLeftEase, "thirdPerson.");
        r.Bool(*tp, "stockToShoulder", d.ThirdPersonStockToShoulder, "thirdPerson.");
        r.Bool(*tp, "stockInCarry", d.ThirdPersonStockInCarry, "thirdPerson.");
        r.Bool(*tp, "torsoGuard", d.ThirdPersonTorsoGuard, "thirdPerson.");
        r.Bool(*tp, "torsoGuardHip", d.ThirdPersonTorsoGuardHip, "thirdPerson.");
        r.Vec3(*tp, "butt", d.ThirdPersonButt, "thirdPerson.");
        if (const json* h = r.Obj(*tp, "holster", "thirdPerson.", true)) {
            std::string slot;
            r.Str(*h, "slot", slot, "thirdPerson.holster.", true);
            if (r.Ok() && !ParseEnum(slot, kSlots, d.HolsterSlot))
                r.Fail("thirdPerson.holster.slot", "'" + slot + "' is not back_primary, back_secondary or hip");
            r.Str(*h, "bone", d.Holster.Bone, "thirdPerson.holster.", true);
            r.Trs(*h, d.Holster.Offset, "thirdPerson.holster.");
            if (const json* sl = r.Obj(*h, "sling", "thirdPerson.holster.", false)) {
                d.HolsterSling = true;
                r.Vec3(*sl, "grip", d.HolsterSlingGrip, "thirdPerson.holster.sling.");
                r.Num(*sl, "tilt", d.HolsterSlingTilt, "thirdPerson.holster.sling.", false);
                if (const json* fo = r.Obj(*sl, "fold", "thirdPerson.holster.sling.", false)) {
                    r.Str(*fo, "node", d.HolsterSlingFoldNode, "thirdPerson.holster.sling.fold.", true);
                    r.Num(*fo, "side", d.HolsterSlingFoldSide, "thirdPerson.holster.sling.fold.", false);
                }
            }
        }
    }
    if (const json* s = r.Obj(root, "sockets", "", true)) {
        r.Socket(*s, "leftHandGrip", d.LeftHandGrip, "sockets.", true);
        r.Socket(*s, "muzzle", d.Muzzle, "sockets.", true);
        r.Str(*s, "magazineBone", d.MagazineBone, "sockets.", false);
        r.Str(*s, "shellBone", d.ShellBone, "sockets.", false);
    }
    if (auto at = root.find("attachments"); at != root.end()) {
        if (!at->is_array()) r.Fail("attachments", "must be an array");
        else
            for (size_t i = 0; i < at->size(); ++i) {
                const json& o = (*at)[i];
                const std::string p = "attachments[" + std::to_string(i) + "].";
                if (!o.is_object()) {
                    r.Fail(p, "must be an object");
                    break;
                }
                WeaponAttachment a;
                r.Str(o, "id", a.Id, p, true);
                r.Str(o, "name", a.Name, p, true);
                r.Str(o, "slot", a.Slot, p, false);
                r.Str(o, "bone", a.Bone, p, true);
                r.Trs(o, a.Mount, p);
                r.Vec3(o, "exit", a.Exit, p);
                r.Num(o, "flashScale", a.FlashScale, p, false);
                r.Str(o, "shotSound", a.ShotSound, p, false);
                r.Str(o, "muzzleFx", a.MuzzleFx, p, false);
                for (const char* key : {"models", "hideBones"}) {
                    auto& list = std::string(key) == "models" ? a.Models : a.HideBones;
                    if (auto l = o.find(key); l != o.end()) {
                        if (!l->is_array()) r.Fail(p + key, "must be an array of strings");
                        else
                            for (const json& m : *l)
                                if (m.is_string()) list.push_back(m.get<std::string>());
                                else r.Fail(p + key, "must be an array of strings");
                    }
                }
                if (r.Ok() && a.Models.empty()) r.Fail(p + "models", "empty");
                if (r.Ok() && !(a.FlashScale >= 0.0f)) r.Fail(p + "flashScale", "must be >= 0");
                d.Attachments.push_back(std::move(a));
            }
    }
    if (const json* f = r.Obj(root, "fire", "", true)) {
        r.Num(*f, "rpm", d.Fire.Rpm, "fire.", true);
        r.Int(*f, "magazine", d.Fire.Magazine, "fire.", true);
        r.Bool(*f, "chamber", d.Fire.Chamber, "fire.");
        r.Bool(*f, "cylinder", d.Fire.Cylinder, "fire.");
        r.Num(*f, "range", d.Fire.Range, "fire.", false);
        std::string cycle;
        r.Str(*f, "cycle", cycle, "fire.", false);
        if (!cycle.empty() && !ParseEnum(cycle, kCycles, d.Fire.Cycle)) r.Fail("fire.cycle", "must be \"self\" or \"pump\"");
        r.Num(*f, "cycleDelay", d.Fire.CycleDelay, "fire.", false);
        if (d.Fire.CycleDelay < 0.0f || d.Fire.CycleDelay > 2.0f) r.Fail("fire.cycleDelay", "must be 0..2 seconds");
        if (d.Fire.CycleDelay > 0.0f && d.Fire.Cycle != WeaponCycle::Pump) r.Fail("fire.cycleDelay", "only a pump gun has one");
        r.Num(*f, "doubleActionPull", d.Fire.DoubleActionPull, "fire.", false);
        if (d.Fire.DoubleActionPull < 0.0f || d.Fire.DoubleActionPull > 0.5f) r.Fail("fire.doubleActionPull", "must be 0..0.5 seconds");
        r.Int(*f, "pellets", d.Fire.Pellets, "fire.", false);
        r.Num(*f, "spreadHip", d.Fire.SpreadHip, "fire.", false);
        r.Num(*f, "spreadAim", d.Fire.SpreadAim, "fire.", false);
        r.Num(*f, "impulse", d.Fire.Impulse, "fire.", false);
        r.Num(*f, "maxPushSpeed", d.Fire.MaxPushSpeed, "fire.", false);
        r.Num(*f, "holeRadius", d.Fire.HoleRadius, "fire.", false);
        if (d.Fire.Pellets < 1 || d.Fire.Pellets > 32) r.Fail("fire.pellets", "must be 1..32");
        if (d.Fire.SpreadHip < 0.0f || d.Fire.SpreadHip > 45.0f || d.Fire.SpreadAim < 0.0f || d.Fire.SpreadAim > 45.0f)
            r.Fail("fire.spreadHip", "spreads must be 0..45 degrees");
        if (d.Fire.Impulse < 0.0f || d.Fire.MaxPushSpeed < 0.0f) r.Fail("fire.impulse", "must not be negative");
        if (d.Fire.HoleRadius < 0.0f || d.Fire.HoleRadius > 0.05f) r.Fail("fire.holeRadius", "must be 0..0.05 m");
        if (const json* t = r.Obj(*f, "tracer", "fire.", false)) {
            const std::string p = "fire.tracer.";
            WeaponTracer& tr = d.Fire.Tracer;
            r.Bool(*t, "enabled", tr.Enabled, p);
            r.Num(*t, "width", tr.Width, p, false);
            r.Num(*t, "minAngle", tr.MinAngle, p, false);
            r.Num(*t, "headSize", tr.HeadSize, p, false);
            r.Num(*t, "intensity", tr.Intensity, p, false);
            r.Vec3(*t, "color", tr.Color, p);
            r.Num(*t, "trail", tr.Trail, p, false);
            r.Num(*t, "burnTime", tr.BurnTime, p, false);
            r.Num(*t, "pelletScale", tr.PelletScale, p, false);
            r.Num(*t, "pelletIntensity", tr.PelletIntensity, p, false);
            if (tr.Width <= 0.0f || tr.Width > 0.2f) r.Fail("fire.tracer.width", "must be 0..0.2 m");
            if (tr.MinAngle < 0.0f || tr.HeadSize < 0.0f || tr.Intensity < 0.0f)
                r.Fail("fire.tracer.intensity", "minAngle, headSize and intensity must not be negative");
            if (tr.Trail < 0.0f || tr.Trail > 0.5f) r.Fail("fire.tracer.trail", "must be 0..0.5 s");
            if (tr.BurnTime < 0.05f || tr.BurnTime > 20.0f) r.Fail("fire.tracer.burnTime", "must be 0.05..20 s");
            if (tr.PelletScale <= 0.0f || tr.PelletScale > 2.0f || tr.PelletIntensity < 0.0f || tr.PelletIntensity > 2.0f)
                r.Fail("fire.tracer.pelletScale", "pelletScale and pelletIntensity must be 0..2");
        }
        if (const json* bl = r.Obj(*f, "ballistics", "fire.", false)) {
            const std::string p = "fire.ballistics.";
            WeaponBallistics& b = d.Fire.Ballistics;
            r.Num(*bl, "velocity", b.Velocity, p, false);
            r.Num(*bl, "massGrams", b.MassGrams, p, false);
            r.Num(*bl, "diameterMm", b.DiameterMm, p, false);
            r.Num(*bl, "dragCoefficient", b.DragCoefficient, p, false);
            if (b.Velocity < 50.0f || b.Velocity > 2000.0f) r.Fail("fire.ballistics.velocity", "must be 50..2000 m/s");
            if (b.MassGrams < 0.1f || b.MassGrams > 100.0f) r.Fail("fire.ballistics.massGrams", "must be 0.1..100 g");
            if (b.DiameterMm < 1.0f || b.DiameterMm > 30.0f) r.Fail("fire.ballistics.diameterMm", "must be 1..30 mm");
            if (b.DragCoefficient < 0.0f || b.DragCoefficient > 1.5f) r.Fail("fire.ballistics.dragCoefficient", "must be 0..1.5");
        }
        if (const json* dmg = r.Obj(*f, "damage", "fire.", false)) {
            const std::string p = "fire.damage.";
            r.Num(*dmg, "base", d.Fire.Damage, p, true);
            r.Num(*dmg, "head", d.Fire.HeadMultiplier, p, false);
            r.Num(*dmg, "limb", d.Fire.LimbMultiplier, p, false);
            r.Num(*dmg, "falloffStart", d.Fire.FalloffStart, p, false);
            r.Num(*dmg, "falloffEnd", d.Fire.FalloffEnd, p, false);
            r.Num(*dmg, "falloffMin", d.Fire.FalloffMin, p, false);
            if (d.Fire.Damage < 0.0f || d.Fire.FalloffEnd < d.Fire.FalloffStart) r.Fail("fire.damage", "base >= 0, falloffEnd >= falloffStart");
        }
        auto modes = f->find("modes");
        if (modes == f->end()) r.Fail("fire.modes", "missing");
        else if (!modes->is_array() || modes->empty()) r.Fail("fire.modes", "must be a list such as [\"auto\", \"semi\"]");
        else {
            d.Fire.Modes.clear();
            for (const json& m : *modes) {
                WeaponFireMode mode;
                if (!m.is_string() || !ParseEnum(m.get<std::string>(), kModes, mode)) {
                    r.Fail("fire.modes", "each mode must be \"semi\" or \"auto\"");
                    break;
                }
                d.Fire.Modes.push_back(mode);
            }
        }
        if (d.Fire.DoubleActionPull > 0.0f &&
            std::find(d.Fire.Modes.begin(), d.Fire.Modes.end(), WeaponFireMode::Auto) != d.Fire.Modes.end())
            r.Fail("fire.doubleActionPull", "a double-action gun fires semi only");
    }
    if (const json* fp = r.Obj(root, "firstPerson", "", true)) {
        WeaponFirstPersonView& v = d.FirstPerson;
        const std::string p = "firstPerson.";
        r.Str(*fp, "anchorBone", v.AnchorBone, p, false);
        if (const json* view = r.Obj(*fp, "view", p, false)) r.Trs(*view, v.View, p + "view.");
        if (const json* cam = r.Obj(*fp, "camera", p, false)) v.HasCamera = true, r.Trs(*cam, v.Camera, p + "camera.");
        r.Str(*fp, "socket", v.Socket, p, false);
        r.Str(*fp, "weaponRoot", v.WeaponRoot, p, false);
        if (const json* mount = r.Obj(*fp, "mount", p, false)) r.Trs(*mount, v.Mount, p + "mount.");
        r.Str(*fp, "idleClip", v.IdleClip, p, true);
        r.Str(*fp, "aimClip", v.AimClip, p, false);
        r.Socket(*fp, "sight", v.Sight, p, false);
        r.Num(*fp, "aimBlendTime", v.AimBlendTime, p, false);
        r.Num(*fp, "aimFovScale", v.AimFovScale, p, false);
        r.Num(*fp, "aimZoom", v.AimZoom, p, false);
        r.Num(*fp, "aimZoomTime", v.AimZoomTime, p, false);
        if (v.AimZoom != 0.0f && !(v.AimZoom >= 1.0f && v.AimZoom <= 8.0f)) r.Fail("firstPerson.aimZoom", "must be 0 (aimFovScale) or 1..8");
        if (!(v.AimZoomTime >= 0.0f && v.AimZoomTime <= 1.0f)) r.Fail("firstPerson.aimZoomTime", "must be 0..1 s");
        r.Vec3(*fp, "aimViewOffset", v.AimViewOffset, p);
        if (fp->contains("bodyFraming")) v.HasBodyFraming = true, r.Vec3(*fp, "bodyFraming", v.BodyFraming, p);
        if (const json* hf = r.Obj(*fp, "hipFraming", p, false)) {
            v.HasHipFraming = true;
            r.Vec3(*hf, "offset", v.HipFramingOffset, p + "hipFraming.");
            r.Vec3(*hf, "rotation", v.HipFramingRotation, p + "hipFraming.");
        }
        r.Num(*fp, "viewModelFov", v.ViewModelFov, p, false);
        r.Num(*fp, "aimViewModelZoom", v.AimViewModelZoom, p, false);
        if (v.ViewModelFov != 0.0f && !(v.ViewModelFov >= 10.0f && v.ViewModelFov <= 120.0f))
            r.Fail("firstPerson.viewModelFov", "must be 0 (the world's) or 10..120 degrees");
        if (!(v.AimViewModelZoom >= 1.0f && v.AimViewModelZoom <= 4.0f)) r.Fail("firstPerson.aimViewModelZoom", "must be 1..4");
        r.Num(*fp, "recoilKickDegrees", v.RecoilKickDegrees, p, false);
        r.Bool(*fp, "hipFireClip", v.HipFireClip, p);
        if (const json* spare = r.Obj(*fp, "spareMagazine", p, false)) {
            auto bones = spare->find("bones");
            if (bones != spare->end()) {
                if (!bones->is_array()) r.Fail(p + "spareMagazine.bones", "must be a list of bone names");
                else
                    for (const json& b : *bones)
                        if (b.is_string()) v.SpareMagazineBones.push_back(b.get<std::string>());
                        else r.Fail(p + "spareMagazine.bones", "must be a list of bone names");
            }
            r.Num(*spare, "grabDistance", v.SpareMagazineGrabDistance, p + "spareMagazine.", false);
        }
        if (const json* mv = r.Obj(*fp, "movement", p, false)) {
            const std::string mp = p + "movement.";
            r.Str(*mv, "walk", v.Move.WalkClip, mp, false);
            r.Str(*mv, "sprintIn", v.Move.SprintInClip, mp, false);
            r.Str(*mv, "sprint", v.Move.SprintClip, mp, false);
            r.Str(*mv, "sprintOut", v.Move.SprintOutClip, mp, false);
            r.Num(*mv, "blendTime", v.Move.BlendTime, mp, false);
            r.Num(*mv, "adsWalkScale", v.Move.AdsWalkScale, mp, false);
            r.Num(*mv, "phaseOffset", v.Move.PhaseOffset, mp, false);
        }
    }
    if (const json* feel = r.Obj(root, "feel", "", false)) {
        r.Str(*feel, "recoil", d.Feel.Recoil, "feel.", false);
        r.Str(*feel, "cameraShake", d.Feel.CameraShake, "feel.", false);
        r.Str(*feel, "muzzleFx", d.Feel.MuzzleFx, "feel.", false);
        r.Str(*feel, "sway", d.Feel.Sway, "feel.", false);
    }
    if (const json* ej = r.Obj(root, "eject", "", false)) {
        WeaponEject& e = d.Eject;
        const std::string p = "eject.";
        e.Enabled = true;
        r.Str(*ej, "model", e.Model, p, true);
        r.Str(*ej, "material", e.Material, p, false);
        r.Str(*ej, "liveModel", e.LiveModel, p, false);
        r.Str(*ej, "bone", e.Bone, p, false);
        r.Str(*ej, "on", e.On, p, false);
        r.Vec3(*ej, "origin", e.Origin, p);
        r.Vec3(*ej, "direction", e.Direction, p);
        if (auto os = ej->find("origins"); os != ej->end()) {
            if (!os->is_array()) r.Fail(p + "origins", "must be a list of [x, y, z]");
            else
                for (const json& o : *os) {
                    if (!o.is_array() || o.size() != 3 || !o[0].is_number() || !o[1].is_number() || !o[2].is_number()) {
                        r.Fail(p + "origins", "must be a list of [x, y, z]");
                        break;
                    }
                    e.Origins.emplace_back(o[0].get<float>(), o[1].get<float>(), o[2].get<float>());
                }
        }
        r.Num(*ej, "speed", e.Speed, p, false);
        r.Num(*ej, "speedJitter", e.SpeedJitter, p, false);
        r.Num(*ej, "spread", e.Spread, p, false);
        r.Num(*ej, "spin", e.Spin, p, false);
        if (r.Ok() && !(glm::length(e.Direction) > 1e-4f)) r.Fail(p + "direction", "must not be zero");
        if (r.Ok() && !(e.Speed >= 0.0f && e.Speed <= 30.0f)) r.Fail(p + "speed", "must be 0..30 m/s");
        if (r.Ok() && !(e.SpeedJitter >= 0.0f && e.SpeedJitter <= 1.0f)) r.Fail(p + "speedJitter", "must be 0..1");
        if (r.Ok() && !(e.Spread >= 0.0f && e.Spread <= 90.0f)) r.Fail(p + "spread", "must be 0..90 degrees");
        if (r.Ok() && !(e.Spin >= 0.0f && e.Spin <= 200.0f)) r.Fail(p + "spin", "must be 0..200 rad/s");
        if (r.Ok() && e.On.empty()) r.Fail(p + "on", "must be \"shot\" or an event name");
        if (r.Ok() && !e.LiveModel.empty() && (e.On == "shot" || e.Origins.empty()))
            r.Fail(p + "liveModel", "needs 'origins' (one a chamber) and an event to dump them on");
    }
    if (const json* actions = r.Obj(root, "actions", "", true)) {
        for (auto it = actions->begin(); it != actions->end() && r.Ok(); ++it) {
            const std::string p = "actions." + it.key() + ".";
            if (!it.value().is_object()) {
                r.Fail("actions." + it.key(), "must be an object");
                break;
            }
            const json& a = it.value();
            WeaponAction act;
            act.Id = it.key();
            act.Aimable = act.Id == "fire";
            r.Num(a, "duration", act.Duration, p, true);
            r.Bool(a, "aimable", act.Aimable, p);
            r.Bool(a, "fidget", act.Fidget, p);
            r.Bool(a, "keepGrip", act.KeepGrip, p);
            r.Bool(a, "firstPersonOnly", act.FirstPersonOnly, p);
            r.Events(a, "events", act.Events, p);
            r.Events(a, "sounds", act.Sounds, p);
            if (const json* fp = r.Obj(a, "firstPerson", p, false)) {
                r.Str(*fp, "arms", act.FirstPerson.Arms, p + "firstPerson.", false);
                r.Str(*fp, "weapon", act.FirstPerson.Weapon, p + "firstPerson.", false);
                r.Str(*fp, "lastShotWeapon", act.FirstPerson.LastShotWeapon, p + "firstPerson.", false);
                if (r.Ok() && !act.FirstPerson.LastShotWeapon.empty() && act.Id != "fire")
                    r.Fail(p + "firstPerson.lastShotWeapon", "only the fire has a last shot");
                r.Num(*fp, "clipLength", act.FirstPerson.Timing.Length, p + "firstPerson.", false);
                if (const json* sh = r.Obj(*fp, "shellInHand", p + "firstPerson.", false)) {
                    r.Trs(*sh, act.FirstPerson.ShellInHand, p + "firstPerson.shellInHand.");
                    act.FirstPerson.HasShellInHand = true;
                }
                r.Events(*fp, "clipEvents", act.FirstPerson.Timing.Events, p + "firstPerson.");
            }
            if (const json* tp = r.Obj(a, "thirdPerson", p, false)) {
                r.Str(*tp, "body", act.ThirdPerson.Body, p + "thirdPerson.", false);
                r.Num(*tp, "clipLength", act.ThirdPerson.Timing.Length, p + "thirdPerson.", false);
                r.Events(*tp, "clipEvents", act.ThirdPerson.Timing.Events, p + "thirdPerson.");
                r.Bool(*tp, "onHand", act.ThirdPerson.OnHand, p + "thirdPerson.");
                if (const json* sh = r.Obj(*tp, "shellInHand", p + "thirdPerson.", false)) {
                    r.Trs(*sh, act.ThirdPerson.ShellInHand, p + "thirdPerson.shellInHand.");
                    act.ThirdPerson.HasShellInHand = true;
                }
                r.Bool(*tp, "leftHandOnGun", act.ThirdPerson.LeftHandOnGun, p + "thirdPerson.");
                if (const json* c = r.Obj(*tp, "crouch", p + "thirdPerson.", false)) {
                    r.Str(*c, "body", act.ThirdPerson.CrouchBody, p + "thirdPerson.crouch.", true);
                    r.Num(*c, "clipLength", act.ThirdPerson.CrouchTiming.Length, p + "thirdPerson.crouch.", false);
                    r.Events(*c, "clipEvents", act.ThirdPerson.CrouchTiming.Events, p + "thirdPerson.crouch.");
                }
            }
            d.Actions.push_back(std::move(act));
        }
    }
    if (!r.Ok()) {
        error = r.err;
        return false;
    }
    std::string why;
    if (!d.Validate(why)) {
        error = why;
        return false;
    }
    out = std::move(d);
    return true;
}

bool WeaponDefinition::LoadFile(const std::string& path, WeaponDefinition& out, std::string& error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        error = "can't open '" + path + "'";
        return false;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    if (!FromJsonString(ss.str(), out, error)) {
        error = path + ": " + error;
        return false;
    }
    return true;
}

bool WeaponDefinition::Validate(std::string& error) const {
    auto fail = [&](const std::string& why) {
        error = why;
        return false;
    };
    if (!ValidId(Id)) return fail("id: must be lower-case letters, digits and _ (\"" + Id + "\")");
    if (DisplayName.empty()) return fail("displayName: empty");
    if (WeaponModel.empty()) return fail("models.weapon: empty");
    if (ArmsModel.empty()) return fail("models.fpArms: empty");
    if (ThirdPersonAttach.Bone.empty()) return fail("thirdPerson.attach.bone: empty");
    if (Holster.Bone.empty()) return fail("thirdPerson.holster.bone: empty");
    if (Muzzle.Bone.empty()) return fail("sockets.muzzle.bone: empty");
    if (LeftHandGrip.Bone.empty()) return fail("sockets.leftHandGrip.bone: empty");
    if (ReloadKind() == WeaponReloadKind::Magazine && MagazineBone.empty() && !Fire.Cylinder)
        return fail("sockets.magazineBone: a magazine-fed weapon needs its magazine bone");
    if (!(Fire.Rpm > 0.0f)) return fail("fire.rpm: must be above 0");
    if (Fire.Magazine < 1) return fail("fire.magazine: must be at least 1");
    if (Fire.Modes.empty()) return fail("fire.modes: empty");
    if (!(Fire.Range > 0.0f)) return fail("fire.range: must be above 0");
    if (FirstPerson.IdleClip.empty()) return fail("firstPerson.idleClip: empty");
    if (!(FirstPerson.AimBlendTime >= 0.0f)) return fail("firstPerson.aimBlendTime: must not be negative");
    if (!(FirstPerson.Move.BlendTime >= 0.0f)) return fail("firstPerson.movement.blendTime: must not be negative");
    if (!(FirstPerson.Move.AdsWalkScale >= 0.0f)) return fail("firstPerson.movement.adsWalkScale: must not be negative");
    if (!(std::fabs(FirstPerson.Move.PhaseOffset) <= 0.5f)) return fail("firstPerson.movement.phaseOffset: must be within -0.5..0.5");
    if (!(FirstPerson.AimFovScale > 0.1f && FirstPerson.AimFovScale <= 1.0f))
        return fail("firstPerson.aimFovScale: must be in (0.1, 1]");
    for (const WeaponAction& a : Actions) {
        const std::string p = "actions." + a.Id;
        if (!ValidId(a.Id)) return fail(p + ": action names are lower-case letters, digits and _");
        if (!(a.Duration > 0.0f)) return fail(p + ".duration: must be above 0");
        for (const WeaponEvent& e : a.Events) {
            if (!ValidId(e.Name)) return fail(p + ".events: '" + e.Name + "' is not a valid event name");
            if (e.Time < 0.0f || e.Time > a.Duration)
                return fail(p + ".events." + e.Name + ": " + std::to_string(e.Time) + " s is outside the action (0 .. " +
                            std::to_string(a.Duration) + " s)");
        }
        for (const WeaponEvent& e : a.Sounds) {
            if (!ValidId(e.Name)) return fail(p + ".sounds: '" + e.Name + "' is not a valid sound name");
            if (e.Time < 0.0f || e.Time > a.Duration)
                return fail(p + ".sounds." + e.Name + ": " + std::to_string(e.Time) + " s is outside the action (0 .. " +
                            std::to_string(a.Duration) + " s)");
        }
        for (const WeaponClipTiming* t : {&a.FirstPerson.Timing, &a.ThirdPerson.Timing, &a.ThirdPerson.CrouchTiming}) {
            const std::string side = t == &a.FirstPerson.Timing ? ".firstPerson" : t == &a.ThirdPerson.Timing ? ".thirdPerson" : ".thirdPerson.crouch";
            if (t->Length < 0.0f) return fail(p + side + ".clipLength: must not be negative");
            if (t->Events.empty()) continue;
            if (!(t->Length > 0.0f)) return fail(p + side + ".clipLength: needed with clipEvents");
            for (const WeaponEvent& e : t->Events)
                if (e.Time < 0.0f || e.Time > t->Length)
                    return fail(p + side + ".clipEvents." + e.Name + ": outside the clip (0 .. " + std::to_string(t->Length) +
                                " s)");
            WeaponTimeWarp w;
            std::string why;
            if (!WeaponTimeWarp::Build(a.Duration, a.Events, t->Length, t->Events, w, &why)) return fail(p + side + ": " + why);
        }
    }
    for (const WeaponActionRequirement& req : WeaponRequiredActions(Class)) {
        const WeaponAction* a = FindAction(req.Action);
        if (!a) return fail(std::string("actions.") + req.Action + ": a " + WeaponClassName(Class) + " needs it");
        for (const char* e : req.Events) {
            // A cylinder may be loaded a round at a time (a round_in per chamber) instead of all at once.
            if (Fire.Cylinder && std::string(e) == "ammo_refill" && a->FindEvent("round_in")) continue;
            if (!a->FindEvent(e)) return fail(std::string("actions.") + req.Action + ".events." + e + ": missing");
        }
        if (a->FirstPerson.Arms.empty() && a->FirstPerson.Weapon.empty())
            return fail(std::string("actions.") + req.Action + ".firstPerson: names no clip");
    }
    // A magazine goes out before the new one goes in, and the gun is only refilled once it is in.
    if (ReloadKind() == WeaponReloadKind::Magazine) {
        for (const char* id : {"tac_reload", "empty_reload"}) {
            const WeaponAction* a = FindAction(id);
            const float out = a->FindEvent("mag_out")->Time, in = a->FindEvent("mag_in")->Time;
            if (!(out < in)) return fail(std::string("actions.") + id + ": mag_out must come before mag_in");
            if (!a->FindEvent("ammo_refill")) {
                // Round by round (a cylinder): one round_in per chamber, all after the empties are out and before
                // the crane closes; the chamber event (if any) after the last.
                int rounds = 0;
                float last = out;
                for (const WeaponEvent& e : a->Events) {
                    if (e.Name != "round_in") continue;
                    if (e.Time < out || e.Time > in)
                        return fail(std::string("actions.") + id + ".events.round_in: every round goes in between mag_out and mag_in");
                    ++rounds;
                    last = std::max(last, e.Time);
                }
                if (rounds != Fire.Magazine)
                    return fail(std::string("actions.") + id + ".events.round_in: " + std::to_string(rounds) + " rounds for " +
                                std::to_string(Fire.Magazine) + " chambers");
                if (const WeaponEvent* chamber = a->FindEvent("chamber"); chamber && chamber->Time < last)
                    return fail(std::string("actions.") + id + ": chamber must not come before the last round_in");
                continue;
            }
            const float refill = a->FindEvent("ammo_refill")->Time;
            if (refill < in) return fail(std::string("actions.") + id + ": ammo_refill must not come before mag_in");
            if (const WeaponEvent* chamber = a->FindEvent("chamber"); chamber && chamber->Time < refill)
                return fail(std::string("actions.") + id + ": chamber must not come before ammo_refill");
        }
    }
    if (ReloadKind() == WeaponReloadKind::PerRound) {
        for (const char* id : {"reload_start_empty", "reload_loop_end"})
            if (const WeaponAction* a = FindAction(id); a && !a->FindEvent("round_in"))
                return fail(std::string("actions.") + id + ".events.round_in: missing");
        if (const WeaponAction* a = FindAction("reload_start_empty"); a && !Fire.Chamber)
            return fail("actions.reload_start_empty: loads the chamber, and this gun has none (fire.chamber)");
    }
    for (const WeaponAction& a : Actions) {
        if (!a.FirstPerson.HasShellInHand) continue;
        if (ShellBone.empty()) return fail("actions." + a.Id + ".firstPerson.shellInHand: needs sockets.shellBone");
        if (!a.FindEvent("round_in")) return fail("actions." + a.Id + ".firstPerson.shellInHand: needs a round_in event");
    }
    if (Fire.Cycle == WeaponCycle::Pump) {
        if (!Fire.Chamber) return fail("fire.cycle: a pump gun needs a chamber (fire.chamber)");
        const WeaponAction* pump = FindAction("pump");
        if (!pump) return fail("actions.pump: a pump gun needs it");
        if (!pump->FindEvent("chamber")) return fail("actions.pump.events.chamber: missing");
        if (pump->FirstPerson.Arms.empty() && pump->FirstPerson.Weapon.empty())
            return fail("actions.pump.firstPerson: names no clip");
    }
    if (const WeaponEvent* shot = FindAction("fire")->FindEvent("shot"); shot && shot->Time != 0.0f)
        return fail("actions.fire.events.shot: the shot leaves at 0 (the trigger press starts the action)");
    return true;
}

std::string WeaponDefinition::ToJsonString() const {
    using oj = nlohmann::ordered_json;
    oj j;
    j["version"] = Version;
    j["id"] = Id;
    j["displayName"] = DisplayName;
    if (!Caliber.empty()) j["caliber"] = Caliber;
    j["class"] = WeaponClassName(Class);
    j["models"] = oj{{"weapon", WeaponModel}, {"fpArms", ArmsModel}};
    oj holster;
    holster["slot"] = WeaponHolsterSlotName(HolsterSlot);
    holster["bone"] = Holster.Bone;
    holster = OTrs(Holster.Offset, holster);
    if (HolsterSling) {
        holster["sling"] = oj{{"grip", {HolsterSlingGrip.x, HolsterSlingGrip.y, HolsterSlingGrip.z}}, {"tilt", HolsterSlingTilt}};
        if (!HolsterSlingFoldNode.empty()) holster["sling"]["fold"] = oj{{"node", HolsterSlingFoldNode}, {"side", HolsterSlingFoldSide}};
    }
    j["thirdPerson"] = oj{{"attach", OSocket(ThirdPersonAttach)}, {"holster", holster}};
    if (ThirdPersonAimOffset != glm::vec3(0.0f))
        j["thirdPerson"]["aimOffset"] = {ThirdPersonAimOffset.x, ThirdPersonAimOffset.y, ThirdPersonAimOffset.z};
    if (ThirdPersonCheekWeld) j["thirdPerson"]["cheekWeld"] = true;
    if (ThirdPersonCheekLift != 0.0f) j["thirdPerson"]["cheekLift"] = ThirdPersonCheekLift;
    if (ThirdPersonCrouchUpright >= 0.0f) j["thirdPerson"]["crouchUpright"] = ThirdPersonCrouchUpright;
    if (ThirdPersonLevelSights) j["thirdPerson"]["levelSights"] = true;
    if (ThirdPersonHoldOnHand) j["thirdPerson"]["holdOnHand"] = true;
    if (ThirdPersonHoldOnGrip) j["thirdPerson"]["holdOnGrip"] = true;
    if (ThirdPersonDrawLeftEase) j["thirdPerson"]["drawLeftEase"] = true;
    if (ThirdPersonStockToShoulder) j["thirdPerson"]["stockToShoulder"] = true;
    if (!ThirdPersonStockInCarry) j["thirdPerson"]["stockInCarry"] = false;
    if (!ThirdPersonTorsoGuard) j["thirdPerson"]["torsoGuard"] = false;
    if (!ThirdPersonTorsoGuardHip) j["thirdPerson"]["torsoGuardHip"] = false;
    if (ThirdPersonButt != glm::vec3(0.0f)) j["thirdPerson"]["butt"] = {ThirdPersonButt.x, ThirdPersonButt.y, ThirdPersonButt.z};
    if (ThirdPersonLeftHandShift != glm::vec3(0.0f))
        j["thirdPerson"]["leftHandShift"] = {ThirdPersonLeftHandShift.x, ThirdPersonLeftHandShift.y, ThirdPersonLeftHandShift.z};
    const auto handOut = [&](const char* key, const ThirdPersonHand& h) {
        if (!h.Valid) return;
        const auto q4 = [](const glm::quat& q) { return oj::array({q.w, q.x, q.y, q.z}); };
        oj lh = oj::object();
        if (h.HasPose) {
            lh["position"] = {h.Position.x, h.Position.y, h.Position.z};
            lh["rotation"] = q4(h.Rotation);
        }
        oj fingers = oj::object();
        for (const auto& [bone, q] : h.Fingers) fingers[bone] = q4(q);
        lh["fingers"] = fingers;
        if (!h.AimFingers.empty()) {
            oj aim = oj::object();
            for (const auto& [bone, q] : h.AimFingers) aim[bone] = q4(q);
            lh["aimFingers"] = aim;
        }
        j["thirdPerson"][key] = lh;
    };
    handOut("leftHand", ThirdPersonLeftHand);
    handOut("rightHand", ThirdPersonRightHand);
    if (!ThirdPersonActionAttach.Bone.empty()) j["thirdPerson"]["actionAttach"] = OSocket(ThirdPersonActionAttach);
    oj sockets;
    sockets["leftHandGrip"] = OSocket(LeftHandGrip);
    sockets["muzzle"] = OSocket(Muzzle);
    if (!MagazineBone.empty()) sockets["magazineBone"] = MagazineBone;
    if (!ShellBone.empty()) sockets["shellBone"] = ShellBone;
    j["sockets"] = sockets;
    if (!Attachments.empty()) {
        oj list = oj::array();
        for (const WeaponAttachment& a : Attachments) {
            oj o;
            o["id"] = a.Id;
            o["name"] = a.Name;
            o["slot"] = a.Slot;
            o["models"] = a.Models;
            o["bone"] = a.Bone;
            o["position"] = {a.Mount.Position.x, a.Mount.Position.y, a.Mount.Position.z};
            if (a.Mount.Rotation != glm::vec3(0.0f)) o["rotation"] = {a.Mount.Rotation.x, a.Mount.Rotation.y, a.Mount.Rotation.z};
            if (a.Mount.Scale != glm::vec3(1.0f)) o["scale"] = {a.Mount.Scale.x, a.Mount.Scale.y, a.Mount.Scale.z};
            if (a.Exit != glm::vec3(0.0f)) o["exit"] = {a.Exit.x, a.Exit.y, a.Exit.z};
            if (!a.HideBones.empty()) o["hideBones"] = a.HideBones;
            if (a.FlashScale != 1.0f) o["flashScale"] = a.FlashScale;
            if (!a.ShotSound.empty()) o["shotSound"] = a.ShotSound;
            if (!a.MuzzleFx.empty()) o["muzzleFx"] = a.MuzzleFx;
            list.push_back(o);
        }
        j["attachments"] = list;
    }
    oj fire;
    fire["rpm"] = Fire.Rpm;
    oj modes = oj::array();
    for (WeaponFireMode m : Fire.Modes) modes.push_back(WeaponFireModeName(m));
    fire["modes"] = modes;
    fire["magazine"] = Fire.Magazine;
    fire["chamber"] = Fire.Chamber;
    if (Fire.Cylinder) fire["cylinder"] = true;
    fire["range"] = Fire.Range;
    if (Fire.Cycle != WeaponCycle::Self) fire["cycle"] = WeaponCycleName(Fire.Cycle);
    if (Fire.CycleDelay != 0.0f) fire["cycleDelay"] = Fire.CycleDelay;
    if (Fire.DoubleActionPull != 0.0f) fire["doubleActionPull"] = Fire.DoubleActionPull;
    {
        const WeaponFire def;
        if (Fire.Pellets != def.Pellets) fire["pellets"] = Fire.Pellets;
        if (Fire.SpreadHip != def.SpreadHip) fire["spreadHip"] = Fire.SpreadHip;
        if (Fire.SpreadAim != def.SpreadAim) fire["spreadAim"] = Fire.SpreadAim;
        if (Fire.Impulse != def.Impulse) fire["impulse"] = Fire.Impulse;
        if (Fire.MaxPushSpeed != def.MaxPushSpeed) fire["maxPushSpeed"] = Fire.MaxPushSpeed;
        if (Fire.HoleRadius != def.HoleRadius) fire["holeRadius"] = Fire.HoleRadius;
        {
            const WeaponTracer& t = Fire.Tracer;
            const WeaponTracer td;
            oj tr;
            if (t.Enabled != td.Enabled) tr["enabled"] = t.Enabled;
            if (t.Width != td.Width) tr["width"] = t.Width;
            if (t.MinAngle != td.MinAngle) tr["minAngle"] = t.MinAngle;
            if (t.HeadSize != td.HeadSize) tr["headSize"] = t.HeadSize;
            if (t.Intensity != td.Intensity) tr["intensity"] = t.Intensity;
            if (t.Color != td.Color) tr["color"] = OVec(t.Color);
            if (t.Trail != td.Trail) tr["trail"] = t.Trail;
            if (t.BurnTime != td.BurnTime) tr["burnTime"] = t.BurnTime;
            if (t.PelletScale != td.PelletScale) tr["pelletScale"] = t.PelletScale;
            if (t.PelletIntensity != td.PelletIntensity) tr["pelletIntensity"] = t.PelletIntensity;
            if (!tr.empty()) fire["tracer"] = tr;
            const WeaponBallistics& b = Fire.Ballistics;
            const WeaponBallistics bd;
            oj bl;
            if (b.Velocity != bd.Velocity) bl["velocity"] = b.Velocity;
            if (b.MassGrams != bd.MassGrams) bl["massGrams"] = b.MassGrams;
            if (b.DiameterMm != bd.DiameterMm) bl["diameterMm"] = b.DiameterMm;
            if (b.DragCoefficient != bd.DragCoefficient) bl["dragCoefficient"] = b.DragCoefficient;
            if (!bl.empty()) fire["ballistics"] = bl;
        }
        if (Fire.Damage != def.Damage || Fire.HeadMultiplier != def.HeadMultiplier || Fire.LimbMultiplier != def.LimbMultiplier ||
            Fire.FalloffStart != def.FalloffStart || Fire.FalloffEnd != def.FalloffEnd || Fire.FalloffMin != def.FalloffMin) {
            oj dmg;
            dmg["base"] = Fire.Damage;
            dmg["head"] = Fire.HeadMultiplier;
            dmg["limb"] = Fire.LimbMultiplier;
            dmg["falloffStart"] = Fire.FalloffStart;
            dmg["falloffEnd"] = Fire.FalloffEnd;
            dmg["falloffMin"] = Fire.FalloffMin;
            fire["damage"] = dmg;
        }
    }
    j["fire"] = fire;
    {
        oj feel;
        if (!Feel.Recoil.empty()) feel["recoil"] = Feel.Recoil;
        if (!Feel.CameraShake.empty()) feel["cameraShake"] = Feel.CameraShake;
        if (!Feel.MuzzleFx.empty()) feel["muzzleFx"] = Feel.MuzzleFx;
        if (!Feel.Sway.empty()) feel["sway"] = Feel.Sway;
        if (!feel.empty()) j["feel"] = feel;
    }
    if (Eject.Enabled) {
        const WeaponEject def;
        oj ej;
        ej["model"] = Eject.Model;
        if (!Eject.Material.empty()) ej["material"] = Eject.Material;
        if (!Eject.LiveModel.empty()) ej["liveModel"] = Eject.LiveModel;
        if (Eject.Bone != def.Bone) ej["bone"] = Eject.Bone;
        if (Eject.On != def.On) ej["on"] = Eject.On;
        ej["origin"] = OVec(Eject.Origin);
        if (!Eject.Origins.empty()) {
            ej["origins"] = oj::array();
            for (const glm::vec3& o : Eject.Origins) ej["origins"].push_back(OVec(o));
        }
        ej["direction"] = OVec(Eject.Direction);
        ej["speed"] = Eject.Speed;
        ej["speedJitter"] = Eject.SpeedJitter;
        ej["spread"] = Eject.Spread;
        ej["spin"] = Eject.Spin;
        j["eject"] = ej;
    }
    const WeaponFirstPersonView& v = FirstPerson;
    oj fp;
    fp["anchorBone"] = v.AnchorBone;
    fp["view"] = OTrs(v.View);
    if (v.HasCamera) fp["camera"] = OTrs(v.Camera);
    fp["socket"] = v.Socket;
    fp["weaponRoot"] = v.WeaponRoot;
    fp["mount"] = OTrs(v.Mount);
    fp["idleClip"] = v.IdleClip;
    if (!v.AimClip.empty()) fp["aimClip"] = v.AimClip;
    if (!v.Sight.Bone.empty()) fp["sight"] = OSocket(v.Sight);
    fp["aimBlendTime"] = v.AimBlendTime;
    fp["aimFovScale"] = v.AimFovScale;
    if (v.AimZoom != 0.0f) {
        fp["aimZoom"] = v.AimZoom;
        fp["aimZoomTime"] = v.AimZoomTime;
    }
    fp["aimViewOffset"] = OVec(v.AimViewOffset);
    if (v.HasBodyFraming) fp["bodyFraming"] = OVec(v.BodyFraming);
    if (v.HasHipFraming) fp["hipFraming"] = oj{{"offset", OVec(v.HipFramingOffset)}, {"rotation", OVec(v.HipFramingRotation)}};
    if (v.ViewModelFov != 0.0f) fp["viewModelFov"] = v.ViewModelFov;
    if (v.AimViewModelZoom != 1.0f) fp["aimViewModelZoom"] = v.AimViewModelZoom;
    if (!v.SpareMagazineBones.empty())
        fp["spareMagazine"] = oj{{"bones", v.SpareMagazineBones}, {"grabDistance", v.SpareMagazineGrabDistance}};
    fp["recoilKickDegrees"] = v.RecoilKickDegrees;
    if (v.HipFireClip) fp["hipFireClip"] = true;
    {
        const WeaponFirstPersonView::Movement& m = v.Move;
        oj mv;
        if (!m.WalkClip.empty()) mv["walk"] = m.WalkClip;
        if (!m.SprintInClip.empty()) mv["sprintIn"] = m.SprintInClip;
        if (!m.SprintClip.empty()) mv["sprint"] = m.SprintClip;
        if (!m.SprintOutClip.empty()) mv["sprintOut"] = m.SprintOutClip;
        if (m.AdsWalkScale != 0.6f) mv["adsWalkScale"] = m.AdsWalkScale;
        if (m.PhaseOffset != 0.15f) mv["phaseOffset"] = m.PhaseOffset;
        if (!mv.empty()) {
            mv["blendTime"] = m.BlendTime;
            fp["movement"] = mv;
        }
    }
    j["firstPerson"] = fp;
    oj actions = oj::object();
    for (const WeaponAction& a : Actions) {
        oj o;
        o["duration"] = a.Duration;
        o["events"] = OEvents(a.Events);
        if (!a.Sounds.empty()) o["sounds"] = OEvents(a.Sounds);
        if (a.Aimable != (a.Id == "fire")) o["aimable"] = a.Aimable;
        if (a.Fidget) o["fidget"] = true;
        if (a.KeepGrip) o["keepGrip"] = true;
        if (a.FirstPersonOnly) o["firstPersonOnly"] = true;
        oj f;
        if (!a.FirstPerson.Arms.empty()) f["arms"] = a.FirstPerson.Arms;
        if (!a.FirstPerson.Weapon.empty()) f["weapon"] = a.FirstPerson.Weapon;
        if (!a.FirstPerson.LastShotWeapon.empty()) f["lastShotWeapon"] = a.FirstPerson.LastShotWeapon;
        if (a.FirstPerson.Timing.Length > 0.0f) f["clipLength"] = a.FirstPerson.Timing.Length;
        if (!a.FirstPerson.Timing.Events.empty()) f["clipEvents"] = OEvents(a.FirstPerson.Timing.Events);
        if (a.FirstPerson.HasShellInHand) f["shellInHand"] = OTrs(a.FirstPerson.ShellInHand);
        o["firstPerson"] = f;
        if (!a.ThirdPerson.Body.empty()) {
            oj t;
            t["body"] = a.ThirdPerson.Body;
            if (a.ThirdPerson.Timing.Length > 0.0f) t["clipLength"] = a.ThirdPerson.Timing.Length;
            if (!a.ThirdPerson.Timing.Events.empty()) t["clipEvents"] = OEvents(a.ThirdPerson.Timing.Events);
            if (a.ThirdPerson.OnHand) t["onHand"] = true;
            if (a.ThirdPerson.HasShellInHand) t["shellInHand"] = OTrs(a.ThirdPerson.ShellInHand);
            if (a.ThirdPerson.LeftHandOnGun) t["leftHandOnGun"] = true;
            if (!a.ThirdPerson.CrouchBody.empty()) {
                oj c;
                c["body"] = a.ThirdPerson.CrouchBody;
                if (a.ThirdPerson.CrouchTiming.Length > 0.0f) c["clipLength"] = a.ThirdPerson.CrouchTiming.Length;
                if (!a.ThirdPerson.CrouchTiming.Events.empty()) c["clipEvents"] = OEvents(a.ThirdPerson.CrouchTiming.Events);
                t["crouch"] = c;
            }
            o["thirdPerson"] = t;
        }
        actions[a.Id] = o;
    }
    j["actions"] = actions;
    return j.dump(2) + "\n";
}
