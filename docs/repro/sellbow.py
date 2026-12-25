r"""StaleItemRows: the arrows are unequipped between a menu action and the refresh that the action queued.

Needs Unequip Quiver NG 1.3.1 (Nexus 128582): when a bow comes off, it unequips the worn arrows from a delayed SKSE
task. The bow is taken off by the menu itself, so its refresh is already queued and `updatePending` is set when the
task frees the arrows' ExtraDataList. The refresh rebuilds only the bow's row, then reads the arrows' row.

mode=sell    BarterMenu (Lucan, Riverwood Trader): the equipped Hunting Bow is sold
mode=drop    InventoryMenu: the equipped bow is dropped
mode=equip   InventoryMenu: the equipped bow is unequipped with its own key
mode=store   ContainerMenu: the equipped bow is put into a chest

wear=menu    the arrows are equipped from the InventoryMenu like a player does (default: by Papyrus)

The refresh reads the freed list every time, but crashes only once that memory is reused. listreuse.cpp leaves each
freed list as the crash log shows it, reused by the InventoryUpdateData of the unequip.

Without the fix (and with listreuse.cpp), mode=sell crashes at SkyrimSE.exe+01792B8 on the first sale. With the fix,
CrashFixCompendium.log records "[StaleItemRows] stale rows in BarterMenu before a queued refresh: 2 row(s), ... added to
it (1 so far)" (the bow's row and the arrows' row).

I ran it as: mode=sell cycles=4 wear=menu (then the other modes)
"""
import re
import time

BOW, ARROW, PLAYER, LUCAN, CHEST = 0x13985, 0x1397D, "0x14", "0x13487", 0x6B30E
MENU = {"sell": "BarterMenu", "drop": "InventoryMenu", "equip": "InventoryMenu", "store": "ContainerMenu"}
LIST = "_root.Menu_mc.inventoryLists.itemList"
SEGMENT = "_root.Menu_mc.inventoryLists.categoryList.activeSegment"
REQUIRED = ["staged", "all cycles done"]


