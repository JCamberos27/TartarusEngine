"""Generates project/animations/graphs/quantum_armed.graph.json: Quantum's graph with a gun (the unarmed graph plus
the rifle sets, the 870's upper body and the weapon layers) from the library manifest and the unarmed graph.

    python tools/anim/gen_armed_graph.py

Prints the clips used and any clip the manifest lacks (a missing clip is a problem: the graph would not bind).
"""
import json, math, os
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'project', 'animations')
MAN = os.path.join(ROOT, 'library.manifest.json')
UNARMED = os.path.join(ROOT, 'graphs', 'quantum_unarmed.graph.json')
OUT = os.path.join(ROOT, 'graphs', 'quantum_armed.graph.json')
# The melees' cock-back is keyed in their first 8 frames (60 Hz): a short fade-in so the wind-up reads (0.15 s hid it).
MELEE_IN = 0.05
man = json.load(open(MAN, encoding='utf-8'))
clips = {c['id']: c for c in man['clips']}
used = set()
problems = []

def need(i):
    if i not in clips: problems.append('missing ' + i)
    used.add(i)
    return i

def rid(stance, gait, d, kind):
    return need(f"RFL_{stance}_{gait}_{d}_{kind}")

def speeds(c):
    rv = c.get('rootVelocity') or {}
    f = rv.get('forward', []); l = rv.get('lateral', [])
    return [math.hypot(a, (l[k] if k < len(l) else 0)) for k, a in enumerate(f)], rv.get('yawRate', []), rv.get('rate', 30)

def onset(i, back=0.15):
    sp, yw, rate = speeds(clips[i])
    for k in range(len(sp)):
        if sp[k] > 0.15 or (k < len(yw) and abs(yw[k]) > 0.3):
            return round(max(0.0, k / rate - back), 3)
    return 0.0

ANG = {'F': 0, 'FR': 45, 'R': 90, 'BR': 135, 'B': 180, 'BL': -135, 'L': -90, 'FL': -45}
D8 = ['F', 'FR', 'R', 'BR', 'B', 'BL', 'L', 'FL']

def cond(param, op, value, **kw):
    d = {'param': param, 'op': op, 'value': value}
    d.update(kw)
    return d

GROUND = cond('grounded', '==', True)
AIR = cond('grounded', '==', False)
MOVE_IN = cond('wishSpeed', '>', 0.1)
STILL = cond('wishSpeed', '<', 0.1)
NOCLIP = cond('transitionClip', '==', 0)

def row(stance, gait, dirs, y):
    # L / R take the plain loop: the BkPd side loops hold the same take as the opposite side's plain loop (the dup probe).
    return [{'clip': rid(stance, gait, d, 'BkPdLoop' if d in ('BL', 'BR') else 'Loop'), 'x': ANG[d], 'y': y} for d in dirs]

