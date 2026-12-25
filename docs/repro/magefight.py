"""CombatCacheRace: two groups of mages fight while the test plugin (combat_cache_hold.cpp) holds the checks of path searches open.

1. Two groups of six Storm Mages (E0FCC), 800 units apart. The second group leaves its factions and joins the player's, so
   that the groups are enemies.
2. Each mage starts combat with its counterpart. Every ten seconds they get their health and magicka back.
3. leave=True (with the plugin's HOLD_DELETE build): every 250 ms a random mage stops its combat and starts it again.

Without the fix the game crashes at SkyrimSE.exe+069B1A7 seconds after the first spells. With the fix the fight completes without crashing."""
import random
import time

MAGE, PLAYER_FACTION = "0xE0FCC", "0xDB1"


def run(g, check, leave=False, secs=60):
    x, y, z = g.scene()["position"]
    groups = [[g.place_at(MAGE, x + 150 * i, y + ahead, z) for i in range(6)] for ahead in (700, 1500)]
    everyone = groups[0] + groups[1]
    foe = {**dict(zip(*groups)), **dict(zip(*reversed(groups)))}
    form = lambda ref: {"form": ref}
    for m in everyone:
        g.call("Actor", "SetActorValue", "Health", 5000.0, on=m)
        g.call("Actor", "SetActorValue", "Aggression", 2.0, on=m)
    for m in groups[1]:
        g.call("Actor", "RemoveFromAllFactions", on=m)
        g.call("Actor", "AddToFaction", form(PLAYER_FACTION), on=m)

    step = lambda fn, ref, *args: {"tool": "papyrus", "args": {"action": "call", "script": "Actor", "function": fn,
                                                               "self": form(ref), "args": list(args)}}
    end, refreshed = time.time() + secs, 0.0
    while time.time() < end:
        steps = []
        if time.time() - refreshed > 10:
            refreshed = time.time()
            for m in everyone:
                steps += [step("RestoreActorValue", m, "Health", 9000.0), step("RestoreActorValue", m, "Magicka", 9000.0),
                          step("StartCombat", m, form(foe[m]))]
        for _ in range(12):
            if leave:
                m = random.choice(everyone)
                steps += [step("StopCombat", m), step("StartCombat", m, form(foe[m]))]
            steps.append({"wait": 250})
        g.tool("scenario", timeout=120, steps=steps, repeat=1, continueOnError=True)
        check("game still runs", g.running(), "")
    for m in everyone:
        g.call("ObjectReference", "Delete", on=m)
