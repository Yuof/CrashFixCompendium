# UnequipWalk

`InventoryChanges::VisitWornItems` (Address Library 16096) iterates over an actor's inventory list and invokes a visitor on each worn item. Because it caches the next list node before calling the visitor, any visitor that unequips an item while a mod removes a second item during that callback leaves the loop holding a freed pointer. Two categories of callers unequip items inside `VisitWornItems`:

- `ActorEquipManager::UnequipAll` (38899) and `InventoryChanges::UnequipItemSlot` (16114), invoked from `papyrus::Actor::UnequipAll` or the console handler
- third-party SKSE plugins that invoke `VisitWornItems` directly, such as Skyrim Outfit System SE Revived 0.6.0, which unequips conflicting armor inside its visitor on every armor equip

Crash Logger or Windows Event Viewer (Event ID 1000 on `SkyrimSE.exe`) reports one of four fault offsets in or below `VisitWornItems`:

- `SkyrimSE.exe+0231AF8`, `mov rcx, [rbx]` (for example with `RBX = 0x8000000000000000`)
- `SkyrimSE.exe+0231AE5`, `mov rbx, [rdi+0x08]`
- `SkyrimSE.exe+0CC90CF`, `cmp [rdi], eax` in `BSReadWriteLock::LockForRead` (68233), below `ExtraDataList::IsWorn` (11696) and `VisitWornItems`
- `SkyrimSE.exe+015F0D8`, `movzx edi, byte ptr [rax+0x02]` in `ExtraDataList::IsWorn` below `VisitWornItems`

Instead of faulting, a worker thread can also hang spinning in `LockForRead` under `IsWorn` while the main thread waits on the job list. When Outfit System sits on the call stack, Crash Logger may write no crash log, leaving only the Windows Event Viewer entry. Reproducing either failure requires a mod that removes an extra item during an unequip, such as mods that attach a helper item alongside body armor and delete it when the armor comes off.

## How to reproduce it
With such a helper-item mod active:

1. Move to an open exterior cell (`cow Tamriel 14 25`), enable `tgm`, and disable AI detection (`tdetect`).
2. Spawn two opposing groups of three Storm Mages (`000E0FCC`). Remove one group from all factions, add it to `PlayerFaction` (`00000DB1`), and start combat between the groups so background allocations cycle heap blocks.
3. Every 2 seconds on the second group, call Papyrus `Actor.SetOutfit` alternating `WarlockOutfitSimple` (`001093AF`) and `WarlockOutfitWithHood` (`001093B0`), then call `Actor.UnequipAll()`.

Each outfit swap equips robes on the mages, and the mod appends and equips its helper item after the robes in `entryList`. `UnequipAll` then frees that helper node after `VisitWornItems` has already saved it as its next step. Ongoing combat allocations overwrite the freed 16-byte block so the following iteration faults instead of terminating on zeros.

With Skyrim Outfit System SE Revived 0.6.0 installed, step 3 can replace `Actor.UnequipAll()` with `Actor.EquipItem` alternating Iron Armor (`00012E49`) and Elven Armor (`000896A3`). Each equip triggers Outfit System's conflict check, which unequips the previously worn cuirass from inside `VisitWornItems`.

Without the fix, every run fails within about two minutes: `UnequipAll` crashes at `SkyrimSE.exe+0231AF8` or `+0231AE5`, while the armor-equip path crashes at `+0231AF8`, `+0CC90CF` or `+015F0D8` or hangs in `LockForRead`. With the fix, neither path fails, and `CrashFixCompendium.log` records `[UnequipWalk] skipped a removed entry on FF00210C (1 so far)` (logged at 1, 10, 100 and so on). Script: [repro/unequipwalk.py](repro/unequipwalk.py).

## Where I met it
First during a scripted combat run that alternated outfits and called `Actor.UnequipAll` every two seconds on fighting Storm Mages while an active mod added and removed a body-armor helper item. `MyPreciouses.dll` appeared on the stack because it hooks `UnequipAll` at its entry, without playing a role in the crash.

A player on the mod page later reported `+0231AE5` while transferring items with a follower in a modlist that ships Skyrim Outfit System SE Revived. Taking worn pieces makes a follower re-dress, and handing over better gear triggers an equip too, so that crash most likely entered `VisitWornItems` through Outfit System's conflict check.

## Why it crashes
An actor's `InventoryChanges` stores per-item state in `entryList`, a singly linked list (`BSSimpleList`) of 16-byte nodes holding an `InventoryEntryData` pointer (`+0x0`) and a `next` pointer (`+0x8`). Each `InventoryEntryData` points to the item form (`+0x0`) and an `extraLists` chain (`+0x8`) of `ExtraDataList` objects. `ExtraWorn` and `ExtraWornLeft` mark equipped items, and each `ExtraDataList` carries its own read-write lock (`+0x18`).

