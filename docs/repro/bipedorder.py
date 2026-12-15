"""FreedSkeletonLookup: six male Whiterun guards with an iron sword at the hip are disabled and enabled again `cycles`
times in the Bannered Mare, with the test plugin's flag file created just before each Disable.

Needs XPMSSE, Recoiling Buns 1.4.0 (it holds each nearby actor's NPC Pelvis) and the test plugin (biped_gate.cpp: it holds the
collector's equipment queue until the guards' skeletons are freed). The player first equips and unequips the sword
three times in third and in first person: the lookup on an intact skeleton, which the fix must leave alone.

I ran it as: npcs=6 cycles=10.

Without the fix the game crashes every time: at SkyrimSE.exe+0E1868D, or at an address in no module with
+0E18693 next on the stack. With it, CrashFixCompendium.log records
"[FreedSkeletonLookup] a weapon's branch outlived its skeleton and now ends at 'NPC Pelvis [Pelv]': ..." (logged at
1, 10, 100, ...) and the run finishes cleanly. Without Recoiling Buns it never crashes.
"""
import time

GUARD, SWORD, ROOM = "0x099CE5", "0x00012EB7", "WhiterunBanneredMare"
FLAG = "My Games/Skyrim Special Edition/SKSE/0E1868D-arm.flag"   # under Documents


def loaded(r):
    return g.call("ObjectReference", "Is3DLoaded", on=r) is True


def bipedorder(p):
    n, cycles = int(p.get("npcs", 6)), int(p.get("cycles", 10))
    g.goto(ROOM)
    guards = [g.spawn(GUARD) for _ in range(n)]
    for r in guards:
        g.call("ObjectReference", "AddItem", {"form": SWORD}, 1, True, on=r)
        g.call("Actor", "EquipItem", {"form": SWORD}, False, True, on=r)

    g.call("ObjectReference", "AddItem", {"form": SWORD}, 1, True, on="0x14")
    for camera in ("ForceThirdPerson", "ForceFirstPerson"):
        g.call("Game", camera)
        for _ in range(3):
            g.call("Actor", "EquipItem", {"form": SWORD}, False, True, on="0x14")
            g.call("Actor", "UnequipItem", {"form": SWORD}, False, True, on="0x14")
    g.call("Game", "ForceThirdPerson")

    for k in range(cycles):
        g.until("guards loaded", lambda: all(loaded(r) for r in guards), 15, 0.5)
        time.sleep(1)                      # one Recoiling Buns scan after the 3D is back
        documents(FLAG).write_text("gate")  # the test plugin holds the equipment queue from now on
        time.sleep(0.3)
        for r in guards:
            g.call("ObjectReference", "Disable", False, on=r)
        time.sleep(2)
        for i, r in enumerate(guards):
            g.call("ObjectReference", "Enable", False, on=r)
            g.call("ObjectReference", "MoveTo", {"form": "0x14"}, 200.0, (i - (n - 1) / 2) * 70.0, 0.0, True, on=r)
        check(f"cycle {k + 1}", g.running(), "the game still runs")
