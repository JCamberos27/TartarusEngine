"""Contact check for the third-person guns: every captured step, the body skinned as the GPU skins it, tested against the
gun and its props.

Capture with the shot harnesses and TARTARUS_SHOTS_CONTACT=1 (contact_frames.bin, contact_model_*.bin in the run's
folder), then run in Blender's Python (for mathutils.bvhtree):

  blender -b --factory-startup --python tools/anim/contact_check.py -- <run dir> [--segments "a|b"] [--every N]

Per step:
  gun     body vertices inside the gun (the gun minus its props), by body region (left/right hand, forearm, upper arm,
          torso, head, legs), with the deepest (mm). A vertex is inside when at least 4 of 6 rays (3 skewed axes, both
          ways) cross the gun's surface an odd number of times; only vertices within 3 cm of the gun are tested.
  prop    hand vertices inside a prop (the 870's shell, the AK's magazine), and, while the prop rides the left hand, the
          gap from the prop to the hand (a held prop touches the hand: a gap over 3 mm floats).
  self    forearm and hand triangles crossing the torso's or the head's (BVH overlap: open meshes are fine).

Writes contact_report.csv (one row per step) and contact_summary.txt (per segment and test) into the run's folder.
"""
import sys, os, struct, math
import numpy as np
from mathutils import Vector
from mathutils.bvhtree import BVHTree

NEAR = 0.03        # m: vertices further than this from the gun are not tested
HELD_GAP = 0.003   # m: a held prop further than this from the hand floats
PROPS = {'Shell', 'magazine'}
DIRS = [np.array(d) / np.linalg.norm(d) for d in ((1, 0.013, 0.021), (-0.017, 1, 0.011), (0.012, -0.019, 1))]
FINGERS = ('thumb', 'index', 'middle', 'ring', 'pinky')


# ------------------------------------------------------------------------------------------------------------- reading
class Reader:
    def __init__(self, data):
        self.d, self.o = data, 0

    def take(self, n):
        b = self.d[self.o:self.o + n]
        self.o += n
        return b

    def i32(self):
        return struct.unpack('<i', self.take(4))[0]

    def f32(self):
        return struct.unpack('<f', self.take(4))[0]

    def u8(self):
        return self.take(1)[0]

    def s(self):
        n = struct.unpack('<H', self.take(2))[0]
        return self.take(n).decode('utf-8', 'replace')

    def arr(self, dtype, count):
        a = np.frombuffer(self.d, dtype=dtype, count=count, offset=self.o)
        self.o += a.nbytes
        return a

    def mat(self):  # glm column-major -> numpy row-major
        return self.arr('<f4', 16).reshape(4, 4).T.astype(np.float64)

    def done(self):
        return self.o >= len(self.d)


def read_model(path):
    r = Reader(open(path, 'rb').read())
    assert r.take(4) == b'TCM1', path
    bones = [r.s() for _ in range(r.i32())]
    meshes = []
    for _ in range(r.i32()):
        skinned = r.u8()
        mat = r.s()
        n = r.i32()
        pos = r.arr('<f4', n * 3).reshape(n, 3).astype(np.float64)
        ids = w = None
        if skinned:
            raw = r.arr('u1', n * 48).reshape(n, 48)
            ids = raw[:, :16].copy().view('<u2').reshape(n, 8).astype(np.int64)
            w = raw[:, 16:].copy().view('<f4').reshape(n, 8).astype(np.float64)
        ni = r.i32()
        idx = r.arr('<u4', ni).reshape(-1, 3).astype(np.int64)
        meshes.append(dict(mat=mat, pos=pos, ids=ids, w=w, tris=idx))
    # one vertex list for the model (indices rebased), and each vertex's strongest bone
    off, P, I, W, T, M = 0, [], [], [], [], []
    for k, m in enumerate(meshes):
        n = len(m['pos'])
        P.append(m['pos'])
        I.append(m['ids'] if m['ids'] is not None else np.zeros((n, 8), np.int64))
        W.append(m['w'] if m['w'] is not None else np.hstack([np.ones((n, 1)), np.zeros((n, 7))]))
        T.append(m['tris'] + off)
        M.append(np.full(len(m['tris']), k))
        off += n
    ibm = None
    if r.o < len(r.d):  # the inverse bind matrices, by bone id (newer dumps)
        ibm = [r.mat() for _ in range(r.i32())]
    I, W = np.vstack(I), np.vstack(W)
    top = I[np.arange(len(I)), np.argmax(W, axis=1)]
    return dict(bones=bones, pos=np.vstack(P), ids=I, w=W, tris=np.vstack(T), tri_mesh=np.concatenate(M),
                top=top, meshes=[m['mat'] for m in meshes], ibm=ibm)


