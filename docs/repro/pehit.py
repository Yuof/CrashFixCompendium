"""PackFreedObject: make Papyrus Extender's queued OnProjectileHit pack a reference the game has freed.

Needs the test plugin (pehit_hold.cpp) and a script registered for Papyrus Extender's OnProjectileHit on the player
(Dynamic Things Alternative registers one by default). In Riverwood at noon, with god mode on, each cycle places a
RockPileL01 (0x226BA) with the console, so no script refers to it. It steps the player back, turns the player onto the
rock and makes the player cast Firebolt (0x12FD0) along that line until the bolt hits the rock. The test plugin then
keeps Papyrus Extender's tasks back, hands the rock to the game's garbage collector and lets the tasks run once the
rock is freed.

Without the fix, the game crashes when the first kept task packs the rock. With the fix, CrashFixCompendium.log names
the freed object and the DLL that handed it over. ammo=<id> makes the player fire that arrow from a Hunting Bow
(0x13985) instead: Papyrus Extender then queues OnWeaponHit beside OnProjectileHit, a second task that packs the same
rock.

I ran it as: cycles=3 volleys=30 gap=300 dist=700, and again with ammo=0x1397D (Iron Arrow)
"""
import math
import re
import time
from pathlib import Path

DOCS = Path.home() / "Documents" / "My Games" / "Skyrim Special Edition" / "SKSE"


def pehit(p):
    cycles, volleys, gap, dist = int(p.get("cycles", 3)), int(p.get("volleys", 30)), int(p.get("gap", 300)), float(p.get("dist", 700))
    ammo, bow, spell = p.get("ammo"), "0x13985", "0x12FD0"
    probe = DOCS / "PEHitHoldProbe.log"
    def lines():   # this launch's part of the test plugin's log
        t = probe.read_text("utf-8", "replace") if probe.exists() else ""
        return t[t.rfind("##### launch"):].splitlines()
    g.goto("Riverwood"); g.ask("set gamehour to 12"); g.console("tgm"); time.sleep(3)
    x, y, z = g.scene()["position"]
    beyond = g.call("ObjectReference", "PlaceAtMe", {"form": "0x3B"}, 1, False, False, on="0x14")["formId"]
    shot = ({"tool": "papyrus", "args": {"action": "call", "script": "Weapon", "function": "Fire", "self": {"form": bow},
                                         "args": [{"form": "0x14"}, {"form": ammo}]}} if ammo else
            {"tool": "papyrus", "args": {"action": "call", "script": "Spell", "function": "Cast", "self": {"form": spell},
                                         "args": [{"form": "0x14"}, {"form": beyond}]}})

    for c in range(cycles):
        # the rock where the player stands, the player dist units back
        g.call("ObjectReference", "SetPosition", x, y, z, on="0x14"); time.sleep(1)
        g.console("player.placeatme 226BA 1"); time.sleep(1)
        rock = [r for r in g.tool("inspect", kind="refs", radius=400, model="rockpile", limit=50)["refs"]
                if int(str(r["base"]["formId"]), 16) == 0x226BA and int(str(r["formId"]), 16) >> 24 == 0xFF][-1]
        g.call("ObjectReference", "SetPosition", x, y - dist, z + 50, on="0x14"); time.sleep(2)
        # Spell.Cast and Weapon.Fire shoot along the player's facing: turn the player onto the rock's middle from the
        # hand, and put the aim marker 40 % of the way past it
        rx, ry, rz = rock["position"]
        px, py, pz = g.scene()["position"]
        dx, dy, dz = rx - px, ry - py, rz + 30 - (pz + 110)
        g.call("ObjectReference", "SetPosition", rx + 0.4 * dx, ry + 0.4 * dy, rz + 30 + 0.4 * dz, on=beyond)
        g.call("ObjectReference", "SetAngle", -math.degrees(math.atan2(dz, math.hypot(dx, dy))), 0.0,
               math.degrees(math.atan2(dx, dy)), on="0x14")
        time.sleep(0.5)
        opened = sum(" opened: " in l for l in lines())
        for v in range(volleys):   # until the test plugin reports the hit on the rock
            g.tool("scenario", timeout=30, continueOnError=True, steps=[shot, {"wait": gap}])
            if sum(" opened: " in l for l in lines()) > opened:
                break
        t0 = time.time()
        while sum(" closed: " in l for l in lines()) <= c and g.running() and time.time() - t0 < 60:
            time.sleep(0.5)    # the kept tasks run when the rock is freed, or after 2 s
        time.sleep(3)
        if not g.running():
            check("no crash", False, "the game crashed when the kept tasks ran")

    win = [l for l in lines() if l.startswith("window")]
    check("rock hit", any(" opened: " in l for l in win), f"{sum(' opened: ' in l for l in win)} window(s)")
    held = [int(n) for n in re.findall(r" opened: .*held so far (\d+) po3", "\n".join(win))]
    check("projectile hit queued", held and all(n >= 2 for n in held), f"Papyrus Extender tasks kept at each hit {held}")
    log = (DOCS / "CrashFixCompendium.log").read_text("utf-8", "replace")
    caught = [l for l in log.splitlines() if "[PackFreedObject]" in l and "handed to Papyrus from" in l]
    check("freed object caught", bool(caught), " | ".join(caught[-3:]) or "no [PackFreedObject] line")
    g.call("ObjectReference", "Delete", on=beyond)
