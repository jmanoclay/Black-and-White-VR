"""Checks for the menus' headset round of 2026-11-28 (the menu checklist's eleven steps passed; three things to fix).

  tick     The menu's tick heard at the first menu after loading (the save with the menu up, before Continue Game);
           at the pause menu after it, the numbers only (the world's own sounds are as loud). Heard, not only asked
           for: the game's own output is measured (`ui audio_meter`: Windows' process loopback of the game alone,
           peak levels only, nothing recorded) in the 0.6 s after each tick against the 0.6 s before. Needs the game
           launched to that first menu with sound on: --launch does it (the test profile in place; not with
           BWVR_MUTE). `[audio] keep_output_running=0` brings the old silence back (ticks at -90 dBFS).
  hand     Continue Game clicked with the laser: the hand back at the controller at once, not eased in from the
           laser's spot out on the land (it flew off and back). Run first with the fix off (`hands
           menu_hand_at_once 0`), to see that the check catches the eased frames, then on.
  panels   The gesture icons over the left palm and the wrist controls on the back of the left hand: up before the
           pause menu, gone while it is up, back after it closes.

Usage: python tools/validate/menu_fixes.py [--launch] [tick] [hand] [panels]   (all three by default; tick needs --launch)
"""
import os
import re
import sys
import time

import near_hand as nh
import leash_direct as ld
import menu_stress as ms
from near_hand import bwctl

LEFT_PALM_UP = "ctrl l pose 0 0 -90 -0.15 -0.3 0.35"  # (as gesture_panel.py: in front and a little left, the palm up)
LEFT_BACK = "ctrl l pose 90 0 90 -0.05 -0.3 0.3"  # the back of the hand turned up to the eyes, below them (the head down 40)
HEAD_DOWN = "pose 0 -40 0 0 0 0"
TICK_RE = re.compile(r"audio meter: the menu's tick: the game's output peaked at (\d+) .*? in the 600 ms after, (\d+)")
POINTER_RE = re.compile(r"\[\s*([\d.]+)\] pointer: near (\d) blend ([\d.]+)")


def launch():
    """The game launched to its first menu, sound on, the scripted head and controllers."""
    if bwctl.running():
        print("   (already running: not launched)")
        return True
    os.environ["BWVR_START"] = "mock"
    os.environ.pop("BWVR_MUTE", None)
    bwctl.launch()
    t0 = time.time()
    while time.time() - t0 < 90 and bwctl.status().get("device") != "1":  # (by then the log is the new game's)
        time.sleep(0.5)
    while time.time() - t0 < 150:
        if nh.LOG.exists() and "ui: menu text starts" in nh.LOG.read_text(encoding="utf-8", errors="replace"):
            print(f"   the first menu up after {time.time() - t0:.0f} s")
            time.sleep(3)
            return True
        time.sleep(1.0)
    return nh.report(False, "the first menu never came up")


def ticks(label, n=3, judge=True):
    """n ticks 1.6 s apart: how many were heard (the output's peak after the tick at least 1000, and well over the
    peak before it). Only where the game is otherwise quiet: under the world's own sounds (peaks of 8000-10000) the
    peak can't tell a tick apart (judge False: the numbers only)."""
    mark = nh.LOG.stat().st_size
    for _ in range(n):
        ld.send("ui play_tick")
        time.sleep(1.6)
    time.sleep(1.0)
    found = [(int(a), int(b)) for a, b in TICK_RE.findall(ld.tail(mark))]
    heard = sum(1 for after, before in found if after >= 1000 and after > 1.5 * before)
    if not judge:
        print(f"   tick: {label}: peaks after / before {found} (under the world's sounds: not judged)")
        return True
    return nh.report(len(found) == n and heard == n, f"tick: {label}: {heard} of {n} heard (peaks after / before: {found})")


