# RaceMenuOverlayRoot

RaceMenu's `SKSETaskInstallOverlay` and `SKSETaskRevertOverlay` crash on a job thread when they run while an actor's 3D is loading and pass a null skeleton (`Get3D()`) into `NiNode::GetObjectByName`. Crash Logger shows `EXCEPTION_ACCESS_VIOLATION` reading address `0` inside `skee64.dll` above `Job_Post_process` (`SkyrimSE.exe+06D356F`, Address Library 39092):

- Install path (`SKSETaskInstallOverlay`, `SKSETaskUpdateOverlays` and a body `BSTriShape` among the objects): `skee64.dll+00D9830` (`mov rax, [rsi]`, `RSI = 0`) in RaceMenu 0.4.20, or `skee64.dll+0194822` (`mov rax, [rdi]`, `RDI = 0`) in 0.5.0.0-beta
- Reset path (`SKSETaskRevertOverlay` and `SKSETaskRevertOverlays` among the objects): `skee64.dll+00D47E2` in 0.4.20, or `skee64.dll+018B08D` in 0.5.0.0-beta (`mov rax, [rcx]`, `RCX = 0`)

Triggering the bug requires RaceMenu and an actor with body overlays. RaceMenu enables overlays on the player by default, on every actor when `bPlayerOnly=0` is set in `skee64.ini`, and on individual NPCs when a mod calls `NiOverride.AddOverlays`.

**This fix has a behavior caveat when an overlay update is skipped.** See "Why the fix looks like this".

