"""Path turn heading: stream the exterior north of Riverwood so that NPCs get paths that start and end where they stand.

1. Riverwood, `set gamehour to 12`.
2. Six hops of five cells north, each a `cow Tamriel 4 <y>` (-7, -2, 3, 8, 13, 18), then a 30 s walk. NPCs in the
   cells that load around each hop get new paths; one to four of them per run get a path of two nodes, both at the
   NPC's own position, and the path follower starts an in-place turn before walking it.
3. The log: a counting build (path_turn_count.cpp) logs every turn without a direction, the value the game read from
   the stack and what it turned toward; with the fix, CrashFixCompendium.log counts them under [PathTurnHeading].
Whether the value read is a NaN (the freeze) depends on where Windows loaded SkyrimSE.exe: about one launch in 256."""
import math


def run(g, check, walk):
    g.goto("Riverwood")
    g.ask("set gamehour to 12")
    x0, y0 = 4, -12
    for k in range(1, 7):
        g.travel(g.con(f"cow Tamriel {x0} {y0 + 5 * k}"))
    a = g.scene()["position"]
    walk(30)
    b = g.scene()["position"]
    check("walk moved", math.dist(a[:2], b[:2]) >= 4096, f"{math.dist(a[:2], b[:2]):.0f} units")
