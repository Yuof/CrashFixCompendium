"""DetectionListener: fill a bandit's detection-listener array to capacity, then let its own detection reaction push
the 5th listener while DispatchDetectionListeners iterates. Vanilla calls only, no test plugin.

Moves to an empty beach at noon with god mode on. Per cycle: places a bandit `far` units in front of the player, where
it is hostile but cannot detect the player: its StandardDetectionListener attaches to its ActorKnowledge for the player
as the first entry and stays registered. After `settle` seconds the bandit gets SetDontMove, then one batch of steps:
`churn` x [StartCombat(player), StopCombat()] - each StartCombat creates a new combat group whose listener is appended
to the same array (4 entries at capacity 4) - then the bandit moved `near` units from the player and turned to face
it. Its next detection update starts combat from inside OnDetectionUpdate, and the new combat group pushes the 5th
listener. Waits 2 + `wait` seconds, removes the bandit.

Without the fix, the game crashes at SkyrimSE.exe+07AF998 (after memmove) or +07AF954 within the first cycles. With
the fix, it never crashes, and every bandit fights the player.

I ran it with the defaults: base=EncBandit01Melee1HNordM far=6000 near=400 settle=6 churn=3 wait=6 cycles=6
"""
import math
import time

BEACH = (60000, 104400, -13955)          # an empty north-coast beach in Tamriel 14,25


def detectionchurn(p):
    base, far, near = p.get("base", "EncBandit01Melee1HNordM"), float(p.get("far", 6000)), float(p.get("near", 400))
    g.travel(g.con("cow Tamriel 14 25"))
    for axis, v in zip("xyz", BEACH):
        g.console(f"player.setpos {axis} {v}")
    time.sleep(3)
    g.console("set gamehour to 12")
    g.console("tgm")                                              # god mode on (tgm toggles)
    call = lambda script, f, on, *a: {"tool": "papyrus", "args": {"action": "call", "script": script, "function": f,
                                                                  "self": {"form": on}, "args": list(a)}}
    for _ in range(int(p.get("cycles", 6))):
        # the bandit `far` units along the player's facing, 200 above the player
        origin = g.scene()["position"]
        yaw = math.radians(g.call("ObjectReference", "GetAngleZ", on="0x14"))
        ref = g.spawn(base)
        g.call("ObjectReference", "SetPosition", origin[0] + math.sin(yaw) * far, origin[1] + math.cos(yaw) * far,
               origin[2] + 200.0, on=ref)
        g.until("bandit 3D", lambda: g.call("ObjectReference", "Is3DLoaded", on=ref) is True, 30, every=0.5)
        time.sleep(float(p.get("settle", 6)))
        g.call("Actor", "SetDontMove", True, on=ref)

        # one batch: the churn, then the bandit near the player, facing it
        me = g.scene()["position"]
        at = [g.call("ObjectReference", f"GetPosition{a}", on=ref) for a in "XYZ"]
        d = math.dist(me[:2], at[:2])
        ux, uy = (at[0] - me[0]) / d, (at[1] - me[1]) / d
        steps = []
        for _ in range(int(p.get("churn", 3))):
            steps += [call("Actor", "StartCombat", ref, {"form": "0x14"}), call("Actor", "StopCombat", ref)]
        steps.append(call("ObjectReference", "SetPosition", ref, me[0] + ux * near, me[1] + uy * near, me[2] + 50.0))
        steps.append(call("ObjectReference", "SetAngle", ref, 0.0, 0.0, math.degrees(math.atan2(-ux, -uy)) % 360.0))
        g.tool("scenario", steps=steps, continueOnError=True)
        time.sleep(2 + float(p.get("wait", 6)))

        g.call("Actor", "StopCombat", on=ref)
        g.call("Actor", "SetRestrained", True, on=ref)
        time.sleep(2)
        g.call("ObjectReference", "Disable", False, on=ref)
        g.call("ObjectReference", "Delete", on=ref)
