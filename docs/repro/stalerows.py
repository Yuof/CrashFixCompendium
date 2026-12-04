"""StaleItemRows: an item in an open ContainerMenu is unequipped from outside before the cursor hovers it.

Spawns a bandit (0x1BCD8), moves an enchanted and poisoned weapon onto it (built on the player so its ExtraDataList
carries ExtraEnchantment and ExtraPoison), equips a Daedric Cuirass (0x1396B, selected first when the menu opens) and
jewelry with lockEquip (ExtraWorn + ExtraCannotWear), kills the bandit, and opens ContainerMenu. With the menu open,
console `unequipitem` frees the jewelry's ExtraDataList while its row keeps the pointer. Two `up` presses then hover
the weapon (allocating and freeing preview copies) and the jewelry.

Pair with stalerows_watch.cdb attached to SkyrimSE.exe to log the ExtraDataList pointer handed to LoadInventoryItem on
every hover. Without the fix, the jewelry hover receives the freed pointer every cycle (crashing once that 0x20 block
is reused). With the fix, CrashFixCompendium.log records "[StaleItemRows] stale rows in ContainerMenu: ... refreshed
(1 so far)" and the rebuilt row hands over no freed pointer.

I ran it as: cycles=8
"""
import time

BANDIT, CUIRASS, PLAYER = "0x1BCD8", "0x1396B", "0x14"
POISON, ENCH = "0x58CFB", "0x45C2C"
PAIRS = [
    ("0x13999", "0x9171B"),  # Daedric Warhammer, Silver Necklace
    ("0x139A1", "0x877D5"),  # Daedric Greatsword, Gold Necklace
    ("0x13982", "0x9171B"),  # Iron Mace, Silver Necklace
    ("0x13991", "0x877D5"),  # Steel Mace, Gold Necklace
]


def stalerows(p):
    g.console("tgm")
    for i in range(int(p.get("cycles", 8))):
        weapon, jewel = PAIRS[i % len(PAIRS)]
        npc = g.spawn(BANDIT)
        raw = npc.lower().replace("0x", "")
        try:
            g.call("Actor", "EnableAI", False, on=npc)
            g.call("ObjectReference", "RemoveAllItems", None, False, True, on=npc)
            g.call("ObjectReference", "AddItem", {"form": weapon}, 1, True, on=PLAYER)
            g.call("Actor", "EquipItem", {"form": weapon}, False, True, on=PLAYER)
            time.sleep(0.5)
            g.call("WornObject", "SetEnchantment", {"form": PLAYER}, 1, 0, {"form": ENCH}, 11890.0)
            g.call("ObjectReference", "AddItem", {"form": POISON}, 1, True, on=PLAYER)
            g.call("Actor", "EquipItem", {"form": POISON}, False, True, on=PLAYER)
            time.sleep(0.7)
            if g.tool("menu", action="list").get("messageBoxOpen"):
                g.tool("menu", action="accept", index=0)
                time.sleep(0.5)
            g.call("ObjectReference", "RemoveItem", {"form": weapon}, 1, True, {"form": npc}, on=PLAYER)
            g.console(f"{raw}.equipitem {CUIRASS[2:]}")
            g.console(f"{raw}.equipitem {jewel[2:]} 1")
            time.sleep(0.5)
            g.call("Actor", "Kill", None, on=npc)
            time.sleep(1.5)

            g.console(f"{raw}.openactorcontainer 1")
            g.until("ContainerMenu", lambda: "ContainerMenu" in g.tool("menu", action="list").get("open", []), 20, 0.25)
            time.sleep(1.0)
            g.console(f"{raw}.unequipitem {jewel[2:]}")

            for wait in (1.5, 1.0):
                g.tool("input", action="tap", key="up", durationMs=50)
                time.sleep(wait)
                check(f"cycle {i} hover", g.running(), "game running after hover")

            g.tool("input", action="tap", key="escape", durationMs=50)
            g.until("closed", lambda: "ContainerMenu" not in g.tool("menu", action="list").get("open", []), 20, 0.25)
        finally:
            g.call("ObjectReference", "Disable", False, on=npc)
            g.call("ObjectReference", "Delete", on=npc)
