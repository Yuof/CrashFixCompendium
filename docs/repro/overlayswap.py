"""RaceMenuOverlayRoot: reload an NPC's 3D while queueing RaceMenu overlay updates or reverts on a worker thread.

Places Camilla Valerius (0x1347B, wearing clothes with a skinned body shape) next to the player and calls
NiOverride.AddOverlays until her "Body [Ovl0]" node is built. Then repeats Disable -> wait for 3D unload -> Enable ->
tight loop of NiOverride.AddOverlays (or NiOverride.RevertOverlays with call="revert") for `spam` seconds while her
fresh 3D loads.

Without the fix, skee64.dll crashes during the reloads (+00D9830 or +00D47E2 on 0.4.20, +0194822 or +018B08D on
0.5.0.0-beta). With the fix, neither path crashes, CrashFixCompendium.log records the skipped null-skeleton pass, and
"Body [Ovl0]" is present again after the reloads.

I ran it as: base=0x1347B cycles=10 spam=4 (with call=add and call=revert)
"""
import time


def overlayswap(p):
    base, cycles, spam = p.get("base", "0x1347B"), int(p.get("cycles", 10)), float(p.get("spam", 4))
    fn = {"add": "AddOverlays", "revert": "RevertOverlays"}[p.get("call", "add")]
    f = g.call("ObjectReference", "PlaceAtMe", {"form": base}, 1, False, False, on="0x14")["formId"]
    g.until("3D loaded", lambda: g.call("ObjectReference", "Is3DLoaded", on=f) is True, 20, every=0.5)
    g.call("NiOverride", "AddOverlays", {"form": f})
    g.until("overlay node built", lambda: g.call("NetImmerse", "HasNode", {"form": f}, "Body [Ovl0]", False) is True, 20, every=0.5)

    for _ in range(cycles):
        g.call("ObjectReference", "Disable", False, on=f)
        g.until("3D released", lambda: g.call("ObjectReference", "Is3DLoaded", on=f) is False, 20, every=0.25)
        g.call("ObjectReference", "Enable", False, on=f)
        end = time.time() + spam
        while time.time() < end:
            g.call("NiOverride", fn, {"form": f})
        g.until("3D back", lambda: g.call("ObjectReference", "Is3DLoaded", on=f) is True, 30, every=0.5)

    g.until("overlay node after the reloads",
            lambda: g.call("NetImmerse", "HasNode", {"form": f}, "Body [Ovl0]", False) is True, 20, every=0.5)
    g.call("ObjectReference", "Delete", on=f)
