r"""Builds tools/mm/takes.csv: which mocap takes the motion matching bake uses, their trims and their tags.

    python tools/mm/gen_takes.py [--source <pack folder>] [--out tools/mm/takes.csv]

The pack folder (anims/, rig/, manifest.json) comes from --source or TARTARUS_MM_SOURCE; it is never hard-coded.
Only the manifest is read (names and lengths), so this runs in a second.

Curation (docs/MOTION_MATCHING_HANDOFF.md, decision 4 and decision 6; the measurements in docs/mm_audit.md):
- Every take of the pack is baked whole (less TRIM seconds at each end, the actor settling in and out - more at the start
  where the capture's setup pose lasts longer, SETUP_POSE), except:
  - the exaggerated takes (`_S`, and one the info sheet names), kept for later as a style variant, tagged `exaggerated`;
  - the dodges, left out by the owner's choice, tagged `dodge`.
  (Until 2026-11-17 each pattern had a budget of seconds that kept a take's start and cut its tail - Run_Loop_Take002
  kept 37 s of 152 - and the strolls were left out. The audit found no cruise redundant enough to drop - its steady
  windows' nearest neighbour in another take is mostly over 1.0 in normalized features - so nothing is cut.)
- The mirrored takes: the strafes of the styles the audit found lopsided (left against right steady seconds more than
  1.25 apart: the stroll's and the jog's strafes), and the walk's (2026-11-18: balanced in seconds, but strafing right
  matched poorly - the walk's right strafes drift forward and turn 17-37 deg a second; costs 5-10 against the left's 4-6,
  `M strafe right (walk)`'s clips at 0.72 of the capsule's pace), and the crouch's (2026-11-27: `M crouch strafe right`
  jumped 2.5 a second over its 2.3 limit) are baked a second time, mirrored left for right (a row
  named `<take>_Mirror`, `source` the take, tagged `mirrored`; MotionBake::MirrorPose).
- The straight jog, looped (JOG_LOOP): one seam-clean stretch of a jog take baked again as its own take, played over and over
  (columns loop, loop_from, loop_to; MotionTake::LoopFrom / LoopTo).
Per-frame labels (gait, style, crouch, strafe, airborne, prone) are computed by the bake, not here; the tags here are per
take: the group, the pattern's kind (idle, turn, jump, start, strafe, loop, circles, snakes, card, stops, transition,
accel), `forward` (takes that walk forward along curves: loop, circles, snakes - the root's facing is checked on these),
the name suffixes (`fo`, `ml`, `fixed`), and the take's intent where its group doesn't say it: `style=<a>+<b>` (the styles
it holds - MotionClipIntent): a start's style is where it goes (Stand_to_Jog: jog), the accelerations and transitions hold
several (each frame's from its speed), the run takes walk back between their sprints (walk + run).

The pack's info sheet (`MotionMatchingLibrary_2025 Info Sheet.pdf`, archived with the pack on the Drive under
`Raw\Animations\Quantum Stage - Motion Matching Library\Docs`) is a PDF, so what it adds is copied into SHEET below
by hand: `_S` is the exaggerated version, `_M_L` the medium and large jumps; `_FO` it doesn't explain (its takes are
plain idle variations). It also calls one take without `_S` exaggerated, and flags one pattern as incomplete.
"""
import argparse
import json
import os
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TRIM = 1.0  # seconds off each end of a take

# The mirrored takes (docs/mm_audit.md, "Left / right balance"): the strafes of these groups.
MIRROR_GROUPS = ('Stroll', 'Jog', 'Walk', 'Crouch')

