#!/usr/bin/env python3
"""Guard rail for the module layering (docs/PERF_BUDGET.md, refactor Phase 1): a module may include only the modules
below it. The engine still builds with flat include paths (every src/ folder is on the path), so the compiler can't
enforce this; this script does.

    Core < Assets < Animation (poses, clips, FK, IK) < Renderer (GPU resources) < Scene (World, components)
         < Physics, Audio < SceneRender (frame passes over a World) < Game < App (runtime) < Editor < Tests < Host
    App < Player (TartarusGame.exe: the runtime alone)
    App < Tools (the offline bake tools: never linked into the player) < Tests, Host

Each module's allowed dependencies are in ALLOWED below. An #include that crosses a boundary the wrong way fails,
unless tools/layering_allowlist.txt lists it (`src/A/x.cpp -> src/B/y.h = reason`). The allowlist is a ratchet:
it holds the violations that existed when the guard landed, and an entry that is no longer a violation also fails,
so fixing one forces deleting its line and the list only shrinks.

Run locally:   python tools/check_layering.py
Self-test:     python tools/check_layering.py --self-test
Re-seed:       python tools/check_layering.py --write-allowlist   (only when the layering itself changes)
"""
import posixpath
import re
import sys
import tempfile
from pathlib import Path

from guard_common import parse_allowlist, strip_cpp_comments

ROOT = Path(__file__).resolve().parent.parent
ALLOWLIST = ROOT / "tools" / "layering_allowlist.txt"

ALLOWED = {
    "Core": set(),
    "Assets": {"Core"},
    # Animation owns the clip, pose and skeleton types and the sampler, FK and IK; Renderer's skinning reads them.
    "Animation": {"Core", "Assets"},
    "Renderer": {"Core", "Assets", "Animation"},
    "Scene": {"Core", "Assets", "Renderer"},
    "Physics": {"Core", "Assets", "Renderer", "Scene"},
    "Audio": {"Core", "Assets"},
    "SceneRender": {"Core", "Assets", "Renderer", "Scene", "Physics"},
    "Game": {"Core", "Assets", "Renderer", "Scene", "Animation", "Physics", "Audio", "SceneRender"},
    "App": {"Core", "Assets", "Renderer", "Scene", "Animation", "Physics", "Audio", "SceneRender", "Game"},
    "Editor": {"Core", "Assets", "Renderer", "Scene", "Animation", "Physics", "Audio", "SceneRender", "Game", "App"},
    # The offline bake tools (animation bake, retarget): built into the editor executable, never into the player.
    "Tools": {"Core", "Assets", "Renderer", "Scene", "Animation", "Physics", "Audio", "SceneRender", "Game", "App"},
    "Tests": {"Core", "Assets", "Renderer", "Scene", "Animation", "Physics", "Audio", "SceneRender", "Game", "App", "Editor",
              "Tools"},
    # The standalone player (TartarusGame.exe): the runtime only, never the editor or the test harnesses.
    "Player": {"Core", "Assets", "Renderer", "Scene", "Animation", "Physics", "Audio", "SceneRender", "Game", "App"},
    # The composition root: the editor session that wires App, Editor and the test harnesses together, and the
    # command-line dispatch. Nothing includes it but main.cpp.
    "Host": {"Core", "Assets", "Renderer", "Scene", "Animation", "Physics", "Audio", "SceneRender", "Game", "App", "Editor",
             "Tools", "Tests"},
}
SOURCE_EXT = (".h", ".hpp", ".inl", ".cpp")
INCLUDE_RE = re.compile(r'^\s*#\s*include\s*"([^"]+)"', re.MULTILINE)


def module_of(rel: str):
    """'src/Renderer/Foo.cpp' -> 'Renderer'; None for files outside a module (src/main.cpp)."""
    parts = rel.split("/")
    return parts[1] if len(parts) > 2 and parts[0] == "src" and parts[1] in ALLOWED else None


