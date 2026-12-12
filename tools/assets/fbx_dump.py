# Reads a binary FBX's node tree the way an importer sees it (no Blender): global settings, every Model node with its
# local transform properties and parent, and each skin cluster's bind (TransformLink). Used to check that a re-exported
# skinned model keeps its source skeleton exactly (the engine binds baked clips by bone name onto the model's own rest
# locals, so a re-export that changes a bone's local frame or the file's units breaks every animation).
#   python tools/assets/fbx_dump.py <a.fbx>                 prints the tree
#   python tools/assets/fbx_dump.py <a.fbx> <b.fbx> [bones] compares the Model nodes both share (world matrices with the
#                                                           file's unit scale, and local frames) and the cluster binds
import math, struct, sys, zlib


def _read_props(f, n):
    props = []
    for _ in range(n):
        t = f.read(1)
        if t == b'Y': props.append(struct.unpack('<h', f.read(2))[0])
        elif t == b'C': props.append(bool(f.read(1)[0]))
        elif t == b'I': props.append(struct.unpack('<i', f.read(4))[0])
        elif t == b'F': props.append(struct.unpack('<f', f.read(4))[0])
        elif t == b'D': props.append(struct.unpack('<d', f.read(8))[0])
        elif t == b'L': props.append(struct.unpack('<q', f.read(8))[0])
        elif t in b'fdlib':
            ln, enc, clen = struct.unpack('<III', f.read(12))
            data = f.read(clen)
            if enc == 1: data = zlib.decompress(data)
            code = {b'f': 'f', b'd': 'd', b'l': 'q', b'i': 'i', b'b': 'B'}[t]
            props.append(list(struct.unpack('<%d%s' % (ln, code), data)))
        elif t in b'SR':
            ln = struct.unpack('<I', f.read(4))[0]
            data = f.read(ln)
            props.append(data.decode('utf-8', 'replace') if t == b'S' else data)
        else:
            raise ValueError('bad prop type %r' % t)
    return props


def _read_node(f, v64):
    if v64: end, nprops, plen = struct.unpack('<QQQ', f.read(24))
    else: end, nprops, plen = struct.unpack('<III', f.read(12))
    nlen = f.read(1)[0]
    name = f.read(nlen).decode()
    if end == 0: return None
    props = _read_props(f, nprops)
    kids = []
    while f.tell() < end:
        k = _read_node(f, v64)
        if k is None: break
        kids.append(k)
    f.seek(end)
    return (name, props, kids)


def read(path):
    with open(path, 'rb') as f:
        head = f.read(27)
        assert head[:20] == b'Kaydara FBX Binary  ', 'not a binary FBX: ' + path
        ver = struct.unpack('<I', head[23:27])[0]
        v64 = ver >= 7500
        nodes = []
        while True:
            n = _read_node(f, v64)
            if n is None: break
            nodes.append(n)
    return ver, nodes


def child(node, name):
    for k in node[2]:
        if k[0] == name: return k
    return None


def props70(node):
    out = {}
    p = child(node, 'Properties70')
    if p:
        for k in p[2]:
            if k[0] == 'P': out[k[1][0]] = k[1][4:]
    return out


def clean(name):
    return name.split('\x00')[0]


def mat_mul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(4)) for j in range(4)] for i in range(4)]


def euler_xyz(r):  # FBX eRotationOrder XYZ: R = Rz * Ry * Rx (column vectors)
    x, y, z = (math.radians(v) for v in r)
    cx, sx, cy, sy, cz, sz = math.cos(x), math.sin(x), math.cos(y), math.sin(y), math.cos(z), math.sin(z)
    rx = [[1, 0, 0, 0], [0, cx, -sx, 0], [0, sx, cx, 0], [0, 0, 0, 1]]
    ry = [[cy, 0, sy, 0], [0, 1, 0, 0], [-sy, 0, cy, 0], [0, 0, 0, 1]]
    rz = [[cz, -sz, 0, 0], [sz, cz, 0, 0], [0, 0, 1, 0], [0, 0, 0, 1]]
    return mat_mul(rz, mat_mul(ry, rx))


def local_matrix(p):
    t = p.get('Lcl Translation', [0, 0, 0])
    r = p.get('Lcl Rotation', [0, 0, 0])
    s = p.get('Lcl Scaling', [1, 1, 1])
    pre = p.get('PreRotation', [0, 0, 0])
    post = p.get('PostRotation', [0, 0, 0])
    T = [[1, 0, 0, t[0]], [0, 1, 0, t[1]], [0, 0, 1, t[2]], [0, 0, 0, 1]]
    S = [[s[0], 0, 0, 0], [0, s[1], 0, 0], [0, 0, s[2], 0], [0, 0, 0, 1]]
    Rpost = euler_xyz(post)
    Rpost_inv = [[Rpost[j][i] if i < 3 and j < 3 else (1 if i == j else 0) for j in range(4)] for i in range(4)]
    return mat_mul(T, mat_mul(euler_xyz(pre), mat_mul(euler_xyz(r), mat_mul(Rpost_inv, S))))


