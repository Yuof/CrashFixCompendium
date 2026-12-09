# RaceMenuTextureSet

RaceMenu 0.5.0.0-beta queues the engine's deferred texture-set task (`QueueSetTextureSet`, Address Library 36987) with a pointer to `BGSTextureSet`'s `BSTextureSet` base subobject (`form + 0x30`) instead of the `BGSTextureSet` form itself. When the task pool runs that task, `BGSTextureSet::ToShaderTextureSet` adds `0x30` a second time, lands on `textures[2]` (a `TESTexture` member), and calls virtual slot `0x25` (`+0x128`) past the end of `TESTexture`'s 7-slot vtable. Crash Logger shows:

- `EXCEPTION_ACCESS_VIOLATION`, `"Tried to execute memory at 0x000000000000"`
- `SkyrimSE.exe+03271A0` (`BGSTextureSet::ToShaderTextureSet`, `21361+0xE0`) at the top of the stack above `BSTaskPool::HandleTask` (`36991+0x233B`)
- `BGSTextureSet*` in `R15`, `TESTexture*` in `RCX` (`R15 + 0x30`), and `SkyrimSE.exe+1782A90` (`TESTexture`'s vtable) in `RAX`

Triggering the crash requires RaceMenu 0.5.0.0-beta and a NiOverride `TextureSet` override applied through RaceMenu's deferred path. RaceMenu 0.4.x passes the `BGSTextureSet` form directly and is unaffected.

## How to reproduce it
1. Place a clothed NPC next to the player, for example `player.placeatme 1347B 1` (Camilla Valerius).
2. Call `NiOverride.AddOverlays` on her reference and wait until her 3D carries the overlay node `Body [Ovl0]`.
3. Call `NiOverride.AddNodeOverrideTextureSet(ref, true, "Body [Ovl0]", 6, -1, <TextureSet 0xEAFA5>, true)`. RaceMenu applies this call immediately in-place without queueing task `0x61`.
4. Call `NiOverride.ApplyNodeOverrides(ref)` (the repro script first overwrites diffuse slot 0 with a temporary unstored path so the deferred write is distinct). RaceMenu re-applies the stored `TextureSet` override through its deferred path.

Without the fix, the next frame crashes in `BGSTextureSet::ToShaderTextureSet`. With the fix, `NiOverride.GetNodePropertyString(ref, false, "Body [Ovl0]", 9, 0)` returns `data\textures\actors\character\female\femalehead.dds` (carrying the `Data\Textures\` prefix added only by `ToShaderTextureSet`), and `CrashFixCompendium.log` records `[RaceMenuTextureSet] a texture set came in as its BSTextureSet base, passed on as the form 000EAFA5 (1 so far)`. Script: [repro/txstapply.py](repro/txstapply.py).

## Where I met it
A player shared a crash log from RaceMenu 0.5.0.0-beta on an NPC indoors, with that NPC's complexion `BGSTextureSet` in `R15`. That override most likely came from a mod applying `TextureSet` overrides to NPCs, which RaceMenu re-applies on 3D updates.

## Why it crashes
In memory, `BGSTextureSet` starts with its `TESBoundObject` base (`0x00..0x2F`), followed by its `BSTextureSet` secondary base at `+0x30`, and eight `TESTexture` members (`textures[0..7]`, `0x10` bytes each) starting at `+0x40`. Virtual slot `0x25` (`+0x128`) on `BSTextureSet` is `GetTexturePath(slot)`.

When `QueueSetTextureSet` queues task `0x61` on `BSTaskPool`, it stores the target `NiAVObject*` and the `BGSTextureSet*` form pointer in the task packet. On the main-thread task drain, `BSTaskPool::HandleTask` passes that stored pointer to `BGSTextureSet::ToShaderTextureSet`, which offsets `+0x30` to reach `BSTextureSet`, calls `GetTexturePath(0..8)` through vtable offset `+0x128`, and prepends `Data\Textures\` into a newly allocated `BSShaderTextureSet`.

In RaceMenu 0.5.0.0-beta, `SKEE::SetNiGeometryTexture` declares the third parameter of `QueueSetTextureSet` (Address Library 36987) as `RE::BSTextureSet*` rather than `RE::BGSTextureSet*`. Passing a non-null `RE::BGSTextureSet*` performs an implicit C++ base-class adjustment (`lea r8, [rsi+30h]`), storing `form + 0x30` in the task. `ToShaderTextureSet` then adds `0x30` again and lands at `form + 0x60` (`textures[2]`). Because `TESTexture`'s vtable contains only 7 entries and the memory at `+0x128` past it is zero, `call [rax+128h]` jumps to `0x0`. Crash Logger still labels `R15` (`form + 0x30`) as `BGSTextureSet` because the `BSTextureSet` secondary vtable's RTTI names `BGSTextureSet`.

Inside RaceMenu 0.5.0.0-beta, this deferred `SetNiGeometryTexture` call runs during:

- 3D-update re-application of stored node, weapon or skin overrides
- `NiOverride.ApplyNodeOverrides`, `ApplyWeaponOverrides` and `ApplySkinOverrides`
- `NiOverride.AddOverrideTextureSet`, `AddWeaponOverrideTextureSet` and `AddSkinOverrideTextureSet`
- preset application for node and skin overrides

`AddNodeOverrideTextureSet` and armor-override re-application build their `BSShaderTextureSet` inside RaceMenu's own task and do not call `QueueSetTextureSet`.

## The code, with the fix in
RaceMenu's declaration and call site (`SKEEHooks.h`, `ShaderUtilities.cpp`, RaceMenu 0.5.0):

```cpp
inline std::uint32_t SetNiGeometryTexture(RE::TaskQueueInterface* a_this, RE::NiAVObject* a_geometry, RE::BSTextureSet* a_textureSet)
{                                                          // BUG: engine function 36987 expects RE::BGSTextureSet*
	static REL::Relocation<std::uint32_t (*)(RE::TaskQueueInterface*, RE::NiAVObject*, RE::BSTextureSet*)> func{ REL::RelocationID(0, 36987) };
	return func(a_this, a_geometry, a_textureSet);
}

case OverrideVariant::kParam_ShaderTextureSet:
	RE::BGSTextureSet* textureSet = nullptr;
	UnpackValue(&textureSet, value);
	if (textureSet) {
		if (immediate) {
			...                                                // builds BSShaderTextureSet directly
		} else
			SKEE::SetNiGeometryTexture(RE::TaskQueueInterface::GetSingleton(), geometry, textureSet);
			                                                   // implicit upcast adds 0x30 (form + 0x30)
	}
```

`QueueSetTextureSet` and `BGSTextureSet::ToShaderTextureSet` (decompiled):

```c
// SkyrimSE+656D40 (Address Library 36987)
void QueueSetTextureSet(BSTaskPool* pool, NiAVObject* geometry, BGSTextureSet* textureSet)   // PATCHED: entry hooked
{
	struct { uint32_t type; NiAVObject* geometry; BGSTextureSet* textureSet; } task;
	task.type = 0x61;
	geometry->IncRefCount();
	task.geometry = geometry;
	task.textureSet = textureSet;                          // form + 0x30 when called from RaceMenu 0.5.0.0-beta
	FUN_1406595d0(pool, &task);                            // enqueue packet onto BSTaskPool
}

// SkyrimSE+3270C0 (Address Library 21361), called from BSTaskPool::HandleTask case 0x61
BSShaderTextureSet* BGSTextureSet::ToShaderTextureSet(BGSTextureSet* textureSet)
{
	auto* result = BSShaderTextureSet::Create();
	for (uint32_t i = 0; i < 9; ++i) {
		BSTextureSet* base = (BSTextureSet*)((char*)textureSet + 0x30);
		const char* path = base->GetTexturePath(i);        // BUG (3271A0, vfunc +0x128): with form + 0x30, base is
		                                                   // textures[2] (TESTexture) and slot 0x25 reads 0
		if (path && *path) {
			char full[MAX_PATH];
			strcpy_s(full, "Data\\Textures\\");
			strcat_s(full, path);
			result->SetTexturePath(i, full);
		}
	}
	return result;
}
```

The entry hook (`src/fixes/RaceMenuTextureSet.cpp`):

```cpp
void Queue(void* a_pool, RE::NiAVObject* a_geometry, RE::BGSTextureSet* a_set)
{
	// VTABLE_BGSTextureSet[0] is the form; VTABLE_BGSTextureSet[1] is its BSTextureSet base at +0x30
	if (a_set && *reinterpret_cast<const std::uintptr_t*>(a_set) == g_baseVtable) {
		a_set = reinterpret_cast<RE::BGSTextureSet*>(reinterpret_cast<std::uintptr_t>(a_set) - kBase);
		...                                                // milestone-logged at 1, 10, 100, ...
	}
	g_queue(a_pool, a_geometry, a_set);
}
```

## Why the fix looks like this
Intercepting `QueueSetTextureSet` catches every deferred RaceMenu path at the single engine choke point without binary-patching `skee64.dll`.

The vtable test is exact: a `BGSTextureSet` form starts with `VTABLE_BGSTextureSet[0]`, whereas its `BSTextureSet` subobject at `+0x30` starts with `VTABLE_BGSTextureSet[1]`. No standalone object uses that secondary vtable, so subtracting `0x30` never alters a valid `BGSTextureSet*` (such as vanilla `Actor.SetEyeTexture` or RaceMenu 0.4.x), and once RaceMenu fixes the signature, the branch simply stops firing.

## What else I considered
Binary-patching `lea r8, [rsi+30h]` inside `skee64.dll` fixes 0.5.0.0-beta directly, at the cost of tying the pattern to specific `skee64.dll` builds rather than handling any caller at the engine boundary.

Fixing `SKEE::SetNiGeometryTexture` in RaceMenu's own header to take `RE::BGSTextureSet*` removes the upcast at compile time. I submitted that one-line change upstream as RaceMenu [pull request #91](https://github.com/expired6978/SKSE64Plugins/pull/91). Once a RaceMenu release ships with it, this hook remains inert.
