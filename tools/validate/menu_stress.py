"""Stress test of the game's menus clicked with the laser (Beta gate, item 3: "menus reliable").

Every click is a press and release of the mock controller's trigger with the laser on a button, timed in the
game itself (stereo.req "after <ms> <command>": requests are read only every 10 frames). What the game made
of each one comes from the mod's log: "hands: trigger pulled ... ui 1" (the trigger pressed on a menu), then
SetupBox::DrawAll's own view of it, "menu: down at ... on <control>" and "menu: up ...: clicked <control>"
(or "not a click"), or "menu: a press and release in one frame ...". A click passes when the game clicked the
control aimed at.

Scenarios (each can be run alone: python tools/validate/menu_stress.py <name> ...):
  tabs_slow, tabs_normal, tabs_fast, tabs_very_fast  the pause menu's tabs (VR Options, Developer), alternately,
                                                     the laser moving between them, at four speeds
  four_tabs        Main Menu, Statistics, VR Options, Developer in turn
  same_fast        one button (the Developer page's miracle picker) clicked fast, again and again
  random           random tabs, presses of 20-300 ms, gaps of 50-600 ms
  head_sway        the head swaying 6 degrees either way, and turned and tilted, while clicking
  hand_jitter      the controller shaking (half a degree, every frame) while clicking
  sweep            the laser swept onto the button, pressed as it arrives, let go while still moving on it
  busy             the game slowed to 25 and to 9 frames a second while clicking
  focus            the window's focus lost, clicks, focus back, clicks; and lost in the middle of a press
  open_close       the menu opened (Esc) and closed with Continue Game, ten times, clicked 0.3-1.5 s after it opens
  pages            the Developer page's Next and Previous, and the VR Options page's checkbox there and back

Boot first (the test profile; BWVR_MUTE=1 python tools/harness/bwctl.py boot). The pause menu's settings are
saved to bwvr.ini when its pages are left: the file is copied aside before and put back after.
Usage: python tools/validate/menu_stress.py [scenario ...] [--repeat N]
"""
import math
import random
import re
import shutil
import sys
import time

import near_hand as nh
import leash_direct as ld
import debug_menu as dm
from near_hand import bwctl

# The buttons' middles in the 1920x1080 layout (the pause menu's box at 560, 240; `ui menu_dump`).
TARGETS = {
    "main": ((640, 270), 2300), "stats": ((804, 270), 2301),
    # (Statistics opens a box of its own, with its own tabs: Main Menu (back to the pause menu) at 570-700 as the
    # pause menu's at 570-726, Player Stats 2301, Creature Stats 2302, Town Stats 2303, Miracle Statistics 2304, Tech Stats 2305.)
    # (Options, 960 660 on the pause menu's main page, opens the game's options box: its tabs where the pause menu's are,
    # Main Menu 2300, Options 2301, Players 2302, Advanced 2303, Controls 2304, and Back (122) at the bottom left; its
    # sliders and Quit Black & White (123, bottom right) aren't clicked.)
    "options_button": ((960, 660), 3), "opt_options": ((804, 270), 2301), "opt_players": ((960, 270), 2302),
    "opt_advanced": ((1116, 270), 2303), "opt_controls": ((1272, 270), 2304), "opt_back": ((610, 790), 122),
    "creature_stats": ((895, 270), 2302), "town_stats": ((1025, 270), 2303), "miracle_stats": ((1155, 270), 2304), "tech_stats": ((1285, 270), 2305), "options": ((960, 270), 2302), "developer": ((1116, 270), 2303),
    "continue": ((960, 420), 0), "picker": ((820, 372), 19456), "next": ((950, 808), 19537), "previous": ((720, 808), 19536),
    "back": ((1190, 808), 19538),
}
HAND = dm.HAND
INI = bwctl.BWVR / "bwvr.ini"
PRESS_RE = re.compile(r"\[\s*([\d.]+)\] hands: trigger pulled: near \d, ui (\d)")
DOWN_RE = re.compile(r"\[\s*([\d.]+)\] menu: down at \((-?\d+), (-?\d+)\).*? on (-?\d+|nothing)")
UP_RE = re.compile(r"\[\s*([\d.]+)\] menu: up at .*?: (clicked (-?\d+)|not a click)")
QUICK_RE = re.compile(r"\[\s*([\d.]+)\] menu: a press and release in one frame at .*? on (-?\d+|nothing).*?: (clicked|not a click)")
OFF_RE = re.compile(r"menu: (down|up) at .* OFF")