def rifle_set(P, S, C, aim):
    """One rifle locomotion set: P the state prefix, S / C the stand / crouch stance names in the clip ids."""
    word = 'Aim' if aim else ''
    stand_to = 'ToStandAim' if aim else 'ToStandRelaxed'
    crouch_to = 'ToCrouchAim' if aim else 'ToCrouch'
    gaits = [('Walk', [cond('gaitSpeed', '<', 1.5)]), ('Jog', [] if aim else [cond('gaitSpeed', '<', 2.5)])] + ([] if aim else [('Run', [])])
    wish = [('Walk', [cond('wishGait', '<', 1.5)]), ('Jog', [] if aim else [cond('wishGait', '<', 2.5)])] + ([] if aim else [('Run', [])])
    spaces = {
        P + 'stand': {'x': 'direction', 'y': 'gaitSpeed', 'sync': 'markers',
                      'samples': row(S, 'Walk', D8, 1) + row(S, 'Jog', D8, 2) + ([] if aim else row(S, 'Run', ['F', 'FR', 'R', 'L', 'FL'], 3))},
        P + 'crouch': {'x': 'direction', 'y': 'gaitSpeed', 'sync': 'markers', 'samples': row(C, 'Walk', D8, 1)},
    }
    idle = [P + 'Idle', P + 'IdleV2', P + 'TurnL', P + 'TurnR']
    cidle = [P + 'CrouchIdle', P + 'CrouchTurnL', P + 'CrouchTurnR']
    T = []
    # Jumps: relaxed has the directional takes, aim only the standing one (a moving aim jump uses it too).
    if aim:
        T.append({'from': idle + [P + 'Move'], 'to': P + 'JumpAir', 'kind': 'clip', 'duration': 0.1, 'blendOut': 0.15,
                  'when': [{'event': 'jump'}], 'clips': [{'clip': rid(S, 'Jump', 'N', 'Start'), 'angle': 0, 'start': 0.3}]})
        T.append({'from': idle + [P + 'Move'], 'to': P + 'JumpAir', 'duration': 0.25, 'when': [AIR]})
        T.append({'from': P + 'JumpAir', 'to': P + 'Move', 'duration': 0.2, 'when': [GROUND, MOVE_IN]})
        T.append({'from': P + 'JumpAir', 'to': P + 'Idle', 'kind': 'clip', 'duration': 0.08, 'blendOut': 0.3, 'when': [GROUND],
                  'clips': [{'clip': rid(S, 'Jump', 'N', 'End'), 'angle': 0}]})
    else:
        jd = {'Walk': ['F', 'L', 'R', 'B'], 'Jog': ['F', 'L', 'R'], 'Run': ['F', 'L', 'R']}
        def jclips(g, part, start=0.0):
            out = []
            for d in jd[g]:
                for foot in ('LU', 'RU'):
                    e = {'clip': rid(S, g, d, f'Jump{foot}{part}'), 'angle': ANG[d], 'foot': foot}
                    if start: e['start'] = start
                    out.append(e)
            return out
        T.append({'from': idle, 'to': P + 'JumpAir', 'kind': 'clip', 'duration': 0.1, 'blendOut': 0.15,
                  'when': [{'event': 'jump'}], 'clips': [{'clip': rid(S, 'Jump', 'N', 'Start'), 'angle': 0, 'start': 0.3}]})
        for g, cs in gaits:
            T.append({'from': P + 'Move', 'to': P + 'JumpAir' + g, 'kind': 'clip', 'duration': 0.1, 'blendOut': 0.15,
                      'when': [{'event': 'jump'}] + cs, 'clips': jclips(g, 'Start', 0.2)})
        T.append({'from': idle + [P + 'Move'], 'to': P + 'JumpAir', 'duration': 0.25, 'when': [AIR]})
        for st in ['JumpAir', 'JumpAirWalk', 'JumpAirJog', 'JumpAirRun']:
            g = st[len('JumpAir'):] or 'Walk'
            T.append({'from': P + st, 'to': P + 'Move', 'kind': 'clip', 'duration': 0.08, 'blendOut': 0.2, 'matchFoot': True,
                      'when': [GROUND, MOVE_IN], 'clips': jclips(g, 'End')})
            T.append({'from': P + st, 'to': P + 'Idle', 'kind': 'clip', 'duration': 0.08, 'blendOut': 0.3, 'when': [GROUND],
                      'clips': [{'clip': rid(S, 'Jump', 'N', 'End'), 'angle': 0}]})
    # Posture. matchReverse: a crouch pressed mid stand-up (or the reverse) starts the clip as far in as the other had
    # left to go; from its start the to-crouch clip took the head back up 38 cm in 8 steps before it came down.
    T.append({'from': idle, 'to': P + 'CrouchIdle', 'kind': 'clip', 'duration': 0.15, 'blendOut': 0.3, 'matchReverse': True,
              'when': [cond('posture', '==', 'crouch')],
              'clips': [{'clip': rid(S, 'Static', 'N', 'ToCrouchAimV2' if aim else 'ToCrouchV2'), 'angle': 0}]})
    T.append({'from': cidle, 'to': P + 'Idle', 'kind': 'clip', 'duration': 0.15, 'blendOut': 0.3, 'matchReverse': True,
              'when': [cond('posture', '==', 'stand')],
              'clips': [{'clip': rid(C, 'Static', 'N', 'ToStandAimV2' if aim else 'ToStandRelaxedV2'), 'angle': 0}]})
    T.append({'from': P + 'Move', 'to': P + 'CrouchMove', 'duration': 0.3, 'matchFoot': True, 'when': [cond('posture', '==', 'crouch')]})
    T.append({'from': P + 'CrouchMove', 'to': P + 'Move', 'duration': 0.3, 'matchFoot': True, 'when': [cond('posture', '==', 'stand')]})
    # Stops.
    stop_dirs = {'Walk': ['F', 'L', 'R', 'B'], 'Jog': ['F', 'L', 'R', 'B'], 'Run': ['F', 'L', 'R']}
    def stops(stance, g, dirs, to):
        return [{'clip': rid(stance, g, d, f'{to}{foot}'), 'angle': ANG[d], 'foot': foot} for d in dirs for foot in ('LU', 'RU')]
    for g, cs in gaits:
        T.append({'from': P + 'Move', 'to': P + 'Idle', 'kind': 'clip', 'duration': 0.2, 'blendOut': 0.3, 'matchDistance': True,
                  'when': [STILL] + cs, 'clips': stops(S, g, stop_dirs[g], stand_to)})
    T.append({'from': P + 'CrouchMove', 'to': P + 'CrouchIdle', 'kind': 'clip', 'duration': 0.2, 'blendOut': 0.3, 'matchDistance': True,
              'when': [STILL], 'clips': stops(C, 'Walk', ['F', 'L', 'R', 'B'], crouch_to)})
    # Starts.
    def starts(stance, gw, fwd, sdirs):
        out = []
        if fwd:
            for name, ang in [('F', 0), ('L45Fwd', -45), ('L90Fwd', -90), ('L135Fwd', -135), ('L180Fwd', -179),
                              ('R45Fwd', 45), ('R90Fwd', 90), ('R135Fwd', 135), ('R180Fwd', 179)]:
                i = rid(stance, 'Static', 'N', f'To{gw}{name}')
                out.append({'clip': i, 'angle': ang, 'start': onset(i)})
        else:
            for d in sdirs:
                i = rid(stance, 'Static', 'N', f'To{gw}{d}')
                out.append({'clip': i, 'angle': ANG[d], 'start': onset(i)})
        return out
    # Responsiveness: a start goes straight into the move set (an inertial 0.15 s blend, the loops speed-matched); the
    # start clips held the keys for up to 2.3 s (see PlayerBody's root motion). starts() stays for when they come back.
    for g, cs in wish:
        for strafe in (False, True):
            T.append({'from': idle, 'to': P + 'Move', 'kind': 'inertial', 'duration': 0.15,
                      'when': [MOVE_IN, cond('strafe', '==', strafe)] + cs})
    for strafe in (False, True):
        T.append({'from': cidle, 'to': P + 'CrouchMove', 'kind': 'inertial', 'duration': 0.15,
                  'when': [MOVE_IN, cond('strafe', '==', strafe)]})
    # Turning in place (no rifle pivots exist).
    for idl, l, r, extra in ((P + 'Idle', P + 'TurnL', P + 'TurnR', [P + 'IdleV2']), (P + 'CrouchIdle', P + 'CrouchTurnL', P + 'CrouchTurnR', [])):
        T.append({'from': [idl] + extra, 'to': l, 'duration': 0.25, 'when': [NOCLIP, cond('facingError', '<', -50)]})
        T.append({'from': [idl] + extra, 'to': r, 'duration': 0.25, 'when': [NOCLIP, cond('facingError', '>', 50)]})
        T.append({'from': l, 'to': idl, 'duration': 0.3, 'when': [cond('facingError', '>', -4)]})
        T.append({'from': r, 'to': idl, 'duration': 0.3, 'when': [cond('facingError', '<', 4)]})
    T.append({'from': P + 'Idle', 'to': P + 'IdleV2', 'kind': 'waitForEnd', 'duration': 0.5, 'when': [NOCLIP, cond('stateTime', '>', 12)]})
    T.append({'from': P + 'IdleV2', 'to': P + 'Idle', 'kind': 'waitForEnd', 'duration': 0.5, 'when': [cond('stateTime', '>', 5)]})
    states = [
        {'name': P + 'Idle', 'clip': rid(S, 'Idle', 'N', 'Loop')},
        {'name': P + 'IdleV2', 'clip': rid(S, 'Idle', 'N', 'V2'), 'loop': True},
        {'name': P + 'TurnL', 'clip': rid(S, 'Static', 'L', 'TurnInPlaceLoop'), 'rate': 1.3},
        {'name': P + 'TurnR', 'clip': rid(S, 'Static', 'R', 'TurnInPlaceLoop'), 'rate': 1.3},
        {'name': P + 'Move', 'blendSpace': P + 'stand', 'speedMatch': True},
        {'name': P + 'CrouchIdle', 'clip': rid(C, 'Idle', 'N', 'Loop')},
        {'name': P + 'CrouchTurnL', 'clip': rid(C, 'Static', 'L', 'TurnInPlaceLoop'), 'rate': 1.3},
        {'name': P + 'CrouchTurnR', 'clip': rid(C, 'Static', 'R', 'TurnInPlaceLoop'), 'rate': 1.3},
        {'name': P + 'CrouchMove', 'blendSpace': P + 'crouch', 'speedMatch': True},
        {'name': P + 'JumpAir', 'clip': rid(S, 'Jump', 'N', 'Air'), 'loop': False},
    ]
    if not aim:
        for g in ('Walk', 'Jog', 'Run'):
            states.append({'name': P + 'JumpAir' + g, 'clip': rid(S, g, 'F', 'JumpLUAir'), 'loop': False})
    return states, T, spaces