`InventoryChanges::VisitWornItems` scans `entryList` for worn armor, weapons, ammo stacks, or torches. At each node it loads `entry` (`[node]`) and `entry->extraLists` (`[entry+0x8]`), then advances its loop variable to `node->next` (`[node+0x8]`) before invoking `visitor->Visit(entry)`. Checking whether an item is equipped calls `ExtraDataList::IsWorn`, which acquires that list's read lock.

`UnequipAll` passes `UnequipAllVisitor` to `VisitWornItems`, whose `Visit` calls `ActorEquipManager::UnequipObject` on each worn entry. `UnequipItemSlot` passes `UnequipArmorFunctor` to unequip armor occupying a target biped slot. Outfit System hooks the engine's equip slot-conflict check and passes its own visitor to `VisitWornItems`, calling `UnequipObject` on any worn armor sharing the incoming piece's slot. Because `UnequipObject` runs standard unequip hooks and event sinks, a secondary item removal during that callback most likely frees the node or extra list on Outfit System's path as well.

When a mod appends an equipped helper item after a mage's robes, its node immediately follows the robes' node in `entryList`. Visiting the robes leaves `VisitWornItems` holding the helper node as the next node to inspect. Inside `UnequipObject`, the mod's callback invokes `RemoveItem` on that item on the current thread. `RemoveItem` unlinks the 16-byte node and frees it along with its `InventoryEntryData` and extra lists.

Once `Visit` returns, `VisitWornItems` dereferences the freed node. The allocator stores its free-list link in the node's first 8 bytes, which load into `RDI` as `entry`. A tagged or unmapped address faults immediately on `[rdi+0x8]` at `SkyrimSE.exe+0231AE5`. If the link points to another free 16-byte slot, that slot's second word loads into `RBX` as `extraLists`, and non-pointer data there faults on `mov rcx, [rbx]` at `+0231AF8` (`RBX = 0x8000000000000000` is an array capacity flag left in reused heap memory). If `extraLists` reaches a freed or overwritten `ExtraDataList`, `IsWorn` faults acquiring its lock at `+0CC90CF` or reading its presence bitmask at `+015F0D8`. When reused memory leaves high bits set in the lock word (such as `0x1904A804` in one hang dump), `LockForRead`'s 28-bit compare-exchange never matches and spins forever.

## The code, with the fix in
`InventoryChanges::VisitWornItems`, as the game ships it (decompiled):

```c
// SkyrimSE+231AA0 (Address Library 16096)
void InventoryChanges::VisitWornItems(InventoryChanges* this, IItemChangeVisitor* visitor)
{
    // PATCHED: the first instruction (mov [rsp+0x10], rbx) is now a jump to UnequipWalk::WalkThunk. The original runs
    // from a stub: that instruction, then a jump back to +0x5.
    Node* node = this->entryList;                                // this + 0x0
    uint32_t res = 1;                                            // 1: kContinue
    do {
        if (!node) return;
        InventoryEntryData* entry = node->item;                  // node + 0x0: free-list link when node was freed
        if (!entry) return;
        ExtraListNode* extraLists = entry->extraLists;           // BUG (231AE5, mov rbx, [rdi+0x08]): reads freed node's target
        bool worn = false;
        node = node->next;                                       // 231AEB: saved before Visit, freed if Visit removes that item
        if (extraLists) {
            do {
                ExtraDataList* xList = extraLists->item;         // BUG (231AF8, mov rcx, [rbx]): extraLists came from a freed slot
                if (!xList) break;
                if (worn) goto filter;
                worn = xList->IsWorn(true, false);               // BUG (0CC90CF in IsWorn's LockForRead, 015F0D8 in IsWorn): xList freed
                extraLists = extraLists->next;
            } while (extraLists);
            if (worn) {
filter:
                ...                                              // armor with biped slots, weapon with equip type, ammo, or light
                res = visitor->Visit(entry);                     // 231B7F: vtable + 0x8
            }
        }
    } while (res == 1);
}
```

The visitor in `UnequipAll`:

```c
// SkyrimSE+6CCE70 (Address Library 38942)
uint32_t UnequipAllVisitor::Visit(UnequipAllVisitor* this, InventoryEntryData* entry)
{
    if (!this->actor || !entry || !entry->object) {              // this + 0x8: the actor
        return 1;
    }
    ExtraDataList* wornMain = entry->GetWornExtraDataList(true);
    ExtraDataList* wornLeft = entry->GetWornExtraDataList(false);
    ...                                                          // stack count for ammo (formType 0x2A)
    // UnequipObject runs hooks and event sinks that can call RemoveItem on another entry in entryList
    if (wornMain) {
        ActorEquipManager::GetSingleton()->UnequipObject(this->actor, entry->object, wornMain, ...);
    }
    if (wornLeft) {
        ActorEquipManager::GetSingleton()->UnequipObject(this->actor, entry->object, wornLeft, ...);
    }
    return 1;
}
```

