#include "AnimParams.h"

#include "PlayerAnimParams.h"

namespace Anim {

namespace {
const char* const kActions[] = {"none", "reload", "draw", "holster", "inspect", "pump", "reload_start",
                                "reload_start_empty", "reload_loop", "reload_loop_end", "reload_end", "mag_check",
                                "melee", "regrip"};
constexpr int kActionCount = (int)(sizeof(kActions) / sizeof(kActions[0]));
} // namespace

const char* AnimActionName(AnimAction a) { return (int)a < kActionCount ? kActions[(int)a] : "none"; }

AnimAction AnimActionForWeaponAction(const std::string& id) {
    for (int i = 2; i < kActionCount; ++i)
        if (id == kActions[i]) return (AnimAction)i;
    return AnimAction::Reload;
}

AnimParams FromPlayerAnimParams(const PlayerAnimParams& p, std::uint32_t weaponClass) {
    AnimParams a;
    a.Speed = p.Speed;
    a.Direction = p.MoveDirection;
    a.Stance = p.Stance == PlayerStance::Aim ? AnimStance::Aim : AnimStance::Relaxed;
    a.Posture = p.Posture == PlayerPosture::Crouch ? AnimPosture::Crouch : AnimPosture::Stand;
    a.AimYaw = p.AimYaw;
    a.AimPitch = p.AimPitch;
    a.FacingYaw = p.FacingYaw;
    a.Grounded = p.Grounded;
    a.WeaponClass = weaponClass;
    if (p.Jumped) a.Raise(AnimEvent_Jump);
    if (p.Landed) a.Raise(AnimEvent_Land);
    return a;
}

bool ParseAnimParam(const std::string& name, AnimParamId& out) {
    static const struct { const char* Name; AnimParamId Id; } kNames[] = {
        {"speed", AnimParamId::Speed},         {"direction", AnimParamId::Direction},
        {"stance", AnimParamId::Stance},       {"posture", AnimParamId::Posture},
        {"aimYaw", AnimParamId::AimYaw},       {"aimPitch", AnimParamId::AimPitch},
        {"facingYaw", AnimParamId::FacingYaw}, {"hitDirection", AnimParamId::HitDirection},
        {"weaponClass", AnimParamId::WeaponClass}, {"grounded", AnimParamId::Grounded},
        {"wishSpeed", AnimParamId::WishSpeed}, {"wishDirection", AnimParamId::WishDirection},
        {"gaitSpeed", AnimParamId::GaitSpeed}, {"wishGait", AnimParamId::WishGait},
        {"facingError", AnimParamId::FacingError}, {"strafe", AnimParamId::Strafe},
        {"action", AnimParamId::Action},       {"actionTime", AnimParamId::ActionTime},
        {"fire", AnimParamId::Fire},           {"fireTime", AnimParamId::FireTime},
        {"weapon", AnimParamId::Weapon},       {"upperAim", AnimParamId::UpperAim},
        {"transitionClip", AnimParamId::TransitionClip},
        {"stateTime", AnimParamId::StateTime}, {"normalizedTime", AnimParamId::NormalizedTime},
    };
    for (const auto& n : kNames)
        if (name == n.Name) {
            out = n.Id;
            return true;
        }
    return false;
}

bool ParseAnimEvent(const std::string& name, std::uint32_t& flag) {
    static const struct { const char* Name; AnimEventFlag Flag; } kNames[] = {
        {"fire", AnimEvent_Fire}, {"reload", AnimEvent_Reload}, {"equip", AnimEvent_Equip},
        {"jump", AnimEvent_Jump}, {"land", AnimEvent_Land},     {"hit", AnimEvent_Hit},
    };
    for (const auto& n : kNames)
        if (name == n.Name) {
            flag = (std::uint32_t)n.Flag;
            return true;
        }
    return false;
}

bool ParseAnimEnumValue(AnimParamId param, const std::string& name, float& out) {
    if (param == AnimParamId::Stance) {
        if (name == "relaxed") { out = 0.0f; return true; }
        if (name == "aim") { out = 1.0f; return true; }
    } else if (param == AnimParamId::Posture) {
        if (name == "stand") { out = 0.0f; return true; }
        if (name == "crouch") { out = 1.0f; return true; }
    } else if (param == AnimParamId::Action) {
        for (int i = 0; i < kActionCount; ++i)
            if (name == kActions[i]) { out = (float)i; return true; }
    } else if (param == AnimParamId::Fire) {
        static const char* kFire[] = {"none", "single", "auto"};
        for (int i = 0; i < 3; ++i)
            if (name == kFire[i]) { out = (float)i; return true; }
    } else if (param == AnimParamId::Grounded || param == AnimParamId::Strafe || param == AnimParamId::UpperAim) {
        if (name == "true") { out = 1.0f; return true; }
        if (name == "false") { out = 0.0f; return true; }
    }
    return false;
}

float AnimParamValue(const AnimParams& p, AnimParamId id) {
    switch (id) {
    case AnimParamId::Speed: return p.Speed;
    case AnimParamId::Direction: return p.Direction;
    case AnimParamId::Stance: return (float)p.Stance;
    case AnimParamId::Posture: return (float)p.Posture;
    case AnimParamId::AimYaw: return p.AimYaw;
    case AnimParamId::AimPitch: return p.AimPitch;
    case AnimParamId::FacingYaw: return p.FacingYaw;
    case AnimParamId::HitDirection: return p.HitDirection;
    case AnimParamId::WeaponClass: return (float)p.WeaponClass; // compared by exact hash (AnimGraph keeps it integral)
    case AnimParamId::Weapon: return (float)p.Weapon;
    case AnimParamId::Grounded: return p.Grounded ? 1.0f : 0.0f;
    case AnimParamId::WishSpeed: return p.WishSpeed;
    case AnimParamId::WishDirection: return p.WishDirection;
    case AnimParamId::GaitSpeed: return p.GaitSpeed;
    case AnimParamId::WishGait: return p.WishGait;
    case AnimParamId::FacingError: return p.FacingError;
    case AnimParamId::Strafe: return p.Strafe ? 1.0f : 0.0f;
    case AnimParamId::UpperAim: return p.UpperAim ? 1.0f : 0.0f;
    case AnimParamId::Action: return (float)p.Action;
    case AnimParamId::ActionTime: return p.ActionTime;
    case AnimParamId::Fire: return (float)p.Fire;
    case AnimParamId::FireTime: return p.FireTime;
    default: return 0.0f;
    }
}

} // namespace Anim