unarmed = json.loads(''.join(l for l in open(UNARMED, encoding='utf-8') if not l.lstrip().startswith('//')))
mob = unarmed['layers'][0]
for s in mob['states']:
    for k in ('clip',):
        if k in s: used.add(s[k])
sets = {
    '': {'states': [s['name'] for s in mob['states']], 'sel': [cond('weaponClass', '==', 'unarmed')]},
}
r_states, r_T, r_spaces = rifle_set('R', 'StandRelaxed', 'CrouchRelaxed', False)
a_states, a_T, a_spaces = rifle_set('A', 'StandAim', 'CrouchAim', True)
ARMED = cond('weaponClass', '!=', 'unarmed')
sets['R'] = {'states': [s['name'] for s in r_states], 'sel': [ARMED, cond('stance', '==', 'relaxed')]}
sets['A'] = {'states': [s['name'] for s in a_states], 'sel': [ARMED, cond('stance', '==', 'aim')]}

# The set switches come first: from any (grounded, not airborne) state of the other sets to the same kind of state.
# Lowered (the aim let go, or a hip shot's ready hold over): every layer out of the aim over AIM_OUT, as
# ThirdPersonWeapon eases the stance's weights (kAimOutSeconds); at 0.2 / 0.25 / 0.15 s each the gun dropped in two
# humps at up to 53 mm a step. Raised, the quicker fades stay.
AIM_OUT = 0.35
kind_of = lambda n: n.lstrip('RA') if n[:1] in 'RA' and n[1:2].isupper() else n
SW = []
for P, tgt in sets.items():
    for Q, src in sets.items():
        if Q == P: continue
        d = (AIM_OUT if (Q, P) == ('A', 'R') else 0.2) if {P, Q} == {'R', 'A'} else 0.35
        groups = {'Idle': [], 'CrouchIdle': [], 'Move': [], 'CrouchMove': []}
        for n in src['states']:
            k = n[len(Q):]
            if k.startswith('Jump'): continue
            if k in ('Idle', 'IdleV2', 'TurnL', 'TurnR'): groups['Idle'].append(n)
            elif k.startswith('Crouch') and k != 'CrouchMove': groups['CrouchIdle'].append(n)
            elif k == 'Move': groups['Move'].append(n)
            elif k == 'CrouchMove': groups['CrouchMove'].append(n)
        for k, frm in groups.items():
            if not frm: continue
            # Into the turn at once where the switch finds the body already off its aim by a turn's worth (raising the
            # gun 90 degrees off the facing): through the idle, the turn's blend began a step after the raise's and the
            # right forearm wobbled 49 -> 56 -> 75 -> 62 -> 40 mm/step as the two overlapped.
            turns = {'Idle': ('TurnL', 'TurnR'), 'CrouchIdle': ('CrouchTurnL', 'CrouchTurnR')}.get(k)
            if turns and P in ('R', 'A') and all(P + n in tgt['states'] for n in turns):
                SW.append({'from': frm, 'to': P + turns[0], 'duration': d, 'when': tgt['sel'] + [GROUND, NOCLIP, cond('facingError', '<', -50)]})
                SW.append({'from': frm, 'to': P + turns[1], 'duration': d, 'when': tgt['sel'] + [GROUND, NOCLIP, cond('facingError', '>', 50)]})
            t = {'from': frm, 'to': P + k, 'duration': d, 'when': tgt['sel'] + [GROUND]}
            if 'Move' in k: t['matchFoot'] = True
            SW.append(t)

blend = dict(unarmed['blendSpaces'])
blend.update(r_spaces)
blend.update(a_spaces)
# Aim offsets: the RFL point poses at the angles their barrels measure (the probe fitted the gun to both hands in
# PointCenter, then read each pose's barrel): x yaw (+ right), y pitch (+ up), degrees from the body's forward. Rows
# share their mean pitch; the 90-degree-up / down rows' yaws are the nominal columns (a near-vertical barrel's yaw is
# noise). Each row blends only the poses it has (fill: interpolate).
def aim_space(stance, rows):
    samples = []
    for y, pts in rows:
        for name, x in pts:
            samples.append({'clip': need(f'RFL_{stance}_Static_{name}'), 'x': x, 'y': y})
    return {'x': 'aimYaw', 'y': 'aimPitch', 'xPeriod': 0, 'sync': 'phase', 'fill': 'interpolate', 'samples': samples}
