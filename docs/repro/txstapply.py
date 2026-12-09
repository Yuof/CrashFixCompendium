"""RaceMenuTextureSet: make RaceMenu 0.5.0.0-beta re-apply a TextureSet override through its deferred path.

Places Camilla Valerius (0x1347B) next to the player and calls NiOverride.AddOverlays until her "Body [Ovl0]" node is
built. Stores a TextureSet override on that node (0xEAFA5, SkinHeadFemaleNordComplexion_Frekles), which RaceMenu
applies through its immediate path: the node's diffuse becomes the set's path as the record writes it. Resets the
diffuse with a texture override that is not stored, then calls NiOverride.ApplyNodeOverrides, which re-applies the
stored override through the game's set-texture-set task.

Without the fix, the game crashes in BGSTextureSet::ToShaderTextureSet on the next frame. With the fix, the diffuse
reads back with the "data\\textures\\" prefix that only the game's task writes.

I ran it as: base=0x1347B txst=0xEAFA5 wait=8
"""
import time


def txstapply(p):
    base, txst, wait = p.get("base", "0x1347B"), p.get("txst", "0xEAFA5"), float(p.get("wait", 8))
    node, want, other = "Body [Ovl0]", "actors\\character\\female\\femalehead.dds", "actors\\character\\overlays\\default.dds"
    diffuse = lambda: str(g.call("NiOverride", "GetNodePropertyString", {"form": f}, False, node, 9, 0) or "").lower()
    f = g.call("ObjectReference", "PlaceAtMe", {"form": base}, 1, False, False, on="0x14")["formId"]
    g.until("3D loaded", lambda: g.call("ObjectReference", "Is3DLoaded", on=f) is True, 20, every=0.5)
    g.call("NiOverride", "AddOverlays", {"form": f})
    g.until("overlay node built", lambda: g.call("NetImmerse", "HasNode", {"form": f}, node, False) is True, 20, every=0.5)

    g.call("NiOverride", "AddNodeOverrideTextureSet", {"form": f}, True, node, 6, -1, {"form": txst}, True)
    g.until("set applied", lambda: diffuse() == want, 10, every=0.25)
    g.call("NiOverride", "AddNodeOverrideString", {"form": f}, True, node, 9, 0, other, False)
    g.until("diffuse reset", lambda: diffuse() == other, 10, every=0.25)

    g.call("NiOverride", "ApplyNodeOverrides", {"form": f})
    time.sleep(wait)
    check("applied by the game's task", diffuse() == "data\\textures\\" + want, diffuse())
    g.call("ObjectReference", "Delete", on=f)
