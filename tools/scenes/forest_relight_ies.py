# Relights the Forest scene with measured IES profiles (Light > Profile): every house fitting's light and the concrete
# wall's wall packs take the profile of the real fixture picked for their fitting model (project/assets/Lighting/IES,
# SOURCES.csv), its brightness from the file (Use Profile Brightness, Intensity 1 = as measured), the product's colour
# temperature, an aim that points the profile's nadir down with its C90 side out from the wall, a range from its
# candela, and Spot or Point by the profile (a fixture lighting only downward culls and shadows as a spot).
#
# Forest.json carries hand edits, so this edits it in place (like forest_densify.py), touching only the "Light" block
# and the rotation of the light entities it matches - matched by entity id and fitting, never by name. The Light Circuit
# components, switches and names belong to the house lighting / switch work and are left alone. Bounce fills ("fill"
# in the name) keep their hand tuning; a light with a non-warm colour (the master bedroom's red) keeps its colour.
#
# After it, re-bake the bounce light: `--bake-gi scenes/Forest.json`.
#
#   python tools/scenes/forest_relight_ies.py [<repo>] [--dry-run] [--scale=0.002] [--emin=0.01]
#                                             [--count=chandelier:5] [--flip=chandelier,bare_bulb]
# --count: lamps per fitting for a profile measured on one lamp (the chandelier's candle bulbs: one per arm); the light's
# Intensity becomes that count. --flip: profiles measured upside down for how the fitting holds them (a bulb measured
# base-down hung base-up): their nadir points up instead.
import csv
import json
import math
import os
import re
import sys

IES_DIR = 'assets/Lighting/IES'
SKIP_IDS = {36174}        # Lamp_stand Den: a light left from a removed floor lamp (the switch work deletes it)
FIT_RADIUS = 1.0          # metres: a light belongs to the nearest fitting model within this

# Fitting model (file stem) -> IES short name (SOURCES.csv's file stem), and whether it hangs on a wall (its profile's
# C90 side then faces out of the wall).
FITTINGS = {
    'Lamp_ceiling_circle': ('ceiling_disc', False),
    'Lamp_chandelier': ('chandelier', False),
    'Lamp_bedroom': ('drum_flush', False),
    'Lamp_kitchen_A': ('pendant_dome', False),
    'Lamp_kitchen_B': ('pendant_dome', False),
    'Lamp_table_A': ('table_lamp', False),
    'Lamp_table_B': ('table_lamp', False),
    'Lamp_stand': ('floor_lamp', False),
    'Lamp_floor': ('floor_lamp', False),
    'Lamp_wall_desk@Lamp_wall_desk': ('wall_desk', True),
    'Lamp_wall_desk@Lamp_wall_desk_lamp': ('wall_desk', True),
    'Lamp_wall_fluorescent': ('wall_linear', True),
    'Lamp_wall_toilet': ('vanity', True),
    'Lamp_wall_original': ('porch_lantern', True),
}
WALL_PACK_NAME = 'Lamp Light'   # the concrete wall's boxes (build_forest.py): no fitting model, matched by its parent


# --- maths: quaternions [x, y, z, w] and 3x3 matrices as lists of rows ---------------------------------------------
def q_to_m(q):
    x, y, z, w = q
    return [[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
            [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
            [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]]


def m_to_q(m):
    t = m[0][0] + m[1][1] + m[2][2]
    if t > 0:
        s = math.sqrt(t + 1.0) * 2
        return [(m[2][1] - m[1][2]) / s, (m[0][2] - m[2][0]) / s, (m[1][0] - m[0][1]) / s, 0.25 * s]
    if m[0][0] > m[1][1] and m[0][0] > m[2][2]:
        s = math.sqrt(1.0 + m[0][0] - m[1][1] - m[2][2]) * 2
        return [0.25 * s, (m[0][1] + m[1][0]) / s, (m[0][2] + m[2][0]) / s, (m[2][1] - m[1][2]) / s]
    if m[1][1] > m[2][2]:
        s = math.sqrt(1.0 + m[1][1] - m[0][0] - m[2][2]) * 2
        return [(m[0][1] + m[1][0]) / s, 0.25 * s, (m[1][2] + m[2][1]) / s, (m[0][2] - m[2][0]) / s]
    s = math.sqrt(1.0 + m[2][2] - m[0][0] - m[1][1]) * 2
    return [(m[0][2] + m[2][0]) / s, (m[1][2] + m[2][1]) / s, 0.25 * s, (m[1][0] - m[0][1]) / s]


def mm(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)] for i in range(3)]


