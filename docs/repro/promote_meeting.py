"""PromoteFreeze: a bandit who has raised a dead one drops to the low process level while the loader thread promotes the
references of a bandit camp.

Needs the test plugin (promote_meeting.cpp), which brings the two threads together.

1. cow Tamriel 2 4, between Halted Stream Camp and Silent Moons Camp. The bandits there move, so the game has changes to
   save for them.
2. cow Tamriel 14 25, an empty beach. Two bandits: one is killed, and the other one raises it with an NPC's Dread Zombie.
3. The one that raised it is moved to Riverwood. The game queues its level change, and the test plugin has the loader thread
   promote the references of one of the two camps. The main thread then takes the bandit down to the low process level,
   deletes its spells and releases the raised one.

I ran it as: rounds=12. Occasionally the two threads miss each other, and the round times out cleanly after 1 s.

Without the fix the game freezes as soon as the two threads meet. With it, CrashFixCompendium.log records
"[PromoteFreeze] skipped a wait that would have frozen the game (1x)" (logged at 1, 10, 100, ...) and every round
completes without freezing."""
import time

BANDIT, RAISE, RIVERWOOD = "0x1BCD8", "0x16C3F", "0x1BDF3"   # a level 1 bandit, an NPC's Dread Zombie, Riverwood's map marker
CAMPS = ("00019193", "000192A9")                             # the locations of the two camps
PLACE = "My Games/Skyrim Special Edition/SKSE/PromoteMeeting.txt"   # under Documents: the plugin reads the location from it


def promote_meeting(p):
    form = lambda ref: {"form": ref}
    g.travel(g.con("cow Tamriel 2 4"))
    time.sleep(20)
    c.stage()
    for n in range(int(p.get("rounds", 12))):
        who = g.spawn(BANDIT)
        g.call("Actor", "SetActorValue", "Aggression", 0.0, on=who)
        g.call("Actor", "SetRestrained", True, on=who)
        dead = g.spawn(BANDIT)
        g.call("Actor", "KillSilent", None, on=dead)
        time.sleep(5)                                        # a body that still moves can't be raised
        g.call("Actor", "DoCombatSpellApply", form(RAISE), form(dead), on=who)
        g.until("the bandit is raised", lambda: g.call("Actor", "IsCommandedActor", on=dead) and
                not g.call("Actor", "IsDead", on=dead), 15, 0.3)
        time.sleep(1.5)
        documents(PLACE).write_text(CAMPS[n % 2])            # the plugin loads this place's references once
        g.call("ObjectReference", "MoveTo", form(RIVERWOOD), 0.0, 0.0, 0.0, False, on=who)
        time.sleep(5)
        check(f"round {n + 1}", bool(g.scene()), "the game still answers")
        g.call("ObjectReference", "Disable", False, on=dead)