# The sprint (2026-11-17, the owner's call): the pack has no held run - its runs are dashes - so the held fast gait is the old
# locomotion's jog (3.26 m/s), a looped set with starts, stops, pivots and turning starts. Project clips (no pack), their travel
# on the root bone (`rootmotion`), the direction loops played LEGACY_LOOPS times over. Style `sprint` (MotionLabel::StyleSprint).
LEGACY_DIR = 'assets/Animations/Mocap/RootMotion/Locomotion_V2/AM_Jog'
LEGACY_LOOPS = 12
LEGACY_LOOP_CLIPS = ['Fwd', 'Fwd_Left', 'Fwd_Right', 'Left', 'Right', 'Bwd', 'Bwd_Left', 'Bwd_Right']
LEGACY_ONE_SHOTS = ['Fwd_Start', 'Fwd_Stop', 'Bwd_Start', 'Bwd_Stop', 'Left_Start', 'Left_Stop', 'Right_Start', 'Right_Stop',
                    'Fwd_Pivot', 'Bwd_Pivot', 'Left_Pivot', 'Right_Pivot'] + \
                   [f'Start_Turn_{s}{a:03d}_{s}foot' for s in ('L', 'R') for a in (45, 90, 135, 180)]
# Mirrored (2026-11-17, measured): the side loops run at different speeds - Left 2.30 m/s, Right 2.96 - so a strafe either way
# finds one of them out of its warp range (0.8-1.25). Each is baked a second time, mirrored: both sides get both speeds.
LEGACY_MIRROR = {'Left', 'Right'}

