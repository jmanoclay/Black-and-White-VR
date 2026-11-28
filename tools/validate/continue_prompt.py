"""The "trigger - continue" prompt only under a line that waits for a click (2026-11-27).

The flat game shows its own click icon only under a line "kept longer" (HelpSystem +0x57C); any other line goes by
itself once its voice is done, and a click does nothing to it. On the test profile with the player's save in slot 20,
the load shows the tip "Click the Action Button to Leash Creature.", an ordinary line:
- it is up 3 s with no prompt (before, every such line had one);
- marked kept until clicked (`ui continue_force`, as a script's line in mode 1 is), the prompt shows;
- the trigger then continues it: the game lets the line go (kept no more) and the prompt goes.

Run right after a boot that starts in VR, so the tip is still up:
  BWVR_MUTE=1 BWVR_START=mock python tools/harness/bwctl.py boot
  python tools/validate/continue_prompt.py
"""
import re
import sys
import time

import near_hand as nh
import leash_direct as ld
from near_hand import bwctl


def state():
    m = nh.LOG.stat().st_size
    ld.send("ui continue_state")
    time.sleep(0.6)
    found = re.search(r"ui: the line: mode (\d+), waits for a click (\d), its voice done (\d), .*the prompt (\d)", ld.tail(m))
    return tuple(int(found.group(i)) for i in range(1, 5)) if found else None


def main():
    results = []
    text = ld.tail(0)
    tip = re.search(r"ui: a caption up 3 s: the game's line mode (\d) \((.*?)\).*\((the prompt|no prompt)\)", text)
    results.append(nh.report(bool(tip) and tip.group(3) == "no prompt",
                             f"the load's tip, an ordinary line: {tip.group(0)[4:] if tip else 'not seen (run right after a VR boot)'}"))
    ld.send("ui continue_force")
    time.sleep(4.5)
    s = state()
    results.append(nh.report(bool(s) and s[1] == 1 and s[3] == 1, f"kept until clicked: the prompt shows (mode, waits, voice done, prompt: {s})"))
    mark = nh.LOG.stat().st_size
    ld.send("base level", "hands near 1", "ctrl r pose 0 -30 0 0.2 -0.3 0.3", "ctrl r trigger 0")
    time.sleep(1)
    bwctl.stereo("ctrl r trigger 1", "after 150 ctrl r trigger 0")
    time.sleep(2)
    s = state()
    went = "the trigger continues" in ld.tail(mark)
    results.append(nh.report(went and bool(s) and s[1] == 0 and s[3] == 0, f"the trigger continues it: the game lets it go, no prompt ({s})"))
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