POSES = {}


def setup():
    ld.send("enabled 1", "vr mock", "base level", "freeze 0", "hands near 1", "hands always 1", "hands laser 0", "ctrl r a 0",
            "ctrl r trigger 0", "ctrl r squeeze 0", "ctrl l off", "sway 0 2", "pose 0 0 0 0 0 0", "ui screen 1")
    time.sleep(1.0)


def menu_up():
    up, _ = dm.menu()
    return bool(up) and up[0] == up[1], up


def open_menu():
    up, _ = menu_up()
    if not up:
        bwctl.request("input.req", "key esc\n")
        time.sleep(3)
        up, _ = menu_up()
    return up


def pose_for(name):
    """(yaw, pitch) that put the cursor on the button (found once, as debug_menu.aim does)."""
    if name in POSES:
        return POSES[name]
    button = TARGETS[name][0]
    unit = dm.WIDTH / 1920
    tx, ty = button
    for _ in range(6):
        target = ((tx - 960) * unit, -dm.DROP + (540 - ty) * unit, dm.DIST)
        d = [t - p for t, p in zip(target, HAND)]
        yaw = math.degrees(math.atan2(d[0], d[2]))
        pitch = math.degrees(math.atan2(d[1], math.hypot(d[0], d[2])))
        bwctl.stereo(f"ctrl r pose {yaw:.3f} {pitch:.3f} 0 {HAND[0]} {HAND[1]} {HAND[2]}")
        time.sleep(0.8)
        land, cx, cy = dm.cursor()
        if land == 0 and abs(cx - button[0]) < 4 and abs(cy - button[1]) < 4:
            POSES[name] = (yaw, pitch)
            return POSES[name]
        if land == 0:
            tx += button[0] - cx
            ty += button[1] - cy
    raise RuntimeError(f"couldn't aim at {name}")


def pose_line(name, dyaw=0.0, dpitch=0.0):
    yaw, pitch = pose_for(name)
    return f"ctrl r pose {yaw + dyaw:.3f} {pitch + dpitch:.3f} 0 {HAND[0]} {HAND[1]} {HAND[2]}"


class Plan:
    """A timed sequence of commands, sent as one request; clicks remembered with the control aimed at."""

    def __init__(self):
        self.lines, self.expected, self.t = [], [], 200.0

    def at(self, t, line):
        self.lines.append(f"after {t:.0f} {line}")

    def click(self, name, hold, gap, lead=120.0, dyaw=0.0, dpitch=0.0):
        """Aim at `name` `lead` ms before the press, hold `hold` ms, then wait `gap` ms."""
        self.at(self.t - lead, pose_line(name, dyaw, dpitch))
        self.at(self.t, "ctrl r trigger 1")
        self.at(self.t + hold, "ctrl r trigger 0")
        self.expected.append(TARGETS[name][1])
        self.t += hold + gap

    def run(self):
        mark = nh.LOG.stat().st_size
        self.lines.sort(key=lambda l: float(l.split()[1]))
        bwctl.stereo(*self.lines)
        time.sleep(self.t / 1000.0 + 1.6)
        return outcome(ld.tail(mark), self.expected)


def outcome(text, expected):
    """What the game made of the clicks: (presses on the menu, presses off it, clicked ids, misses, problems)."""
    presses = [m for m in PRESS_RE.finditer(text)]
    on_menu = sum(1 for m in presses if m.group(2) == "1")
    clicked, misses = [], []
    events = []
    for m in DOWN_RE.finditer(text):
        events.append((float(m.group(1)), "down", m))
    for m in UP_RE.finditer(text):
        events.append((float(m.group(1)), "up", m))
    for m in QUICK_RE.finditer(text):
        events.append((float(m.group(1)), "quick", m))
    events.sort(key=lambda e: (e[0], e[1] != "down"))
    for _, kind, m in events:
        if kind == "up":
            if m.group(3) is not None:
                clicked.append(int(m.group(3)))
            else:
                misses.append(m.group(0))
        elif kind == "quick":
            if m.group(3) == "clicked":
                clicked.append(int(m.group(2)) if m.group(2) != "nothing" else -1)
            else:
                misses.append(m.group(0))
    off = len(OFF_RE.findall(text))
    return {"presses": len(presses), "on_menu": on_menu, "clicked": clicked, "misses": misses, "off": off, "expected": expected,
            "ok": clicked == expected and on_menu == len(expected)}


