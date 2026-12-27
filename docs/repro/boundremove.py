"""RemoveWornItem: a script removes a bound sword that an NPC has equipped.

Per cycle: a Storm Mage (E0FCC, AI off) gets the Bound Sword (58F5F) and equips it, extra=1 puts a health value
of 1.5 on the worn sword (SKSE WornObject.SetItemHealthPercent: one more extra data entry beside ExtraWorn), then
ObjectReference.RemoveItem takes the sword.

extra=0 leaves the worn mark as the list's only entry: the game predicts that the unequip frees it, so no crash."""
import time

MAGE, SWORD = "0xE0FCC", "0x58F5F"
RIGHT = 1  # WornObject's hand slot
REQUIRED = ["sword equipped", "extra data as staged", "removal called"]


def run(g, check, p):
    extra, cycles = int(p.get("extra", 1)), int(p.get("cycles", 5))
    sword = {"form": SWORD}
    for i in range(1, cycles + 1):
        npc = g.spawn(MAGE)
        g.call("Actor", "EnableAI", False, on=npc)
        g.call("ObjectReference", "AddItem", sword, 1, True, on=npc)
        g.call("Actor", "EquipItem", sword, False, True, on=npc)
        g.until("the sword is equipped", lambda: g.call("Actor", "IsEquipped", sword, on=npc), 15, 0.5)
        check("sword equipped", True, f"cycle {i}: {npc}")
        if extra:
            g.call("WornObject", "SetItemHealthPercent", {"form": npc}, RIGHT, 0, 1.5)
        health = g.call("WornObject", "GetItemHealthPercent", {"form": npc}, RIGHT, 0)
        check("extra data as staged", abs(float(health) - (1.5 if extra else 1.0)) < 0.01, f"cycle {i}: health {health}")
        check("removal called", True, f"cycle {i}: RemoveItem next")
        g.call("ObjectReference", "RemoveItem", sword, 1, True, None, on=npc)
        time.sleep(2)
        left = g.call("ObjectReference", "GetItemCount", sword, on=npc)
        check("sword gone", left == 0, f"cycle {i}: {left} left")
        g.call("ObjectReference", "Disable", False, on=npc)
        g.call("ObjectReference", "Delete", on=npc)
    time.sleep(10)
    check("game still runs", g.running(), "")
