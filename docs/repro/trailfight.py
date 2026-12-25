"""PrecisionTrailList: two rows of bandits fight, and all of them swing at the same moment.

1. Two rows of ten bandits with one-handed weapons (1BCD8), 300 units apart. The second row leaves its factions and joins
   the player's, so that the rows are enemies. Each bandit starts combat with its counterpart.
2. Once a second every bandit gets the animation event attackStart, all of them in one frame. Left alone, the twenty swing
   about once in two seconds all together, and hardly ever two in one frame.

Run it with the test plugin trail_hold.cpp, which lets two additions to the trail list wait for each other and checks the
list. Without the fix it reports lost trails and empty entries, and the game crashes in Precision.dll. With the fix the list
is always right.

With BFCO installed, an attackStart in the middle of a combo can crash the game's own animation code
(SkyrimSE.exe+0ADE8D7, in the state machine Bfco_Attack123Temp_Behavior). That has nothing to do with the trails."""
import time

BANDIT, PLAYER_FACTION = "0x1BCD8", "0xDB1"


def run(g, check, secs=60):
    x, y, z = g.scene()["position"]
    rows = [[g.place_at(BANDIT, x + 110 * i, y + ahead, z) for i in range(10)] for ahead in (600, 900)]
    everyone = rows[0] + rows[1]
    foe = {**dict(zip(*rows)), **dict(zip(*reversed(rows)))}
    form = lambda ref: {"form": ref}
    for b in everyone:
        g.call("Actor", "SetActorValue", "Health", 5000.0, on=b)
        g.call("Actor", "SetActorValue", "Aggression", 2.0, on=b)
    for b in rows[1]:
        g.call("Actor", "RemoveFromAllFactions", on=b)
        g.call("Actor", "AddToFaction", form(PLAYER_FACTION), on=b)
    for b in everyone:
        g.call("Actor", "StartCombat", form(foe[b]), on=b)

    swing = [{"tool": "console", "args": {"command": f"{b[2:]}.sendanimevent attackStart"}} for b in everyone]
    end = time.time() + secs
    while time.time() < end:
        g.tool("scenario", timeout=60, steps=swing, repeat=1, continueOnError=True)
        time.sleep(1)
        check("game still runs", g.running(), "")
