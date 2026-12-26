def effectlistvolley(p):
    """EffectListLock. Outside Whiterun, places an iron ore vein with k=<n> (default 16) X markers in a ring of 450 units
    around it, 200 above its base. Every marker casts spell=<id> at the vein in the same moment: volleys=<n> of them,
    gap=<ms> apart.

    The default spell is dunDeadMensRespiteUnsealDoorSpell: one script effect without a script or a condition, with a
    normal projectile. The game adds no value effect to an object, so Firebolt does not reach the vein's effect list.
    Pick a spell with a missile projectile: beams hit on the main thread, one after the other.

    dur=<s> makes the effect last. The next hit then ends the older effect before it adds its own.

    Without the fix the game crashes during the volleys, most often with no crash log. With the fix every volley
    completes without crashing."""
    import math
    k, vol, gap = int(p.get("k", 16)), int(p.get("volleys", 250)), int(p.get("gap", 150))
    spell = p.get("spell", "0xE482F")
    g.travel(g.con("cow Tamriel 5 -3"))
    g.console("tgm")

    if p.get("dur"): g.call("Spell", "SetNthEffectDuration", 0, int(p["dur"]), on=spell)   # SKSE, for this session only

    x, y, z = g.scene()["position"]
    vein = g.place_at("0xA2C46", x, y + 900, z + 60)                   # MineOreIron01
    srcs = []
    for i in range(k):
        s = g.call("ObjectReference", "PlaceAtMe", {"form": "0x3B"}, 1, False, False, on=vein)["formId"]
        a = 2 * math.pi * i / k
        g.call("ObjectReference", "SetPosition", x + 450 * math.cos(a), y + 900 + 450 * math.sin(a), z + 260, on=s)
        srcs.append(s)

    cast = [{"tool": "papyrus", "args": {"action": "call", "script": "Spell", "function": "RemoteCast",
                                         "self": {"form": spell},
                                         "args": [{"form": s}, {"form": "0x14"}, {"form": vein}]}} for s in srcs]
    r = g.tool("scenario", timeout=2 * vol * (gap / 1000 + k * 0.05) + 120,
               steps=cast + [{"wait": gap}], repeat=vol, continueOnError=True)
    res = r.get("results") or []
    bad = [q for q in res if q.get("ok") is False]
    check("volleys cast", r.get("ok") is not False and len(bad) < len(res) / 10, f"{len(res)} steps, {len(bad)} failed")
    for s in srcs + [vein]: g.call("ObjectReference", "Delete", on=s)


# I ran it as: effectlistvolley