def scene(path):
    ver, nodes = read(path)
    top = {n[0]: n for n in nodes}
    gs = props70(child(top['GlobalSettings'], 'Properties70') and top['GlobalSettings'])
    models, clusters, deformers = {}, {}, {}
    for o in top['Objects'][2]:
        uid = o[1][0]
        if o[0] == 'Model':
            models[uid] = {'name': clean(o[1][1]), 'type': o[1][2], 'p': props70(o), 'parent': None, 'kids': []}
        elif o[0] == 'Deformer' and o[1][2] == 'Cluster':
            tl = child(o, 'TransformLink')
            tr = child(o, 'Transform')
            clusters[uid] = {'link': tl[1][0] if tl else None, 'xf': tr[1][0] if tr else None, 'bone': None}
    for c in top['Connections'][2]:
        if c[1][0] != 'OO': continue
        a, b = c[1][1], c[1][2]
        if a in models and b in models:
            models[a]['parent'] = b
            models[b]['kids'].append(a)
        elif b in clusters and a in models:
            clusters[b]['bone'] = models[a]['name']
    return ver, gs, models, clusters


def world(models, uid):
    m = models[uid]
    loc = local_matrix(m['p'])
    return mat_mul(world(models, m['parent']), loc) if m['parent'] in models else loc


def dump(path):
    ver, gs, models, clusters = scene(path)
    print('FBX', ver, path)
    for k in ('UpAxis', 'UpAxisSign', 'FrontAxis', 'FrontAxisSign', 'CoordAxis', 'CoordAxisSign', 'UnitScaleFactor',
              'OriginalUnitScaleFactor'):
        print('  ', k, gs.get(k))

    def walk(uid, d):
        m = models[uid]
        p = m['p']
        extra = {k: [round(x, 4) for x in p[k]] for k in ('Lcl Translation', 'Lcl Rotation', 'Lcl Scaling', 'PreRotation',
                                                          'PostRotation', 'RotationPivot', 'ScalingPivot') if k in p}
        print('  ' * d, m['name'], m['type'], extra)
        if d < 4 or '--all' in sys.argv:
            for k in m['kids']: walk(k, d + 1)
    for uid, m in models.items():
        if m['parent'] is None: walk(uid, 1)
    print('  clusters', len(clusters))


def compare(pa, pb, only=None):
    _, ga, ma, ca = scene(pa)
    _, gb, mb, cb = scene(pb)
    ua, ub = ga.get('UnitScaleFactor', [1])[0], gb.get('UnitScaleFactor', [1])[0]
    print('UnitScaleFactor', ua, ub, 'UpAxis', ga.get('UpAxis'), gb.get('UpAxis'))
    byname_a = {m['name']: u for u, m in ma.items()}
    byname_b = {m['name']: u for u, m in mb.items()}
    common = [n for n in byname_a if n in byname_b and (not only or n in only)]
    worst_t = worst_r = worst_lt = worst_lr = 0.0
    bad = []
    for n in common:
        wa, wb = world(ma, byname_a[n]), world(mb, byname_b[n])
        # metres
        dt = math.sqrt(sum((wa[i][3] * ua / 100 - wb[i][3] * ub / 100) ** 2 for i in range(3)))
        # rotation part, normalised columns
        def cols(w):
            out = []
            for j in range(3):
                c = [w[i][j] for i in range(3)]
                l = math.sqrt(sum(x * x for x in c)) or 1
                out.append([x / l for x in c])
            return out
        A, B = cols(wa), cols(wb)
        dr = max(math.degrees(math.acos(max(-1, min(1, sum(A[j][i] * B[j][i] for i in range(3)))))) for j in range(3))
        la, lb = local_matrix(ma[byname_a[n]]['p']), local_matrix(mb[byname_b[n]]['p'])
        dlt = math.sqrt(sum((la[i][3] - lb[i][3]) ** 2 for i in range(3)))
        LA, LB = cols(la), cols(lb)
        dlr = max(math.degrees(math.acos(max(-1, min(1, sum(LA[j][i] * LB[j][i] for i in range(3)))))) for j in range(3))
        worst_t, worst_r, worst_lt, worst_lr = max(worst_t, dt), max(worst_r, dr), max(worst_lt, dlt), max(worst_lr, dlr)
        if dt > 1e-4 or dr > 0.01 or dlr > 0.01 or dlt > 1e-3: bad.append((n, round(dt, 6), round(dr, 4), round(dlt, 5), round(dlr, 4)))
    print('common nodes', len(common), 'only in a', len(byname_a) - len(common), 'only in b', len(byname_b) - len(common))
    print('missing in b:', [n for n in byname_a if n not in byname_b][:20])
    print('extra in b:', [n for n in byname_b if n not in byname_a][:20])
    print('worst world dt (m) %.6f dr (deg) %.4f | local dt (file units) %.5f dr (deg) %.4f' % (worst_t, worst_r, worst_lt, worst_lr))
    for b in bad[:40]: print('  DIFF', b)
    # cluster binds by bone
    la = {c['bone']: c['link'] for c in ca.values() if c['bone']}
    lb = {c['bone']: c['link'] for c in cb.values() if c['bone']}
    worst = 0.0
    for n in la:
        if n in lb and la[n] and lb[n]:
            worst = max(worst, max(abs(la[n][i] * (ua if i in (12, 13, 14) else 1) - lb[n][i] * (ub if i in (12, 13, 14) else 1)) for i in range(16)))
    print('cluster binds: a', len(la), 'b', len(lb), 'shared', len([n for n in la if n in lb]), 'worst link diff (scaled)', worst)
    return len(bad) == 0


if __name__ == '__main__':
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    if not args: sys.exit(open(__file__, encoding='utf-8').read().split('\nimport')[0])
    elif len(args) == 1: dump(args[0])
    else: sys.exit(0 if compare(args[0], args[1], set(args[2].split(',')) if len(args) > 2 else None) else 1)