def read_frames(path):
    r = Reader(open(path, 'rb').read())
    out = []
    while not r.done():
        f = dict(vf=r.i32(), seg=r.s(), act=r.s(), t=r.f32(), gun=r.s(), flags=r.u8(), fpw=r.f32())
        f['body_world'] = r.mat()
        f['gun_world'] = r.mat()
        pals = []
        for _ in range(2):
            n = r.i32()
            pals.append(r.arr('<f4', n * 16).reshape(n, 4, 4).transpose(0, 2, 1).astype(np.float64))
        f['body_pal'], f['gun_pal'] = pals
        out.append(f)
    return out


def skin(model, pal):
    v4 = np.hstack([model['pos'], np.ones((len(model['pos']), 1))])
    out = np.zeros((len(v4), 4))
    for k in range(8):
        wk = model['w'][:, k]
        on = wk > 0
        if not on.any():
            continue
        M = pal[model['ids'][on, k]]
        out[on] += wk[on, None] * np.einsum('nij,nj->ni', M, v4[on])
    return out[:, :3]


def xform(M, p):
    return p @ M[:3, :3].T + M[:3, 3]


# ------------------------------------------------------------------------------------------------------------- regions
def region(name):
    n = name.lower()
    side = 'L' if n.endswith('_l') or '_l_' in n else 'R' if n.endswith('_r') or '_r_' in n else ''
    if n.startswith(FINGERS) or n.startswith(('hand_', 'wrist_')) or 'metacarpal' in n:
        return side + ' hand'
    if n.startswith('lowerarm'):
        return side + ' forearm'
    if n.startswith('upperarm'):
        return side + ' upper arm'
    if n.startswith(('head', 'neck')) or any(k in n for k in ('jaw', 'eye', 'brow', 'lip', 'cheek', 'nose', 'ear', 'tongue', 'teeth', 'face')):
        return 'head'
    if n.startswith(('spine', 'pelvis', 'clavicle', 'root', 'breast', 'pec')):
        return 'torso'
    if n.startswith(('thigh', 'calf', 'foot', 'ball', 'toe')):
        return 'legs'
    return 'other:' + name


# ------------------------------------------------------------------------------------------------------------- tests
def parity(tree, p, d):
    o, hits = Vector(p), 0
    d = Vector(d)
    for _ in range(40):
        loc, nor, fi, dist = tree.ray_cast(o, d, 2.0)
        if loc is None:
            break
        hits += 1
        o = loc + d * 1e-5
    return hits % 2


def inside(tree, p):
    votes = 0
    for k, d in enumerate(DIRS):
        votes += parity(tree, p, d) + parity(tree, p, -d)
        if votes >= 4:
            return True
        if votes + 2 * (len(DIRS) - 1 - k) < 4:
            return False
    return votes >= 4


def tree_of(verts, tris):
    if len(tris) == 0:
        return None
    a = verts[tris]
    area = np.linalg.norm(np.cross(a[:, 1] - a[:, 0], a[:, 2] - a[:, 0]), axis=1)
    keep = tris[area > 1e-12]  # a collapsed part (the pouch's spare magazine, scale 0) has no surface
    if len(keep) == 0:
        return None
    used, remap = np.unique(keep, return_inverse=True)  # only the vertices these triangles use (a few of the body's)
    return BVHTree.FromPolygons(verts[used].tolist(), remap.reshape(-1, 3).tolist(), all_triangles=True, epsilon=0.0)


