"""Give removable parts of a skinned weapon mesh their own bones, in place, in a cooked FBX.

An attachment that replaces a stock part (a suppressor for the muzzle booster, a rail handguard for the wooden one)
hides it through its weapon's "Hide Weapon Nodes": Model::SetHiddenNodes collapses skin that is weighted to a hidden
bone. Each new bone is a child of `parent` with an identity local transform (so it never moves, and nothing collapses
anywhere visible), and its part's skin moves onto it from `parent` at full weight.

A part given as polygons may share control points with the rest of the mesh (a booster welded to the barrel): those
points are duplicated first, so hiding the part never pulls on the faces that stay.

usage: add_hide_bones.py <src.fbx> <dst.fbx> <spec.json>
spec: {"mesh": "aks74u", "parent": "root", "template": "magazine",
       "bones": {"booster": {"polys": [...]}, "handguard_lower": {"verts": [...]}}}
"""
import array
import copy
import json
import random
import sys

sys.path.insert(0, __file__.rsplit("\\", 1)[0].rsplit("/", 1)[0])
import fbx_export_edit as fx


def name_of(n):
    return n.props[1].split(b'\x00')[0]


def setarr(node, vals):
    old = node.props[0]
    node.props[0] = array.array(old.typecode, vals) if isinstance(old, array.array) else type(old)(vals)


def arr(node, key):
    return next((n for n in node.elems if n.id == key), None)