def report(name, r):
    n = len(r["expected"])
    good = sum(1 for a, b in zip(r["clicked"], r["expected"]) if a == b) if len(r["clicked"]) == n else None
    text = (f"{name}: {n} clicks sent, {r['on_menu']} pressed on the menu ({r['presses'] - r['on_menu']} off it), "
            f"{len(r['clicked'])} taken by the game{'' if good is None else f' ({good} on the control aimed at)'}, "
            f"{len(r['misses'])} not; cursor off the laser {r['off']} times")
    nh.report(r["ok"], text)
    if not r["ok"]:
        print(f"      expected {r['expected']}")
        print(f"      clicked  {r['clicked']}")
        for m in r["misses"][:6]:
            print("      " + m[:220])
    return r["ok"]


def page():
    up, _ = dm.menu()
    return up[2] if up else None


def tabs(name, n, hold, gap, lead):
    if page() != "options":
        dm.press(TARGETS["options"][0])
    p = Plan()
    for i in range(n):
        p.click("developer" if i % 2 == 0 else "options", hold, gap, lead)
    r = p.run()
    ok = report(name, r)
    final = page()
    return nh.report(ok and final == "options", f"{name}: the page shown at the end is VR Options ({final})") and ok


def s_tabs_slow():
    return tabs("tabs_slow", 10, 300, 700, 300)


def s_tabs_normal():
    return tabs("tabs_normal", 20, 120, 280, 150)


def s_tabs_fast():
    return tabs("tabs_fast", 20, 60, 140, 80)


def s_tabs_very_fast():
    return tabs("tabs_very_fast", 20, 30, 90, 50)


def s_four_tabs():
    """The pause menu's four tabs, and the statistics box (Statistics) with its own tabs and its way back."""
    p = Plan()
    for i in range(3):
        for name in ("main", "options", "developer", "stats", "creature_stats", "town_stats", "miracle_stats", "tech_stats", "main"):
            p.click(name, 100, 450, 150)
    p.click("options", 100, 400, 150)
    ok = report("four_tabs (and the statistics box's tabs)", p.run())
    final = page()
    return nh.report(ok and final == "options", f"four_tabs: the pause menu's VR Options page at the end ({final})") and ok


def s_same_fast():
    if page() != "developer":
        dm.press(TARGETS["developer"][0])
    mark = nh.LOG.stat().st_size
    p = Plan()
    for i in range(20):
        p.click("picker", 50, 100, 80)
    r = p.run()
    steps = len(re.findall(r"debug menu: miracle \d+", ld.tail(mark)))
    ok = report("same_fast", r)
    return nh.report(ok and steps == 20, f"same_fast: the picker stepped {steps} times") and ok


def s_random():
    rnd = random.Random(1127)
    p = Plan()
    prev_gap = 400.0
    for i in range(30):
        hold, gap = rnd.uniform(20, 300), rnd.uniform(50, 600)
        # (The laser moves to the next button after the last release: within the gap before this press.)
        p.click(rnd.choice(("options", "developer")), hold, gap, rnd.uniform(30, min(250, prev_gap - 15)))
        prev_gap = gap
    return report("random", p.run())


def s_head_sway():
    ok = True
    ld.send("sway 6 1.3")
    p = Plan()
    for i in range(16):
        p.click("developer" if i % 2 == 0 else "options", 120, 300, 150)
    ok &= report("head_sway (swaying 6 degrees)", p.run())
    ld.send("sway 0 2", "pose 25 -15 8 0 0 0")  # (turned, looking down, tilted: under the 40 degrees that moves the panel)
    time.sleep(0.5)
    p = Plan()
    for i in range(10):
        p.click("developer" if i % 2 == 0 else "options", 120, 300, 150)
    ok &= report("head_sway (turned 25, down 15, tilted 8)", p.run())
    ld.send("pose 0 0 0 0 0 0")
    time.sleep(0.5)
    return ok


def s_hand_jitter():
    rnd = random.Random(42)
    p = Plan()
    for i in range(16):
        name = "developer" if i % 2 == 0 else "options"
        # (From the aim to the release, every 15 ms the aim shaken by up to half a degree about the button.)
        k = -150.0
        while k <= 150:
            p.at(p.t + k, pose_line(name, rnd.uniform(-0.5, 0.5), rnd.uniform(-0.5, 0.5)))
            k += 15
        p.at(p.t, "ctrl r trigger 1")
        p.at(p.t + 150, "ctrl r trigger 0")
        p.expected.append(TARGETS[name][1])
        p.t += 150 + 250
    return report("hand_jitter", p.run())