# The capture's setup pose (the actor in a T- or A-pose, both arms out) runs past the TRIM in these takes - at the start (SETUP_POSE:
# take -> where the take starts, seconds) and at the end, the actor going back into it (SETUP_POSE_END: take -> where it ends).
# Measured 2026-11-30 on the baked frames (FK on the rig, TARTARUS_MM_POSE_DUMP): both upper arms over 40 deg out from the side
# (the T-pose 65-80, walking and jogging under 30) from the take's first frame, to the first frame after with both under 25 deg,
# plus 0.25 s; at the end, the last frame with both under 25 deg before arms out to the take's end (reaching 60 deg), less 0.25 s.
# The load's hands-over-the-shoulder exclusion kept most of these frames out of the search, not all: the A-poses (hands under
# the shoulders) and the arms' way down stayed searchable, and a take played through to its end went into the closing one.
# A mirror row takes its take's trims.
SETUP_POSE = {
    'AccelerationDeceleration_Take001': 3.35, 'AccelerationDeceleration_Take002': 2, 'AccelerationDeceleration_Take003': 2.15,
    'AccelerationDeceleration_Take004': 1.9, 'Crouch_Card_noStops_Take001': 2.5, 'Crouch_Card_withStops_Take001': 1.6,
    'Crouch_Loop_Take001': 1.7, 'Crouch_Repositions_Star_Take001': 1.7, 'Crouch_Strafe_Diamond_Take001': 1.85,
    'Crouch_Strafe_Square_Take001': 1.9, 'Crouch_Strafe_Star_Take001': 2.05,
    'Crouch_to_CrouchWalk_Interrupted_360_Take001': 1.75, 'Crouch_to_CrouchWalk_Interrupted_360_Take002': 3.5,
    'Jog_Card_noStops_Take001': 2.3, 'Jog_Card_noStops_Take002': 1.9, 'Jog_Card_noStops_Take003': 2,
    'Jog_Card_noStops_Freestyle_Take001': 3, 'Jog_Card_noStops_Freestyle_Take002': 1.95,
    'Jog_Card_noStops_Freestyle_Take003': 1.85, 'Jogg_Card_withStops_Take001': 2.15, 'Jog_Card_withStops_Take002': 2.05,
    'Jog_Card_withStops_Take003': 2.4, 'Jog_Circles_Take001': 1.4, 'Jog_Loop_Take001': 1.4, 'Jog_Snakes_Take001': 3.3,
    'Jog_Snakes_Take002': 3.25, 'Jog_Snakes_Take003': 1.8, 'Jog_Strafe_Diamond_Take001': 1.95,
    'Jog_Strafe_Diamond_Take002': 2.1, 'Jog_Strafe_Square_Take001': 1.65, 'Jog_Strafe_Square_Take002': 1.7,
    'Jog_Strafe_Star_Take001': 1.9, 'Jog_Strafe_Star_Take002': 2, 'Run_CardLong_noStops_Take001': 1.5,
    'Run_CardLong_noStops_Take003': 1.5, 'Run_Card_withStops_Take001': 2.65, 'Run_Circles_Take001': 4.65,
    'Run_Circles_Take002': 1.5, 'Run_Snakes_Take001': 2.1, 'Stand_Idle_Fidgets_Take001': 2.35,
    'Stand_Idle_LookAround_Take001': 1.5, 'Stand_Idle_Neutral_Take001': 1.7, 'Stand_Idle_Neutral_FO_Take001': 1.75,
    'Stand_Idle_Neutral_FO_Take002': 1.8, 'Stand_Idle_Variations_FO_Take001': 2.2, 'Stand_Jump_360_Take001': 1.5,
    'Stand_Jump_InPlace_Take001': 1.75, 'Stand_Repositions_Star_Take001': 1.8, 'Stand_Step_Fixed_360_Take002': 1.45,
    'Stand_Step_Turned_360_Take001': 1.45, 'Stand_Turn_360_Take001': 2.9, 'Stand_to_Jog_360_Take001': 1.55,
    'Stand_to_Jog_360_Fixed_Take001': 1.5, 'Stand_to_Jog_Interrupted_360_Take001': 1.6,
    'Stand_to_Jog_Interrupted_360_Take002': 1.5, 'Stand_to_Run_360_Fixed_Take001': 1.5, 'Stand_to_Run_360_Fixed_Take002': 1.65,
    'Stand_to_Run_Interrupted_360_Take001': 1.85, 'Stand_to_Run_Interrupted_360_Take002': 1.4,
    'Stand_to_Walk_Fixed_Take001': 1.6, 'Stand_to_Walk_Interrupted_360_Take001': 1.7,
    'Stand_to_Walk_Interrupted_360_Take002': 1.5, 'Stroll_Card_noStops_Take001': 2.2,
    'Stroll_Card_noStops_Freestyle_Take001': 4.65, 'Stroll_Card_noStops_Freestyle_Take003': 2.25,
    'Stroll_Card_withStops_Take001': 1.7, 'Stroll_Card_withStops_Take002': 2.1, 'Stroll_Strafe_Diamond_Take001': 2.5,
    'Stroll_Strafe_Square_Take001': 1.8, 'Stroll_Strafe_Star_Take001': 1.8, 'Transitions_Movement_Take001': 2.95,
    'Transitions_Movement_Take002': 1.9, 'Transitions_stationary_Take001': 7.25, 'Walk_Card_noStops_Take001': 2,
    'Walk_Card_noStops_Take002': 1.65, 'Walk_Card_noStops_Freestyle_Take001': 1.9, 'Walk_Card_noStops_Freestyle_Take002': 1.6,
    'Walk_Card_withStops_Take001': 1.8, 'Walk_Card_withStops_Take002': 2.95, 'Walk_Circles_Take002': 1.75,
    'Walk_Loop_Take001': 1.4, 'Walk_Snakes_Take001': 1.7, 'Walk_Snakes_Take002': 1.6, 'Walk_Snakes_Take003': 1.9,
    'Walk_Snakes_Take004': 1.75, 'Walk_Snakes_Take005': 2.05, 'Walk_Strafe_Diamond_Take001': 1.85,
    'Walk_Strafe_Square_Take001': 2.1, 'Walk_Strafe_Square_L_Take001': 3.55, 'Walk_Strafe_Square_R_Take001': 1.9,
    'Walk_Strafe_Star_Take001': 3.6, 'Walk_Strafe_Star_Take002': 1.85,
}
SETUP_POSE_END = {
    'Crouch_Idles_Take001': 80.4, 'Jog_Card_noStops_Freestyle_Take003': 69.75, 'Jog_Strafe_Diamond_Take002': 23.15,
    'Jog_Strafe_Square_Take002': 29.75, 'Stand_Repositions_Star_Take001': 91.15, 'Stand_Step_Fixed_360_Take003': 56.3,
    'Stand_Step_Turned_360_Take001': 91, 'Stand_to_Run_360_Fixed_Take002': 133.9, 'Stand_to_Run_360_Fixed_Take003': 24.25,
    'Stand_to_Walk_Take001': 63.95, 'Stroll_Strafe_Square_Take001': 60.8, 'Transitions_Movement_Take001': 31,
    'Walk_Card_withStops_Take001': 54.2, 'Walk_Strafe_Star_Take001': 58.2, 'Walk_Strafe_Star_Take002': 64.75,
}

