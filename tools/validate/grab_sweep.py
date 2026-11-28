"""Scripted test of the grab's feel: a rock swept past by the palm and gripped as the palm passes it
(playtests 2026-11-13 to 11-27, four times: a pick-up "a moment late", a rock "teleporting" into the
hand, sweeping past it most of all).

For each trial the palm starts beside a light rock and moves past it at a set speed (the mock
controller's velocity), 10 cm above the level ground on its way or over the rock's top, and the grip
closes at a set moment: while the palm is inside the rock's touch range, or a set time after it has
left it. Each grip's trace ("hands: grip trace", every grip logs one; "hands grip_trace 2" adds every
frame) says when the game took, held and named it, when the rock was first drawn at the palm and from
how far, every jump in its drawn place or turn (as the renderer drew it, at the eye pass's end), and
how closed the drawn fingers were. A trial passes when the game holds the rock itself. After each
trial the rock is put back where it lay.

The frames are held to 120 a second (stereo "mock_hz", --hz), as in the player's headset: unheld, the
harness runs some 700 a second and the game's hand acts within a few ms of a grip, not 25 ms.
"--as040" turns the grab's switches back to 0.4.0's, to compare (they stay so in that game).

"--burst N" saves the left eye of N frames from just before the grip (bwvr/captures/grab_sweep_*.bmp,
about 9 MB each; a burst slows the frames to some 40 a second); "--watch" puts the head 0.6 m back from
the rock, looking down at it, so they show the palm come to it and go on.

Boot first (BWVR_MUTE=1 python tools/harness/bwctl.py boot), on a save with light rocks on level
ground away from the village (--near x,z; the default is a spot on the land of the save the harness
uses).
Usage: python tools/validate/grab_sweep.py [--trials quick|full] [--only 1,4] [--as040]
       [--grab "<grace ms> <at grip 0|1> <ease ms>"] [--cmd "<stereo command>"]... [--hz 120]
       [--frames] [--burst [N]] [--watch] [--near x,z|rig]
"""
import argparse
import math
import re
import sys
import time

import near_hand as nh
import leash_direct as ld

OBJ = re.compile(r"object (\S+) \.\?AV(\w+)@@ at \(([-\d.]+), \+?([-\d.]+), ([-\d.]+)\)(.*?), sphere \(([-\d.]+), ([-\d.]+), ([-\d.]+)\) r ([-\d.]+)")
TRACE = re.compile(r"hands: grip trace: (.*)")
FRAMES = re.compile(r"hands: grip trace frames \([^)]*\):(.*)")
SCALE = 10.0
PITCH = -55  # (the head looks down at the palm)


def objects(x, z, radius):
    mark = nh.LOG.stat().st_size
    ld.send(f"hands objects {x:.1f} {z:.1f} {radius}")
    time.sleep(1.0)
    out = {}
    for m in OBJ.finditer(ld.tail(mark)):
        out[m.group(1).lower()] = dict(kind=m.group(2), c=(float(m.group(7)), float(m.group(8)), float(m.group(9))), r=float(m.group(10)),
                                       flags=m.group(6))
    return out


def sweep_height(c, r):
    """How high above its middle the palm sweeps past it: 10 cm above the highest ground on its way (1 m
    before it to 1.5 m after), where that ground is level (within 10 cm) and the palm then still passes
    through its lower half; else None. (Rocks lie sunk, their middles near the ground: a palm through the
    middle would sweep through the ground, and on a slope through the hill, out of sight.)"""
    g = []
    for dx in (-10.0, -5.0, 0.0, 5.0, 10.0, 15.0):
        g.append(nh.ground_at(c[0] + dx, c[2]))
        if max(g) - min(g) > 1.0:
            return None
    dy = max(g) + 1.0 - c[1]
    return dy if dy <= 0.5 * r else None