blend['aimStand'] = aim_space('StandAim', [
    (-76.9, [('N_PointLD90', -93.3), ('N_PointD90', -3.3), ('N_PointRD90', 86.7)]),
    (-32.3, [('N_PointLD45', -94.9), ('N_PointD45', -3.8), ('N_PointRD45', 87.4)]),
    (12.2, [('L90_Point', -92.8), ('L45_Point', -48.0), ('N_PointCenter', -3.3), ('R45_Point', 41.4), ('R90_Point', 86.2)]),
    (57.3, [('N_PointLU45', -92.8), ('N_PointU45', -5.7), ('N_PointRU45', 80.7)]),
    (77.0, [('N_PointLU90', -93.3), ('N_PointU90', -3.3), ('N_PointRU90', 86.7)]),
])
blend['aimCrouch'] = aim_space('CrouchAim', [
    (-77.0, [('N_PointLD90', -93.1), ('N_PointD90', -3.1), ('N_PointRD90', 86.9)]),
    (-31.8, [('N_PointLD45', -94.7), ('N_PointRD45', 87.4)]),
    (12.5, [('L90_Point', -92.6), ('N_PointCenter', -3.1), ('R90_Point', 86.2)]),
    (57.8, [('N_PointLU45', -92.4), ('N_PointRU45', 80.8)]),
    (77.1, [('N_PointLU90', -93.1), ('N_PointU90', -3.1), ('N_PointRU90', 86.9)]),
])

RIFLE = cond('weaponClass', '==', 'rifle')
SHOTGUN = cond('weaponClass', '==', 'shotgun')
PISTOL = cond('weaponClass', '==', 'pistol')
NOT_PISTOL = cond('weaponClass', '!=', 'pistol')
NOT_SHOTGUN = cond('weaponClass', '!=', 'shotgun')
# Each pistol with a set of its own: (state prefix, the set's clips, its own aim pose, the weapon it is for). A pistol
# without one of its own (the .38, any other) takes the first, the revolver's.
MAKAROV = cond('weapon', '==', 'makarov')
NOT_MAKAROV = cond('weapon', '!=', 'makarov')
PISTOL_SETS = [('Pistol', 'R38_StandRevolver_', 'R38_StandAim_Static_N_Pose', NOT_MAKAROV),
               ('PM', 'PM_StandPistol_', 'PM_StandAim_Static_N_Pose', MAKAROV)]
def act(name):
    return cond('action', '==', name)
action_states = [{'name': 'None', 'empty': True}]
# A reload from the aim: the action layer eases in, and the aim offset out, over RELOAD_FADE (the layers' own 0.15 / 0.2 s
# took the gun off the shoulder at up to 9 m/s with the corrections' own fade on top); the clips start on the aim pose
# and barely move for their first 0.1 s, so nothing of theirs is lost. Melee and the rest keep the layers' own fades.
# 0.4 s, not 0.3: the aim stance's weights (ThirdPersonWeapon: the stock, the upright chest, the cheek) keep step with
# the action layer as an action takes the body, so this fade alone paces a reload's way out of the aim: at 0.3 s the
# AK's aimed reload swung the gun in at 98 mm/step and the crouched one jolted 26 -> 72 -> 98; at 0.4 s, 85 and a ramp.
RELOAD_ENTRY = ('reload', 'reload_start', 'reload_start_empty')
RELOAD_FADE = 0.4
# The aim offset's own ease in: the aim stance's other weights (ThirdPersonWeapon: the upright chest, the stock, the aim
# correction) ease over 0.25 s; at 0.15 s the pose ran ahead of them, the gun swung up from the low ready at 5 m/s and
# the aim correction peaked at 18 degrees as it went (a hip shot held for the gun to come on, then frozen through the
# kick at that turn, overshot the target 14 degrees).
AIM_FADE_IN = 0.25
action_T = []
# The 870 is held, aimed and fired with the Rifle pack (one body language for both long guns); its own set (Remington870
# 3P, the upper body alone, standing; crouched they play over the crouch) keeps what the Rifle pack has no clip for: the
# shell-by-shell reload, the pump, the melee and the regrip (the inspect and the mag check are first person only). Those carry the gun on the right hand (the weapon's onHand clips).
W870 = 'W870_StandShotgun_Static_N_'
for a, clip in (('reload_start', 'ReloadStart'), ('reload_start_empty', 'ReloadStartEmpty'), ('reload_loop', 'ReloadLoop'),
                ('reload_loop_end', 'ReloadLoopEnd'), ('reload_end', 'ReloadEnd'), ('draw', None), ('holster', None),
                ('melee', 'Melee'), ('regrip', 'Regrip')):
    if clip is None:
        continue  # the 870 draws from the back like the rifle (the W870 draw starts with the gun already in hand)
    name = 'Shotgun' + clip
    action_states.append({'name': name, 'clip': need(W870 + clip), 'time': 'actionTime', 'loop': False})
    t = {'from': '*', 'to': name, 'duration': 0.12 if a.startswith('reload_') else MELEE_IN if a == 'melee' else 0.15, 'when': [SHOTGUN, act(a)]}
    if a in RELOAD_ENTRY: t['layerFade'] = RELOAD_FADE
    action_T.append(t)
# The AK's standing reload is its own (AKS-74U 3P, keyed on Quantum: the old mag to the hip pouch, a fresh one seated);
# crouched it keeps the Rifle pack's.
# The 870's draw / holster: its own W870 *Back takes (True) or the rifle's RFL equip, as the AK (False).
SHOTGUN_OWN_EQUIP = False
AK_RELOAD = 'AK_StandRifle_Static_N_TacReload' if 'AK_StandRifle_Static_N_TacReload' in clips else 'RFL_StandAim_Static_N_Reload'
for a, stand, crouch in (('reload', AK_RELOAD, 'RFL_CrouchAim_Static_N_Reload'),
                         ('draw', 'RFL_StandRelaxed_Static_N_EquipGetFromMOB', 'RFL_CrouchRelaxed_Static_N_EquipGetFromMOB'),
                         ('holster', 'RFL_StandRelaxed_Static_N_EquipReturnToMOB', 'RFL_CrouchRelaxed_Static_N_EquipReturnToMOB')):
    A = a.capitalize()
    action_states.append({'name': A, 'clip': need(stand), 'time': 'actionTime', 'loop': False})
    action_states.append({'name': 'Crouch' + A, 'clip': need(crouch), 'time': 'actionTime', 'loop': False})
    gun = [RIFLE] if a == 'reload' else [ARMED, NOT_PISTOL]
    if a in ('draw', 'holster') and SHOTGUN_OWN_EQUIP and W870 + A + 'Back' in clips:
        gun = gun + [NOT_SHOTGUN]  # the 870 has its own (below)
    fade = {'layerFade': RELOAD_FADE} if a in RELOAD_ENTRY else {}
    action_T.append({'from': '*', 'to': A, 'duration': 0.15, 'when': gun + [act(a), cond('posture', '==', 'stand')], **fade})
    action_T.append({'from': '*', 'to': 'Crouch' + A, 'duration': 0.2, 'when': gun + [act(a), cond('posture', '==', 'crouch')], **fade})
