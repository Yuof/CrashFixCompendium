"""PerkEntryLists: twelve NPCs load and unload while a second thread goes through their perk entries.

1. Twelve Storm Mages (E0FCC) near the player, combat AI off, aggression 0, so that nobody fights.
2. The thread of perk_walk.cpp starts on them.
3. For two minutes, three random mages every 300 ms: Disable, then Enable. The game unloads them and loads their 3D anew.

Without the fix the game nearly always crashes at SkyrimSE.exe+0715926 within two minutes. With the fix the run
completes without crashing, and the reader thread logs zero entries in freed memory."""
import random
import time

MAGE = "0xE0FCC"


def run(g, check, start_walk, stop_walk, secs=120):
    mages = [g.spawn(MAGE) for _ in range(12)]
    g.console("tcai")
    for m in mages:
        g.call("Actor", "SetActorValue", "Health", 1000000.0, on=m)
        g.call("Actor", "SetActorValue", "Aggression", 0.0, on=m)

    step = lambda fn, ref: {"tool": "papyrus", "args": {"action": "call", "script": "ObjectReference", "function": fn,
                                                        "self": {"form": ref}, "args": [False]}}
    start_walk(mages)
    end = time.time() + secs
    while time.time() < end:
        steps = []
        for _ in range(8):
            for m in random.sample(mages, 3):
                steps += [step("Disable", m), step("Enable", m)]
            steps.append({"wait": 300})
        g.tool("scenario", timeout=120, steps=steps, repeat=1, continueOnError=True)
        check("game still runs", g.running(), "")
    stop_walk()
    for m in mages:
        g.call("ObjectReference", "Delete", on=m)