def s_sweep():
    p = Plan()
    for i in range(12):
        name = "developer" if i % 2 == 0 else "options"
        other = "options" if name == "developer" else "developer"
        # (From the other tab, in five steps over 60 ms, pressed 0-40 ms after arriving, let go while drifting 0.6 degrees.)
        y0, p0 = pose_for(other)
        y1, p1 = pose_for(name)
        for k in range(1, 6):
            f = k / 5
            p.at(p.t - 60 + k * 12, f"ctrl r pose {y0 + (y1 - y0) * f:.3f} {p0 + (p1 - p0) * f:.3f} 0 {HAND[0]} {HAND[1]} {HAND[2]}")
        press = p.t + (i % 3) * 20
        p.at(press, "ctrl r trigger 1")
        for k in range(1, 4):
            p.at(press + k * 30, f"ctrl r pose {y1 + 0.2 * k:.3f} {p1 + 0.1 * k:.3f} 0 {HAND[0]} {HAND[1]} {HAND[2]}")
        p.at(press + 100, "ctrl r trigger 0")
        p.expected.append(TARGETS[name][1])
        p.t = press + 100 + 400
    return report("sweep", p.run())


def s_busy():
    ok = True
    ld.send("stall 40 9")
    time.sleep(0.5)
    p = Plan()
    for i in range(14):
        p.click("developer" if i % 2 == 0 else "options", 120, 300, 150)
    ok &= report("busy (25 frames a second)", p.run())
    ld.send("stall 100 9")
    time.sleep(0.5)
    p = Plan()
    for i in range(10):
        p.click("developer" if i % 2 == 0 else "options", 150, 400, 250)
    ok &= report("busy (9 frames a second)", p.run())
    ld.send("stall 0 0")
    time.sleep(1.0)
    return ok


def s_focus():
    ok = True
    p = Plan()
    p.at(50, "input focus 0")
    for i in range(8):
        p.click("developer" if i % 2 == 0 else "options", 120, 300, 150)
    ok &= report("focus (lost)", p.run())
    p = Plan()
    p.at(50, "input focus 1")
    for i in range(8):
        p.click("developer" if i % 2 == 0 else "options", 120, 300, 150)
    ok &= report("focus (back)", p.run())
    # Lost in the middle of a press, and back before the release: that one may be lost; the next ones must not.
    p = Plan()
    p.at(p.t - 150, pose_line("developer"))
    p.at(p.t, "ctrl r trigger 1")
    p.at(p.t + 60, "input focus 0")
    p.at(p.t + 120, "input focus 1")
    p.at(p.t + 200, "ctrl r trigger 0")
    p.t += 600
    for i in range(6):
        p.click("options" if i % 2 == 0 else "developer", 120, 300, 150)
    r = p.run()
    first = "clicked" if r["clicked"][:1] == [TARGETS["developer"][1]] and len(r["clicked"]) == 7 else "lost"
    if first == "clicked":
        r["clicked"] = r["clicked"][1:]
    r["on_menu"] -= 1
    r["misses"] = [m for m in r["misses"] if "2303" not in m][:]
    r["ok"] = r["clicked"] == r["expected"] and r["on_menu"] == len(r["expected"])
    ok &= report(f"focus (lost and back in the middle of a press, that one {first}; the six clicks after it)", r)
    return ok


def s_open_close():
    ok = True
    delays = [0.3, 0.5, 0.8, 1.0, 1.5] * 2
    closed, opened = 0, 0
    for d in delays:
        up = open_menu()
        opened += up
        if not up:
            print(f"      the menu didn't open")
            continue
        # Closed, then opened again by Esc, and Continue Game clicked `d` s later.
        close_menu()
        if menu_up()[0]:
            print("      Continue Game didn't close it")
            ok = False
            continue
        p = Plan()
        p.at(100, "input key esc")
        p.t = 100 + d * 1000
        p.click("continue", 120, 800, 150)
        r = p.run()
        if not menu_up()[0]:
            closed += 1
        else:
            print(f"      clicked {d:.1f} s after Esc: still open ({r['clicked']}, {r['misses'][:1]})")
    return nh.report(closed == len(delays) and ok, f"open_close: Continue Game clicked 0.3-1.5 s after Esc closed the menu {closed} of {len(delays)} times")