def run(g, check, p):
    modes, cycles = str(p.get("mode", "sell")).split("+"), int(p.get("cycles", 6))
    quiver = p.get("quiver", "1") == "1"        # quiver=0: the control without Unequip Quiver NG, the arrows stay on
    log = g.SKSE_LOGS / "CrashFixCompendium.log"
    form = lambda x: {"form": hex(x) if isinstance(x, int) else x}
    count = lambda x, on=PLAYER: g.call("ObjectReference", "GetItemCount", form(x), on=on)
    worn = lambda x: bool(g.call("Actor", "IsEquipped", form(x), on=PLAYER))
    tap = lambda key: g.tool("input", action="tap", device="keyboard", key=key, durationMs=50, owner="sellbow")
    fixed = lambda: [l for l in log.read_text("utf-8", "replace").splitlines() if "[StaleItemRows]" in l]

    def get(menu, path):
        try:
            return g.tool("gfx", op="get", menu=menu, path=path).get("value")
        except g.Step:
            return None

    def opened(menu, yes=True):
        g.until(f"{menu} {'open' if yes else 'closed'}", lambda: (menu in g.menus()) == yes, 20, every=0.1)
        time.sleep(1.2 if yes else 0.6)

    def rows(menu):
        n = int(get(menu, f"{LIST}.entryList.length") or 0)
        return [(int(get(menu, f"{LIST}.entryList.{r}.formId") or 0), int(get(menu, f"{LIST}.entryList.{r}.filterFlag") or 0))
                for r in range(n)]

    def select(menu, item):
        """The player's row of the item. In the two-sided menus the player's rows have filterFlag < 1024 (2048 for the chest)."""
        limit = {"BarterMenu": 1024, "ContainerMenu": 2048}.get(menu, 1 << 30)
        hits = [i for i, (fid, flag) in enumerate(rows(menu)) if fid == item and flag < limit]
        if not hits:
            raise g.Step(f"no player row for {item:X} in {menu}: {rows(menu)[:40]}")
        for _ in range(4):
            g.tool("gfx", op="call", menu=menu, path=f"{LIST}.doSetSelectedIndex", args=[-1, 1])
            g.tool("gfx", op="call", menu=menu, path=f"{LIST}.doSetSelectedIndex", args=[hits[0], 1])
            time.sleep(0.4)
            if get(menu, f"{LIST}.selectedIndex") == hits[0]:
                return
        raise g.Step(f"row {hits[0]} of {item:X} not selected in {menu}")

    def own_side(menu):
        for _ in range(5):
            if int(get(menu, SEGMENT) or 0) == 1:
                return
            tap(56)     # Left Alt: SkyUI's Switch Tab
            time.sleep(0.8)
        raise g.Step(f"{menu}: still on the other side's tab")

    def wear(item):
        if p.get("wear") != "menu":
            g.call("Actor", "EquipItem", form(item), False, True, on=PLAYER)
        elif not worn(item):
            g.tool("menu", action="open", name="InventoryMenu")
            opened("InventoryMenu")
            select("InventoryMenu", item)
            tap("e")
            time.sleep(0.8)
            g.tool("menu", action="close", name="InventoryMenu")
            opened("InventoryMenu", False)

    g.travel(g.con("coc RiverwoodRiverwoodTrader"))
    g.settle()
    g.console("set gamehour to 12")
    g.call("ObjectReference", "AddItem", form(ARROW), 100, True, on=PLAYER)
    chest = None
    if "store" in modes:
        g.console(f"player.placeatme {CHEST:x} 1")
        time.sleep(1)
        chest = (g.call("Game", "FindClosestReferenceOfTypeFromRef", form(CHEST), form(PLAYER), 2000.0) or {}).get("formId")
    check("staged", count(ARROW) >= 100 and ("store" not in modes or bool(chest)), f"arrows {count(ARROW)}, chest {chest}")

    done, notes = 0, []
    for mode in modes:
        menu = MENU[mode]
        for i in range(cycles):
            if count(BOW) < 1:
                g.call("ObjectReference", "AddItem", form(BOW), 1, True, on=PLAYER)
            wear(BOW)
            wear(ARROW)
            time.sleep(0.8)
            if not (worn(BOW) and worn(ARROW)):
                raise g.Step(f"{mode} {i + 1}: bow worn {worn(BOW)}, arrows worn {worn(ARROW)}")
            bows, lines = count(BOW), len(fixed())
            if mode == "sell":
                try:
                    g.call("Actor", "ShowBarterMenu", on=LUCAN)
                except g.Step:
                    pass                        # the call can time out while the menu it opened is up
            elif mode == "store":
                g.call("ObjectReference", "Activate", form(PLAYER), False, on=chest)
            else:
                g.tool("menu", action="open", name=menu)
            opened(menu)
            if mode in ("sell", "store"):
                own_side(menu)
            select(menu, BOW)
            if mode == "equip":
                tap("e")
            else:
                path = "_root.Menu_mc.doTransaction" if mode == "sell" else "_root.Menu_mc.onQuantityMenuSelect"
                g.tool("gfx", op="call", menu=menu, path=path, args=[1] if mode == "sell" else [{"amount": 1}])
            time.sleep(1.5)                     # the refresh, the task and the next refresh; a crash lands here
            listed = [fid for fid, _ in rows(menu)]
            g.tool("menu", action="close", name=menu)
            opened(menu, False)
            left, arrows = count(BOW), worn(ARROW)
            took = left == bows - 1 if mode != "equip" else not worn(BOW)
            if not took or arrows == quiver or ARROW not in listed:
                raise g.Step(f"{mode} {i + 1}: bows {bows} -> {left}, bow worn {worn(BOW)}, arrows worn {arrows}, "
                             f"arrow row listed {ARROW in listed}")
            notes.append(f"{mode} {i + 1}: {len(fixed()) - lines} fix line(s)")
            done += 1
    during = [re.sub(r"^.*?\[StaleItemRows\] ", "", l) for l in fixed()]
    g.NOTES.append("; ".join(notes))
    g.NOTES.append("fix log: " + (" | ".join(during) or "none"))
    check("all cycles done", done == len(modes) * cycles, f"{done} of {len(modes) * cycles}")