def check_tick():
    ld.send("ui audio_meter 1")
    time.sleep(2.0)
    if "audio meter: listening" not in nh.LOG.read_text(encoding="utf-8", errors="replace"):
        return nh.report(False, "tick: the audio meter didn't start (see the log)")
    up, _ = ms.menu_up()
    if not up:
        return nh.report(False, "tick: not at the first menu (run with --launch)")
    ok = ticks("the first menu after loading")
    bwctl.request("input.req", "key esc\n")  # Continue Game
    time.sleep(6)
    ms.open_menu()
    ticks("the pause menu after Continue Game", judge=False)
    ms.close_menu()
    time.sleep(1.0)
    return ok


def continue_blends(at_once):
    """Continue Game clicked with the laser, the hand's state sampled every 25 ms for 0.7 s after the release: the
    blends seen once the hand is on again."""
    ld.send(f"hands menu_hand_at_once {1 if at_once else 0}")
    if not ms.open_menu():
        return None
    if ms.page() not in ("off", None):
        ms.dm.press(ms.TARGETS["main"][0])
    ms.pose_for("continue")
    p = ms.Plan()
    p.click("continue", 120, 0, 150)
    for k in range(0, 700, 25):
        p.at(p.t + k, "pointerinfo")
    p.t += 800
    mark = nh.LOG.stat().st_size
    clicked = p.run()
    text = ld.tail(mark)
    samples = [(int(n), float(b)) for _, n, b in POINTER_RE.findall(text)]
    return clicked, samples


def check_hand():
    ms.setup()
    ok = True
    for at_once in (False, True):
        r = continue_blends(at_once)
        if r is None:
            return nh.report(False, "hand: the menu didn't open")
        clicked, samples = r
        eased = [b for n, b in samples if n == 1 and 0.0 < b < 1.0]
        on = [b for n, b in samples if n == 1]
        line = f"{len(samples)} samples, the hand on in {len(on)}, eased in {len(eased)} ({', '.join(f'{b:.2f}' for b in eased[:6])})"
        if at_once:
            ok &= nh.report(len(on) >= 5 and not eased, f"hand: after Continue Game, the fix on: {line}")
        else:
            ok &= nh.report(len(eased) >= 2, f"hand: the same with the fix off (the check sees the easing): {line}")
        time.sleep(1.0)
    ld.send("hands menu_hand_at_once 1")
    return ok


def gesture_up():
    mark = nh.LOG.stat().st_size
    ld.send("ui gesture_state")
    time.sleep(0.5)
    m = re.search(r"ui: gesture panel (\w+)", ld.tail(mark))
    return m.group(1) if m else "?"


def wrist_shown():
    mark = nh.LOG.stat().st_size
    ld.send("hands wrist_log 1")
    time.sleep(0.5)
    shown = "hands: wrist: button" in ld.tail(mark)
    ld.send("hands wrist_log 0")
    return shown


def check_panels():
    ms.setup()
    if ms.menu_up()[0]:
        ms.close_menu()
        time.sleep(1.0)
    ok = True
    for name, pose, probe, want in (("the gesture icons", LEFT_PALM_UP, gesture_up, "up"), ("the wrist controls", LEFT_BACK, wrist_shown, True)):
        ld.send(HEAD_DOWN if probe is wrist_shown else "pose 0 0 0 0 0 0", pose)
        time.sleep(1.0)
        before = probe()
        bwctl.request("input.req", "key esc\n")
        time.sleep(2.5)
        menu = ms.menu_up()[0]
        under = probe()
        ms.close_menu()
        time.sleep(1.5)
        after = probe()
        ok &= nh.report(before == want and menu and under != want and after == want,
                        f"panels: {name}: before the menu {before}, under it {under} (menu up {menu}), after {after}")
    ld.send("ctrl l off", "pose 0 0 0 0 0 0")
    return ok


def main(argv):
    do_launch = "--launch" in argv
    names = [a for a in argv if not a.startswith("--")] or (["tick", "hand", "panels"] if do_launch else ["hand", "panels"])
    if do_launch and not launch():
        return 1
    results = []
    if "tick" in names:
        results.append(check_tick())
    if "hand" in names:
        results.append(check_hand())
    if "panels" in names:
        results.append(check_panels())
    if ms.menu_up()[0]:
        ms.close_menu()
    print(f"{sum(results)} of {len(results)} checks passed")
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
