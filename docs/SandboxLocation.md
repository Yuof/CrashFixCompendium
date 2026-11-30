# SandboxLocation

The game crashes while NPCs are idling in a town or a camp. The crash log says `SkyrimSE.exe+070A2EE`, `call [rax+0x28]` with RAX = 0, reading address 0x28. On the stack is the random-scene check (Address Library 39736), called from `RunPackageStepHigh` (39637) on an AI job thread. Two NPCs are among the objects: the asking NPC and the target NPC.

This requires an NPC on a sandbox package anchored to a marker, and a mod that deletes that marker while the package remains active. SeverActions gives NPCs routines that work this way. The faulting call reads the freed block's first 8 bytes as a vtable pointer (giving `RAX = 0` when zeroed, or a crash at an invalid pointer or slot). Because the crash happens later on an AI job thread inside engine code, neither the faulting address nor the stack names the mod that deleted the marker.

## How to reproduce it
The steps need a test plugin and Papyrus calls:

1. A test plugin gives Saffir (`0001A66C`) a sandbox package "near linked reference" with a radius of 300 units.
2. Move to an empty exterior cell near a cell border (for example `cow Tamriel 2 -3`, so no adjacent NPC puts Saffir in a random conversation already) and move Saffir to the player. A script places a persistent XMarker 700 units across the border with `PlaceAtMe(XMarker, 1, true, false)` and links Saffir to it with `PO3_SKSEFunctions.SetLinkedRef`.
3. Console: `resetai` on Saffir. Her package restarts and resolves the marker; she sandboxes in the cell across the border (outside the player's cell, which is required for step 5's 3D reload to run the package visitor).
4. A script clears the link and calls `Disable()` and `Delete()` on the marker, as SeverActions does when ending a routine.
5. `SetRace` on Saffir to another race and back. Each race change reloads her 3D.

Step 5 must run before Saffir's own next AI step after step 4. A test plugin skips her AI steps in that window so the order is deterministic. In normal play, a loading screen (a door, a fast travel, a cell border crossing) creates the same window because no AI step runs while cells attach and 3D loads.

Without the fix, her next AI step calls through the freed sandbox area once for each nearby high-process NPC that passes the conversation checks. What happens depends on what occupies the freed block: a zeroed first word crashes reading `0x28` (`RAX = 0`); an invalid vtable or slot pointer crashes jumping to an invalid address; another valid vtable produces a silent wrong virtual call. With the fix, `CrashFixCompendium.log` records `[SandboxLocation] cleared a freed sandbox area of 0001A66C (vtable 0x...): distance test instead (1 so far)` (logged at 1, 10, 100 and so on), and the game continues without calling through the freed object.

Scripts: [repro/sandboxloc.py](repro/sandboxloc.py) runs the steps. [repro/zzTestSbF1.psc](repro/zzTestSbF1.psc) is the Papyrus side. [repro/sandbox_hold.cpp](repro/sandbox_hold.cpp) is the hook that skips her AI steps.

## Where I met it
A player sent me two crash logs from Whiterun market, both with Saffir as the asking NPC. That load order runs SeverActions (driven by SkyrimNet), which gives NPCs routines around markers it places and deletes. This was most likely the path in that game; the logs do not name the marker.

## Why it crashes
An NPC on a sandbox package moves and uses idle markers inside a bounded area. The package stores the area as a `BGSAIWorldLocation` object: a radius around a reference, a radius around a point, or an interior cell. For a sandbox "near linked reference", the area stores the linked reference by handle.

The NPC's high-process data also holds a raw pointer to that area (`HighProcessData+0x28`, referred to below as the area pointer). The sandbox update writes it whenever it is null.

The random-scene check reads the area pointer. Before the NPC starts a random conversation with a target NPC, the check calls the area's range test to check whether the target is inside the area. When the area pointer is null, it falls back to a fixed distance test: 900 units outdoors, 500 indoors.

The NPC's AI step runs three operations in order:

1. It runs the random-scene check once per NPC in the high-process list. The check validates the target NPC first and reads the area pointer only for a target that can take part in a conversation.
2. It sets the area pointer to null.
3. It runs the package. The sandbox update writes the current area into the null pointer.

When a mod deletes the marker, the engine garbage-collects the reference once no script holds a handle to it, and the area's handle becomes invalid. The sandbox package remains active.

If the NPC's own AI step runs next, no dangling pointer is created. Its check still reads a live area object, the step sets the area pointer to null, and the sandbox update then detects the invalid area, frees it and resolves a new one while the area pointer is already null.

A package visitor can run before the NPC's next AI step. A visitor walks the NPC's procedure tree and invokes a callback on each procedure; the engine runs one when the NPC's 3D loads (outside the player's cell or during a loading screen) or when `MoveToPackageLocation` executes. The sandbox callback validates the area, finds it invalid, frees the old object and resolves a new one without clearing `HighProcessData+0x28`. On the NPC's next AI step, the random-scene check calls through the freed object. `RAX = 0` in the crash log is that object's vtable pointer: its first 8 bytes read `0`.

Deleting a marker reaches this state only while the NPC keeps the same package; switching packages clears the area pointer and ends the old sandbox. SeverActions re-adds its sandbox overrides on cell load without removing the prior copy, and its teardown removes one copy. According to SeverActions' comments, PapyrusUtil stacks duplicate overrides, leaving the package active after the marker is deleted; package re-evaluation is also deferred if the NPC is mid-transition on furniture.

## The code, with the fix in
The random-scene check, as the game ships it (decompiled):