# The 870's own draw from the back and holster to it (W870 *Back, standing and crouched), off: the 870 draws and holsters
# with the rifle's RFL equip takes, as the AK does (the user preferred that look). SHOTGUN_OWN_EQUIP True puts the W870
# *Back takes back (the clips stay in the library).
for a in ('draw', 'holster'):
    A = a.capitalize()
    stand, crouch = W870 + A + 'Back', 'W870_CrouchShotgun_Static_N_' + A + 'Back'
    if not SHOTGUN_OWN_EQUIP or stand not in clips:
        continue
    action_states.append({'name': 'Shotgun' + A, 'clip': need(stand), 'time': 'actionTime', 'loop': False})
    action_states.append({'name': 'CrouchShotgun' + A, 'clip': need(crouch), 'time': 'actionTime', 'loop': False})
    action_T.append({'from': '*', 'to': 'Shotgun' + A, 'duration': 0.15, 'when': [SHOTGUN, act(a), cond('posture', '==', 'stand')]})
    action_T.append({'from': '*', 'to': 'CrouchShotgun' + A, 'duration': 0.2, 'when': [SHOTGUN, act(a), cond('posture', '==', 'crouch')]})
# The AK: its own set (AKS-74U 3P, the upper body alone) for what the Rifle pack has no clip for: the melee and the
# regrip. Carried on its own gun bone (the weapon's onHand clips, thirdPerson.actionAttach).
AK = 'AK_StandRifle_Static_N_'
for a, clip in (('melee', 'Melee'), ('regrip', 'Regrip')):
    if AK + clip not in clips:
        continue
    name = 'Rifle' + clip
    action_states.append({'name': name, 'clip': need(AK + clip), 'time': 'actionTime', 'loop': False})
    action_T.append({'from': '*', 'to': name, 'duration': MELEE_IN if a == 'melee' else 0.15, 'when': [RIFLE, act(a)]})
# A pistol: its own set (Revolver38 3P / MakarovPM 3P, the upper body alone), every action, standing or crouched.
for prefix, cset, _, which in PISTOL_SETS:
    # The melee and the regrip where the set has them (the Makarov's has none: the body holds the gun). The inspect and
    # the mag check are first person only.
    for a, clip in (('reload', 'Reload'), ('draw', 'Draw'), ('holster', 'Holster'), ('melee', 'Melee'), ('regrip', 'Regrip')):
        if a in ('melee', 'regrip') and cset + 'Static_N_' + clip not in clips:
            continue
        name = prefix + clip
        action_states.append({'name': name, 'clip': need(cset + 'Static_N_' + clip), 'time': 'actionTime', 'loop': False})
        action_T.append({'from': '*', 'to': name, 'duration': 0.15, 'when': [PISTOL, which, act(a)]})
# A melee's recovery: its clip ends at a guard far from the hold (the butt thrown forward), and the layers' own 0.25 s
# fade carried the gun half a metre back at up to 53 mm/step in two lurches (the torso guard reacting as the gun passed
# the chest): eased back over MELEE_OUT.
MELEE_OUT = 0.4
action_T.append({'from': [s['name'] for s in action_states if s['name'] in ('RifleMelee', 'ShotgunMelee')], 'to': 'None',
                 'duration': 0.25, 'layerFade': MELEE_OUT, 'when': [act('none')]})
action_T.append({'from': '*', 'to': 'None', 'duration': 0.25, 'when': [act('none')]})

aim_states = [{'name': 'None', 'empty': True},
              {'name': 'Stand', 'blendSpace': 'aimStand', 'additiveRef': need('RFL_StandAim_Static_N_PointCenter')},
              {'name': 'Crouch', 'blendSpace': 'aimCrouch', 'additiveRef': need('RFL_CrouchAim_Static_N_PointCenter')}]
# The aimed chest: the aim stance, or upperAim (PlayerBody: first person keeps the aimed chest over the relaxed legs).
AIMING = [ARMED, cond('stance', '==', 'aim')]
UPPER_AIM = [ARMED, cond('upperAim', '==', True)]
# The aim offset is off through any action with an upper body of its own (its clip is the pose, aimed or not: a reload,
# melee or regrip bent by the aim offset's arms comes apart); it stays for the pump (an aimed pump keeps the gun on target).
OWN_POSE = ['draw', 'holster', 'reload', 'reload_start', 'reload_start_empty', 'reload_loop', 'reload_loop_end',
            'reload_end', 'melee', 'regrip']
NOT_EQUIP = [cond('action', '!=', a) for a in OWN_POSE]
aim_T = [
    {'from': '*', 'to': 'Stand', 'duration': 0.15, 'when': AIMING + NOT_EQUIP + [cond('posture', '==', 'stand')]},
    {'from': '*', 'to': 'Stand', 'duration': 0.15, 'when': UPPER_AIM + NOT_EQUIP + [cond('posture', '==', 'stand')]},
    {'from': '*', 'to': 'Crouch', 'duration': 0.2, 'when': AIMING + NOT_EQUIP + [cond('posture', '==', 'crouch')]},
    {'from': '*', 'to': 'Crouch', 'duration': 0.2, 'when': UPPER_AIM + NOT_EQUIP + [cond('posture', '==', 'crouch')]},
    {'from': ['Stand', 'Crouch'], 'to': 'None', 'duration': 0.2, 'when': [cond('weaponClass', '==', 'unarmed')]},
    {'from': ['Stand', 'Crouch'], 'to': 'None', 'duration': AIM_OUT, 'layerFade': AIM_OUT, 'when': [cond('stance', '==', 'relaxed'), cond('upperAim', '==', False)]},
] + [{'from': ['Stand', 'Crouch'], 'to': 'None', 'duration': 0.2, 'when': [act(a)], **({'layerFade': RELOAD_FADE} if a in RELOAD_ENTRY else {})}
     for a in OWN_POSE]
