"""Collision material index: drop objects onto a mesh whose big collision triangles name a material it does not have.

1. `coc SolitudeBluePalace` (Drengin's Blue Palace Terrace places a skeleton there whose collision has the defect:
   meshes\\Oaristys\\Skeletons\\Skeleton01.nif, 91 big triangles, all material 65535, one material in the table).
2. drops (30) x an iron ingot (0x5ACE4) placed 60 to 100 units above the skeleton at a random spread of 30 units
   around its origin, 1.5 s apart. Each landing makes the impact code look up the material of the triangle it hit.
3. The log: without the fix, a counting build (collision_material_count.cpp) logs every lookup that points past the
   table; with the fix, CrashFixCompendium.log counts them under [CollisionMaterialIndex]."""
import random
import time


def run(g, check, drops=30, spread=30.0, gap=1.5, seed=1):
    rng = random.Random(seed)
    g.travel(g.con("coc SolitudeBluePalace"))

    skeleton = g.call("Game", "GetFormFromFile", 0x187452, "BluePalaceTerrace.esp")["formId"]
    check("skeleton loaded", g.call("ObjectReference", "Is3DLoaded", on=skeleton), skeleton)
    x, y, z = (g.call("ObjectReference", f"GetPosition{a}", on=skeleton) for a in "XYZ")

    for _ in range(drops):
        # PlaceAtMe at the player (disabled), SetPosition above the skeleton, Enable: the ingot falls onto it
        g.place_at("0x5ACE4", x + rng.uniform(-spread, spread), y + rng.uniform(-spread, spread),
                   z + rng.uniform(60, 100))
        time.sleep(gap)