# The straight jog, looped (2026-11-30): the pack's jog takes run straight for a second or two at a time, so a held straight jog
# re-searched every few tenths of a second (2.6 jumps a second). One seam-clean stretch - its pose, pelvis height and speed at
# the end match its start, straight ahead - is baked as its own take, played JOG_LOOP['loops'] times over (MotionTake::LoopFrom /
# LoopTo: each cycle carries on from where the last left the body, the seam blended). The stretch is one gait cycle of the
# frames the held straight jog already played most (Freestyle_Take001 12.2-12.8 s): 1.80 m/s (the jog's 1.81), the bones'
# mean turn between its ends 2.5 deg, the heading 1.5 deg apart, the yaw rate under 8 deg/s. (A stretch the jog never
# played - 78.6-79.9 s of the same take - was looped first and never chosen.)
# Straight-line jog only: the jog's turns stay as captured.
JOG_LOOP = dict(name='Jog_Straight_Loop', source='Jog_Card_noStops_Freestyle_Take001', loop_from=12.6, loop_to=13.5, loops=17)

# The intent of the takes whose group doesn't name one style (MotionClipIntent): pattern regex -> the styles they hold.
STYLE_RULES = [
    (r'^Stand_to_Walk', 'walk'), (r'^Stand_to_Jog', 'jog'), (r'^Stand_to_Run', 'run'),
    (r'^AccelerationDeceleration', 'walk+jog+run'),
    (r'^Transitions_Movement_Jogs', 'walk+jog'), (r'^Transitions_Movement', 'walk+jog+run+crouch'),
]

# From the pack's info sheet: takes it marks that their names don't. (exaggerated, note)
SHEET = {
    'Stand_to_Walk_Take002': (True, 'info sheet: "Exaggerated version" (no _S in its name)'),
    'Crouch_Strafe_Star_Take001': (False, 'info sheet: "Pattern incomplete"'),
    'Stand_Jump_360_M_L_Take001': (False, 'info sheet: medium and large jumps (_M_L)'),
    'Stand_Jump_360_Take001': (False, 'info sheet: small jumps'),
}


def parse(name):
    m = re.match(r'^(.*?)_Take(\d+)$', name)
    base, take = (m.group(1), int(m.group(2))) if m else (name, 0)
    exaggerated = bool(re.search(r'(^|_)S($|_)', base))
    pattern = re.sub(r'_S(?=$|_)', '', base)
    group = pattern.split('_')[0]
    if group == 'Jogg':  # the pack spells one file Jogg_Card_withStops
        group = 'Jog'
        pattern = 'Jog' + pattern[4:]
    return group, pattern, take, exaggerated