def build_index(src: Path):
    """Every source file by its path relative to the repo, and by bare file name (the flat include path)."""
    files, by_name = set(), {}
    for p in src.rglob("*"):
        if p.suffix in SOURCE_EXT and p.is_file():
            rel = p.relative_to(src.parent).as_posix()
            files.add(rel)
            by_name.setdefault(p.name, []).append(rel)
    return files, by_name


def resolve(include: str, includer: str, files, by_name):
    """The repo-relative file an include names, as the build's include path would find it; None for third-party."""
    base = includer.rsplit("/", 1)[0]
    for cand in (posixpath.normpath(f"{base}/{include}"), posixpath.normpath(f"src/{include}")):
        if cand in files:
            return cand
    # Flat include path: a bare name found in exactly one module folder.
    hits = by_name.get(include.rsplit("/", 1)[-1], [])
    hits = [h for h in hits if h.endswith(include)]
    return hits[0] if len(hits) == 1 else None


def violations(root: Path):
    src = root / "src"
    files, by_name = build_index(src)
    out = []
    for rel in sorted(files):
        mod = module_of(rel)
        if mod is None:
            continue
        text = strip_cpp_comments((root / rel).read_text(encoding="utf-8", errors="ignore"))
        for inc in INCLUDE_RE.findall(text):
            target = resolve(inc, rel, files, by_name)
            tmod = module_of(target) if target else None
            if tmod and tmod != mod and tmod not in ALLOWED[mod]:
                out.append(f"{rel} -> {target}")
    return sorted(set(out))


def check(root: Path, allowlist_path: Path) -> int:
    found = violations(root)
    allowed = parse_allowlist(allowlist_path.read_text(encoding="utf-8")) if allowlist_path.exists() else {}
    new = [v for v in found if v not in allowed]
    stale = [a for a in allowed if a not in found]
    for v in new:
        src_mod, dst_mod = module_of(v.split(" -> ")[0]), module_of(v.split(" -> ")[1])
        print(f"layering: {v}  ({src_mod} may not include {dst_mod}; allowed: {', '.join(sorted(ALLOWED[src_mod])) or 'nothing'})")
    for a in stale:
        print(f"layering: stale allowlist entry (no longer a violation - delete its line): {a}")
    print(f"layering: {len(found)} violation(s): {len(found) - len(new)} allow-listed, {len(new)} new; {len(stale)} stale entr(ies)")
    return 1 if new or stale else 0


def write_allowlist(root: Path, path: Path):
    found = violations(root)
    header = ("# Layering violations that predate tools/check_layering.py (refactor Phase 1 removes them).\n"
              "# A ratchet: never add a line; delete one when its include is fixed.\n")
    path.write_text(header + "".join(f"{v} = pre-refactor\n" for v in found), encoding="utf-8")
    print(f"wrote {len(found)} entries to {path}")


def self_test() -> int:
    with tempfile.TemporaryDirectory() as d:
        root = Path(d)
        (root / "src/Core").mkdir(parents=True)
        (root / "src/Game").mkdir(parents=True)
        (root / "src/Core/Low.h").write_text('#include "High.h"\n// #include "High.h" in a comment is ignored\n')
        (root / "src/Game/High.h").write_text('#include "Low.h"\n#include <vector>\n#include "missing_thirdparty.h"\n')
        allow = root / "allow.txt"
        allow.write_text("")
        assert violations(root) == ["src/Core/Low.h -> src/Game/High.h"], violations(root)
        assert check(root, allow) == 1, "an upward include must fail"
        allow.write_text("src/Core/Low.h -> src/Game/High.h = test\n")
        assert check(root, allow) == 0, "an allow-listed include passes"
        (root / "src/Core/Low.h").write_text("\n")
        assert check(root, allow) == 1, "a stale allowlist entry must fail"
    print("layering self-test: OK")
    return 0


if __name__ == "__main__":
    if "--self-test" in sys.argv:
        sys.exit(self_test())
    if "--write-allowlist" in sys.argv:
        write_allowlist(ROOT, ALLOWLIST)
        sys.exit(0)
    sys.exit(check(ROOT, ALLOWLIST))