def main(src, dst, spec_path):
    spec = json.load(open(spec_path))
    root, version = fx.load(src)
    obs = fx.objects(root)
    conn_node = fx.child(root, b'Connections')
    conns = [n.props for n in conn_node.elems]
    models = fx.models(root)
    mesh_model = models[spec["mesh"].encode()].props[0]
    parent_model = models[spec["parent"].encode()]
    template_model = models[spec["template"].encode()]
    geo = next(obs[c[1]] for c in conns if c[2] == mesh_model and c[1] in obs and obs[c[1]].id == b'Geometry')
    skin = next(obs[c[1]] for c in conns if c[2] == geo.props[0] and c[1] in obs and obs[c[1]].id == b'Deformer')
    clusters = {}
    for c in conns:
        if c[2] == skin.props[0] and c[1] in obs and obs[c[1]].id == b'Deformer':
            cl = obs[c[1]]
            bone = next(obs[d[1]] for d in conns if d[2] == cl.props[0] and d[1] in obs and obs[d[1]].id == b'Model')
            clusters[name_of(bone)] = cl
    for b in spec["bones"]:
        if b.encode() in models: raise SystemExit("bone already exists: " + b)
    parent_cluster = clusters[spec["parent"].encode()]

    verts = list(arr(geo, b'Vertices').props[0])
    pvi_node = arr(geo, b'PolygonVertexIndex')
    pvi = list(pvi_node.props[0])
    polys, cur = [], []
    for k, i in enumerate(pvi):
        cur.append(k)
        if i < 0: polys.append(cur); cur = []
    cp = lambda k: pvi[k] if pvi[k] >= 0 else ~pvi[k]
    nverts = len(verts) // 3
    if "nverts" in spec: assert nverts == spec["nverts"], (nverts, spec["nverts"])
    if "npolys" in spec: assert len(polys) == spec["npolys"], (len(polys), spec["npolys"])

    ri, rw = arr(parent_cluster, b'Indexes'), arr(parent_cluster, b'Weights')
    weights = dict(zip(ri.props[0], rw.props[0]))
    others = {b: set(arr(cl, b'Indexes').props[0]) for b, cl in clusters.items()
              if b != spec["parent"].encode() and arr(cl, b'Indexes') is not None}

    moves = {}
    for bone, part in spec["bones"].items():
        if "polys" in part:
            sel = set(part["polys"])
            inside = set(cp(k) for p in sel for k in polys[p])
            outside = set(cp(k) for p, ks in enumerate(polys) if p not in sel for k in ks)
            shared = sorted(inside & outside)
            remap = {}
            for v in shared:
                remap[v] = nverts; nverts += 1
                verts += verts[3 * v:3 * v + 3]
                weights[remap[v]] = weights.get(v, 0.0)
            for p in sel:
                for k in polys[p]:
                    v = cp(k)
                    if v in remap: pvi[k] = remap[v] if pvi[k] >= 0 else ~remap[v]
            idx = sorted((inside - set(shared)) | set(remap.values()))
            print("%s: %d polys, %d points (%d split from the faces that stay)" % (bone, len(sel), len(idx), len(shared)))
        else:
            idx = sorted(set(part["verts"]))
            print("%s: %d points" % (bone, len(idx)))
        for i in idx:
            assert abs(weights.get(i, 0.0) - 1.0) < 1e-6, ("point not fully on the parent bone", bone, i)
            for b, s in others.items(): assert i not in s, ("point also weighted to", b, bone, i)
        moves[bone] = idx

    setarr(arr(geo, b'Vertices'), verts)
    setarr(pvi_node, pvi)
    moved = set(i for idx in moves.values() for i in idx)
    keep = sorted((i, w) for i, w in weights.items() if i not in moved)
    setarr(ri, [i for i, _ in keep]); setarr(rw, [w for _, w in keep])

    # templates: the template bone's model + attribute, the parent's cluster (its bind matrices are the new bones' own)
    attr = next(obs[c[1]] for c in conns if c[2] == template_model.props[0] and c[1] in obs and obs[c[1]].id == b'NodeAttribute')
    pose = next(n for n in obs.values() if n.id == b'Pose')
    parent_pose = next(pn for pn in pose.elems if pn.id == b'PoseNode' and arr(pn, b'Node').props[0] == parent_model.props[0])
    used = set(obs)
    rng = random.Random(0x7a17)
    def new_id():
        while True:
            i = rng.randrange(1 << 30, 1 << 62)
            if i not in used: used.add(i); return i
    objects_node = fx.child(root, b'Objects')
    for bone, idx in moves.items():
        b = bone.encode()
        mid, aid, cid = new_id(), new_id(), new_id()
        m = copy.deepcopy(template_model); m.props[0] = mid; m.props[1] = b + b'\x00\x01Model'
        props = fx.properties(m)
        for key in (b'Lcl Translation', b'Lcl Rotation', b'PreRotation', b'PostRotation'):
            if key in props: props[key].props[4:] = [0.0, 0.0, 0.0]
        if b'Lcl Scaling' in props: props[b'Lcl Scaling'].props[4:] = [1.0, 1.0, 1.0]
        a = copy.deepcopy(attr); a.props[0] = aid; a.props[1] = b + b'\x00\x01NodeAttribute'
        cl = copy.deepcopy(parent_cluster); cl.props[0] = cid; cl.props[1] = b + b'\x00\x01SubDeformer'
        setarr(arr(cl, b'Indexes'), idx); setarr(arr(cl, b'Weights'), [1.0] * len(idx))
        objects_node.elems.extend([a, m, cl])
        for child, par in ((aid, mid), (mid, parent_model.props[0]), (cid, skin.props[0]), (mid, cid)):
            conn_node.elems.append(fx.parser.FBXElem(b'C', [b'OO', child, par], bytearray(b'SLL'), []))
        pn = copy.deepcopy(parent_pose); arr(pn, b'Node').props[0] = mid
        pose.elems.append(pn)
        print("bone %s: %d points" % (bone, len(idx)))
    nb = arr(pose, b'NbPoseNodes'); nb.props[0] = sum(1 for e in pose.elems if e.id == b'PoseNode')
    fx.write(dst, root, version)
    print("wrote", dst, "points", nverts)


if __name__ == '__main__':
    main(*sys.argv[1:4])
