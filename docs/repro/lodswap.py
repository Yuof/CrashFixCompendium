"""LodSwapWait: two ways to leave a distant-land task in the queue that never finishes, each ended by a fast travel on the map.
Both need Distant Object Detail on Ultra (fBlockLevel0Distance=60000, fBlockLevel1Distance=90000).

route(): the game's own files. The player arrives at Kagrumez from Skyrim, then goes by Saering's Watch to Solstheim's
west coast and a little south along it, and fast travels back to Kagrumez on the map. Without the fix the first round
after the arrival completes, and about half of the later ones freeze.

gapfile(): a level 4 file inside a level 8 block without one. Before the start, put Tamriel.4.0.0.bto from
"Skyrim - Meshes1.bsa" into Data\\Meshes\\Terrain\\Tamriel\\Objects under the name Tamriel.4.12.40.bto. The player goes from
Dawnstar 13,000 units north, then 16,000 units south, and fast travels back to Dawnstar on the map. Without the fix every
round freezes.

TranslateTo moves the player at 700 units per second, so the blocks on the way load as they do on foot. The last step has
to be the map's own fast travel: Game.FastTravel doesn't wait for the queue. A round counts as frozen when the game's
frame counter stands still for ten seconds."""
import math
import time

KAGRUMEZ, DAWNSTAR = "0x040143C3", "0x0001773A"  # their map markers, with Dragonborn.esm at load order index 04
COAST = [(55600, 58100, 11500), (53000, 67400, 11500), (44000, 84000, 11500), (17600, 80300, 9500), (18000, 73500, 340)]


def rounds(g, check, marker, name, way, count):
    g.console("tgm")
    g.call("ObjectReference", "AddToMap", True, on=marker)
    g.goto("Riverwood")
    g.travel({"tool": "papyrus", "args": {"action": "call", "script": "Game", "function": "FastTravel", "args": [{"form": marker}]}})
    home = g.scene()["position"]
    for k in range(1, count + 1):
        move(g, way(home))
        check(f"round {k}", travel_on_map(g, name, home), f"fast travel to {name}")


def move(g, points):
    at = g.scene()["position"]
    for p in points:
        g.call("ObjectReference", "TranslateTo", *map(float, p), 0.0, 0.0, 0.0, 700.0, 0.0, on="0x14")
        time.sleep(math.dist(at, p) / 700)
        at = p
    g.call("ObjectReference", "StopTranslation", on="0x14")
    time.sleep(5)  # the map refuses a fast travel in midair


def travel_on_map(g, name, home):
    g.console("killall")  # the map refuses a fast travel with an enemy nearby
    g.tool("menu", action="open", name="MapMenu")
    time.sleep(4)
    markers = g.tool("gfx", op="get", menu="MapMenu", path="_root.WorldMap._markerList", depth=2)["value"]
    index = next(int(m["index"]) for m in markers if m["_label"] == name)
    g.tool("gfx", op="call", menu="MapMenu", path=f"_root.WorldMap._markerList.{index}.MarkerClick", args=[])
    g.until("the question", lambda: "MessageBoxMenu" in g.menus(), 10, 0.3)
    g.tool("menu", action="accept", index=0)  # Yes
    frame, since = None, time.time()
    while time.time() - since < 10:
        time.sleep(0.5)
        now = g.health()["frame"]
        if now != frame:
            frame, since = now, time.time()
            busy = {"MapMenu", "Loading Menu", "Fader Menu"} & set(g.menus())
            if not busy and math.dist(g.scene()["position"][:2], home[:2]) < 1500:
                return True
    return False


def route(g, check, count=6):
    rounds(g, check, KAGRUMEZ, "Kagrumez", lambda home: COAST, count)


def gapfile(g, check, count=3):
    rounds(g, check, DAWNSTAR, "Dawnstar", lambda p: [(p[0], p[1] + 13000, -13800), (p[0], p[1] - 3000, -13000)], count)
