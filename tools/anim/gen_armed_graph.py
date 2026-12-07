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
    # Posture.
    T.append({'from': idle, 'to': P + 'CrouchIdle', 'kind': 'clip', 'duration': 0.15, 'blendOut': 0.3,
              'when': [cond('posture', '==', 'crouch')],
              'clips': [{'clip': rid(S, 'Static', 'N', 'ToCrouchAimV2' if aim else 'ToCrouchV2'), 'angle': 0}]})
    T.append({'from': cidle, 'to': P + 'Idle', 'kind': 'clip', 'duration': 0.15, 'blendOut': 0.3,
              'when': [cond('posture', '==', 'stand')],
              'clips': [{'clip': rid(C, 'Static', 'N', 'ToStandAimV2' if aim else 'ToStandRelaxedV2'), 'angle': 0}]})
    T.append({'from': P + 'Move', 'to': P + 'CrouchMove', 'duration': 0.3, 'matchFoot': True, 'when': [cond('posture', '==', 'crouch')]})
    T.append({'from': P + 'CrouchMove', 'to': P + 'Move', 'duration': 0.3, 'matchFoot': True, 'when': [cond('posture', '==', 'stand')]})
    # Stops.
    stop_dirs = {'Walk': ['F', 'L', 'R', 'B'], 'Jog': ['F', 'L', 'R', 'B'], 'Run': ['F', 'L', 'R']}
    def stops(stance, g, dirs, to):
        return [{'clip': rid(stance, g, d, f'{to}{foot}'), 'angle': ANG[d], 'foot': foot} for d in dirs for foot in ('LU', 'RU')]
    for g, cs in gaits:
        T.append({'from': P + 'Move', 'to': P + 'Idle', 'kind': 'clip', 'duration': 0.2, 'blendOut': 0.3, 'matchSpeed': True,
                  'when': [STILL] + cs, 'clips': stops(S, g, stop_dirs[g], stand_to)})
    T.append({'from': P + 'CrouchMove', 'to': P + 'CrouchIdle', 'kind': 'clip', 'duration': 0.2, 'blendOut': 0.3, 'matchSpeed': True,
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
    for g, cs in wish:
        for strafe in (False, True):
            sdirs = ('F', 'L', 'R') if g == 'Run' else ('F', 'L', 'R', 'B')
            T.append({'from': idle, 'to': P + 'Move', 'kind': 'clip', 'duration': 0.2, 'blendOut': 0.25,
                      'matchSpeed': True, 'matchFoot': True, 'angleParam': 'wishDirection',
                      'when': [MOVE_IN, cond('strafe', '==', strafe)] + cs, 'clips': starts(S, g + word, not strafe, sdirs)})
    for strafe in (False, True):
        T.append({'from': cidle, 'to': P + 'CrouchMove', 'kind': 'clip', 'duration': 0.2, 'blendOut': 0.25,
                  'matchSpeed': True, 'matchFoot': True, 'angleParam': 'wishDirection',
                  'when': [MOVE_IN, cond('strafe', '==', strafe)], 'clips': starts(C, 'CrouchWalk' + word, not strafe, ('F', 'L', 'R', 'B'))})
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
kind_of = lambda n: n.lstrip('RA') if n[:1] in 'RA' and n[1:2].isupper() else n
SW = []
for P, tgt in sets.items():
    for Q, src in sets.items():
        if Q == P: continue
        d = 0.2 if {P, Q} == {'R', 'A'} else 0.35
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
# Each pistol with a set of its own: (state prefix, the set's clips, its own aim pose, the weapon it is for). A pistol
# without one of its own (the .38, any other) takes the first, the revolver's.
MAKAROV = cond('weapon', '==', 'makarov')
NOT_MAKAROV = cond('weapon', '!=', 'makarov')
PISTOL_SETS = [('Pistol', 'R38_StandRevolver_', 'R38_StandAim_Static_N_Pose', NOT_MAKAROV),
               ('PM', 'PM_StandPistol_', 'PM_StandAim_Static_N_Pose', MAKAROV)]
def act(name):
    return cond('action', '==', name)
action_states = [{'name': 'None', 'empty': True}]
action_T = []
# The 870 is held, aimed and fired with the Rifle pack (one body language for both long guns); its own set (Remington870
# 3P, the upper body alone, standing; crouched they play over the crouch) keeps what the Rifle pack has no clip for: the
# shell-by-shell reload, the pump, the inspect, the mag check, the melee and the regrip. Those carry the gun on the right hand (the weapon's onHand clips).
W870 = 'W870_StandShotgun_Static_N_'
for a, clip in (('reload_start', 'ReloadStart'), ('reload_start_empty', 'ReloadStartEmpty'), ('reload_loop', 'ReloadLoop'),
                ('reload_loop_end', 'ReloadLoopEnd'), ('reload_end', 'ReloadEnd'), ('draw', None), ('holster', None),
                ('inspect', 'Inspect'), ('mag_check', 'MagCheck'), ('melee', 'Melee'), ('regrip', 'Regrip')):
    if clip is None:
        continue  # the 870 draws from the back like the rifle (the W870 draw starts with the gun already in hand)
    name = 'Shotgun' + clip
    action_states.append({'name': name, 'clip': need(W870 + clip), 'time': 'actionTime', 'loop': False})
    action_T.append({'from': '*', 'to': name, 'duration': 0.12 if a.startswith('reload_') else 0.15, 'when': [SHOTGUN, act(a)]})
for a, stand, crouch in (('reload', 'RFL_StandAim_Static_N_Reload', 'RFL_CrouchAim_Static_N_Reload'),
                         ('draw', 'RFL_StandRelaxed_Static_N_EquipGetFromMOB', 'RFL_CrouchRelaxed_Static_N_EquipGetFromMOB'),
                         ('holster', 'RFL_StandRelaxed_Static_N_EquipReturnToMOB', 'RFL_CrouchRelaxed_Static_N_EquipReturnToMOB')):
    A = a.capitalize()
    action_states.append({'name': A, 'clip': need(stand), 'time': 'actionTime', 'loop': False})
    action_states.append({'name': 'Crouch' + A, 'clip': need(crouch), 'time': 'actionTime', 'loop': False})
    gun = [RIFLE] if a == 'reload' else [ARMED, NOT_PISTOL]
    action_T.append({'from': '*', 'to': A, 'duration': 0.15, 'when': gun + [act(a), cond('posture', '==', 'stand')]})
    action_T.append({'from': '*', 'to': 'Crouch' + A, 'duration': 0.2, 'when': gun + [act(a), cond('posture', '==', 'crouch')]})
# The AK: its own set (AKS-74U 3P, the upper body alone) for what the Rifle pack has no clip for: the inspect, the mag
# check, the melee and the regrip. Carried on the right hand (the weapon's onHand clips).
AK = 'AK_StandRifle_Static_N_'
for a, clip in (('inspect', 'Inspect'), ('mag_check', 'MagCheck'), ('melee', 'Melee'), ('regrip', 'Regrip')):
    if AK + clip not in clips:
        continue
    name = 'Rifle' + clip
    action_states.append({'name': name, 'clip': need(AK + clip), 'time': 'actionTime', 'loop': False})
    action_T.append({'from': '*', 'to': name, 'duration': 0.15, 'when': [RIFLE, act(a)]})
# A pistol: its own set (Revolver38 3P / MakarovPM 3P, the upper body alone), every action, standing or crouched.
for prefix, cset, _, which in PISTOL_SETS:
    # The mag check, the melee and the regrip where the set has them (the Makarov's has none: the body holds the gun).
    for a, clip in (('reload', 'Reload'), ('draw', 'Draw'), ('holster', 'Holster'), ('inspect', 'Inspect'),
                    ('mag_check', 'MagCheck'), ('melee', 'Melee'), ('regrip', 'Regrip')):
        if a in ('mag_check', 'melee', 'regrip') and cset + 'Static_N_' + clip not in clips:
            continue
        name = prefix + clip
        action_states.append({'name': name, 'clip': need(cset + 'Static_N_' + clip), 'time': 'actionTime', 'loop': False})
        action_T.append({'from': '*', 'to': name, 'duration': 0.15, 'when': [PISTOL, which, act(a)]})
action_T.append({'from': '*', 'to': 'None', 'duration': 0.25, 'when': [act('none')]})

aim_states = [{'name': 'None', 'empty': True},
              {'name': 'Stand', 'blendSpace': 'aimStand', 'additiveRef': need('RFL_StandAim_Static_N_PointCenter')},
              {'name': 'Crouch', 'blendSpace': 'aimCrouch', 'additiveRef': need('RFL_CrouchAim_Static_N_PointCenter')}]
AIMING = [ARMED, cond('stance', '==', 'aim')]
NOT_EQUIP = [cond('action', '!=', 'draw'), cond('action', '!=', 'holster')]
aim_T = [
    {'from': '*', 'to': 'Stand', 'duration': 0.15, 'when': AIMING + NOT_EQUIP + [cond('posture', '==', 'stand')]},
    {'from': '*', 'to': 'Crouch', 'duration': 0.2, 'when': AIMING + NOT_EQUIP + [cond('posture', '==', 'crouch')]},
    {'from': ['Stand', 'Crouch'], 'to': 'None', 'duration': 0.2, 'when': [cond('weaponClass', '==', 'unarmed')]},
    {'from': ['Stand', 'Crouch'], 'to': 'None', 'duration': 0.2, 'when': [cond('stance', '==', 'relaxed')]},
    {'from': ['Stand', 'Crouch'], 'to': 'None', 'duration': 0.2, 'when': [act('draw')]},
    {'from': ['Stand', 'Crouch'], 'to': 'None', 'duration': 0.2, 'when': [act('holster')]},
]
fire_states = [{'name': 'None', 'empty': True},
               {'name': 'Single', 'clip': need('RFL_StandRelaxed_Static_N_FireSingle'), 'time': 'fireTime', 'loop': False},
               {'name': 'Auto', 'clip': need('RFL_StandRelaxed_Static_N_FireContinuous'), 'time': 'fireTime', 'loop': True},
               {'name': 'Shotgun', 'clip': need('RFL_StandRelaxed_Static_N_FirePowerful'), 'time': 'fireTime', 'loop': False}]
fire_T = [
    {'from': '*', 'to': 'Single', 'duration': 0.06, 'when': [PISTOL, cond('fire', '==', 'single')]},
    {'from': '*', 'to': 'Single', 'duration': 0.06, 'when': [RIFLE, cond('fire', '==', 'single')]},
    {'from': '*', 'to': 'Auto', 'duration': 0.06, 'when': [RIFLE, cond('fire', '==', 'auto')]},
    {'from': '*', 'to': 'Shotgun', 'duration': 0.04, 'when': [SHOTGUN, cond('fire', '==', 'single')]},
    {'from': ['Single', 'Auto', 'Shotgun'], 'to': 'None', 'duration': 0.2, 'when': [cond('fire', '==', 'none')]},
]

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
for prefix, cset, aim_pose, which in PISTOL_SETS:
    hip, aim, sprint = prefix + 'Hip', prefix + 'Aim', prefix + 'Sprint'
    hold_states += [{'name': hip, 'clip': need(cset + 'Idle_N_Loop'), 'loop': True},
                    {'name': aim, 'clip': need(aim_pose), 'loop': True},
                    {'name': sprint, 'clip': need(cset + 'Sprint_N_Loop'), 'loop': True}]
    others = [q + w for q, _, _, _ in PISTOL_SETS if q != prefix for w in ('Hip', 'Aim', 'Sprint')]
    G = [PISTOL, which]
    hold_T += [
        {'from': others, 'to': 'None', 'duration': 0.2, 'when': G},
        {'from': ['None', hip, sprint], 'to': aim, 'duration': 0.15, 'when': G + [cond('stance', '==', 'aim')]},
        {'from': ['None', hip], 'to': sprint, 'duration': 0.25, 'when': G + [RELAXED, cond('gaitSpeed', '>', 2.6)]},
        {'from': ['None', aim], 'to': hip, 'duration': 0.2, 'when': G + [RELAXED, cond('gaitSpeed', '<', 2.6)]},
        {'from': sprint, 'to': hip, 'duration': 0.3, 'when': G + [RELAXED, cond('gaitSpeed', '<', 2.4)]},
        {'from': aim, 'to': sprint, 'duration': 0.25, 'when': G + [RELAXED, cond('gaitSpeed', '>', 2.6)]},
    ]

graph = {
    'eventWeightThreshold': 0.3, 'playRateDeviation': 0.1,
    'carry': [{'bone': 'ik_hand_gun', 'with': 'hand_r'}],
    'masks': {
        'upperBody': [{'bone': 'spine_01', 'weight': 0.5, 'descendants': False}, {'bone': 'spine_02', 'weight': 1.0},
                      {'bone': 'ik_hand_root', 'weight': 1.0}],
        'aimChain': [{'bone': 'spine_01', 'weight': 1.0}],
        'recoil': [{'bone': 'spine_03', 'weight': 1.0}],
    },
    'blendSpaces': blend,
    'layers': [
        {'name': 'locomotion', 'entry': 'Idle', 'states': mob['states'] + r_states + a_states, 'transitions': SW + mob['transitions'] + r_T + a_T},
        {'name': 'cycle', 'blend': 'additive', 'mask': 'recoil', 'fadeIn': 0.08, 'fadeOut': 0.15, 'entry': 'None',
         'states': cycle_states, 'transitions': cycle_T},
        {'name': 'hold', 'blend': 'override', 'mask': 'upperBody', 'fadeIn': 0.15, 'fadeOut': 0.2, 'entry': 'None',
         'states': hold_states, 'transitions': hold_T},
        {'name': 'action', 'blend': 'override', 'mask': 'upperBody', 'fadeIn': 0.15, 'fadeOut': 0.25, 'entry': 'None',
         'states': action_states, 'transitions': action_T},
        {'name': 'aim', 'blend': 'meshAdditive', 'mask': 'aimChain', 'fadeIn': 0.15, 'fadeOut': 0.2, 'entry': 'None',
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
          '// action layer (reloads, draw, holster, the 870\'s own shell-by-shell reload, inspect, mag check,\n'
          '// melee and regrip, the AK\'s own inspect, mag check, melee and regrip, each pistol\'s own set:\n'
          '// the Makarov\'s, the .38\'s for any other); a pistol\'s upper-body hold (its set\'s hip, sights and sprint clips\n'
          '// over the rifle legs)\n'
          '// played at the weapon timeline\'s warped time; the aim offset (the RFL point poses at their measured barrel\n'
          '// angles); and the recoil additive (the fire clips at the weapon\'s own cadence). Generated by\n'
          '// tools/anim/gen_armed_graph.py from the library manifest and the unarmed graph: start offsets from the clips\' root\n'
          '// velocity, blend-space rows are gaits so speeds come from the clips.\n')
open(OUT, 'w', encoding='utf-8', newline='\n').write(header + json.dumps(graph, indent=1) + '\n')
print('clips used', len(used), 'transitions', len(SW) + len(mob['transitions']) + len(r_T) + len(a_T))
for p in problems: print('  ', p)
