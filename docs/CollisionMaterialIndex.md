# CollisionMaterialIndex

`hkpCompressedMeshShape::GetMeshMaterial` (Address Library 80704) resolves per-triangle surface materials without checking the triangle's material index against `numMaterials` (`+0x102`), so modded meshes whose big triangles carry index `65535` (`0xFFFF`) return a pointer 512 KB past the mesh's material table. Whenever an object lands on, an actor steps on, or a projectile strikes one of those triangles and that offset falls in unmapped memory, the caller faults:

- `SkyrimSE.exe+0EE448C`, `mov eax, [rax+0x04]` in `bhkCompressedMeshShape::GetMaterialID` (Crash Logger's `bhkCompressedMeshShape::Func54`, Address Library 79445), with `RDX = 0xFFFF`, `hkpCompressedMeshShapeShared` in `R8`, and `FOCollisionListener` on the stack

`RDX = 0xFFFF` is the triangle's 16-bit material index, and `RAX - R11` equals `0x7FFF8` (`65535 * 8` bytes). Most out-of-range lookups silently read mapped heap data belonging to unrelated allocations and return a bogus surface ID, crashing only when `table + 0x7FFF8` lands on an unallocated page.

## How to reproduce it
Reproducing the out-of-bounds read requires a NIF with `0xFFFF` big-triangle indices, such as `meshes\Oaristys\Skeletons\Skeleton01.nif` placed in the Blue Palace by Drengin's Blue Palace Terrace.

1. Run `coc SolitudeBluePalace`.
2. Spawn iron ingots (`player.placeatme 5ACE4`) and drop them onto the skeleton from above with `setpos` ([repro/collisionmaterial.py](repro/collisionmaterial.py) drops thirty ingots).

Every impact at 60 units per second or faster on a big triangle triggers the out-of-bounds lookup. Because an unpatched crash depends on heap layout 512 KB above the table, an instrument build ([repro/collision_material_count.cpp](repro/collision_material_count.cpp)) counts every out-of-range pointer and checks `VirtualQuery`, with an optional `kForce` switch that redirects out-of-bounds pointers onto a `PAGE_NOACCESS` page. With `kForce` enabled and the fix off, the first impact crashes at `SkyrimSE.exe+0EE448C` every time. With the fix on, `CrashFixCompendium.log` logs `[CollisionMaterialIndex] a collision mesh names material 65535 of 1, read as its first material (1 so far)` and no crash occurs.

## Where I met it
Once during a cell load of the Blue Palace when a mod-placed book settled onto Drengin's skeleton mesh. A separate crash log posted by another player showed the identical `RDX = 0xFFFF` read at `+0EE448C` when dropped clothing landed on a wooden tub from a laundry mod.

## Why it crashes
Static collision geometry is stored as an `hkpCompressedMeshShape`. Small triangles are grouped into compressed chunks, while triangles too large for a chunk's quantized bounds sit in a dedicated `bigTriangles` array (`+0x98`, 16 bytes per triangle). Each triangle stores an index into `meshMaterials` (`+0xF8`), an array of 8-byte `hkpMeshMaterial` entries holding a Havok filter layer and a Skyrim surface material ID (stone, wood, bone) for impact audio and decals.

Given a 32-bit shape key, `GetMeshMaterial` splits it into a chunk index and a triangle index. When the chunk index is `0`, it reads `bigTriangles[index].material`, multiplies that integer by `materialStriding` (`+0x100`, 8 bytes), and adds `meshMaterials` without comparing against `numMaterials` (`+0x102`).

Across 86 modded NIFs found in my load order (spanning shared modder-resource packs and custom static meshes, never vanilla assets), every `BigTriangle` carries material index `65535` while `numMaterials` is between `1` and `4`. Two engine callers dereference the resulting `table + 0x7FFF8` pointer:

- `bhkCompressedMeshShape::GetMaterialID` (79445), called for physics impacts, character footing, projectiles and explosions
- `bhkCompressedMeshShape::GetCollisionFilterInfo` (`SkyrimSE+F201D0`), called by per-triangle raycast filters

## The code, with the fix in
Havok's material lookup (decompiled):

```c
// SkyrimSE+F20360 (Address Library 80704)
const hkpMeshMaterial* hkpCompressedMeshShape::GetMeshMaterial(const hkpCompressedMeshShape* shape, uint32_t key)
{
    // PATCHED: entry hooked by CollisionMaterialIndex::GetMaterial
    if (!shape->meshMaterials)                                // +0xF8
        return nullptr;

    uint32_t index = key & shape->indexMask;                  // +0x3C
    uint32_t chunk = key >> (shape->bitsPerWIndex & 0x1F);    // +0x34
    uint32_t material;
    if (chunk == 0) {
        material = shape->bigTriangles[index].material;       // +0x98, 16 bytes per BigTriangle
    } else {
        ...                                                   // chunk material lookup by materialType (+0x45)
    }
    // BUG: no check against shape->numMaterials (+0x102), so material = 65535 steps 512 KB past meshMaterials
    return (const hkpMeshMaterial*)((const char*)shape->meshMaterials + shape->materialStriding * material);
}
```

The faulting caller on physics impacts (`Func54` in Crash Logger):

```c
// SkyrimSE+EE4470 (Address Library 79445)
uint32_t bhkCompressedMeshShape::GetMaterialID(const bhkCompressedMeshShape* self, uint32_t key)
{
    if (!self->shape || key == 0xFFFFFFFF)
        return 0;
    const hkpMeshMaterial* material = GetMeshMaterial(self->shape, key);   // wrapped by GetMaterial
    return material ? material->materialID : 0;                            // faults at +0EE448C without the fix
}
```

The entry wrapper (`src/fixes/CollisionMaterialIndex.cpp`):

```cpp
const RE::hkpMeshMaterial* GetMaterial(const RE::hkpCompressedMeshShape* a_shape, std::uint32_t a_key)
{
    const auto* material = g_getMaterial(a_shape, a_key);
    if (!material) {
        return nullptr;
    }

    const auto* table = a_shape->meshMaterials;
    const auto  stride = a_shape->materialStriding;
    const auto  count = a_shape->numMaterials;
    const auto  offset = reinterpret_cast<std::uintptr_t>(material) - reinterpret_cast<std::uintptr_t>(table);
    if (stride == 0 || offset < std::uintptr_t{ stride } * count) {
        return material;                                    // in range: unchanged
    }

    if (const auto n = ++g_badMaterials; Milestone(n)) {
        logger::warn(
            "[CollisionMaterialIndex] a collision mesh names material {} of {}, read as its first material ({} so far)"sv,
            static_cast<std::int64_t>(offset) / stride, count, n);
    }
    return count ? table : nullptr;                         // clamp to entry 0, or nullptr if empty
}
```

## Why the fix looks like this
Both `GetMaterialID` and `GetCollisionFilterInfo` funnel through `GetMeshMaterial`, so wrapping its entry covers physics impacts, character footing, projectiles and raycast filters with one bounds check. Calling `g_getMaterial` first and range-checking the returned pointer against `stride * count` avoids duplicating Havok's chunk-packing branches while catching out-of-range indices from both big triangles and chunk tables.

Clamping to entry `0` preserves the intended surface material on single-material meshes, which make up most affected NIFs, and returns `nullptr` when `numMaterials == 0` (a return value both callers already guard against). If another plugin hooked `GetMeshMaterial` first, `HookEntry` chains to it so both run.

## What else I considered
Repairing individual `.nif` files by zeroing `BigTriangle::material` fixes known assets offline, without protecting against any newly installed mod or bundled resource mesh carrying the same export defect.

Sanitizing `bigTriangles` during NIF stream load runs once per mesh load rather than once per lookup, at the cost of coupling to Havok's serialization path instead of adding a single unsigned comparison on `GetMeshMaterial`'s return pointer.

Returning `nullptr` instead of entry `0` on out-of-bounds indices would strip impact sounds and fall back to collision layer `0` even on single-material meshes whose sole table entry holds the author's chosen material.