# Recoil: each shot's kick, as an additive. The long guns kick with the Rifle pack's fire clips, standing or crouched
# (the crouched takes brace on the knee); a pistol with its own set's Fire clip (thirdPerson.fireLead puts its kick on
# the round). additiveScale: the Rifle pack's kicks were taken at a low ready and read as nothing on the aim pose (a
# 5.45 round): played stronger. The 870 kicks with its own set's Fire clip (the body its pump is taken on; the Rifle
# pack's FirePowerful threw the muzzle 32 degrees off the target for most of a second, through the pump), doubled to
# about 12 degrees; crouched too (spine_03 up, over the crouched legs). The pistols' own clips flip the muzzle 12-15
# degrees, as authored.
# Crouched the standing take's kick lands on a chest already bent over the knee: doubled, the head went 11 cm.
SHOTGUN_CROUCH_KICK = 1.4
STAND = cond('posture', '==', 'stand')
CROUCH = cond('posture', '==', 'crouch')
fire_states = [{'name': 'None', 'empty': True}]
fire_T = []
for post, P, stance in (('stand', '', 'StandRelaxed'), ('crouch', 'Crouch', 'CrouchRelaxed')):
    pc = cond('posture', '==', post)
    fire_states += [
        {'name': P + 'Single', 'clip': need(f'RFL_{stance}_Static_N_FireSingle'), 'time': 'fireTime', 'loop': False, 'additiveScale': 1.8},
        {'name': P + 'Auto', 'clip': need(f'RFL_{stance}_Static_N_FireContinuous'), 'time': 'fireTime', 'loop': True, 'additiveScale': 1.4},
        {'name': P + 'Shotgun', 'clip': need('W870_StandShotgun_Static_N_Fire'), 'time': 'fireTime', 'loop': False,
         'additiveScale': 2.0 if post == 'stand' else SHOTGUN_CROUCH_KICK}]
    fire_T += [
        {'from': '*', 'to': P + 'Single', 'duration': 0.06, 'when': [RIFLE, pc, cond('fire', '==', 'single')]},
        {'from': '*', 'to': P + 'Auto', 'duration': 0.06, 'when': [RIFLE, pc, cond('fire', '==', 'auto')]},
        {'from': '*', 'to': P + 'Shotgun', 'duration': 0.04, 'when': [SHOTGUN, pc, cond('fire', '==', 'single')]}]
for prefix, cset, _, which in PISTOL_SETS:
    fire_states.append({'name': prefix + 'Fire', 'clip': need(cset + 'Static_N_Fire'), 'time': 'fireTime', 'loop': False})
    fire_T.append({'from': '*', 'to': prefix + 'Fire', 'duration': 0.04, 'when': [PISTOL, which, cond('fire', '!=', 'none')]})
fire_T.append({'from': [s_['name'] for s_ in fire_states if not s_.get('empty')], 'to': 'None', 'duration': 0.2,
               'when': [cond('fire', '==', 'none')]})

PUMP_CHEST = 0.35  # the pump's chest rock kept (spine_03-05; the neck and head out)
PUMP_GUN_ARM = 0.3  # ...and the right (gun) arm's; the left arm in full
cycle_states = [{'name': 'None', 'empty': True},
                {'name': 'Pump', 'clip': need(W870 + 'Pump'), 'time': 'actionTime', 'loop': False}]
cycle_T = [
    {'from': '*', 'to': 'Pump', 'duration': 0.08, 'when': [SHOTGUN, act('pump')]},
    {'from': 'Pump', 'to': 'None', 'duration': 0.15, 'when': [cond('action', '!=', 'pump')]},
    {'from': 'Pump', 'to': 'None', 'duration': 0.12, 'when': [cond('weaponClass', '!=', 'shotgun')]},
]

# A pistol is held by its own clips over the rifle sets' legs: the upper body overridden by its set's hip hold, its
# sights-up pose, or its sprint carry (the aim offset still turns the chest onto the aim). From one pistol's set to
# another's through None.
hold_states = [{'name': 'None', 'empty': True}]
RELAXED = cond('stance', '==', 'relaxed')
hold_T = [{'from': '*', 'to': 'None', 'duration': 0.2, 'when': [NOT_PISTOL]}]
# The sprint's start and stop: a set's own IdleToSprint / SprintToIdle take played on the way (the gun swung up into the
# carry and back down to the hip; a 0.25 / 0.3 s crossfade slid one pose into the other). The layer is in the target
# state while the take plays, so its transitions (the aim) cut in at once. A set without its own takes borrows another's
# where it fits the gun (SPRINT_TAKES), else keeps the crossfade.
SPRINT_IN, SPRINT_IN_OUT = 0.12, 0.2    # into the IdleToSprint take, and from its end into the loop
SPRINT_STOP, SPRINT_STOP_OUT = 0.15, 0.25
def sprint_clip(base, take):
    return need(base + take) if base else None
SPRINT_TAKES = {'Pistol': 'R38_StandRevolver_Static_N_', 'PM': None}
# The carry follows the sprint key, not the speed (the body takes ~0.6 s to reach a sprint's gait and ~0.9 s to brake
# out of it): in when sprinting is asked for while moving, out when it no longer is (the key let go, or the stick).
SPRINT_WANTED = [cond('wishGait', '>', 2.5), cond('wishSpeed', '>', 0.1)]
SPRINT_DROPPED = ([cond('wishGait', '<', 2.5)], [cond('wishSpeed', '<', 0.1)])
def sprint_out(t):
    # one transition per way the sprint is let go (conditions are all-of)
    return [dict(t, when=t['when'] + d) for d in SPRINT_DROPPED]
