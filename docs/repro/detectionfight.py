"""DetectionListener: a bandit, a draugr and a wolf fight each other next to the player, so their detection reactions
start combat.

Moves to an empty beach, gives the player 2000 health and an iron sword, places the three actors, starts combat between
them (each one with the next as its target), draws the weapon and swings three times, then waits up to 90 seconds until
at most one of them is alive or none is in combat, and removes them.

Run it with the test plugin detection_force.cpp installed: it moves the listener list during the standard listener's
call, which is what a push into a full list does. Without the fix, the game crashes at the first forced move on a list
with two or more entries. With the fix, it never crashes, and CrashFixCompendium.log records
"[DetectionListener] the list changed during a listener call" for the forced moves, and for the listeners the fight
adds by itself (most likely the combat groups' own).

I ran it with the defaults.
"""
import time

BEACH = (60000, 104400, -13955)          # an empty north-coast beach in Tamriel 14,25
FOES = ("EncBandit01Melee1HNordM", "EncDraugr01Melee1HHeadM09", "EncWolf")   # Skyrim.esm 01BCD8 / 055944 / 023ABE


def detectionfight(p):
    g.travel(g.con("cow Tamriel 14 25"))
    for axis, v in zip("xyz", BEACH):
        g.console(f"player.setpos {axis} {v}")
    time.sleep(3)
    g.console("player.setav health 2000")
    g.call("ObjectReference", "AddItem", {"form": "IronSword"}, 1, True, on="0x14")
    g.call("Actor", "EquipItem", {"form": "IronSword"}, False, True, on="0x14")
    foes = [g.spawn(f) for f in p.get("foes", FOES)]
    for a, b in zip(foes, foes[1:] + foes[:1]):
        g.call("Actor", "StartCombat", {"form": b}, on=a)
    g.call("Actor", "DrawWeapon", on="0x14")
    time.sleep(2)
    for _ in range(3):
        g.tool("input", action="tap", device="keyboard", key="mouseLeft", durationMs=120)
        time.sleep(1)

    def over():
        alive = [f for f in foes if not g.call("Actor", "IsDead", on=f)]
        return len(alive) <= 1 or not any(g.call("Actor", "IsInCombat", on=f) for f in alive)

    g.until("fight over", over, 90, 3)
    for f in foes:
        if not g.call("Actor", "IsDead", on=f):
            g.call("Actor", "StopCombat", on=f)
            g.call("Actor", "SetRestrained", True, on=f)
    time.sleep(2)
    for f in foes:
        g.call("ObjectReference", "Disable", False, on=f)
        g.call("ObjectReference", "Delete", on=f)