def tags_for(group, pattern, exaggerated):
    t = [group.lower()]
    p = pattern.lower()
    rules = [
        ('idle', r'idle'), ('turn', r'turn_360|step_(fixed|turned)_360'), ('jump', r'jump'), ('dodge', r'dodge'),
        ('start', r'stand_to_|crouch_to_'), ('interrupted', r'interrupted'), ('strafe', r'strafe'),
        ('loop', r'_loop'), ('circles', r'circles'), ('snakes', r'snakes'), ('card', r'_card'),
        ('stops', r'withstops'), ('transition', r'^transitions'), ('accel', r'^accelerationdeceleration'),
        ('reposition', r'repositions'), ('fo', r'_fo(_|$)'), ('ml', r'_m_l(_|$)'), ('fixed', r'_fixed(_|$)'),
    ]
    t += [tag for tag, rx in rules if re.search(rx, p)]
    if re.search(r'_loop|circles|snakes', p) and 'strafe' not in t:
        t.append('forward')
    if exaggerated:
        t.append('exaggerated')
    for rx, styles in STYLE_RULES:
        if re.search(rx, pattern):
            t.append('style=' + styles)
            break
    return t


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--source', default=os.environ.get('TARTARUS_MM_SOURCE', ''))
    ap.add_argument('--out', default=None)
    # The full-pack audit (tools/mm/audit.py, docs/mm_audit.md): every take - exaggerated ones too, tagged - with the same
    # trims and no budgets, to measure what the whole pack holds before choosing what to keep.
    ap.add_argument('--audit', action='store_true')
    a = ap.parse_args()
    if a.out is None:
        a.out = str(ROOT / 'work' / 'mm_audit' / 'takes_audit.csv') if a.audit else str(ROOT / 'tools' / 'mm' / 'takes.csv')
    manifest = Path(a.source) / 'manifest.json' if a.source else None
    if not manifest or not manifest.is_file():
        print('gen_takes: set TARTARUS_MM_SOURCE (or --source) to the mocap pack folder holding manifest.json')
        return 2
    anims = json.loads(manifest.read_text(encoding='utf-8-sig'))['animations']
    rows = []
    for an in anims:
        group, pattern, take, exaggerated = parse(an['name'])
        exaggerated = exaggerated or SHEET.get(an['name'], (False, ''))[0]
        rows.append(dict(name=an['name'], group=group, pattern=pattern, take=take, seconds=float(an['length_seconds']),
                         frames=int(an['num_frames']), exaggerated=exaggerated,
                         tags=tags_for(group, pattern, exaggerated)))
    rows.sort(key=lambda r: (r['group'], r['pattern'], r['exaggerated'], r['take']))

    mirrored = []
    for r in rows:
        r['include'], r['trim_start'], r['trim_end'], r['notes'], r['source'] = 0, TRIM, round(r['seconds'] - TRIM, 3), '', ''
        setup = SETUP_POSE.get(r['name'], 0.0) > TRIM or r['name'] in SETUP_POSE_END
        r['trim_start'] = max(TRIM, SETUP_POSE.get(r['name'], 0.0))
        r['trim_end'] = min(r['trim_end'], SETUP_POSE_END.get(r['name'], r['trim_end']))
        sheet_note = SHEET.get(r['name'], (False, ''))[1]
        if r['trim_end'] <= r['trim_start']:  # under 2 x TRIM: nothing left between the trims
            r['notes'] = f"left out: {r['seconds']:.2f} s, under the {2 * TRIM:.0f} s of trims"
            continue
        if a.audit:
            r['include'], r['notes'] = 1, sheet_note
            continue
        if r['exaggerated']:
            r['notes'] = 'exaggerated: kept for later' + ('; ' + sheet_note if sheet_note else '')
            continue
        if 'dodge' in r['tags']:
            r['notes'] = "left out (the owner's choice)"
            continue
        r['notes'] = '; '.join(x for x in (sheet_note, 'trimmed past the setup pose' if setup else '') if x)
        r['include'] = 1
        if r['group'] in MIRROR_GROUPS and 'strafe' in r['tags']:
            m = dict(r, name=r['name'] + '_Mirror', source=r['name'], tags=r['tags'] + ['mirrored'],
                     notes='mirrored: the ' + r['group'].lower() + ' strafes matched poorly to the right'
                     if r['group'] in ('Walk', 'Crouch')
                     else 'mirrored: the audit found the ' + r['group'].lower() + ' strafes lopsided')
            mirrored.append(m)
    rows += mirrored
    if not a.audit and JOG_LOOP['source']:
        src = next(r for r in rows if r['name'] == JOG_LOOP['source'])
        cycle = JOG_LOOP['loop_to'] - JOG_LOOP['loop_from']
        rows.append(dict(name=JOG_LOOP['name'], source=JOG_LOOP['source'], group='Jog', pattern=JOG_LOOP['name'], take=1,
                         seconds=round(cycle * JOG_LOOP['loops'], 3), frames=0, exaggerated=False,
                         tags=['jog', 'loop', 'forward', 'looped'], include=1, trim_start=0.0, trim_end=0.0, loop=JOG_LOOP['loops'],
                         loop_from=JOG_LOOP['loop_from'], loop_to=JOG_LOOP['loop_to'],
                         notes=f"the straight jog: {src['name']} {JOG_LOOP['loop_from']:.3f}-{JOG_LOOP['loop_to']:.3f} s looped"))
    rows.sort(key=lambda r: (r['group'], r['pattern'], r['exaggerated'], r['take'], r['name']))
    if not a.audit:
        for clip in LEGACY_LOOP_CLIPS + LEGACY_ONE_SHOTS:
            loop = LEGACY_LOOPS if clip in LEGACY_LOOP_CLIPS else 0
            tags = ['sprint', 'rootmotion', 'style=sprint'] + (['loop', 'forward'] if clip == 'Fwd' else ['loop'] if loop else []) + \
                   (['strafe'] if clip in ('Left', 'Right') else [])
            rows.append(dict(name='Legacy_Jog_' + clip, source=f'{LEGACY_DIR}/AM_Loco_Jog_{clip}', group='Sprint',
                             pattern='Legacy_Jog_' + clip, take=1, seconds=0.0, frames=0, exaggerated=False, tags=tags,
                             include=1, trim_start=0.0, trim_end=0.0, loop=loop, notes='the old locomotion\'s jog: the held sprint'))
            if clip in LEGACY_MIRROR:
                r = dict(rows[-1])
                rows.append(dict(r, name=r['name'] + '_Mirror', pattern=r['pattern'] + '_Mirror', tags=r['tags'] + ['mirrored'],
                                 notes='mirrored: the side loops differ (Left 2.30 m/s, Right 2.96), so each side gets both'))

    out = Path(a.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    cols = ['name', 'source', 'group', 'pattern', 'take', 'seconds', 'frames', 'include', 'trim_start', 'trim_end', 'loop', 'loop_from',
            'loop_to', 'tags', 'notes']
    with out.open('w', encoding='utf-8', newline='\n') as f:
        f.write('# Generated by tools/mm/gen_takes.py from the pack manifest - edit the script, not this file.\n')
        f.write(','.join(cols) + '\n')
        for r in rows:
            vals = dict(r, tags=';'.join(r['tags']), seconds=f"{r['seconds']:.3f}", trim_start=f"{r['trim_start']:.3f}",
                        trim_end=f"{r['trim_end']:.3f}", loop=r.get('loop', 0), loop_from=f"{r.get('loop_from', 0.0):.3f}",
                        loop_to=f"{r.get('loop_to', 0.0):.3f}")
            f.write(','.join(str(vals[c]).replace(',', ' ') for c in cols) + '\n')
    inc = [r for r in rows if r['include']]
    secs = sum(r['trim_end'] - r['trim_start'] for r in inc)
    by_group = {}
    for r in inc:
        by_group[r['group']] = by_group.get(r['group'], 0.0) + r['trim_end'] - r['trim_start']
    print(f'gen_takes: {len(inc)} of {len(rows)} takes, {secs / 60.0:.1f} min ({secs / 3600.0:.2f} h) -> {out}')
    for g, s in sorted(by_group.items()):
        print(f'  {g:26s} {s / 60.0:5.1f} min')
    return 0


if __name__ == '__main__':
    sys.exit(main())