## How to reproduce it
1. Place a clothed NPC next to the player, for example `player.placeatme 1347B 1` (Camilla Valerius).
2. Call `NiOverride.AddOverlays` on her reference (with [devbench](https://github.com/alandtse/devbench)'s `papyrus call` or a console Papyrus runner) and wait until her 3D has the overlay node `Body [Ovl0]`.
3. Repeat 10 times: `Disable` her, wait until `Is3DLoaded` is false, `Enable` her, and call `NiOverride.AddOverlays` on her in a loop for 4 seconds while her 3D loads. Calling `NiOverride.RevertOverlays` instead exercises the reset path.

Without the fix, the game crashes in `skee64.dll` during the reloads on both paths. With the fix, neither path crashes, `CrashFixCompendium.log` records `[RaceMenuOverlayRoot] skipped a RaceMenu overlay on an actor whose skeleton is not set yet (1 so far)` (or `overlay reset`, at 1, 10, 100 and so on), and `Body [Ovl0]` is present again after the reloads. Script: [repro/overlayswap.py](repro/overlayswap.py).

## Where I met it
A player sent me a crash log from RaceMenu 0.5.0.0-beta on an NPC in an inn shortly after loading a save (`skee64.dll+0194822`, `RDI = 0`). After a save loads, RaceMenu queues an overlay update and a revert for each actor with overlays while nearby actors are still loading their 3D, which is the most likely route in that log. Reproducing the window with the 3D reloads above hit the same fault on both RaceMenu 0.4.20 and 0.5.0.0-beta.

## Why it crashes
An actor's `BipedAnim` holds each worn armor slot's form, armor addon and cloned scene-graph node (`partClone`). RaceMenu's body overlays are extra copies of the body geometry with their own textures, attached alongside the body shape inside a worn piece under the skeleton's `NPC Root [Root]` bone.

RaceMenu builds overlays in `SKSETaskUpdateOverlays`, an SKSE task. For each overlay slot it runs `SKSETaskInstallOverlay`, which walks the actor's biped through `VisitBipedNodes`. That walk reads `BipedAnim` from the actor, fetches the skeleton from `Get3D()`, and invokes a callback on every populated `partClone`. The install callback finds the first skinned body geometry in the armor node and calls `GetObjectByName("NPC Root [Root]")` on the skeleton. The revert task (`NiOverride.RevertOverlays`, preset loads, and every save load for each actor with overlays) uses the same walk and passes the skeleton to `OverlayInterface::ResetOverlay`, which calls `GetObjectByName` on it to locate the overlay node.

The engine builds an NPC's 3D before publishing it on the reference. `TESNPC::Clone3D` allocates `BipedAnim` and stores it on the actor, loads the skeleton model, and binds the biped and worn pieces to that skeleton. Only after `Clone3D` returns does the caller store the model as the actor's 3D via `Set3D`. During that window the actor already has a populated `BipedAnim`, while `Get3D()` still returns null to other threads.

SKSE dispatches queued tasks from `Job_Post_process` on a worker thread alongside the main frame. When an overlay or revert task runs during that `Clone3D` window, `VisitBipedNodes` sees the populated biped and passes a null skeleton pointer to the callback. `RSI = 0` (0.4.20 install), `RDI = 0` (0.5.0.0-beta install) and `RCX = 0` (both builds' `ResetOverlay`) in the crash logs are that null skeleton.

## The code, with the fix in
RaceMenu's biped walk, from its source (`NifUtils.cpp`, RaceMenu 0.5.0):

```cpp
void VisitBipedNodes(RE::TESObjectREFR* refr, std::function<void(bool, std::uint32_t, RE::NiNode*, RE::TESForm*, RE::TESForm*, RE::NiAVObject*)> functor)
{
	for (std::int32_t k = 0; k <= 1; ++k)                          // third person, then first person
	{
		auto& bipedSmart = refr->GetBiped1(k == 1);
		auto* weightModel = bipedSmart.get();
		if (!weightModel)
			continue;                                              // no biped: nothing to walk

		RE::NiNode* rootNode = refr->Get3D(k == 1) ? refr->Get3D(k == 1)->AsNode() : nullptr;
		// null while the 3D loads, while partClone entries are already populated
		for (std::int32_t i = 0; i < RE::BIPED_OBJECTS::kTotal; ++i)
		{
			auto& data = weightModel->objects[i];
			if (data.partClone.get())
				functor(k == 1, static_cast<std::uint32_t>(i), rootNode, data.item, data.addon ? static_cast<RE::TESForm*>(data.addon) : nullptr, data.partClone.get());
		}
		...                                                        // same loop over bufferedObjects
	}
}
```

The install callback in `SKSETaskInstallOverlay::Run` (`OverlayInterface.cpp`):

```cpp
VisitArmorAddon(actor, armor, foundAddon, [&](bool isFirstPerson, RE::NiNode* skeleton, RE::NiAVObject* armorNode)
{
	// PATCHED by entry stub: if (!skeleton) return;
	RE::BSGeometry* firstSkin = GetFirstShaderType(armorNode, ...);   // body shape inside the worn piece
	if (firstSkin)
	{
		RE::BSFixedString rootName("NPC Root [Root]");
		RE::NiAVObject* root = skeleton->GetObjectByName(rootName);   // BUG: skeleton == nullptr
		...
	}
});
```

`OverlayInterface::ResetOverlay`, called by `SKSETaskRevertOverlay`'s callback with the same skeleton:

```cpp
void OverlayInterface::ResetOverlay(const char* nodeName, RE::TESObjectREFR* refr, RE::BSGeometry* source, RE::NiNode* destination, RE::BGSTextureSet* textureSet, bool resetDiffuse)
{
	// PATCHED by entry stub: if (!destination) return;
	...
	RE::BSFixedString overlayName(nodeName);
	RE::NiAVObject* foundNode = destination->GetObjectByName(overlayName);   // BUG: destination == nullptr
	...
}
```

`TESNPC::Clone3D`, which publishes `BipedAnim` on the actor before `Set3D` stores the finished model:

```c
// SkyrimSE+3BB600 (Address Library 24721)
NiAVObject* TESNPC::Clone3D(TESNPC* npc, Actor* actor)
{
	...
	BSTSmartPointer<BipedAnim> biped = actor->GetBiped2();
	if (!biped) {
		biped = FUN_140212340(alloc, actor, 0);                    // 15655: allocate BipedAnim
		actor->SetBiped(biped);                                    // visible to worker threads from here on
	}
	NiAVObject* model = FUN_1402726A0(npc, actor);                 // 17667: load the skeleton model
	if (NiAVObject::GetBoneFromName(model, ..., true)) {
		FUN_1402124C0(biped, model);                               // 15657: bind biped to model's NPC Root [Root]
		NiAVObject::Update(model);
	}
	return model;                                                  // caller's Set3D stores it as the actor's 3D
}
```

The fix changes no instructions in `SkyrimSE.exe`. It matches the install callback and `ResetOverlay` in `skee64.dll` by masked byte patterns, copies each entry's prologue into a nearby stub, and writes a 5-byte `jmp` at each entry (`src/fixes/RaceMenuOverlayRoot.cpp`). The install callback's stub:

```asm
mov  rax, [r8]               ; skeleton (callback's 2nd parameter, passed by reference in r8)
test rax, rax
jz   skip
mov  r11, rsp                ; relocated prologue instructions
mov  [r11+18h], rbx          ; (0.5.0.0-beta: mov [r11+10h], rdx)
jmp  [rip+0]                 ; back to entry + 7
skip:
sub  rsp, 28h
call OnSkipOverlay           ; milestone-logged counter
add  rsp, 28h
ret                          ; return before touching skeleton
```

`ResetOverlay`'s stub has the same shape with `mov rax, [rsp+28h]` (its fifth argument, `destination`) and its own relocated prologue (`push rsi`, `push rdi`, `sub rsp, 38h` on 0.4.x, `mov [rsp+8], rbx` on 0.5.0.0-beta).

## Why the fix looks like this
Both checks sit at the functions that dereference the skeleton rather than inside `VisitBipedNodes`. `VisitBipedNodes` also runs RaceMenu's body morphs, shader overrides and dyes, whose callbacks operate on `partClone` directly without reading the skeleton and must still run when mods such as OBody apply presets during a 3D load. Guarding `ResetOverlay` directly also covers plugins that trigger `RevertOverlay` or `RevertOverlays` through RaceMenu's messaging interface.

`Install` scans `skee64.dll`'s executable sections with masked byte patterns that leave RIP-relative displacements and call offsets wild. One pair of patterns matches every Anniversary Edition release from RaceMenu 0.4.19.9 through 0.4.20 (Steam and GOG), and the second pair matches 0.5.0.0-beta, requiring an exact count of one match per function. Older builds such as 0.4.16 match neither. Any unrecognized build is left unpatched and logged. Because SKSE's default trampoline is allocated near `SkyrimSE.exe` and can sit more than 2 GB away from `skee64.dll`, `Install` allocates its own stub page within `rel32` reach of `skee64.dll`.

The runtime cost is one pointer load and test per call to the install callback or `ResetOverlay`. Skips log at 1, 10, 100 and so on.

**The behavior change.** When an overlay update runs while an actor's skeleton is still null, the install callback returns without attaching overlays on that pass. If the actor already had overlays, RaceMenu's armor-attach hook calls `BuildOverlays` with the new skeleton as worn pieces attach, restoring them automatically. Two paths rely on the queued task alone: on save load or a new game, RaceMenu builds overlays only through its queued update, and a mod's first `NiOverride.AddOverlays` call on an NPC during a 3D load can run after her worn pieces have already attached. An actor caught in that window has no overlays until her next armor change or 3D reload (with `bPlayerOnly=0`, that can include any NPC on load). Skipping `ResetOverlay` loses nothing because an unset 3D has no overlay nodes to clear.

## What else I considered
Skipping `VisitBipedNodes` when `Get3D()` is null (as RaceMenu pull request #59 does on the 0.4 branch) stops the install crash in one place, but it also drops body-morph, override and dye walks that run safely during a 3D load, misses direct `ResetOverlay` calls, and has not shipped in a release.

Re-queueing `SKSETaskUpdateOverlays` onto a later frame while the actor's biped exists and `Get3D()` is null would avoid the missing-overlay window on save load and first `AddOverlays`. Inside RaceMenu itself, bouncing the retry through the UI task queue works cleanly (queueing directly back onto `BSTaskPool` from inside a task would run again in the same drain pass), whereas synthesizing and re-queueing RaceMenu's internal task objects from another DLL would tie the fix to RaceMenu's internal class layout across versions. So that part went into RaceMenu instead: my pull request [#90](https://github.com/expired6978/SKSE64Plugins/pull/90) for its 0.5 code adds the same two null checks and the re-queue. A RaceMenu build with it makes this fix unnecessary for that build.
