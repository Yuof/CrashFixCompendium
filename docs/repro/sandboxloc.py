"""SandboxLocation: an NPC sandboxes around a linked marker that a script deletes, then her 3D reloads.

Needs a test plugin that gives Saffir (ref 0x1A66C) a sandbox package "near linked reference" (Mila's market package
copied, location type 6, radius 300, any time, as her first package), and zzTestSbF1.psc compiled.

run(cycles=3, site="2,-3"): cow to an empty Tamriel cell (no other NPC adjacent to her, so she is never already in a
random conversation), Saffir moved to the player. Per cycle:
  1. the player 700 units across the nearest cell border; zzTestSbF1.Setup places a persistent XMarker at the player
     and links Saffir to it (inside Papyrus: a marker that the harness reads keeps a script handle and is never
     garbage-collected);
  2. the player back to 500 units on this side; resetai on Saffir, so her package binds the marker; 25 s for her to
     walk there - she sandboxes in the other cell, about 900 units from the player;
  3. zzTestSbF1.Teardown: link cleared, Disable + Delete of the marker; its handle becomes invalid when the script
     returns;
  4. SetRace to Nord and back to Redguard: two 3D reloads, each runs the visitor over her package.
Step 4 must run before her own next AI step after step 3. sandbox_hold.cpp skips her AI steps from the marker's
garbage collection to the next visitor, so the order holds every time.

Without the fix her next step calls through the freed sandbox area for every free (crashing when the freed block holds
0 or an invalid vtable/slot pointer). With it, CrashFixCompendium.log records "[SandboxLocation] cleared a freed
sandbox area of 0001A66C" on the first clear (logged at 1, 10, 100, ...) and the game runs on.
"""
import time

SAFFIR, NORD, REDGUARD = "0x1A66C", "0x13746", "0x13748"


def run(cycles=3, site="2,-3"):
    g.travel(g.con(f"cow Tamriel {site.replace(',', ' ')}"))
    time.sleep(3)
    g.ask(f"prid {SAFFIR[2:]}"); g.ask("moveto player"); g.ask("prid 14")
    time.sleep(8)
    g.console("tgm"); g.ask("tdetect")
    y = g.scene()["position"][1]
    lo = (y // 4096) * 4096
    border, side = (lo + 4096, 1) if lo + 4096 - y < y - lo else (lo, -1)
    for _ in range(cycles):
        g.ask(f"player.setpos y {border + side * 700:.0f}"); time.sleep(2)
        g.call("zzTestSbF1", "Setup", {"form": SAFFIR}, {"form": "0x14"})
        g.ask(f"player.setpos y {border - side * 500:.0f}"); time.sleep(2)
        g.ask(f"prid {SAFFIR[2:]}"); g.ask("resetai"); g.ask("prid 14")
        time.sleep(25)
        her = (g.call("ObjectReference", "GetParentCell", on=SAFFIR) or {}).get("formId")
        mine = (g.call("ObjectReference", "GetParentCell", on="0x14") or {}).get("formId")
        check("she sandboxes across the border", her != mine, f"her cell {her}, the player's {mine}")
        g.call("zzTestSbF1", "Teardown", {"form": SAFFIR})
        time.sleep(2)
        g.call("Actor", "SetRace", {"form": NORD}, on=SAFFIR)
        time.sleep(3)
        g.call("Actor", "SetRace", {"form": REDGUARD}, on=SAFFIR)
        time.sleep(8)
