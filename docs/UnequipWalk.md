# UnequipWalk

`ActorEquipManager::UnequipAll` and `InventoryChanges::UnequipItemSlot` crash when an unequip callback removes another item from the actor's inventory and frees the `BSSimpleList` node that `InventoryChanges::VisitWornItems` saved as its next node. Crash Logger shows `SkyrimSE.exe+0231AF8`, `mov rcx, [rbx]` (for example with `RBX = 0x8000000000000000`), or `SkyrimSE.exe+0231AE5`, `mov rbx, [rdi+0x08]`, inside `VisitWornItems` (Address Library 16096), above `UnequipAll` (38899) below `papyrus::Actor::UnequipAll` or the console handler, with `` `anonymous namespace'::UnequipAllVisitor* `` in `R14` and the actor on the stack (`UnequipItemSlot`, 16114, runs the same walk for one slot).

Triggering the bug requires a mod that removes a second item during an unequip, such as mods that equip a helper item alongside body armor and remove it when the armor comes off.

## How to reproduce it
The steps need a mod that adds a helper item when an actor equips body armor, and removes it when that armor comes off:

1. Move to an open exterior cell (`cow Tamriel 14 25`), enable `tgm`, and disable AI detection (`tdetect`).
2. Spawn two opposing groups of three Storm Mages (`000E0FCC`). Remove one group from all factions, add it to `PlayerFaction` (`00000DB1`), and start combat between the groups so background allocations cycle heap blocks.
3. Every 2 seconds on the second group, call Papyrus `Actor.SetOutfit` alternating `WarlockOutfitSimple` (`001093AF`) and `WarlockOutfitWithHood` (`001093B0`), then call `Actor.UnequipAll()`.

Each outfit change equips robes on the mages, and the mod adds and equips its helper item after the robes in their inventory lists. `UnequipAll` then frees that item's list node while the walk holds it as the next node. Combat allocations overwrite the freed 16-byte block so the next iteration faults instead of stopping on zeros.

Without the fix, the game crashes at `SkyrimSE.exe+0231AF8` or `SkyrimSE.exe+0231AE5` every time within about two minutes. With the fix, it never crashes, and `CrashFixCompendium.log` records `[UnequipWalk] skipped a removed entry on FF00210C (1 so far)` (logged at 1, 10, 100 and so on). Script: [repro/unequipwalk.py](repro/unequipwalk.py).

## Where I met it
During a scripted combat test that alternated outfits and called `Actor.UnequipAll` every two seconds on fighting Storm Mages. An active mod equipped a helper item alongside body armor and removed it on unequip. `MyPreciouses.dll` sat on the stack because it hooks `UnequipAll` at its entry, without taking part in the fault.

## Why it crashes
An actor's `InventoryChanges` stores per-item state in `entryList`, a singly linked list (`BSSimpleList`) of 16-byte nodes. Each node holds an `InventoryEntryData` pointer (`+0x0`) and a `next` pointer (`+0x8`). Each `InventoryEntryData` holds the item form (`+0x0`) and an `extraLists` chain (`+0x8`) whose `ExtraWorn` and `ExtraWornLeft` entries mark worn items.

`InventoryChanges::VisitWornItems` walks `entryList` and calls a visitor on each worn armor piece, weapon, ammo stack, or torch. On each node it reads `entry` (`[node]`), reads `entry->extraLists` (`[entry+0x8]`), and advances its loop variable to `node->next` (`[node+0x8]`) before it calls `visitor->Visit(entry)`.

`UnequipAll` passes `UnequipAllVisitor` to `VisitWornItems`, and its `Visit` calls `ActorEquipManager::UnequipObject` on the worn entry. `UnequipItemSlot` passes `UnequipArmorFunctor`, which calls `UnequipObject` on armor matching the requested biped slot.

When a mod adds and equips a helper item alongside robes, that item's node sits after the robes' node in `entryList`. When `UnequipAll` visits the robes, `VisitWornItems` has already saved the helper item's node as the next node to visit.

Inside `UnequipObject`, the mod's unequip hook calls `RemoveItem` on that helper item on the same thread. `RemoveItem` unlinks that node from `entryList` and frees both the 16-byte node and its `InventoryEntryData`.

When `Visit` returns, the next iteration of `VisitWornItems` reads the freed node. The allocator writes its free-list link into the node's first 8 bytes, which `VisitWornItems` loads into `RDI` as `entry`. If those 8 bytes hold a tagged or unmapped value, the `[rdi+0x8]` read faults at `SkyrimSE.exe+0231AE5`. If they point to another free 16-byte slot, `VisitWornItems` loads that slot's second 8 bytes into `RBX` as `extraLists`. Non-pointer data there faults at `SkyrimSE.exe+0231AF8` (`mov rcx, [rbx]`). `RBX = 0x8000000000000000` in the crash log is an array capacity flag left in that reused slot.