for prefix, cset, aim_pose, which in PISTOL_SETS:
    hip, aim, sprint = prefix + 'Hip', prefix + 'Aim', prefix + 'Sprint'
    hold_states += [{'name': hip, 'clip': need(cset + 'Idle_N_Loop'), 'loop': True},
                    {'name': aim, 'clip': need(aim_pose), 'loop': True},
                    {'name': sprint, 'clip': need(cset + 'Sprint_N_Loop'), 'loop': True}]
    others = [q + w for q, _, _, _ in PISTOL_SETS if q != prefix for w in ('Hip', 'Aim', 'Sprint')]
    G = [PISTOL, which]
    takes = SPRINT_TAKES.get(prefix)
    to_sprint = {'from': hip, 'to': sprint, 'duration': 0.25, 'when': G + [RELAXED] + SPRINT_WANTED}
    to_hip = {'from': sprint, 'to': hip, 'duration': 0.3, 'when': G + [RELAXED]}
    if takes:
        to_sprint.update({'kind': 'clip', 'duration': SPRINT_IN, 'blendOut': SPRINT_IN_OUT,
                          'clips': [{'clip': sprint_clip(takes, 'IdleToSprint'), 'angle': 0}]})
        to_hip.update({'kind': 'clip', 'duration': SPRINT_STOP, 'blendOut': SPRINT_STOP_OUT,
                       'clips': [{'clip': sprint_clip(takes, 'SprintToIdle'), 'angle': 0}]})
    hold_T += [
        {'from': others, 'to': 'None', 'duration': 0.2, 'when': G},
        {'from': ['None', hip, sprint], 'to': aim, 'duration': 0.15, 'when': G + [cond('stance', '==', 'aim')]},
        {'from': 'None', 'to': sprint, 'duration': 0.25, 'when': G + [RELAXED] + SPRINT_WANTED},
        to_sprint,
    ] + [dict(t, **{'from': ['None', aim]}, duration=0.2) for t in sprint_out({'to': hip, 'when': G + [RELAXED]})] + sprint_out(to_hip) + [
        {'from': aim, 'to': sprint, 'duration': 0.25, 'when': G + [RELAXED] + SPRINT_WANTED},
    ]

# The 870 at the hip: its own set's idle, and its sprint carry (upper body, over the Rifle pack's relaxed legs). The
# Rifle pack's relaxed hold is a short-stocked rifle's: the 870's long straight stock went through the right forearm
# from the wrist to the elbow, and the left hand hung open under the fore-end. Aimed, it stays on the Rifle pack.
# Its own layer (holdOnHand), masked off the gun bone: the weapon carries the gun on the right hand through it
# (thirdPerson.holdOnHand), and the set's own gun bone (a high port across the chest) blended into the gun's place
# through every fade, the left hand slipping 3-8 cm off the pump.
SG_HIP, SG_SPRINT = 'ShotgunHip', 'ShotgunSprint'
gun_hold_states = [{'name': 'None', 'empty': True}]
gun_hold_states += [{'name': SG_HIP, 'clip': need('W870_StandShotgun_Idle_N_Loop'), 'loop': True},
                {'name': SG_SPRINT, 'clip': need('W870_StandShotgun_Sprint_N_Loop'), 'loop': True}]
SG_RELAXED = [SHOTGUN, RELAXED, cond('upperAim', '==', False)]
gun_hold_T = [
    {'from': [SG_HIP, SG_SPRINT], 'to': 'None', 'duration': 0.2, 'when': [cond('weaponClass', '!=', 'shotgun')]},
    {'from': [SG_HIP, SG_SPRINT], 'to': 'None', 'duration': 0.15, 'when': [cond('stance', '==', 'aim')]},
    {'from': [SG_HIP, SG_SPRINT], 'to': 'None', 'duration': 0.15, 'when': [cond('upperAim', '==', True)]},
    {'from': 'None', 'to': SG_SPRINT, 'duration': 0.25, 'when': SG_RELAXED + SPRINT_WANTED},
] + [dict(t, **{'from': 'None', 'to': SG_HIP, 'duration': AIM_OUT, 'layerFade': AIM_OUT}) for t in sprint_out({'when': SG_RELAXED})] + [
    # Its own sprint start and stop takes (as the pistols').
    {'from': SG_HIP, 'to': SG_SPRINT, 'kind': 'clip', 'duration': SPRINT_IN, 'blendOut': SPRINT_IN_OUT,
     'when': SG_RELAXED + SPRINT_WANTED, 'clips': [{'clip': need(W870 + 'IdleToSprint'), 'angle': 0}]},
] + sprint_out({'from': SG_SPRINT, 'to': SG_HIP, 'kind': 'clip', 'duration': SPRINT_STOP, 'blendOut': SPRINT_STOP_OUT,
                'when': SG_RELAXED, 'clips': [{'clip': need(W870 + 'SprintToIdle'), 'angle': 0}]})

# The AK's sprint carry: EPC's rifle sprint (the gun across the chest, both hands on), its upper body over the Rifle
# pack's run. On the same layer as the 870's (no gun bone in its mask): EPC's ik_hand_gun drifts 31 cm off the hand, so
# the weapon carries the gun on the right hand at its own grip (thirdPerson.holdOnGrip) and the left hand reaches the
# handguard. Its steps come every 0.25 s, the run's every 0.3 s: played slower to the run's beat.
RF_SPRINT = 'RifleSprint'
gun_hold_states.append({'name': RF_SPRINT, 'clip': need('EPC_StandHip_Sprint_F_Rifle'), 'loop': True, 'rate': 0.85})
RF_RELAXED = [RIFLE, RELAXED, cond('upperAim', '==', False)]
RF_SPRINT_FADE = 0.3
gun_hold_T = [
    {'from': RF_SPRINT, 'to': 'None', 'duration': 0.2, 'when': [cond('weaponClass', '!=', 'rifle')]},
    {'from': RF_SPRINT, 'to': 'None', 'duration': 0.15, 'when': [cond('stance', '==', 'aim')]},
    {'from': RF_SPRINT, 'to': 'None', 'duration': 0.15, 'when': [cond('upperAim', '==', True)]},
    {'from': 'None', 'to': RF_SPRINT, 'duration': RF_SPRINT_FADE, 'layerFade': RF_SPRINT_FADE, 'when': RF_RELAXED + SPRINT_WANTED},
] + [dict(t, **{'from': RF_SPRINT, 'to': 'None', 'duration': RF_SPRINT_FADE, 'layerFade': RF_SPRINT_FADE}) for t in sprint_out({'when': [RIFLE]})] + gun_hold_T