def s_grip():
    """The grip squeezed (Index grips sense force: a firm hold can be past it) while clicking with the trigger; and
    the grip alone pressed and let go of on a tab (it isn't the menus' button)."""
    ok = True
    p = Plan()
    p.at(50, "ctrl r squeeze 1")
    for i in range(10):
        p.click("developer" if i % 2 == 0 else "options", 120, 300, 150)
    p.at(p.t, "ctrl r squeeze 0")
    ok &= report("grip (squeezed throughout)", p.run())
    p = Plan()
    for i in range(6):
        name = "developer" if i % 2 == 0 else "options"
        p.at(p.t - 150, pose_line(name))
        p.at(p.t, "ctrl r squeeze 1")
        p.at(p.t + 150, "ctrl r squeeze 0")
        p.t += 450
    r = p.run()
    ok &= nh.report(not r["clicked"], f"grip: pressed and let go of on a tab six times: {len(r['clicked'])} clicks (none wanted)")
    p = Plan()
    for i in range(4):
        p.click("developer" if i % 2 == 0 else "options", 120, 300, 150)
    ok &= report("grip: the trigger's clicks after it", p.run())
    return ok


def s_carry():
    """A miracle's bubble held with the grip as the menu is opened (the other hand's A), the grip kept closed: the
    trigger clicks the menu, and the bubble is still held after it, let go of when the grip opens. Then a second
    bubble popped into the hand (the miracle charged): the menu's clicks don't cast it, and it is still there after."""
    ok = True
    bubbles = []
    global CARRY_RUNS
    CARRY_RUNS += 1
    for k in range(2):
        # (Each run's bubbles somewhere new: those of a run before still float where they were let go of.)
        ld.send("pose 0 0 0 0 0 0", f"ctrl r pose 0 0 0 {HAND[0]} {HAND[1]} {HAND[2]}")
        time.sleep(0.5)
        open_menu()
        if page() != "developer":
            dm.press(TARGETS["developer"][0])
        mark = nh.LOG.stat().st_size
        dm.press((1175, 372))  # (Give miracle: the menu closes, the bubble is made in front of the hand)
        time.sleep(1.5)
        x, z = 3150.0 + 30 * k, 3350.0 + 60 * (CARRY_RUNS - 1)
        ld.send("pose 0 -45 0 0 0 0", f"ctrl r pose 0 0 0 {ld.PALM[0]} {ld.PALM[1]} {ld.PALM[2]}")
        ld.place_palm((x, nh.ground_at(x, z) + 3.0, z))
        time.sleep(1.5)
        made = re.search(r"a miracle's bubble, type (\d+) .*?made at \(([-\d.]+), ([-\d.]+)\)", ld.tail(mark))
        if not made:
            return nh.report(False, "carry: no bubble was made")
        bubbles.append((float(made.group(2)), float(made.group(3))))

    def over(b, dy):
        ld.place_palm((b[0], nh.ground_at(b[0], b[1]) + dy, b[1]))
        time.sleep(0.8)

    def menu_clicks(what):
        ld.send("pose 0 0 0 0 0 0", f"ctrl r pose 0 0 0 {HAND[0]} {HAND[1]} {HAND[2]}")
        bwctl.request("input.req", "key esc\n")
        time.sleep(3)
        if not menu_up()[0]:
            return nh.report(False, f"carry: the menu didn't open ({what})")
        p = Plan()
        for i in range(6):
            p.click("developer" if i % 2 == 0 else "options", 120, 300, 150)
        good = report(f"carry ({what})", p.run())
        close_menu()
        time.sleep(1.0)
        return good

    held = False
    for dy in (2.0, 3.0, 1.0, 4.0, 1.5):
        over(bubbles[0], dy)
        ld.send("ctrl r squeeze 1")
        time.sleep(1.2)
        if hand_state() == 4:
            held = True
            break
        ld.send("ctrl r squeeze 0")
        time.sleep(0.8)
    if not held:
        return nh.report(False, f"carry: the bubble couldn't be picked up (state {hand_state()})")
    ok &= menu_clicks("a bubble held with the grip as the menu opened")
    st = hand_state()
    ok &= nh.report(st == 4, f"carry: still held after the menu (state {st})")
    ld.send("ctrl r squeeze 0")
    time.sleep(1.5)
    st = hand_state()
    ok &= nh.report(st != 4, f"carry: let go of when the grip opens (state {st})")
    for dy in (2.0, 3.0, 1.0, 4.0):
        over(bubbles[1], dy)
        bwctl.stereo("ctrl r trigger 1", "after 150 ctrl r trigger 0")
        time.sleep(1.8)
        if hand_state() == 8:
            break
    st = hand_state()
    if st != 8:
        return nh.report(False, f"carry: the second bubble wasn't popped into the hand (state {st})")
    mark = nh.LOG.stat().st_size
    ok &= menu_clicks("a miracle charged in the hand")
    cast = re.findall(r"hands: trigger (with|while) .*", ld.tail(mark))
    st = hand_state()
    ok &= nh.report(st == 8 and not cast, f"carry: the miracle still in the hand after the menu (state {st}), not cast by its clicks ({len(cast)})")
    # (Shaken out of the hand, left and right, so the next run starts with it empty.)
    for attempt in range(3):
        p = Plan()
        for k in range(16):
            p.at(p.t + k * 45, f"ctrl r pose 0 0 0 {HAND[0] + (0.25 if k % 2 else -0.25):.2f} {HAND[1]} {HAND[2]}")
        p.t += 16 * 45 + 300
        p.at(p.t, f"ctrl r pose 0 0 0 {HAND[0]} {HAND[1]} {HAND[2]}")
        p.run()
        if hand_state() != 8:
            break
    st = hand_state()
    nh.report(st != 8, f"carry: the miracle shaken out of the hand afterwards (state {st})")
    return ok


