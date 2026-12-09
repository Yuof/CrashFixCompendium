"""UnequipWalk: two teams of Storm Mages fight while team B's outfits alternate and UnequipAll runs every `every` s
(mode=unequipall), or while team B alternates outfits and two body armor pieces (mode=armorswap: needs Skyrim Outfit
System SE Revived, whose equip-conflict check unequips the worn body armor from inside the walk on every armor equip).

Needs The New Gentleman installed. Equipping a male mage's robes makes The New Gentleman add and equip its cover item
after the robes in his inventory list. UnequipAll walks the worn items and saves the cover's list node as its next
node before unequipping the robes. Unequipping the robes makes The New Gentleman remove the cover item and free that
node.

I ran it as: cycles=2 secs=40 every=2, once per mode.

Without the fix the game crashes within about two minutes: at SkyrimSE.exe+0231AF8 or +0231AE5 (mode=unequipall),
or at +0231AF8, +0CC90CF or +015F0D8, or it freezes (mode=armorswap). With it, CrashFixCompendium.log records
"[UnequipWalk] skipped a removed entry on ..." (logged at 1, 10, 100, ...) and the run finishes cleanly.
"""
import time

STORM_MAGE, PLAYER_FACTION = "0xE0FCC", "0xDB1"
OUTFITS = ("0x1093AF", "0x1093B0")  # WarlockOutfitSimple, WarlockOutfitWithHood
CUIRASSES = ("0x12E49", "0x896A3")  # Iron Armor, Elven Armor


def unequipwalk(p):
    c.stage(); c.reset_player(); g.console("tgm")
    if "ON" in g.ask("tdetect").upper():
        g.ask("tdetect")  # AI detection off so the mages fight each other, not the player
    per, secs, every = int(p.get("per", 3)), float(p.get("secs", 40)), float(p.get("every", 2))
    armorswap = p.get("mode", "unequipall") == "armorswap"
    step = 0
    for i in range(1, int(p.get("cycles", 2)) + 1):
        a = [c.spawn(STORM_MAGE, dist=900 + 150 * k, pin=False, health=3000.0) for k in range(per)]
        b = [c.spawn(STORM_MAGE, dist=1300 + 150 * k, pin=False, health=3000.0) for k in range(per)]
        try:
            for f in b:
                g.call("Actor", "RemoveFromAllFactions", on=f)
                g.call("Actor", "AddToFaction", {"form": PLAYER_FACTION}, on=f)
            for f in a + b:
                g.call("Actor", "SetActorValue", "Aggression", 2.0, on=f)
            g.until("3D loaded", lambda: all(g.call("ObjectReference", "Is3DLoaded", on=f) is True for f in a + b), 30, 0.5)
            t0 = time.time()
            while sum(1 for f in a + b if g.call("Actor", "IsInCombat", on=f) is True) < 2 and time.time() - t0 < 30:
                for x, y in zip(a, b):
                    g.call("Actor", "StartCombat", {"form": y}, on=x)
                    g.call("Actor", "StartCombat", {"form": x}, on=y)
                time.sleep(1)
            t0 = time.time()
            while time.time() - t0 < secs:
                t1 = time.time()
                while time.time() - t1 < 10:
                    step += 1
                    outfit = OUTFITS[step % 2]
                    for f in b:
                        g.call("Actor", "SetOutfit", {"form": outfit}, False, on=f)
                        if armorswap:  # each equip unequips the worn body armor inside Outfit System's walk
                            cuirass = {"form": CUIRASSES[step % 2]}
                            if not g.call("ObjectReference", "GetItemCount", cuirass, on=f):
                                g.call("ObjectReference", "AddItem", cuirass, 1, True, on=f)
                            g.call("Actor", "EquipItem", cuirass, False, True, on=f)
                        else:
                            g.call("Actor", "UnequipAll", on=f)
                    time.sleep(every)
                for f in a + b:
                    g.call("Actor", "RestoreActorValue", "Health", 9000.0, on=f)
            check(f"cycle {i}", g.running(), f"{step * len(b)} SetOutfit + {'EquipItem' if armorswap else 'UnequipAll'} pairs")
        finally:
            for f in a + b:
                c.remove(f)