# The hold layers' masks: the legs' stride carried up the spine, fading out toward the shoulders (the old hard step at
# spine_02 put a still chest over running legs); the upper chest, shoulders, arms, neck and head are the hold's own. The
# action layer keeps upperBody (a reload's own chest).
TORSO_FADE = [('spine_01', 0.15), ('spine_02', 0.35), ('spine_03', 0.6), ('spine_04', 0.8)]
def hold_mask(gun):
    m = [{'bone': b, 'weight': w, 'descendants': False} for b, w in TORSO_FADE] + [{'bone': 'spine_05', 'weight': 1.0}]
    return m + ([{'bone': 'ik_hand_root', 'weight': 1.0}] if gun else [])

graph = {
    'eventWeightThreshold': 0.3, 'playRateDeviation': 0.1,
    'carry': [{'bone': 'ik_hand_gun', 'with': 'hand_r'}],
    'masks': {
        'upperBody': [{'bone': 'spine_01', 'weight': 0.5, 'descendants': False}, {'bone': 'spine_02', 'weight': 1.0},
                      {'bone': 'ik_hand_root', 'weight': 1.0}],
        'upperBodyNoGun': [{'bone': 'spine_01', 'weight': 0.5, 'descendants': False}, {'bone': 'spine_02', 'weight': 1.0}],
        'holdBody': hold_mask(True),
        'holdBodyNoGun': hold_mask(False),
        'aimChain': [{'bone': 'spine_01', 'weight': 1.0}],
        'recoil': [{'bone': 'spine_03', 'weight': 1.0}],
        # The pump: the left arm works the slide, the right holds the gun (the take's right arm rocked the gun 8-10
        # degrees muzzle down, and aimed the welded head with it: 27 mm a step, the gun 82 crouched); the chest barely
        # rocks and the neck and head not at all.
        'pump': [{'bone': 'spine_03', 'weight': PUMP_CHEST, 'descendants': False},
                 {'bone': 'spine_04', 'weight': PUMP_CHEST, 'descendants': False},
                 {'bone': 'spine_05', 'weight': PUMP_CHEST, 'descendants': False},
                 {'bone': 'clavicle_l', 'weight': 1.0}, {'bone': 'clavicle_r', 'weight': PUMP_GUN_ARM}],
    },
    'blendSpaces': blend,
    'layers': [
        {'name': 'locomotion', 'entry': 'Idle', 'states': mob['states'] + r_states + a_states, 'transitions': SW + mob['transitions'] + r_T + a_T},
        {'name': 'cycle', 'blend': 'additive', 'mask': 'pump', 'fadeIn': 0.08, 'fadeOut': 0.15, 'entry': 'None',
         'states': cycle_states, 'transitions': cycle_T},
        {'name': 'hold', 'blend': 'override', 'mask': 'holdBody', 'fadeIn': 0.15, 'fadeOut': 0.2, 'entry': 'None',
         'states': hold_states, 'transitions': hold_T},
        {'name': 'holdOnHand', 'blend': 'override', 'mask': 'holdBodyNoGun', 'fadeIn': 0.15, 'fadeOut': 0.2, 'entry': 'None',
         'states': gun_hold_states, 'transitions': gun_hold_T},
        {'name': 'action', 'blend': 'override', 'mask': 'upperBody', 'fadeIn': 0.15, 'fadeOut': 0.25, 'entry': 'None',
         'states': action_states, 'transitions': action_T},
        {'name': 'aim', 'blend': 'meshAdditive', 'mask': 'aimChain', 'fadeIn': AIM_FADE_IN, 'fadeOut': 0.2, 'entry': 'None',
         'states': aim_states, 'transitions': aim_T},
        {'name': 'recoil', 'blend': 'additive', 'mask': 'recoil', 'fadeIn': 0.05, 'fadeOut': 0.2, 'entry': 'None',
         'states': fire_states, 'transitions': fire_T},
    ],
}
for i in sorted(used):
    c = clips.get(i)
    if not c: continue
    if c.get('loop') and c.get('loopSeamCm', 0) >= 1.0: problems.append(f'seam {i} {c["loopSeamCm"]}')
header = ('// Quantum with a gun: the unarmed graph (Mobility Pro, the guns on the back) plus the Rifle pack\'s relaxed and aim\n'
          '// locomotion sets (both guns: weaponClass not unarmed), switched by stance; the 870\'s pump added on top; an upper-body\n'
          '// action layer (reloads, draw, holster, the 870\'s own shell-by-shell reload, melee and regrip,\n'
          '// the AK\'s own melee and regrip, each pistol\'s own set (no inspect or mag check: first person only):\n'
          '// the Makarov\'s, the .38\'s for any other); a pistol\'s upper-body hold (its set\'s hip, sights and sprint clips\n'
          '// over the rifle legs)\n'
          '// played at the weapon timeline\'s warped time; the aim offset (the RFL point poses at their measured barrel\n'
          '// angles); and the recoil additive (the fire clips at the weapon\'s own cadence). Generated by\n'
          '// tools/anim/gen_armed_graph.py from the library manifest and the unarmed graph: start offsets from the clips\' root\n'
          '// velocity, blend-space rows are gaits so speeds come from the clips.\n'
          '// Responsiveness: a start goes straight into the move set (a 0.15 s inertial blend, the loops speed-matched) and\n'
          '// moving has no turn clips (the facing steers). Start and turn clips held the keys for up to 2.3 s: see PlayerBody\'s\n'
          '// root motion. The stand-to-crouch, jump and stop clips stay.\n')
open(OUT, 'w', encoding='utf-8', newline='\n').write(header + json.dumps(graph, indent=1) + '\n')
print('clips used', len(used), 'transitions', len(SW) + len(mob['transitions']) + len(r_T) + len(a_T))
for p in problems: print('  ', p)
