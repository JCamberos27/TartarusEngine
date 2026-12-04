"""Make the weapon controllers' walk bob and jog carry first person only.

The world body's arms and gun (third person) are posed from the "arms3p" track; the first-person arms from "arms". This
tool keeps the arms' walk bob (Weapon Walk) and the jog's lowered carry (Weapon Locomotion's IdleToSprint / Sprint /
SprintToIdle, entered on Jog) on "arms" only:
  - Weapon Walk: no state has an arms3p (or weapon) motion but the reference (an additive of nothing).
  - Weapon Locomotion: the jog gets its own copies of the carry states ("Jog " + name), with no weapon motion; the Jog
    transitions go to them. Third person keeps the original's arms3p carry (the world body's jog: muzzle down, not the
    standing hold). A sprint (the Sprint parameter) keeps the original states.
Idempotent. Usage: python tools/weapons/fp_only_locomotion.py <controller>...
"""
import copy
import json
import sys

CARRY = ("IdleToSprint", "Sprint", "SprintToIdle")
WORLD_TRACKS = ("arms3p", "weapon")


def reference_motions(layer):
    ref = next((s for s in layer["states"] if s["name"] == layer.get("additiveReferenceState")), None)
    return (ref or {}).get("motions", {})


def world_neutral(state, ref):
    # No motion on the track: the layer samples its reference pose there (a delta of exactly nothing), and a track no
    # stacked state has skips the layer. (The reference's own clip would not do: played at the walk's rate, its idle
    # breathing came back as a delta.)
    motions = state.setdefault("motions", {})
    for track in WORLD_TRACKS:
        motions.pop(track, None)


def jog_world(state, original):
    # The jog's copy: no weapon motion (the gun's own clip stays first person's), third person's carry as the original's.
    world_neutral(state, None)
    if "arms3p" in original.get("motions", {}):
        state["motions"]["arms3p"] = original["motions"]["arms3p"]


def uses_jog(t):
    return any(c.get("param") == "Jog" and c.get("mode") == "if" for c in t.get("conditions", []))


def convert(path):
    raw = open(path, "rb").read()
    j = json.loads(raw)
    for layer in j["layers"]:
        ref = reference_motions(layer)
        if layer["name"] == "Weapon Walk":
            for s in layer["states"]:
                if s["name"] != layer.get("additiveReferenceState"):
                    world_neutral(s, ref)
        if layer["name"] != "Weapon Locomotion":
            continue
        names = {s["name"] for s in layer["states"]}
        if not all(n in names for n in CARRY):
            continue
        jog = {n: "Jog " + n for n in CARRY}
        for n in CARRY:
            original = next(s for s in layer["states"] if s["name"] == n)
            if jog[n] in names: # (a generated controller re-pointed it: its world tracks set again)
                jog_world(next(s for s in layer["states"] if s["name"] == jog[n]), original)
                continue
            s = copy.deepcopy(next(s for s in layer["states"] if s["name"] == n))
            s["name"] = jog[n]
            if "position" in s:
                s["position"] = [s["position"][0], s["position"][1] + 280.0]
            jog_world(s, original)
            layer["states"].append(s)
        transitions = layer["transitions"]
        # The Jog entries go to the jog's copies.
        for t in transitions:
            if uses_jog(t) and t.get("to") in jog:
                t["to"] = jog[t["to"]]
        # The copies leave as the originals do (between themselves: to each other).
        have = {(t.get("from"), t.get("to"), json.dumps(t.get("conditions", []))) for t in transitions}
        for t in list(transitions):
            if t.get("from") not in jog or t.get("fromAny"):
                continue
            c = copy.deepcopy(t)
            c["from"] = jog[t["from"]]
            if c.get("to") in jog and not any(x.get("param") == "Sprint" and x.get("mode") == "if" for x in c.get("conditions", [])):
                c["to"] = jog[c["to"]]
            key = (c.get("from"), c.get("to"), json.dumps(c.get("conditions", [])))
            if key not in have:
                transitions.append(c)
                have.add(key)
        # A sprint from the jog's carry (its way in or its hold): onto the sprint's own states, third person's carry with them.
        for n in CARRY[:2]:
            c = {"conditions": [{"mode": "if", "param": "Sprint", "threshold": 0.0}], "duration": 0.15, "exitTime": 0.9,
                 "from": jog[n], "hasExitTime": False, "to": n}
            key = (c["from"], c["to"], json.dumps(c["conditions"]))
            if key not in have:
                transitions.append(c)
                have.add(key)
    out = (json.dumps(j, indent=2, ensure_ascii=False).replace("\n", "\r\n") + "\r\n").encode("utf-8")
    if out != raw:
        open(path, "wb").write(out)
        print("updated", path)
    else:
        print("unchanged", path)


if __name__ == "__main__":
    for p in sys.argv[1:]:
        convert(p)