## The code, with the fix in
`InventoryChanges::VisitWornItems`, as the game ships it (decompiled):

```c
// SkyrimSE+231AA0 (Address Library 16096)
void InventoryChanges::VisitWornItems(InventoryChanges* this, IItemChangeVisitor* visitor)
{
    Node* node = this->entryList;                                // this + 0x0
    uint32_t res = 1;                                            // 1: kContinue
    do {
        if (!node) return;
        InventoryEntryData* entry = node->item;                  // node + 0x0: free-list link when node was freed
        if (!entry) return;
        ExtraListNode* extraLists = entry->extraLists;           // BUG (231AE5, mov rbx, [rdi+0x08]): reads freed node's target
        bool worn = false;
        node = node->next;                                       // 231AEB: saved before Visit; freed if Visit removes that item
        if (extraLists) {
            do {
                ExtraDataList* xList = extraLists->item;         // BUG (231AF8, mov rcx, [rbx]): extraLists came from a freed slot
                if (!xList) break;
                if (worn) goto filter;
                worn = xList->IsWorn(true, false);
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

`ActorEquipManager::UnequipAll`, with the patched call:

```c
// SkyrimSE+6C9DB0 (Address Library 38899)
void ActorEquipManager::UnequipAll(ActorEquipManager* this, Actor* actor)
{
    if (actor) {
        ...
        InventoryChanges* changes = actor->GetInventoryChanges();
        if (changes) {
            UnequipAllVisitor visitor{ &vtable, actor };         // rsp + 0x28
            // PATCHED: was changes->VisitWornItems(&visitor) (6C9E0F)
            UnequipWalk::WalkThunk(changes, &visitor);
        }
    }
    ...                                                          // unequip left-hand and right-hand spells
}
```

`InventoryChanges::UnequipItemSlot` (`SkyrimSE+234050`, Address Library 16114) sets up `UnequipArmorFunctor` on the stack and makes the same patched call at `+0x2E`.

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

void WalkThunk(RE::InventoryChanges* a_changes, Visitor* a_visitor)
{
    Collector worn;
    g_visitWornItems(a_changes, &worn);                          // the game's filter, with no unequip inside the walk
    for (auto* entry : worn.entries) {
        auto* list = a_changes->entryList;
        if (!list || std::ranges::find(*list, entry) == list->end()) {
            ...                                                  // removed during an earlier unequip: skip and log at 1, 10, 100, ...
            continue;
        }
        if (a_visitor->Visit(entry) != RE::BSContainer::ForEachResult::kContinue) {
            break;
        }
    }
}
```

## Why the fix looks like this
`WalkThunk` first calls `VisitWornItems` with `Collector`, which reuses the engine's worn-item and form-type filter without changing `entryList` during the walk.

Before `WalkThunk` passes a recorded `InventoryEntryData` pointer to the game's visitor, it checks that the pointer still sits in `entryList`. If an earlier unequip removed that item, `WalkThunk` skips it. It calls `a_visitor->Visit(entry)` through the visitor's vtable, so any hook on the visitor still runs.

`VisitWornItems` has 18 live call sites in the executable, and the other 16 only inspect worn items (`CalcArmorRating`, `GetWornMask`, `WornHasKeyword`, and 3D biped setup). Because the fix patches only the two calls in `UnequipAll` and `UnequipItemSlot`, those read-only paths avoid heap allocations and list scans. That call-site patch also avoids entry hooks on `UnequipAll` such as `MyPreciouses.dll`.

One case passes the `entryList` check: an unequip frees a recorded `InventoryEntryData`, and a newly added item reuses that exact address on `entryList` before its turn. The visitor then receives that live entry without crashing.

The runtime cost is one small `std::vector` allocation per `UnequipAll` or `UnequipItemSlot` call, plus one scan of `entryList` per worn item.

At startup, `Install` locates each `VisitWornItems` call by its target inside `UnequipAll` and `UnequipItemSlot`. If another plugin altered a call site, `Install` logs an error and leaves that caller unpatched. If neither call site matches, `Install` patches nothing.

## What else I considered
If `VisitWornItems` read `node->next` after `visitor->Visit(entry)` instead of before, an unequip that removed the visited item itself would still fail. `RemoveItem` frees the current node too.

An entry hook on `InventoryChanges::VisitWornItems` would cover every caller in one place. It would also allocate a vector and scan `entryList` on read-only queries like `CalcArmorRating` and `WornHasKeyword`. None of the other live callers in the executable unequips items inside its visitor.

A mod could defer its `RemoveItem` call out of the unequip stack. That stops the free for that mod alone. Any other mod or event sink that removes an item during an unequip would still hit the stale node read in engine code.