```c
// SkyrimSE+70A1B0 (Address Library 39736)
uint32_t TryStartRandomScene(Actor** asker, ObjectRefHandle* targetHandle)
{
    Actor* target = targetHandle->get();
    uint32_t result = 1;                                         // 1: no scene, continue the loop
    if (target && *asker) {
        ...                                                      // the target has no scene, is not in a random scene,
                                                                 // is not the asker or the player; both can talk
        AIProcess* process = (*asker)->currentProcess;           // asker + 0xF8
        BGSAIWorldLocation* area = nullptr;
        if (process->high) {                                     // process + 0x10
            area = process->high->sandboxArea;                   // + 0x28, the area pointer
        }
        float range = (*asker)->parentCell->IsInteriorCell() ? 500.0f : 900.0f;
        if (area == nullptr) {
            if (target->GetDistanceSquared(*asker) > range * range) {
                goto done;
            }
        } else if (!area->IsInRange(target)) {                   // BUG: vtable + 0x28 of a freed area
            goto done;                                           // (70A2EE, call [rax+0x28])
        }
        ...                                                      // post the random-scene story event
        result = 0;
    }
done:
    ...
    return result;
}
```

The free, in the sandbox procedure's vtable slot 9. The visitor callbacks invoke it when the area is invalid:

```c
// SkyrimSE+476140 (Address Library 28991)
void BGSProcedureSandbox::Func9(ExecContext* context)
{
    SandboxExecState* exec = context->execState;                 // context + 0x8
    if (exec->area == nullptr || !exec->area->IsValid()) {       // exec + 0x28; IsValid = vtable + 0x90: the
                                                                 // reference's handle is valid and it has a cell
        ResolveLocationParam(this, context, 0, &exec->area);     // 476196: frees the old area, writes the new one.
                                                                 // BUG: HighProcessData+0x28 still holds the old pointer
        if (exec->area == nullptr || !exec->area->IsValid()) {
            ExecStateContext::SetStepFailed();
        }
        ...
    }
}
```

The AI step, with the patched call:

```c
// SkyrimSE+6F20A0 (Address Library 39637)
    ...
    for (ActorHandle& handle : processLists->highActorHandles) {         // ProcessLists + 0x30, count at + 0x40
        // PATCHED: was TryStartRandomScene(&asker, &handle) (6F2913)
        if (SandboxLocation::RandomSceneThunkAE(&asker, &handle) != 1) {
            break;
        }
    }
    ...
    if (process->high) {
        process->high->sandboxArea = nullptr;                    // 6F2AA1: the step's clear
    }
    ...                                                          // the package; the sandbox update writes the area pointer
```

The second caller, the conversation check (Address Library 39316), runs the same loop and calls `RandomSceneThunkAE` as well.

The fix functions (`src/fixes/SandboxLocation.cpp`):

```cpp
void DropFreedArea(RE::Actor** a_asker)
{
    auto* high = ...;                                            // the asker's HighProcessData, or return
    auto& field = *reinterpret_cast<void**>(reinterpret_cast<std::uint8_t*>(high) + kAreaField);
    void* area = field;
    if (!area) {
        return;
    }
    // a live area starts with one of the three area vtables; a freed one starts with its base class's,
    // 0, or whatever the allocator wrote
    const auto vtable = ReadVtable(area);                        // inside __try: the page may be unmapped
    if (std::ranges::find(g_areaVtables, vtable) != std::end(g_areaVtables)) {
        return;
    }
    field = nullptr;                                             // the check falls back to its distance test
    ...                                                          // log at 1, 10, 100, ...
}

std::uint32_t RandomSceneThunkAE(RE::Actor** a_asker, void* a_targetHandle)
{
    DropFreedArea(a_asker);
    return reinterpret_cast<RandomSceneAE_t>(g_randomScene)(a_asker, a_targetHandle);
}
```

## Why the fix looks like this
The sandbox area can be freed from several paths: package visitors that re-resolve an invalid area, branch switches that end the sandbox procedure, and the sandbox's reset and destructor. The read has two call sites on AE (one on SE), so guarding the read covers every free path, including any not traced individually.

A null area pointer is a normal state for the engine. The check falls back to its distance test, and the next sandbox update stores the current area back into the pointer, so the NPC loses at most one sandbox-area range test.

The check validates the object's vtable. A live area has one of three vtables: `BGSAIWorldLocationRefRadius`, `BGSAIWorldLocationPointRadius`, or `BGSAIWorldLocationInteriorCell`. A freed area holds its base class's vtable (left by its destructor) or whatever the allocator wrote over it. The vtable read runs inside an SEH `__try` block (catching access violations and in-page errors), so an unmapped page also evaluates as freed.

One case passes the vtable check: the freed block has already been reused by another live `BGSAIWorldLocation`. The check then tests range against that other area for one conversation without crashing.

The runtime cost is one pointer check and up to three vtable comparisons per random-scene check while the NPC has a sandbox area bound. If the pointer is stale, it is cleared on the first iteration of the loop.

At startup, `Install` locates each call by its target inside its caller. If another plugin modified a call site, that caller remains unpatched and is logged as an error; if no expected call site is found, the fix patches nothing.

## What else I considered
Clearing the area pointer at the free in `BGSProcedureSandbox::Func9` would close the visitor path. The area is also freed in the sandbox's destructor, in its reset, and when a branch switch ends the sandbox; the engine clears the area pointer after most of those, but later than the free. A guard at `Func9` covers one free path, whereas guarding the read covers all of them with two patched calls on AE (one on SE).

Each mod that deletes a marker could end the package before deleting it, but the engine leaves the same dangling pointer for any mod that deletes a linked marker under an active sandbox, so the guard belongs in engine code.
