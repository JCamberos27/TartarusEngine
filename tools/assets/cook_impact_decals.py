"""Cooks the bullet-impact decals (project/assets/Decals/Impacts) from Knife's "PRO Effects FPS
Muzzle flashes & Impacts" pack, and writes each set's DA_Impact_<Set>.decal and the .meta files.

    python tools/assets/cook_impact_decals.py --source "<pack>/Decals/Textures" [--project <repo>]
        [--tier 1024] [--only Concrete] [--sheet out.png]

    --source   the pack's Decals/Textures folder (one sub-folder per surface set; the Drive copy lives
               under Asset Library/Effects/Knife/PRO Effects FPS Muzzle Flashes Impacts)
    --project  the repo root (default: two folders up from this script)
    --tier     the cooked size (default 1024: a 2x2 atlas of 512 cells; a hole is ~5-15 cm across,
               so 512 cells are ~4-10 px/mm, past what any view resolves, and a set is one 1024 slot)
    --only     regex on the set name, to cook a subset
    --sheet    write a contact sheet of the cooked albedo / normal / surface maps

Each source set is a 2x2 atlas (Unity's Standard shader tiles every map by _MainTex_ST = 0.5) of
AlbedoTransparency (sRGB rgb, a coverage), Normal (OpenGL, green up, as the engine's) and
SpecularSmoothness (rgb specular colour, a smoothness). Cooked, per set (straight alpha, 8-bit PNG):

  T_Impact_<Set>.png    rgb albedo; a = coverage. The alpha-tested sets (Unity mode 1, cutoff c) get
                        a = smoothstep(c - 0.12, c + 0.12, a): the cut-out the pack was made for, with a
                        2-3 texel anti-aliased edge instead of the hard step. Blended sets keep their a.
  T_Impact_<Set>_N.png  rgb = n * 0.5 + 0.5, renormalised, tilted back to flat where a is 0 (no
                        shading outside the mark). Linear, textureType 1.
  T_Impact_<Set>_S.png  r roughness = 1 - smoothness * glossScale (the material's _GlossMapScale)
                        g metal = smoothstep(0.30, 0.55, luminance(specular)): Unity's specular
                          workflow keeps dielectrics at ~0.22 sRGB (F0 0.04) and metals bright
                        b AO = 1 - 1.6 * max(0, blur(h, 6 texels) - h), clamped to [0.35, 1]: the
                          crater's walls and the hole darken
                        a height = h, integrated per atlas cell from the normals (Frankot-Chellappa,
                          FFT, mirrored so the cell's edges don't wrap, mean tilt removed), 0.5 = the
                          wall, 0 the bottom, faded to 0.5 outside the (dilated) coverage
                        Linear.

Payloads are third-party: the PNGs stay out of git (external_assets.csv, the Drive's Used mirror);
the .meta and .decal files are committed. An existing .meta keeps its GUID.
"""
import argparse
import json
import os
import re
import secrets
import sys

import numpy as np
from PIL import Image
from scipy import ndimage

