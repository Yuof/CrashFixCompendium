"""BindingDirection: two rows of bandits fight, and all of them go to the next attack of their combo at the same moment.

1. Two rows of fifteen bandits with one-handed weapons (1BCD8), 300 units apart. The second row leaves its factions and
   joins the player's, so that the rows are enemies. Each bandit starts combat with its counterpart.
2. Once a second every bandit gets the animation event attackStart, all of them in one frame. A bandit whose attack still
   runs goes to the next one of BFCO's combo.

Needs BFCO. Run it with the test plugin binding_hold.cpp, which makes two bandits meet while one of them works out the binding
set, and logs the direction that the other one reads. Without the fix a state machine is marked as started before the game
starts it, and the game crashes at SkyrimSE.exe+0ADE8D7. With the fix the direction is always right."""
import time

BANDIT, PLAYER_FACTION = "0x1BCD8", "0xDB1"


def run(g, check, secs=60):
    x, y, z = g.scene()["position"]
    rows = [[g.place_at(BANDIT, x + 110 * i, y + ahead, z) for i in range(15)] for ahead in (600, 900)]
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

    attack = [{"tool": "console", "args": {"command": f"{b[2:]}.sendanimevent attackStart"}} for b in everyone]
    end = time.time() + secs
    while time.time() < end:
        g.tool("scenario", timeout=60, steps=attack, repeat=1, continueOnError=True)
        time.sleep(1)
        check("game still runs", g.running(), "")