CARRY_RUNS = 0


def hand_state():
    m = nh.LOG.stat().st_size
    ld.send("handinfo 1")
    time.sleep(0.5)
    found = re.search(r"handinfo: eye \S+ hand \S+ state (\d+)", ld.tail(m))
    return int(found.group(1)) if found else -1


def close_menu():
    """Continue Game, from the pause menu's main page (on the mod's pages that place is a setting's line)."""
    if page() not in ("off", None):
        dm.press(TARGETS["main"][0])
    p = Plan()
    p.click("continue", 120, 600, 150)
    p.run()


def hover_ticks():
    m = nh.LOG.stat().st_size
    ld.send("ui hover_ticks")
    time.sleep(0.5)
    found = re.findall(r"menu: (\d+) ticks as the laser came onto a button", ld.tail(m))
    return int(found[-1]) if found else -1


def sweep_poses(names, steps):
    """Aims from one button to the next through each one's own aim (yaw and pitch both: the same pitch with the yaw
    turning bends the laser's path down off a row)."""
    out = []
    for a, b in zip(names, names[1:]):
        ya, pa = pose_for(a)
        yb, pb = pose_for(b)
        for k in range(steps):
            f = k / steps
            out.append((ya + (yb - ya) * f, pa + (pb - pa) * f))
    out.append(pose_for(names[-1]))
    return out


def s_hover():
    """The laser swept across the four tabs and back, slowly and quickly: a tick (and a buzz) as it comes onto each
    one, none while it stays on one, none faster than every 60 ms; and with the trigger held, none."""
    if page() != "options":
        dm.press(TARGETS["options"][0])
    ok = True
    tabs4 = ["main", "stats", "options", "developer"]
    for steps, dt, want in ((8, 40, 6), (3, 12, None)):
        bwctl.stereo(pose_line("main"))
        time.sleep(0.6)
        before = hover_ticks()
        mark = nh.LOG.stat().st_size
        p = Plan()
        path = sweep_poses(tabs4, steps) + sweep_poses(tabs4[::-1], steps)[1:]
        for k, (y, pi) in enumerate(path):
            p.at(p.t + k * dt, f"ctrl r pose {y:.3f} {pi:.3f} 0 {HAND[0]} {HAND[1]} {HAND[2]}")
        p.t += len(path) * dt + 200
        p.run()
        n = hover_ticks() - before
        played = len(re.findall(r"menu: the tick \(sound 159", ld.tail(mark)))
        span = len(path) * dt / 2000
        if want is not None:
            ok &= nh.report(n == want, f"hover: across the four tabs and back, {span:.1f} s each way: {n} ticks (wanted {want}; the game's tick "
                                       f"played {played} times)")
        else:
            ok &= nh.report(1 <= n <= want_fast(len(path), dt), f"hover: the same in {span:.2f} s each way: {n} ticks (at most one every 60 ms)")
    before = hover_ticks()
    p = Plan()
    p.at(p.t - 100, pose_line("main"))
    p.at(p.t, "ctrl r trigger 1")
    for k, (y, pi) in enumerate(sweep_poses(tabs4, 4)):
        p.at(p.t + 50 + k * 40, f"ctrl r pose {y:.3f} {pi:.3f} 0 {HAND[0]} {HAND[1]} {HAND[2]}")
    p.at(p.t + 700, pose_line("main"))
    p.at(p.t + 900, "ctrl r trigger 0")
    p.t += 1300
    p.run()
    n = hover_ticks() - before
    ok &= nh.report(n == 0, f"hover: swept with the trigger held: {n} ticks (none wanted)")
    if page() != "options":
        dm.press(TARGETS["options"][0])
    return ok