# name, source sub-folder, file stem, alpha-tested cutoff (None = blended), gloss scale,
# category tags. Surfaces they serve: see assets/Effects/Impacts/Bullets.impacts.
SETS = [
    ("Asphalt",   "Asphalt",             "Plane 1-1_DefaultMaterial", 0.5,   1.0,   ["asphalt"]),
    ("Bricks",    "Bricks",              "Plane 1-1_DefaultMaterial", 0.5,   1.0,   ["brick"]),
    ("Concrete",  "Concrete 1",          "concrete 1_DefaultMaterial", 0.5,  1.0,   ["concrete"]),
    ("ConcreteChip", "Concrete 2 no hole", "concrete 1_DefaultMaterial", 0.5, 1.0,  ["concrete", "chip"]),
    ("Glass",     "Glass",               "Plane_DefaultMaterial",     None,  1.0,   ["glass"]),
    ("Metal",     "metal 1",             "Plane_DefaultMaterial",     0.078, 0.537, ["metal"]),
    ("MetalSheet", "metal 2",            "Plane_DefaultMaterial",     0.5,   1.0,   ["metal", "sheet"]),
    ("Mud",       "mud 1",               "Mud 1_Mud 1",               None,  1.0,   ["mud", "dirt"]),
    ("Dirt",      "mud 2",               "Mud 1_Mud 2",               None,  0.0,   ["dirt"]),
    ("Rock",      "Rock",                "Plane 1-1_DefaultMaterial", 0.5,   1.0,   ["rock"]),
    ("Sand",      "sand",                "Mud 1_Send",                0.5,   1.0,   ["sand"]),
    ("Flesh",     "skin",                "BODY_DECAL_LOW_BODY_DECAL", None,  1.0,   ["flesh", "blood"]),
    ("Tiles",     "tile",                "Plane 1-1_DefaultMaterial", 0.5,   1.0,   ["tile"]),
    ("Wood",      "Wood 1",              "Plane 1-1_DefaultMaterial", None,  0.0,   ["wood"]),
    ("WoodSplinter", "Wood 2",           "Plane_DefaultMaterial",     None,  1.0,   ["wood", "splinter"]),
]

OUT_REL = "assets/Decals/Impacts"
# Sets whose height comes from the albedo's darkness rather than the normals (see cook_set).
LUMA_HEIGHT = {"MetalSheet"}


def find_map(folder, stem, kind):
    for ext in (".tga", ".png"):
        p = os.path.join(folder, f"{stem}_{kind}{ext}")
        if os.path.isfile(p):
            return p
    raise FileNotFoundError(f"{folder}: no {stem}_{kind}.tga/.png")


def load(path, size):
    im = Image.open(path).convert("RGBA")
    if im.size != (size, size):
        im = im.resize((size, size), Image.LANCZOS)
    return np.asarray(im).astype(np.float32) / 255.0


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / max(e1 - e0, 1e-6), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def integrate_height(nx, ny):
    """Frankot-Chellappa on one cell: the height whose gradient best fits -nx/nz, -ny/nz. The cell is
    mirrored to 2x so the FFT's periodic boundary sees no step."""
    h, w = nx.shape
    gx = np.concatenate([nx, -nx[:, ::-1]], axis=1)
    gx = np.concatenate([gx, gx[::-1, :]], axis=0)
    gy = np.concatenate([ny, ny[:, ::-1]], axis=1)
    gy = np.concatenate([gy, -gy[::-1, :]], axis=0)
    H, W = gx.shape
    u = np.fft.fftfreq(W) * 2 * np.pi
    v = np.fft.fftfreq(H) * 2 * np.pi
    U, V = np.meshgrid(u, v)
    denom = U * U + V * V
    denom[0, 0] = 1.0
    Z = (-1j * U * np.fft.fft2(gx) - 1j * V * np.fft.fft2(gy)) / denom
    Z[0, 0] = 0.0
    z = np.real(np.fft.ifft2(Z))[:h, :w]
    return z


