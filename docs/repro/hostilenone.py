def hostilenone(p):
    """IsHostileToActor. Spawns a bandit next to the player as the control: bandit.IsHostileToActor(player) returns
    True and player.IsHostileToActor(player) returns False. Then calls IsHostileToActor(None) calls=<n> (3) times.
    Without the fix the game crashes on the first call. With it each call returns False, and the Papyrus log gets an
    error line naming the calling stack.

    target=teammate (or asker=teammate): the bandit becomes the player's teammate (SetPlayerTeammate) and receives the
    call instead of the player, hitting the helper's vtable dereference on the None actor.

    Papyrus Tweaks NG has the same check: with it installed, set bFixIsHostileToActorCrash = false in
    PapyrusTweaks.ini for the run without the fix."""
    bandit = g.spawn("EncBandit01Melee1HNordM")
    g.call("ObjectReference", "MoveTo", {"form": "0x14"}, 0.0, 300.0, 0.0, False, on=bandit)
    g.call("Actor", "SetDontMove", True, on=bandit)
    check("control hostile", g.call("Actor", "IsHostileToActor", {"form": "0x14"}, on=bandit) is True)
    check("control self", g.call("Actor", "IsHostileToActor", {"form": "0x14"}, on="0x14") is False)

    caller = "0x14"
    if p.get("asker") == "teammate":
        g.call("Actor", "SetPlayerTeammate", True, True, on=bandit)
        check("teammate", g.call("Actor", "IsPlayerTeammate", on=bandit) is True)
        caller = bandit

    n = int(p.get("calls", 3))
    results = [g.call("Actor", "IsHostileToActor", None, on=caller) for _ in range(n)]
    check("None returned False", results == [False] * n, f"{results!r}")
