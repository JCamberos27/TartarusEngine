#include "PlayerAnimParams.h"

#include "Animation/AnimParams.h"

namespace Anim {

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

} // namespace Anim