def verts_inside(tree, verts, idx):
    """[(vertex index, depth m)] of idx inside the closed surface of tree (only those within NEAR tested)."""
    out = []
    for i in idx:
        p = Vector(verts[i])
        loc, nor, fi, d = tree.find_nearest(p, NEAR)
        if loc is None:
            continue
        if inside(tree, p):
            out.append((i, d))
    return out


def render_step(run, fi, bv, gv, body, g, breg, hits, tri_prop):
    """contact_step<fi>_<view>.png: the gun (grey, its props blue) and the body near it (skin tan), the vertices found
    inside the gun as red dots, from four sides of the worst spot (Workbench, headless)."""
    import bpy
    vmesh = np.zeros(len(bv), np.int64)
    vmesh[body['tris'][:, 0]] = body['tri_mesh']
    seen = {}
    for i, d in sorted(hits, key=lambda h: -h[1]):
        seen[breg[i]] = seen.get(breg[i], 0) + 1
        if seen[breg[i]] > 3:
            continue
        print('   step %d  %-10s %-18s %-28s %5.1f mm' % (fi, breg[i], body['bones'][body['top'][i]], body['meshes'][vmesh[i]], d * 1000))
    sc = bpy.context.scene
    for o in list(bpy.data.objects):
        bpy.data.objects.remove(o)
    lo, hi = gv.min(0) - 0.4, gv.max(0) + 0.4
    keep = np.all((bv > lo) & (bv < hi), axis=1)
    bt = body['tris'][keep[body['tris']].all(axis=1)]

    def mesh(name, verts, tris, color):
        me = bpy.data.meshes.new(name)
        me.from_pydata([tuple(v) for v in verts], [], [tuple(t) for t in tris])
        ob = bpy.data.objects.new(name, me)
        sc.collection.objects.link(ob)
        ob.color = color
        return ob

    treg = breg[bt[:, 0]]
    lh, rh = treg == 'L hand', treg == 'R hand'
    mesh('body', bv, bt[~(lh | rh)], (0.75, 0.6, 0.5, 1))
    mesh('hand_l', bv, bt[lh], (0.45, 0.75, 0.4, 1))  # left hand green
    mesh('hand_r', bv, bt[rh], (0.85, 0.75, 0.3, 1))  # right hand yellow
    mesh('gun', gv, g['tris'][~tri_prop], (0.35, 0.35, 0.38, 1))
    if tri_prop.any():
        mesh('prop', gv, g['tris'][tri_prop], (0.2, 0.4, 0.9, 1))
    if hits:
        hp = bv[[i for i, _ in hits]]
        me = bpy.data.meshes.new('hits')
        me.from_pydata([tuple(v) for v in hp], [], [])
        ob = bpy.data.objects.new('hits', me)
        sc.collection.objects.link(ob)
        centre = hp[np.argmax([d for _, d in hits])]
        for v in hp[:: max(1, len(hp) // 300)]:
            bpy.ops.mesh.primitive_uv_sphere_add(radius=0.0018, location=tuple(v), segments=6, ring_count=4)
            bpy.context.object.color = (1, 0, 0, 1)
    else:
        centre = gv.mean(0)
    if os.environ.get('CONTACT_FOCUS') == 'prop' and tri_prop.any():
        centre = gv[np.unique(g['tris'][tri_prop])].mean(0)
    dist = float(os.environ.get('CONTACT_DIST', '0.18'))
    sc.render.engine = 'BLENDER_WORKBENCH'
    sc.display.shading.color_type = 'OBJECT'
    sc.display.shading.light = 'STUDIO'
    sc.render.resolution_x = sc.render.resolution_y = 700
    cam = bpy.data.objects.new('cam', bpy.data.cameras.new('cam'))
    sc.collection.objects.link(cam)
    sc.camera = cam
    cam.data.lens = 50
    c = Vector(centre)
    for name, d in (('a', (1, 0.3, 0.4)), ('b', (-1, 0.3, 0.4)), ('c', (0.2, 1, 0.5)), ('d', (0.2, -1, 0.5))):
        dv = Vector(d).normalized()
        cam.location = c + dv * dist
        cam.rotation_euler = (-dv).to_track_quat('-Z', 'Y').to_euler()
        sc.render.filepath = os.path.join(os.path.abspath(run), 'contact_step%d_%s.png' % (fi, name))
        bpy.ops.render.render(write_still=True)


def main():
    argv = sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else sys.argv[1:]
    run = argv[0]
    segs = None
    every = 1
    if '--segments' in argv:
        segs = set(argv[argv.index('--segments') + 1].split('|'))
    if '--every' in argv:
        every = int(argv[argv.index('--every') + 1])
    render = set()
    if '--render' in argv:
        render = set(int(x) for x in argv[argv.index('--render') + 1].split(','))
    only = render if '--only-render' in argv else None
    frames = read_frames(os.path.join(run, 'contact_frames.bin'))
    body = read_model(os.path.join(run, 'contact_model_body.bin'))
    guns = {}
    breg = np.array([region(body['bones'][b]) for b in body['top']])
    others = sorted(set(r for r in breg if r.startswith('other:')))
    if others:
        print('unclassified body bones:', others[:40])
    hand = {s: np.where(breg == s + ' hand')[0] for s in 'LR'}
    arm_tris = {}
    tri_reg = breg[body['tris'][:, 0]]
    for s in 'LR':
        arm_tris[s] = body['tris'][(tri_reg == s + ' hand') | (tri_reg == s + ' forearm')]
    trunk_tris = body['tris'][(tri_reg == 'torso') | (tri_reg == 'head')]
    print('body: %d verts, %d tris; regions: %s' % (len(body['pos']), len(body['tris']),
          {k: int((breg == k).sum()) for k in sorted(set(breg)) if not k.startswith('other:')}))

    rows = []
    for fi, f in enumerate(frames):
        if only is not None and fi not in only:
            continue
        if only is None and (f['flags'] & 8 or (segs and f['seg'] not in segs) or fi % every):
            continue
        g = guns.get(f['gun'])
        if g is None:
            g = guns[f['gun']] = read_model(os.path.join(run, 'contact_model_%s.bin' % f['gun']))
            g['prop'] = np.array([g['bones'][b] in PROPS for b in g['top']])
            print('gun %s: %d verts, props %s' % (f['gun'], len(g['pos']), sorted(set(g['bones'][b] for b in g['top'][g['prop']]))))
        to_gun = np.linalg.inv(f['gun_world']) @ f['body_world']
        bv = xform(to_gun, skin(body, f['body_pal']))
        gv = skin(g, f['gun_pal'])
        tri_prop = g['prop'][g['tris'][:, 0]]
        gtree = tree_of(gv, g['tris'][~tri_prop])
        row = dict(vf=fi, seg=f['seg'], act=f['act'], t=f['t'], flags=f['flags'])
        # gun: body vertices inside the gun body
        lo, hi = gv.min(0) - NEAR, gv.max(0) + NEAR
        near = np.where(np.all((bv > lo) & (bv < hi), axis=1))[0]
        hits = verts_inside(gtree, bv, near) if gtree else []
        byreg = {}
        for i, d in hits:
            c, m = byreg.get(breg[i], (0, 0.0))
            byreg[breg[i]] = (c + 1, max(m, d))
        row['gun'] = byreg
        # prop: hand vertices inside it, and the held prop's gap to the left hand
        row['prop'] = {}
        if g['prop'].any() and tri_prop.any():
            ptree = tree_of(gv, g['tris'][tri_prop])
            if ptree:
                pv = gv[g['prop']]
                plo, phi = pv.min(0) - NEAR, pv.max(0) + NEAR
                for s in 'LR':
                    idx = hand[s][np.all((bv[hand[s]] > plo) & (bv[hand[s]] < phi), axis=1)]
                    h = verts_inside(ptree, bv, idx)
                    if h:
                        row['prop'][s + ' hand in prop'] = (len(h), max(d for _, d in h))
                if f['flags'] & 3:
                    htree = tree_of(bv, body['tris'][tri_reg == 'L hand'])
                    gap = min(htree.find_nearest(Vector(p))[3] for p in pv[::max(1, len(pv) // 400)])
                    row['held_gap'] = gap
        # self: forearm / hand through the torso or head
        row['self'] = {}
        ttree = tree_of(bv, trunk_tris)
        for s in 'LR':
            at = tree_of(bv, arm_tris[s])
            if at and ttree:
                n = len(at.overlap(ttree))
                if n:
                    row['self'][s + ' arm x trunk'] = n
        rows.append(row)
        if fi in render:
            render_step(run, fi, bv, gv, body, g, breg, hits, tri_prop)
        if len(rows) % 100 == 0:
            print('  %d steps' % len(rows), flush=True)

    # report
    rep = os.path.join(run, 'contact_report.csv')
    with open(rep, 'w', encoding='utf-8') as o:
        o.write('step,segment,action,t,flags,test,what,count,deepest_mm\n')
        for r in rows:
            for k, (c, d) in r['gun'].items():
                o.write('%d,"%s",%s,%.3f,%d,gun,%s,%d,%.1f\n' % (r['vf'], r['seg'], r['act'], r['t'], r['flags'], k, c, d * 1000))
            for k, (c, d) in r['prop'].items():
                o.write('%d,"%s",%s,%.3f,%d,prop,%s,%d,%.1f\n' % (r['vf'], r['seg'], r['act'], r['t'], r['flags'], k, c, d * 1000))
            if 'held_gap' in r and r['held_gap'] > HELD_GAP:
                o.write('%d,"%s",%s,%.3f,%d,held,prop off the hand,1,%.1f\n' % (r['vf'], r['seg'], r['act'], r['t'], r['flags'], r['held_gap'] * 1000))
            for k, c in r['self'].items():
                o.write('%d,"%s",%s,%.3f,%d,self,%s,%d,0\n' % (r['vf'], r['seg'], r['act'], r['t'], r['flags'], k, c))
    lines = ['contact check: %s, %d steps checked' % (run, len(rows))]
    order = []
    per = {}
    for r in rows:
        if r['seg'] not in per:
            order.append(r['seg'])
            per[r['seg']] = dict(n=0, issues={})
        P = per[r['seg']]
        P['n'] += 1
        items = [('gun: ' + k, d) for k, (c, d) in r['gun'].items()] + [('prop: ' + k, d) for k, (c, d) in r['prop'].items()]
        if 'held_gap' in r and r['held_gap'] > HELD_GAP:
            items.append(('held prop off the hand (gap)', r['held_gap']))
        items += [('self: ' + k, 0.0) for k in r['self']]
        for k, d in items:
            c, m, first, worst = P['issues'].get(k, (0, 0.0, r['vf'], r['vf']))
            if d >= m:
                worst = r['vf']
            P['issues'][k] = (c + 1, max(m, d), first, worst)
    for s in order:
        P = per[s]
        if not P['issues']:
            lines.append('  %-36s %4d steps  clean' % (s, P['n']))
            continue
        lines.append('  %-36s %4d steps' % (s, P['n']))
        for k, (c, m, first, worst) in sorted(P['issues'].items()):
            lines.append('      %-34s %4d steps  deepest %5.1f mm  (step %d first, %d worst)' % (k, c, m * 1000, first, worst))
    txt = '\n'.join(lines)
    print(txt)
    open(os.path.join(run, 'contact_summary.txt'), 'w', encoding='utf-8').write(txt + '\n')


if __name__ == "__main__":
    main()