Outfit System's visitor (`Patches.cpp`, `FixEquipConflictCheck`, shortened) has the same shape:

```cpp
VisitorReturn Visit(RE::InventoryEntryData* data) override
{
    auto form = data->object;
    if (form && form->formType == RE::FormType::Armor) {
        auto armor = skyrim_cast<RE::TESObjectARMO*>(form);
        if (armor && RE::TESObjectARMOAugments::TestBodyPartByIndex(armor, this->conflictIndex)) {
            // inside VisitWornItems: calls UnequipObject while the list scan is open
            RE::ActorEquipManager::GetSingleton()->UnequipObject(this->target, form, nullptr, 1, ...);
        }
    }
    return VisitorReturn::kContinue;
}
```

The fix functions (`src/fixes/UnequipWalk.cpp`):

```cpp
struct Collector : Visitor
{
    RE::BSContainer::ForEachResult Visit(RE::InventoryEntryData* a_entry) override
    {
        entries.push_back(a_entry);
        return RE::BSContainer::ForEachResult::kContinue;
    }

    std::vector<RE::InventoryEntryData*> entries;
};

// Every call of VisitWornItems lands here
void WalkThunk(RE::InventoryChanges* a_changes, Visitor* a_visitor)
{
    if (...) {                                                   // a visitor of the engine that only reads
        g_visitWornItems(a_changes, a_visitor);
        return;
    }
    Collector worn;
    g_visitWornItems(a_changes, &worn);                          // the game's walk and filter, with nothing changing entryList
    for (auto* entry : worn.entries) {
        auto* list = a_changes->entryList;
        if (!list || std::ranges::find(*list, entry) == list->end()) {
            ...                                                  // removed during an earlier visit: skip and log at 1, 10, 100, ...
            continue;
        }
        if (a_visitor->Visit(entry) != RE::BSContainer::ForEachResult::kContinue) {
            break;
        }
    }
}
```

## Why the fix looks like this
Every walk enters at one address. Hooking `VisitWornItems` there guards engine callers, plugins that invoke it directly, and hooks chained onto its call sites. Patching callers one by one would miss any unknown plugin with an unequipping visitor.

`WalkThunk` first invokes the original `VisitWornItems` with `Collector`, reusing the engine's worn-state and form-type filter while `entryList` cannot mutate. It then re-checks each recorded `InventoryEntryData` pointer in `entryList` before forwarding it through `a_visitor->Visit(entry)`, skipping entries deleted during an earlier visit and preserving vtable hooks on the caller's visitor.

Eight of the engine's visitors only read and run often: the armor rating, `GetWornMask`, `WornHasKeyword`, the keyword count, the clothing value, the warmth rating and two more. `WalkThunk` recognizes them by their vtable and hands them straight to the original walk. With armor perks that test worn keywords, the inventory menu starts such walks for every row, and an `entryList` search per worn item would add seconds to opening a very large inventory.

Every other visitor, including all visitors of other plugins, takes the guarded path. Each guarded pass adds one small `std::vector` allocation plus a linear `entryList` check per worn item. Visitors that stop early still break on the matching return code. If an unequip frees a recorded `InventoryEntryData` and a newly added item reuses that exact heap address on `entryList` before its turn, the visitor receives that live entry without faulting.

Another plugin can hook the entry of `VisitWornItems` first, as Inventory Lag Fix 1.2.0 does to cache the worn items during an armor rating calculation. `Install` then chains to it: `WalkThunk` takes the entry, and its call of the original walk goes to that plugin's hook.

## What it doesn't cover
Concurrent removals from another thread remain unguarded. `InventoryChanges` has no lock on `entryList`, and `VisitWornItems` also runs on worker threads during condition checks and queued 3D updates, so another thread can still free an entry between collection and visit.

## What else I considered
Patching only the `VisitWornItems` call sites inside `UnequipAll` and `UnequipItemSlot` is what 1.10.0 did. That leaves every plugin that unequips from inside its own `VisitWornItems` call exposed, including Outfit System on every armor equip.

Changing Outfit System's `FixEquipConflictCheck` to collect conflicting armor pieces first and unequip them after `VisitWornItems` returns would fix that mod at the source, while leaving any other plugin with a similar visitor unguarded.

Advancing `node->next` after `visitor->Visit(entry)` instead of before fails whenever an unequip deletes the currently visited item itself, because `RemoveItem` frees the current node too.

Deferring `RemoveItem` out of the unequip callback inside a helper-item mod would avoid the mid-unequip free for that single mod, leaving every other mod or event sink that removes items during an unequip able to trigger the engine's stale node read.