def want_fast(n, dt):
    return int(n * dt / 60) + 1


def s_options_box():
    """The pause menu's Options button: the game's options box, its five tabs clicked through twice at two speeds, and
    its Back (the pause menu again)."""
    if page() not in ("off", None):
        dm.press(TARGETS["main"][0])
    p = Plan()
    p.click("options_button", 120, 900, 150)
    r = p.run()
    ok = report("options_box: Options", r)
    if not ok:
        return False
    p = Plan()
    for hold, gap in ((150, 450), (60, 160)):
        for name in ("opt_options", "opt_players", "opt_advanced", "opt_controls", "opt_options"):
            p.click(name, hold, gap, min(150, gap - 20))
    ok &= report("options_box: its tabs", p.run())
    p = Plan()
    p.click("opt_back", 120, 900, 150)
    ok &= report("options_box: Back", p.run())
    up, state = menu_up()
    ok &= nh.report(up and state[2] == "off", f"options_box: the pause menu's main page again ({state})")
    return ok


def s_pages():
    if page() != "developer":
        dm.press(TARGETS["developer"][0])
    p = Plan()
    for i in range(6):
        p.click("next", 100, 400, 150)
        p.click("previous", 100, 400, 150)
    r = p.run()
    return report("pages (Next, Previous)", r) and nh.report(dm.menu()[0][3] == "1", f"pages: back on page 1 ({dm.menu()[0][3]})")


SCENARIOS = {n[2:]: f for n, f in globals().items() if n.startswith("s_")}


def main(argv):
    repeat = 1
    if "--repeat" in argv:
        i = argv.index("--repeat")
        repeat = int(argv[i + 1])
        argv = argv[:i] + argv[i + 2:]
    names = argv or list(SCENARIOS)
    backup = INI.with_name("bwvr.ini.menu_stress")
    shutil.copy2(INI, backup)
    results = []
    try:
        setup()
        if not open_menu():
            return nh.report(False, "the pause menu didn't open") and 1
        for name in ("options", "developer", "main", "stats", "continue", "creature_stats", "town_stats", "miracle_stats", "tech_stats"):
            pose_for(name)
        if page() != "developer":
            dm.press(TARGETS["developer"][0])
        for name in ("picker", "next", "previous"):
            pose_for(name)
        mark = nh.LOG.stat().st_size
        ld.send("ui menu_input_reset")
        for k in range(repeat):
            for name in names:
                open_menu()
                results.append(SCENARIOS[name]())
        ld.send("ui menu_input")
        time.sleep(0.5)
        tot = re.findall(r"menu: input: .*", ld.tail(mark))
        if tot:
            print("   " + tot[-1][:200])
    finally:
        ld.send("ctrl r trigger 0", "stall 0 0", "sway 0 2", "pose 0 0 0 0 0 0")
        time.sleep(0.5)
        # The menu closed at the end (Continue Game, else Esc): left open, a test run after this one in the same game
        # found the hand put away (2026-11-28).
        try:
            if menu_up()[0]:
                close_menu()
                time.sleep(1.0)
            if menu_up()[0]:
                bwctl.request("input.req", "key esc\n")
                time.sleep(1.5)
            print(f"   the menu {'still open' if menu_up()[0] else 'closed'} at the end")
        except Exception as e:  # (a failed close mustn't keep bwvr.ini from being put back)
            print(f"   the menu not closed at the end: {e}")
        shutil.copy2(backup, INI)
        backup.unlink()
    print(f"{sum(results)} of {len(results)} scenarios passed")
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