def cook_set(name, folder, stem, cutoff, gloss, size):
    alb = load(find_map(folder, stem, "AlbedoTransparency"), size)
    nrm = load(find_map(folder, stem, "Normal"), size)
    spc = load(find_map(folder, stem, "SpecularSmoothness"), size)

    a = alb[..., 3]
    if cutoff is not None:
        lo, hi = max(cutoff - 0.12, 0.0), min(cutoff + 0.12, 1.0)
        a = smoothstep(lo, hi, a)
    albedo = np.dstack([alb[..., :3], a])

    n = nrm[..., :3] * 2.0 - 1.0
    if np.mean(nrm[..., 2]) < 0.35:  # DXT5nm-style swizzle (x in a, y in g): rebuild z
        n = np.dstack([nrm[..., 3] * 2 - 1, nrm[..., 1] * 2 - 1, np.zeros_like(a)])
        n[..., 2] = np.sqrt(np.clip(1 - n[..., 0] ** 2 - n[..., 1] ** 2, 0, 1))
    # Flat outside the mark (soft: the coverage dilated a little so the rim keeps its lip).
    keep = np.clip(ndimage.maximum_filter(a, size=max(3, size // 256)) * 1.5, 0.0, 1.0)
    n[..., 0] *= keep
    n[..., 1] *= keep
    n[..., 2] = np.maximum(n[..., 2], 1e-3)
    n /= np.linalg.norm(n, axis=-1, keepdims=True)

    # Height per atlas cell: image rows run down, the normal's y runs up.
    half = size // 2
    hgt = np.zeros_like(a)
    for cy in range(2):
        for cx in range(2):
            sl = (slice(cy * half, (cy + 1) * half), slice(cx * half, (cx + 1) * half))
            p = -n[sl][..., 0] / n[sl][..., 2]
            q = n[sl][..., 1] / n[sl][..., 2]  # d h / d(down) = -(d h / d up)
            # A gradient's mean is a tilt the mirrored FFT turns into a cross-shaped ramp: drop it.
            z = integrate_height(p - p.mean(), q - q.mean())
            # The wall (where there is no mark) is the zero: subtract its median, then scale so the
            # deepest point of the cell sits at 0 and a lip at most at 1.
            m = a[sl] < 0.05
            base = np.median(z[m]) if m.any() else np.median(z)
            z = z - base
            depth = max(-z.min(), 1e-6)
            # Outside the mark the wall is flat whatever the integration left there.
            hgt[sl] = np.clip(0.5 + 0.5 * (z / depth) * keep[sl], 0.0, 1.0)
    if name in LUMA_HEIGHT:
        # Normals that don't integrate (painted-over sheet: the rings fight the hole): the dark core
        # is the hole, the rest of the mark a shallow dent.
        lum = alb[..., 0] * 0.2126 + alb[..., 1] * 0.7152 + alb[..., 2] * 0.0722
        hgt = 0.5 - (0.08 + 0.42 * smoothstep(0.25, 0.03, lum)) * a

    rough = 1.0 - spc[..., 3] * gloss
    lum = spc[..., 0] * 0.2126 + spc[..., 1] * 0.7152 + spc[..., 2] * 0.0722
    metal = smoothstep(0.30, 0.55, lum)
    ao = 1.0 - 1.6 * np.maximum(0.0, ndimage.gaussian_filter(hgt, size / 170.0) - hgt)
    ao = np.clip(ao, 0.35, 1.0)
    surf = np.dstack([rough, metal, ao, hgt])

    return albedo, np.clip(n * 0.5 + 0.5, 0, 1), surf


def to_png(arr, path, mode):
    data = (np.clip(arr, 0, 1) * 255.0 + 0.5).astype(np.uint8)
    Image.fromarray(data, mode).save(path, optimize=True)


def read_guid(meta_path):
    try:
        with open(meta_path, "r", encoding="utf-8") as f:
            g = json.load(f).get("guid")
            if g:
                return g
    except (OSError, ValueError):
        pass
    return None


def new_guid():
    while True:
        g = secrets.randbits(64)
        if g:
            return f"{g:016x}"


def write_json(path, obj):
    text = json.dumps(obj, indent=2) + "\n"
    try:
        with open(path, "r", encoding="utf-8") as f:
            if f.read() == text:
                return
    except OSError:
        pass
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


def write_texture_meta(png, folder_rel, srgb, normal, tier):
    meta = png + ".meta"
    write_json(meta, {
        "folder": folder_rel,
        "guid": read_guid(meta) or new_guid(),
        "importer": {
            "anisoLevel": 8,
            "compression": 1,
            "filterMode": 2,
            "generateMipmaps": True,
            "isSRGB": srgb,
            "maxTextureSize": tier,
            "textureType": 1 if normal else 0,
            "wrapMode": 1,
        },
        "metaVersion": 1,
        "type": "texture",
    })


def write_decal(path, folder_rel, name, metal, glass, tags, tier):
    stem = f"{folder_rel}/T_Impact_{name}"
    decal = {
        "decalVersion": 1,
        "textures": {
            "albedo": f"{stem}.png",
            "normal": f"{stem}_N.png",
            "surface": f"{stem}_S.png",
            "aux": "",
        },
        "lumaMask": False,
        "invertMask": False,
        "tier": tier,
        "atlas": {"cols": 2, "rows": 2},
        "defaultSize": [0.12, 0.12, 0.06],
        "channels": {
            "albedo": 1.0,
            "normal": 1.0,
            "roughness": 1.0,
            "metal": 1.0 if metal else 0.0,
            "ao": 1.0,
            "emissive": 0.0,
        },
        "baseColor": [0.87, 0.96, 1.0] if glass else [1.0, 1.0, 1.0],
        "roughness": 1.0,
        "metal": 1.0 if metal else 0.0,
        "emissive": [0.0, 0.0, 0.0],
        "angleFade": [0.3, 0.1],
        "edgeFade": 0.05,
        "heightBlend": 0.0,
        "heightContrast": 4.0,
        "paint": {"enabled": False, "roughness": 0.35, "metal": 0.0, "relief": 0.3, "uv": False},
        "weathering": {"fade": 0.0, "bleach": 0.0, "peel": 0.0, "buff": 0.0, "sceneGrading": False},
        "category": "Runtime/Bullet Impacts",
        "tags": ["runtime", "bullet hole", "impact"] + tags,
    }
    write_json(path, decal)
    write_json(path + ".meta", {"guid": read_guid(path + ".meta") or new_guid(), "metaVersion": 1, "type": "decal"})


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--source", required=True)
    ap.add_argument("--project", default=os.path.normpath(os.path.join(os.path.dirname(__file__), "..", "..")))
    ap.add_argument("--tier", type=int, default=1024, choices=[512, 1024, 2048])
    ap.add_argument("--only")
    ap.add_argument("--sheet")
    args = ap.parse_args()

    rows = []
    for name, sub, stem, cutoff, gloss, tags in SETS:
        if args.only and not re.search(args.only, name, re.I):
            continue
        folder = os.path.join(args.source, sub)
        folder_rel = f"{OUT_REL}/{name}"
        out = os.path.join(args.project, "project", *folder_rel.split("/"))
        os.makedirs(out, exist_ok=True)
        albedo, normal, surf = cook_set(name, folder, stem, cutoff, gloss, args.tier)
        base = os.path.join(out, f"T_Impact_{name}")
        to_png(albedo, base + ".png", "RGBA")
        to_png(normal, base + "_N.png", "RGB")
        to_png(surf, base + "_S.png", "RGBA")
        write_texture_meta(base + ".png", folder_rel, True, False, args.tier)
        write_texture_meta(base + "_N.png", folder_rel, False, True, args.tier)
        write_texture_meta(base + "_S.png", folder_rel, False, False, args.tier)
        is_metal = name.startswith("Metal")
        write_decal(os.path.join(out, f"DA_Impact_{name}.decal"), folder_rel, name, is_metal,
                    name == "Glass", tags, args.tier)
        rows.append((name, albedo, normal, surf))
        print(f"cooked {folder_rel}  rough {surf[...,0][albedo[...,3]>0.5].mean() if (albedo[...,3]>0.5).any() else 0:.2f}"
              f"  metal {surf[...,1][albedo[...,3]>0.5].mean() if (albedo[...,3]>0.5).any() else 0:.2f}")

    if args.sheet and rows:
        t = 256
        sheet = Image.new("RGB", (t * 4, t * len(rows)), (40, 44, 52))
        for i, (name, alb, nrm, srf) in enumerate(rows):
            checker = ((np.indices((args.tier, args.tier)).sum(0) // 32) % 2)[..., None] * 0.15 + 0.4
            comp = alb[..., :3] * alb[..., 3:4] + checker * (1 - alb[..., 3:4])
            for j, img in enumerate([comp, nrm, srf[..., :3], np.repeat(srf[..., 3:4], 3, axis=2)]):
                tile = Image.fromarray((np.clip(img, 0, 1) * 255).astype(np.uint8), "RGB").resize((t, t))
                sheet.paste(tile, (j * t, i * t))
        sheet.save(args.sheet)
        print("sheet", args.sheet)
    return 0


if __name__ == "__main__":
    sys.exit(main())
