Scriptname zzTestSbF1 Hidden
{Test script for SandboxLocation (sandboxloc.py). The marker lives only inside Papyrus, so its script handle is
released when Teardown returns. Setup places it the way SeverActions places a routine marker; Teardown removes it the
way SeverActions ends a routine.}

Function Setup(Actor akNpc, Actor akPlayer) Global
    ObjectReference mk = akPlayer.PlaceAtMe(Game.GetFormFromFile(0x3B, "Skyrim.esm"), 1, true, false)
    PO3_SKSEFunctions.SetLinkedRef(akNpc, mk, None)
EndFunction

Function Teardown(Actor akNpc) Global
    ObjectReference mk = akNpc.GetLinkedRef()
    PO3_SKSEFunctions.SetLinkedRef(akNpc, None, None)
    If mk
        mk.Disable()
        mk.Delete()
    EndIf
EndFunction
