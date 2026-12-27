# RemoveWornItem

`InventoryChanges::RemoveItem` (Address Library 16059) double-frees an `ExtraDataList` when removing an equipped bound weapon that carries extra data beyond its worn marker (such as tempering health, poison, or an enchantment). `RemoveItem` unequips the worn weapon first while holding a raw pointer to its `ExtraDataList`. Because unequipping a bound weapon automatically deletes the weapon from the actor's inventory and frees that `ExtraDataList`, `RemoveItem`'s subsequent recursive call frees the same `0x20`-byte block a second time.

How that double free surfaces depends on the active memory allocator:

- With `bDisableTBB = true` in Engine Fixes, Windows heap validation terminates the process immediately with exception `0xC0000374` inside `ntdll.dll`, below `EngineFixes.dll` (`Deallocate`), `SkyrimSE.exe+011BDC1`, `SkyrimSE.exe+022844B`, and `SkyrimSE.exe+022ABB3`. The last two frames are recursive `InventoryChanges::RemoveItem` calls, with the weapon and actor listed in Crash Logger's relevant objects.
- With Engine Fixes' default TBB allocator enabled, linking the same block onto TBB's free list twice creates a cycle, most often freezing the game with no crash log while a thread spins inside `rml::internal::Block::privatizePublicFreeList` (`EngineFixes.dll`).
- Also under TBB, the game can fault moments later in unrelated code (for example `SkyrimSE.exe+122AFD6`, `mov [rcx], eax`, in another NPC's obstacle avoidance), consistent with the allocator handing the double-freed block out twice.

`ntdll.dll` with `0xC0000374` alone appears in any heap corruption; the two nested `RemoveItem` frames (`+022844B` below `+022ABB3`) identify this bug specifically.

## How to reproduce it
1. Spawn a Storm Mage (`000E0FCC`) and disable its AI.
2. Add the Bound Sword (`00058F5F`) via `ObjectReference.AddItem` and equip it via `Actor.EquipItem`.
3. Call SKSE's `WornObject.SetItemHealthPercent` on the mage's right hand with `1.5`, attaching an `ExtraHealth` entry alongside `ExtraWorn`.
4. Call `ObjectReference.RemoveItem` for the Bound Sword.

With `bDisableTBB = true`, the very first removal crashes with `0xC0000374`. With TBB active, the game freezes or crashes within a few cycles. Omitting step 3 avoids the bug because `RemoveItem`'s pre-check anticipates lists holding `ExtraWorn` alone. With the fix active, the sword is removed cleanly every cycle and `CrashFixCompendium.log` records `[RemoveWornItem] 00058F5F was removed from FF000D5D while it was unequipped (1 so far)` at milestones (1, 10, 100, and so on). Script: [repro/boundremove.py](repro/boundremove.py).

## Where I met it
A player reported repeatable crashes in Sightless Pit when a script stripped a Bound Sword from a Falmer; enabling TBB turned the crash into a main-thread freeze inside `EngineFixes.dll` in the same room.

## Why it crashes
`InventoryChanges` groups an actor's items into one `InventoryEntryData` per base form, each holding a singly linked list of `ExtraDataList` instances that distinguish individual stacks (equipped state, tempering health, poison, charge, unique ID). Whenever removing an extra leaves an `ExtraDataList` empty, the engine unlinks and frees that `0x20`-byte list.

Bound weapons exist only while wielded. Inside the unequip handler (`UnequipItem`, Address Library 38920), after stripping `ExtraWorn`, the engine checks `kBoundWeapon` (`weapon->flags` bit 13) and invokes `actor->RemoveItem` directly on that weapon and its `ExtraDataList`, deleting the weapon and freeing the list.

When an external script calls `RemoveItem` on a worn weapon, `InventoryChanges::RemoveItem` initiates that unequip itself via `ActorEquipManager::UnequipObject` while keeping `worn` (its `ExtraDataList*`) in a local variable, and relies on two signals to decide whether `worn` survived the unequip:

1. `UnequipObject`'s boolean return value (`data->listFreed`), which reflects only whether stripping `ExtraWorn` *before* the bound-weapon check emptied the list.
2. A pre-unequip heuristic (`emptied`) that assumes `worn` will vanish only if it held `ExtraWorn` alone (1 entry), or `ExtraWorn` paired with `ExtraCount`, `ExtraLeveledItem`, or `ExtraOutfitItem` (2 entries).

Neither check accounts for `kBoundWeapon`'s inner `RemoveItem` call. When the bound sword also carries `ExtraHealth`, stripping `ExtraWorn` leaves 1 entry remaining (so `data->listFreed` stays `false`), and the pre-unequip heuristic sees an unrecognized second entry, leaving `emptied` `false` as well. Moments later, the bound-weapon branch inside `UnequipItem` removes the sword and frees `worn` without updating `data->listFreed`.

Back in the outer `RemoveItem`, `worn` is not cleared. `RemoveItem` then calls itself recursively to finish removing the now-unequipped item, passing the dangling `worn` pointer. Near the top of `RemoveItem`, an empty-list cleanup tests `list && list->GetCount() == 0`; because `~ExtraDataList` zeroed the list's head pointer (`+0x8`) before freeing it, `GetCount()` reads `0` from the freed block and calls `operator delete(list, 0x20)` a second time (`+0228446`).

Windows Heap immediately aborts on the duplicate free with `0xC0000374`. TBB lacks a double-free guard and pushes the block onto its per-bin intrusive free list a second time, linking the block to itself so subsequent allocator walks spin forever (or hand the same address to two live objects).

## The code, with the fix in
`UnequipItem` freeing the bound weapon's `ExtraDataList` while leaving `data->listFreed` false:

```c
// UnequipItem, SkyrimSE+6CB550 (Address Library 38920)
void UnequipItem(void* unused, Actor* actor, TESBoundObject* item, UnequipData* data)
{
    ...
    data->listFreed = FUN_1406a02a0(actor, item, data);          // true only if removing ExtraWorn already emptied data->list
    ...
    if (item->formType == FormType::Weapon && (item->flags & kBoundWeapon)) {    // item + 0x198, bit 13
        ExtraDataList* list = data->listFreed ? nullptr : data->list;
        // BUG: removes the bound weapon and frees `list`, leaving data->listFreed == false
        actor->RemoveItem(item, 1, ITEM_REMOVE_REASON::kRemove, list, nullptr, nullptr, nullptr);
    }
    ...
}
```

`InventoryChanges::RemoveItem` trusting `UnequipObject`'s return value and recursing with the freed `ExtraDataList*`:

```c
// InventoryChanges::RemoveItem, SkyrimSE+228180 (Address Library 16059)
ObjectRefHandle* InventoryChanges::RemoveItem(InventoryChanges* this, ObjectRefHandle* result, TESObjectREFR* owner,
    TESBoundObject* item, int32_t count, ITEM_REMOVE_REASON reason, ExtraDataList* list, ...)
{
    ...
    if (list && list->GetCount() == 0) {                         // reads 0 from the zeroed head pointer of the freed block
        ...                                                      // attempts to unlink `list` from the entry
        list->~ExtraDataList();
        operator delete(list, 0x20);                             // +228446: second free
        list = nullptr;
    }
    ...
    uint32_t entries = worn->GetCount();
    bool emptied = entries <= 1 ||
        (entries == 2 && (worn->GetItemCount() > 1 || worn->HasLeveledItem() || worn->HasType(kOutfitItem)));
    ...
    // PATCHED: redirected to RemoveWornItem::UnequipThunk
    bool freed = ActorEquipManager::GetSingleton()->UnequipObject(actor, item, worn, worn->GetItemCount(), ...);
    if (freed || emptied) {
        worn = nullptr;
    }
    ...                                                          // returns early if the item remained equipped
    RemoveItem(this, &handle, owner, item, count, reason, worn, ...);    // +22ABAE: passes freed `worn` when freed == false
    ...
}
```

The call wrapper (`src/fixes/RemoveWornItem.cpp`):

```cpp
// Compares pointer addresses only; never dereferences a_extra
bool HasList(RE::Actor* a_actor, const RE::TESBoundObject* a_object, const RE::ExtraDataList* a_extra)
{
    const auto* changes = a_actor->GetInventoryChanges(true);
    if (!changes || !changes->entryList) {
        return false;
    }
    for (const auto* entry : *changes->entryList) {
        if (entry && entry->object == a_object && entry->extraLists &&
            std::ranges::find(*entry->extraLists, a_extra) != entry->extraLists->end()) {
            return true;
        }
    }
    return false;
}

bool UnequipThunk(RE::ActorEquipManager* a_manager, RE::Actor* a_actor, RE::TESBoundObject* a_object,
    RE::ExtraDataList* a_extra, ...)
{
    const bool freed = g_unequip(a_manager, a_actor, a_object, a_extra, ...);
    if (freed || !a_extra || HasList(a_actor, a_object, a_extra)) {
        return freed;
    }
    ...                                                          // milestone-logged at 1, 10, 100, ...
    return true;                                                 // list no longer in inventory; RemoveItem clears `worn`
}
```

## Why the fix looks like this
`InventoryChanges::RemoveItem` already handles `freed == true` properly: that is the exact branch an unmodified bound weapon takes today. Returning `true` from `UnequipThunk` whenever `a_extra` is no longer present in the actor's `InventoryChanges` lets `RemoveItem` null out `worn` and finish cleanly.

Checking inventory membership rather than `kBoundWeapon` also covers SKSE plugins or Papyrus unequip listeners that strip or replace an item synchronously inside an unequip event, which would otherwise leave `RemoveItem` holding the same dangling `ExtraDataList*`.

`HasList` compares pointer values against live `extraLists` nodes without dereferencing `a_extra`. Even in the contrived case where a hook inside `UnequipObject` frees `a_extra` and immediately allocates a brand-new `ExtraDataList` at the identical address for the same `TESBoundObject`, that address now names a valid live list on that entry and is safe for `RemoveItem` to remove.

Redirecting only `RemoveItem`'s single `UnequipObject` call site leaves every other `UnequipObject` caller untouched, adding just one linear scan of the actor's inventory entries when a worn item is removed.

## What else I considered
Mid-function patching `UnequipItem` to set `data->listFreed = true` after the `kBoundWeapon` removal fixes vanilla bound weapons at the source, yet requires an interior hook and still fails whenever a third-party unequip hook removes a non-bound worn item mid-unequip.

Unconditionally clearing `worn = nullptr` after every `UnequipObject` call would break stack targeting on normal weapons: when an actor owns both a tempered iron sword and an untempered one, `RemoveItem` needs the surviving `ExtraDataList*` to remove the specific stack that was equipped.