def mt(a):
    return [[a[j][i] for j in range(3)] for i in range(3)]


def col(m, j):
    return [m[0][j], m[1][j], m[2][j]]


def norm(v):
    n = math.sqrt(sum(c * c for c in v)) or 1.0
    return [c / n for c in v]


def cross(a, b):
    return [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]


def dot(a, b):
    return sum(x * y for x, y in zip(a, b))


def kelvin_rgb(k):
    """InspectorWidgets.h KelvinToRGB: the colour the engine shows for a temperature."""
    t = min(max(k, 1000.0), 40000.0) / 100.0
    if t <= 66.0:
        r, g = 1.0, min(max(0.39008157 * math.log(max(t, 1e-3)) - 0.63184144, 0.0), 1.0)
    else:
        r = min(max(1.29293618 * (t - 60.0) ** -0.1332047592, 0.0), 1.0)
        g = min(max(1.12989086 * (t - 60.0) ** -0.0755148492, 0.0), 1.0)
    b = 1.0 if t >= 66.0 else 0.0 if t <= 19.0 else min(max(0.54320679 * math.log(t - 10.0) - 1.19625408, 0.0), 1.0)
    return [r, g, b]


# --- IES: just what the relight needs (the engine's IesProfile reads the rest) -----------------------------------
def ies_summary(path):
    """(peak candela, widest lit vertical angle, horizontal angle of the peak) of an LM-63 file, Type C."""
    text = open(path, encoding='latin-1').read()
    # The TILT= line itself, not an earlier header keyword that contains the word (Signify's files have one).
    m = re.search(r'^[ \t]*TILT', text, re.IGNORECASE | re.MULTILINE)
    at = m.start() if m else text.upper().find('TILT')
    rest = text[text.find('\n', at) + 1:]
    nums = [float(x) for x in rest.replace(',', ' ').split()]
    tilt = text[at:text.find('\n', at)].split('=', 1)[1].strip().upper()
    i = 0
    if tilt == 'INCLUDE':
        pairs = int(nums[1])
        i = 2 + 2 * pairs
    mult, n_v, n_h = nums[i + 2], int(nums[i + 3]), int(nums[i + 4])
    ballast, blf = nums[i + 10], nums[i + 11]
    i += 13
    v_ang = nums[i:i + n_v]
    h_ang = nums[i + n_v:i + n_v + n_h]
    i += n_v + n_h
    vals = [c * mult * (ballast or 1) * (blf or 1) for c in nums[i:i + n_v * n_h]]
    peak = max(vals)
    at = vals.index(peak)
    # The side the fixture throws to: the horizontal angle of the peak, unless the peak is (near) straight down.
    peak_h = h_ang[at // n_v] if v_ang[at % n_v] > 10.0 else 90.0
    cutoff = 0.0
    for h in range(n_h):
        for j in range(n_v):
            if vals[h * n_v + j] > 1e-3 * peak:
                cutoff = max(cutoff, v_ang[j])
    return peak, cutoff, peak_h


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    opts = dict(a[2:].split('=', 1) if '=' in a else (a[2:], '1') for a in sys.argv[1:] if a.startswith('--'))
    dry = 'dry-run' in opts
    scale = float(opts.get('scale', 0.002))   # = the scene's Photometric Scale (Lighting panel)
    emin = float(opts.get('emin', 0.01))      # engine illuminance where a light's range ends
    counts = {k: float(v) for k, v in (kv.split(':') for kv in opts.get('count', 'chandelier:5').split(',') if kv)}
    flips = set(x for x in opts.get('flip', '').split(',') if x)
    repo = os.path.abspath(args[0] if args else os.path.join(os.path.dirname(__file__), '..', '..'))
    project = os.path.join(repo, 'project')
    scene_path = os.path.join(project, 'scenes', 'Forest.json')

    profiles = {}
    with open(os.path.join(project, IES_DIR, 'SOURCES.csv'), encoding='utf-8') as f:
        for row in csv.DictReader(f):
            stem = os.path.splitext(os.path.basename(row['file']))[0]
            path = os.path.join(project, IES_DIR, stem + '.ies')
            if not os.path.exists(path):
                continue
            peak, cutoff, peak_h = ies_summary(path)
            profiles[stem] = dict(rel=f'{IES_DIR}/{stem}.ies', cct=float(row.get('cct_k') or 2700), peak=peak,
                                  cutoff=cutoff, peak_h=peak_h)
    print('profiles:', ', '.join(f"{k} ({v['peak']:.0f} cd, to {v['cutoff']:.0f} deg, {v['cct']:.0f} K)" for k, v in profiles.items()))

    with open(scene_path, encoding='utf-8') as f:
        d = json.load(f)
    every = [e for k in ('empties', 'models', 'boxes') if k in d for e in d[k]]
    by_id = {e['id']: e for e in every}
    world = {}

    def xform(e):
        """World (rotation matrix, position) of entity e (scale divided out of the rotation)."""
        if e['id'] in world:
            return world[e['id']]
        r = q_to_m(e.get('rotation', [0, 0, 0, 1]))
        s = e.get('scale', [1, 1, 1])
        rs = [[r[i][j] * s[j] for j in range(3)] for i in range(3)]
        p = list(e.get('position', [0, 0, 0]))
        parent = by_id.get(e.get('parentId'))
        if parent:
            pr, pp = xform(parent)
            rs = mm(pr, rs)
            p = [pp[i] + dot(pr[i], p) for i in range(3)]
        world[e['id']] = (rs, p)
        return world[e['id']]

    def rot_only(m):
        """m with its columns (the axes) made unit length: the rotation without the scale."""
        return mt([norm(col(m, j)) for j in range(3)])

    fittings = []
    for e in every:
        stem = os.path.splitext(os.path.basename(e.get('path', '') or ''))[0]
        if stem in FITTINGS:
            fittings.append((e, stem))

    changed = 0
    for e in every:
        light = e.get('Light')
        if not light or light.get('Type') == 'Directional' or e['id'] in SKIP_IDS or 'fill' in e['name'].lower():
            continue
        _, pos = xform(e)
        short, on_wall, out_dir, fit_rot = None, False, None, None
        parent = by_id.get(e.get('parentId'))
        if e['name'] == WALL_PACK_NAME and parent and parent['name'] == 'Wall Lamp':
            short, on_wall = 'wall_pack', True
            # Out of the wall: the light sits in front of its housing (build_forest puts it +0.25 m out along the
            # lamp's +Z). The legacy spot was pitched back down the wall face, so its aim can't be used for this.
            pp = xform(parent)[1]
            out_dir = norm([pos[0] - pp[0], 0.0, pos[2] - pp[2]])
            fit_rot = rot_only(xform(parent)[0])
        else:
            best = None
            for fe, stem in fittings:
                fp = xform(fe)[1]
                dist = math.dist(fp, pos)
                if dist <= FIT_RADIUS and (best is None or dist < best[0]):
                    best = (dist, fe, stem)
            if not best:
                print(f"  {e['id']} {e['name']}: no fitting within {FIT_RADIUS} m, left as it is")
                continue
            short, on_wall = FITTINGS[best[2]]
            fit_r, fit_p = xform(best[1])
            fit_rot = rot_only(fit_r)
            if on_wall:
                # Out of the wall: from the fitting's middle toward the light, flattened; the fitting's +Z if they sit level.
                off = [pos[0] - fit_p[0], 0.0, pos[2] - fit_p[2]]
                z = col(fit_rot, 2)
                out_dir = norm(off) if math.hypot(off[0], off[2]) > 0.02 else norm([z[0], 0.0, z[2]])
        prof = profiles.get(short)
        if not prof:
            print(f"  {e['id']} {e['name']}: no '{short}' profile yet, left as it is")
            continue

        # Orientation: -Z (nadir) straight down. Wall fittings: the profile's brightest side (the horizontal angle of its
        # peak: C90 in some files, C0 in others, e.g. Lithonia's wall packs) out of the wall. Others: +X (C0) along the
        # fitting's own +X, so a linear profile runs along its fitting.
        z_axis = [0.0, -1.0, 0.0] if short in flips else [0.0, 1.0, 0.0]
        if on_wall:
            # direction(phi) = cos(phi) X + sin(phi) Y must be out_dir at phi = the peak's angle; X x Y = Z.
            phi = math.radians(prof['peak_h'])
            t = cross(z_axis, out_dir)
            x_axis = [math.cos(phi) * o - math.sin(phi) * tt for o, tt in zip(out_dir, t)]
            y_axis = [math.sin(phi) * o + math.cos(phi) * tt for o, tt in zip(out_dir, t)]
        else:
            fx = col(fit_rot, 0)
            x_axis = norm([fx[0], 0.0, fx[2]]) if math.hypot(fx[0], fx[2]) > 1e-3 else [1.0, 0.0, 0.0]
            y_axis = cross(z_axis, x_axis)
        world_rot = mt([x_axis, y_axis, z_axis])      # columns = the light's axes in world space
        parent_rot = rot_only(xform(parent)[0]) if parent else [[1, 0, 0], [0, 1, 0], [0, 0, 1]]
        local = mm(mt(parent_rot), world_rot)
        q = m_to_q(local)

        kind = 'Spot' if prof['cutoff'] <= 90.0 and short not in flips else 'Point'
        warm = light.get('ColorTempK', 0) > 0 or min(light.get('Color', [1, 1, 1])) > 0.3
        peak = prof['peak'] * scale * counts.get(short, 1.0)
        # Wall packs throw their peak ~72 deg off nadir, landing 3-4 mounting heights out: give them the reach.
        rng = min(max(math.sqrt(peak / emin), 3.0), 24.0 if short == 'wall_pack' else 14.0)
        new = dict(light)
        new.update({
            'Type': kind,
            'Profile': prof['rel'],
            'Use Profile Brightness': True,
            'Intensity': counts.get(short, 1.0),
            'Range': round(rng, 2),
            'Spot Angle': round(min(prof['cutoff'], 89.0), 1),
        })
        if warm:
            new['ColorTempK'] = prof['cct']
            new['Color'] = kelvin_rgb(prof['cct'])
        print(f"  {e['id']:6d} {e['name'][:36]:36s} -> {short:13s} {kind:5s} range {rng:4.1f} m"
              f"{'' if warm else ' (colour kept)'}{' wall, peak C%.0f out' % prof['peak_h'] if on_wall else ''}")
        if not dry:
            e['Light'] = new
            e['rotation'] = [round(c, 6) for c in q]
        changed += 1

    print(f'{changed} lights relit' + (' (dry run)' if dry else ''))
    if not dry and changed:
        sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'assets'))
        from import_model_library import write_json   # the scene files' own formatting (sorted keys, indent 2)
        write_json(scene_path, d)


if __name__ == '__main__':
    main()