def find_rock(around):
    objs = objects(around[0], around[1], 400)
    rocks = [(k, o) for k, o in objs.items() if o["kind"] == "Rock" and " light" in o["flags"] and 1.0 <= o["r"] <= 4.0]
    rocks.sort(key=lambda ko: math.hypot(ko[1]["c"][0] - around[0], ko[1]["c"][2] - around[1]))
    # (none with anything else liftable near its way, people and animals most of all, who walk into it:
    # the hand would take them first)
    others = [o["c"] for o in objs.values() if o["kind"] not in ("Rock", "Abode", "Field", "Scaffold", "ScriptHighlight", "TownCentre",
                                                                  "WorshipSite", "Graveyard", "Workshop", "CitadelHeart", "Feature", "Creche")]
    for k, o in rocks[:40]:
        c = o["c"]
        if any(-20.0 < p[0] - c[0] < 30.0 and abs(p[2] - c[2]) < 15.0 for p in others):
            continue
        dy = sweep_height(o["c"], o["r"])
        if dy is not None:
            o["dy0"] = dy
            return k, o
    return None, None


def wait_trace(mark, timeout=3.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        text = ld.tail(mark)
        m = TRACE.search(text)
        if m:
            f = FRAMES.search(text)
            return m.group(1), (f.group(1) if f else "")
        time.sleep(0.2)
    return None, ""


def trial(key, rock, speed, grip_after, over, burst, watch=False):
    """speed m/s; grip_after: seconds after the palm leaves the rock's touch range (negative: inside it);
    over: 0 through its middle, 1 skimming its top. Returns (held, trace)."""
    c, r = rock["c"], rock["r"]
    reach = r + 0.05 * SCALE  # (its touch range: its sphere and the margin)
    dy = max(rock.get("dy0", 0.0), over * r * 0.8)
    chord = math.sqrt(max(0.0, reach * reach - dy * dy))
    v = speed * SCALE  # units/s
    lead = chord + v * 0.35  # (start 0.35 s before the palm reaches it)
    start = (c[0] - lead, c[1] + dy, c[2])
    rig = [start[i] - ld.PALM[i] * SCALE for i in range(3)]
    pose = f"ctrl r pose 0 -30 0 {ld.PALM[0]} {ld.PALM[1]} {ld.PALM[2]}"
    # (watch: the head 0.6 m back from the rock and 0.5 m above the palm, looking down at it, so the bursts
    # see the palm come to it and go on; otherwise the head stays where the palm started, as in a playtest)
    head = f"pose 0 -40 0 {lead / SCALE:.2f} 0.2 -0.1" if watch else f"pose 0 {PITCH} 0 0 0 0"
    ld.send("ctrl r vel 0 0 0", "ctrl r squeeze 0", f"rig set {rig[0]:.2f} {rig[1]:.2f} {rig[2]:.2f} 0", head, pose)
    time.sleep(1.2)
    t_out = (lead + chord) / v
    t_grip = max(0.05, t_out + grip_after)
    mark = nh.LOG.stat().st_size
    lines = [pose, f"ctrl r vel {speed} 0 0", f"ctrl r squeeze_after {t_grip:.3f} 1"]
    name = f"grab_sweep_{int(speed * 10)}_{int(grip_after * 1000)}_{over}"
    nh.bwctl.stereo(*lines)
    if burst:
        time.sleep(max(0.0, t_grip - 0.05))
        nh.bwctl.stereo(f"burst {name} {burst}")
        time.sleep(0.3)
    else:
        time.sleep(t_grip + 0.3)
    nh.bwctl.stereo("ctrl r vel 0 0 0")
    text, frames = wait_trace(mark)
    _, holding, _, _ = nh.hand()
    # (put it back where it lay: the palm back to its place, let go)
    back = [c[i] + (0.5 if i == 1 else 0.0) - ld.PALM[i] * SCALE for i in range(3)]
    nh.bwctl.stereo(pose, f"rig set {back[0]:.2f} {back[1]:.2f} {back[2]:.2f} 0")
    time.sleep(1.5)  # (the hand still a while: let go at once after the jump back, the game threw it)
    nh.bwctl.stereo("ctrl r squeeze 0")
    time.sleep(1.5)
    # (held: the game holds the rock itself, named as the thing in its hand; not a person walking by)
    return holding == 1 and bool(text) and text.startswith(".?AVRock@@") and "naming it +-" not in text, text, frames, name


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--burst", type=int, nargs="?", const=24, default=0, help="frames to save from just before the grip")
    ap.add_argument("--watch", action="store_true", help="the head back from the rock, looking at it")
    ap.add_argument("--grab", default=None)
    ap.add_argument("--trials", default="quick")
    ap.add_argument("--frames", action="store_true")
    ap.add_argument("--only", default=None, help="the plan's trials by index, e.g. 1,4")
    ap.add_argument("--near", default="3236,3176", help="x,z to find a rock near (default: a level spot away from the village); \"rig\": the rig")
    ap.add_argument("--hz", type=int, default=120, help="frames a second (0: as fast as the harness runs)")
    ap.add_argument("--as040", action="store_true", help="the grab's switches as 0.4.0's")
    ap.add_argument("--cmd", action="append", default=[], help="a command to send first (stereo.req), e.g. \"hands grab_fingers 1\"")
    a = ap.parse_args()
    ld.send("enabled 1", "vr mock", "base level", "freeze 0", "hands near 1", "hands always 1", "hands laser 0", "ctrl r a 0",
            "ctrl r trigger 0", "ctrl r squeeze 0", "ctrl l off", f"hands grip_trace {2 if a.frames else 1}", "hands option gravity_gloves 0",
            f"mock_hz {a.hz}")
    if a.as040:
        ld.send("draw_restore_late 0", "hands grab_offer 0", "hands grab_fingers 0", "hands grab 100 0 0")
    if a.grab:
        ld.send(f"hands grab {a.grab}")
    if a.cmd:
        ld.send(*a.cmd)
    time.sleep(1)
    if a.near and a.near != "rig":
        around = tuple(float(v) for v in a.near.split(","))
    else:
        (m,) = nh.query("rig info", [r"rig: pos \(([-\d.]+), ([-\d.]+), ([-\d.]+)\)"])
        around = (float(m.group(1)), float(m.group(3)))
    key, rock = find_rock(around)
    if not key:
        print(f"FAIL  no light rock on flat ground within 400 units of the rig ({around[0]:.0f}, {around[1]:.0f})")
        return 1
    print(f"      rock {key} at ({rock['c'][0]:.1f}, {rock['c'][1]:.1f}, {rock['c'][2]:.1f}) r {rock['r']:.1f}, the palm {rock['dy0']:+.1f} from its middle")
    plan = [(1.4, -0.03, 0), (1.4, 0.05, 0), (1.4, 0.15, 0), (1.4, 0.15, 1), (2.0, 0.1, 0), (0.3, -0.1, 0)]
    if a.trials == "full":
        plan += [(1.4, 0.25, 0), (2.0, 0.2, 1), (0.8, 0.0, 1), (1.0, 0.12, 0)]
    if a.only:
        plan = [plan[int(i)] for i in a.only.split(",")]
    results = []
    for speed, after, over in plan:
        key2, rock2 = key, objects(rock["c"][0], rock["c"][2], 20).get(key)
        if rock2 and math.dist(rock2["c"], rock["c"]) < 1.0:
            rock2["dy0"] = rock["dy0"] + rock["c"][1] - rock2["c"][1]
        elif rock2:
            dy = sweep_height(rock2["c"], rock2["r"])
            rock2 = dict(rock2, dy0=dy) if dy is not None else None
        if not rock2:
            key2, rock2 = find_rock(around)
            if not key2:
                print("FAIL  the rock is gone")
                return 1
        key, rock = key2, rock2
        held, text, frames, name = trial(key, rock, speed, after, over, a.burst, a.watch)
        results.append(held)
        print(f"{'held' if held else 'MISS'}  {speed:.1f} m/s, grip {after * 1000:+.0f} ms from leaving it, {'over the top' if over else 'through the middle'}: {text}")
        if frames:
            print(f"      frames:{frames[:1500]}")
    ld.send("ctrl r vel 0 0 0", "ctrl r squeeze 0", "ctrl r off", "hands option gravity_gloves 1", "pose 0 0 0 0 0 0", "mock_hz 0")
    print(f"{sum(results)}/{len(results)} held")
    return 0


if __name__ == "__main__":
    sys.exit(main())
