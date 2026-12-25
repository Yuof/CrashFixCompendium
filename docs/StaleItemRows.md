# StaleItemRows

Hovering an item in `ContainerMenu`, `InventoryMenu`, `BarterMenu` or `GiftMenu` crashes when the row holds a freed `ExtraDataList` pointer. Crash Logger shows `Inventory3DManager::LoadInventoryItem` (Address Library 51758) on the stack above the menu, with the hovered item and `Inventory3DManager` among the objects, in one of two forms:

- `SkyrimSE.exe+017933D`, `call [rax+0x08]`, in `ExtraDataList::GetExtraData` (12329)
- an access violation executing a heap address, with `SkyrimSE.exe+015502D` in `ExtraDataList_CopyInventoryExtras` (11592) next on the stack

The same freed pointer can also be read by the menu's own refresh, for example right after a sale. That crash has no `Inventory3DManager` on the stack:

- `SkyrimSE.exe+01792B8`, `test [r8+r9], dl`, in `ExtraDataList::GetExtraData` (12329), called from `InventoryEntryData::GetValue` (15995) under `BarterMenu::ProcessMessage` (50945)

Each menu marks its row list invalid before handling an action of its own, then rebuilds the rows on the next UI pass. Inventory changes from outside the menu, such as Papyrus or console `UnequipItem`, `DropObject` and `RemoveAllItems`, skip that flag. If an outside unequip or removal frees an item's `ExtraDataList` while the menu is open, the row keeps a dangling pointer. Taking or transferring that row can also pass the freed pointer to `InventoryChanges::RemoveItem`, which frees the block a second time and corrupts the heap.

## How to reproduce it
1. Spawn an NPC (`player.placeatme 1BCD8 1`), note its reference ID, equip body armor (`<ref>.equipitem 1396B`) and lock-equipped jewelry (`<ref>.equipitem 9171B 1`), and kill it (`<ref>.kill`).
2. Open its container menu (`<ref>.openactorcontainer 1`). The cuirass starts selected.
3. Keep the container menu open, unequip the necklace in the console (`<ref>.unequipitem 9171B`), close the console, and move the selection onto the necklace.

Step 3 frees the necklace's `ExtraDataList` while the open `ContainerMenu` row keeps its pointer. As long as the freed block's `BSExtraData` head (`+0x8`) remains `0`, the preview reads an empty list without crashing. Once another allocation reuses that `0x20`-byte block, hovering the row jumps through the overwritten bytes and faults.

Attaching [repro/stalerows_watch.cdb](repro/stalerows_watch.cdb) makes the check deterministic without waiting for heap reuse: it logs the `ExtraDataList` pointer (`R8`) passed to `LoadInventoryItem` on every hover. Without the fix, hovering the necklace passes the freed pointer on every cycle. With the fix, `CrashFixCompendium.log` logs `[StaleItemRows] stale rows in ContainerMenu: 1 row(s), first Silver Necklace (0009171B) of FF001837, refreshed (1 so far)` (at 1, 10, 100 and so on), and the rebuilt row passes `0` instead of the freed pointer. Script: [repro/stalerows.py](repro/stalerows.py).

The refresh crash requires an unequip to land between a player menu action and the refresh message that action queued. Unequip Quiver NG 1.3.1 reproduces that sequence: selling, dropping, unequipping or storing an equipped bow fires an unequip event from which a delayed SKSE task unequips the worn arrows after `updatePending` is already set. The partial refresh rebuilds only the bow's row and then reads the arrows' freed `ExtraDataList`, faulting once that `0x20`-byte block is reused. Installing the diagnostic plugin [repro/listreuse.cpp](repro/listreuse.cpp) overwrites each freed `ExtraDataList` with the `InventoryUpdateData` layout seen in the crash log: selling an equipped bow then crashes at `SkyrimSE.exe+01792B8` on the first sale every time without the update, and never with it. Script: [repro/sellbow.py](repro/sellbow.py).

## Where I met it
First from a crash log while looting a corpse after a mod script unequipped a lock-equipped accessory with `ContainerMenu` open (`+015502D` on the stack), and on a corpse wearing a Gold Ring on the cached-mesh path at `SkyrimSE.exe+017933D` (`RAX = 2`). A player later reported the `SkyrimSE.exe+01792B8` variant on the mod page after selling an item to a blacksmith, with an arrow row's freed `ExtraDataList` already reused by an `InventoryUpdateData` message.

## Why it crashes
When an item menu builds its rows, `InventoryChanges::GetInventoryItemAt` allocates a fresh `InventoryEntryData` copy per row. That copy has its own linked-list nodes for `extraLists` (`+0x8`), but inside those nodes it stores the owner's live `ExtraDataList` pointers.

Inside the menu, every player action (equip, drop, take, transfer) ends in `ItemList::Update_Impl`. That sets `ItemList::updatePending` (`+0x50`) to `1` and posts an object-less `kInventoryUpdate` message to commit the refresh. While `updatePending` is `1`, `ItemList::GetSelectedItem` returns null and bulk walks like Take All do nothing. On the next UI message pass, the menu drops the queued objects' rows, rebuilds them from the live inventories and clears `updatePending`.

Changes from outside the menu do not set `updatePending`. Papyrus and console `UnequipItem` and `DropObject` post an object-specific `kInventoryUpdate` message that appends the base form to the menu's dirty list and leaves `updatePending` at `0`. `RemoveAllItems` posts no UI message at all. Until a menu action sets `updatePending`, the menu keeps reading the old rows.

Every unequip calls `InventoryChanges_UnwearAndRestackList`. After `SetWorn(false)` removes the worn extra data, any `ExtraDataList` with no `BSExtraData` entries left is unlinked and freed (or merged into a matching stack and freed). An item equipped with `abPreventRemoval` carries only `ExtraWorn` and `ExtraCannotWear`, so unequipping it frees its `ExtraDataList` immediately while the open row still points to that `0x20`-byte block.

A pending partial refresh does not protect rows freed after the action was queued either. Committing a refresh rebuilds only the base forms listed in `queuedForms` (or every row when `queuedForms` is empty), clears `updatePending`, and immediately walks all remaining rows to tag the best gear and ammunition via `InventoryEntryData::GetValue`. Any unqueued row whose `ExtraDataList` was freed before the commit is dereferenced during that best-item pass. In the reported `BarterMenu` crash, an `InventoryUpdateData` allocation had already reused the freed `0x20`-byte block, causing `GetExtraData` to read the message's owner handle (`0x100000`) as its presence-bitmask pointer.

Hovering that row passes the dangling `ExtraDataList` pointer to `Inventory3DManager::LoadInventoryItem`. On an uncached mesh, `ExtraDataList_CopyInventoryExtras` walks `list->data` (`+0x8`) and calls each node's `GetType` (`vtable + 0x8`). On a cached mesh, `ExtraDataList::GetExtraData` walks the same chain and calls `vtable + 0x8` at `SkyrimSE.exe+017933D`. Once another allocation reuses the freed block, `list->data` points into unrelated heap data and that virtual call jumps to an invalid address.

Taking or transferring that row fails even before reuse. `InventoryChanges::RemoveItem` frees a passed `ExtraDataList` when its `data` head (`+0x8`) is `0`, and a freshly freed list already holds `0` there, causing a double free.

## The code, with the fix in
The 3D preview's extra-data copy, where an uncached hover reads the freed list (decompiled):

```c
// SkyrimSE+154F90 (Address Library 11592)
void ExtraDataList_CopyInventoryExtras(ExtraDataList* dst, ExtraDataList* src)
{
    ...                                                          // read-lock src + 0x18, write-lock dst + 0x18
    for (BSExtraData* node = src->data; node; node = node->next) {   // src + 0x8: non-null once src is reused
        uint32_t type = node->GetType();                         // BUG: vtable + 0x8 on reused heap data
        switch (type) {
        case 0x16: ...                                           // copy display-relevant extra data into dst
        }
    }
    ...
}
```

On the cached-mesh preview path, `ExtraDataList::GetExtraData` (`SkyrimSE+179250`, Address Library 12329) walks the same `src->data` chain and faults on `node->GetType()` at `SkyrimSE+17933D`.

The menu's `updatePending` guard and commit (`ItemList`):

```c
// SkyrimSE+8EFB90 (Address Library 51031)
void ItemList::Update_Impl(ItemList* this, TESObjectREFR* owner)
{
    ...
    this->updatePending = true;                                  // this + 0x50: blocks row reads until rebuild
    SendInventoryUpdateMessage(owner, nullptr);                  // object-less kInventoryUpdate = commit
}

// SkyrimSE+8EF4F0 (Address Library 51017)
ItemList::Item* ItemList::GetSelectedItem(ItemList* this)
{
    if (this->updatePending) {                                   // this + 0x50
        return nullptr;
    }
    ...                                                          // read selectedIndex from GFx root and index items
}
```

During the commit, each menu removes queued objects' rows through `ItemList::RemoveByObject` before it rebuilds them. `RemoveByObject` compares only `objDesc->object` and never dereferences `objDesc->extraLists`:

```c
// SkyrimSE+8FD190 (Address Library 51146)
void ContainerMenu_RefreshQueuedItemRows(ContainerMenu* menu)
{
    for (TESForm* form : menu->queuedForms) {                    // menu + 0x60, count at + 0x70
        ItemList::RemoveByObject(menu->itemList, &form);         // 50976: compares objDesc->object only
    }
    ...                                                          // re-add rows for queuedForms from player and target
}
```

The fix changes no instructions in `SkyrimSE.exe`. It swaps vtable slot 4 (`ProcessMessage`) and slot 5 (`AdvanceMovie`) on all four item menus. Each detour runs `Check` before the original slot function (`src/stale_rows.h`, `src/fixes/StaleItemRows.cpp`):

```cpp
// Pointer check only: never dereferences a_list
inline bool RowIsLive(const void* a_object, std::span<const void* const> a_rowLists, const LiveLists& a_live)
{
    return std::ranges::all_of(a_rowLists, [&](const void* a_list) {
        if (!a_list) {
            return true;
        }
        const auto it = a_live.find(a_list);
        return it != a_live.end() && it->second == a_object;
    });
}

// a_queue: the menu's dirty list, or null from AdvanceMovie, which can't run a refresh
void Check(RE::IMenu* a_menu, RE::ItemList* a_list, RE::BSTArray<Object*>* a_queue, std::string_view a_name)
{
    if (!a_list || (a_list->updatePending && !a_queue)) {
        return;
    }
    ...                                                          // collect stale (owner, object) keys via RowIsLive
                                                                 // (skip Barter vendor rows, allow dead actors' dropped weapons)
    if (a_queue) {
        StaleRows::QueueStale(*a_queue, stale);                  // adds the missing base forms unless the list is empty
    }
    if (a_list->updatePending) {
        return;
    }
    if (!g_guard.MayAct(a_menu, stale) || stale.empty()) {
        return;
    }
    if (ownerGone && isGift) {
        a_list->Update(player);                                  // sets updatePending until kHide closes the menu
        RE::UIMessageQueue::GetSingleton()->AddMessage(a_name, RE::UI_MESSAGE_TYPE::kHide, nullptr);
        return;
    }
    for (const auto& key : stale) {
        auto* owner = refOf(key.owner);
        RE::SendUIMessage::SendInventoryUpdateMessage(owner ? owner : player,
            static_cast<const RE::TESBoundObject*>(key.object));
    }
    auto* firstOwner = refOf(stale[0].owner);
    a_list->Update(firstOwner ? firstOwner : player);            // sets updatePending and posts the commit
}
```

## Why the fix looks like this
`RowIsLive` compares a row's `ExtraDataList` pointers against a map of live `(ExtraDataList*, TESBoundObject*)` pairs built from the owner's current `InventoryChanges`. Because it never dereferences a row's list pointers, a freed or unmapped block cannot fault inside `Check`.

When `Check` finds stale rows, it uses the menu's own two-step refresh: queue each stale base form with `SendInventoryUpdateMessage(owner, object)`, then commit with `ItemList::Update(owner)`. `Update` sets `updatePending` right away, so hover previews and transfers read no rows for the rest of the frame, and the next UI message pass drops and rebuilds those rows.

Both `ProcessMessage` and `AdvanceMovie` run `Check`. `AdvanceMovie` catches frees from console commands and Papyrus VM jobs before Scaleform runs hover and transfer callbacks in that frame. `ProcessMessage` catches frees from end-of-frame SKSE tasks before native message handlers like `ContainerMenu`'s Take All run on the next frame.

Before `ProcessMessage`, `Check` also runs while `updatePending` is set because the incoming message can be the refresh commit or a sort-column click, both of which walk every row. Appending any newly stale base forms into `queuedForms` (and re-sorting by pointer address for the engine's binary search, while leaving an empty full-rebuild queue untouched) forces the partial refresh to rebuild those rows before the best-item scan runs. Clearing `queuedForms` to force a full rebuild would be shorter, except an incoming object-specific `kInventoryUpdate` message would immediately push its own single form into the emptied array and turn the full rebuild back into a one-item rebuild, dropping the previously queued forms.

Three menus have cases of their own:

- `BarterMenu` builds vendor rows from `TESDataHandler::merchantInventory`, a temporary merge of the merchant container and vendor items that allocates merged `ExtraDataList` objects of its own and leaves out worn gear. Those merged lists do not appear in the vendor's `InventoryChanges`, so `BarterMenu` checks player-owned rows only.
- `ContainerMenu` on a dead actor adds rows for weapons and shields in the corpse's `ExtraDroppedItemList`, each with a row-owned `ExtraDataList` for `ExtraItemDropper`. Those lists sit in no inventory, so `Check` lets one single-list row pass per live dropped reference of that base object on a dead owner.
- `GiftMenu` accepts `kInventoryUpdate` messages only from its gifter reference. If a stale row's gifter no longer resolves, `Check` calls `Update(player)` to set `updatePending` at once and queues `kHide` to close the menu.

If a row's `(owner, object)` key comes back stale on the very next check after a refresh, `LoopGuard` logs one warning and stops acting on that menu until it closes instead of rebuilding it every frame. `kShow`, `kHide` and `kForceHide` clear that state so a new menu at the same address starts clean.

Refreshing from outside a menu action has two minor interactions with open UI state. If an outside change frees a row's list in the same UI pass as a native Take All, `Check` sets `updatePending` first and Take All skips that press while the menu closes. If a refresh rebuilds the list while the quantity slider is open, confirming the slider acts on whatever row then occupies that index, matching a vanilla refresh.

One case passes `RowIsLive`: a list is freed, and before `Check` runs a new `ExtraDataList` for the same item on the same owner is allocated at the exact same address. The row then points to a live list of the right item.

In an open inventory of 1,000 rows, `Check` takes under 100 microseconds per pass.

## What else I considered
Guarding the readers (`ExtraDataList::GetExtraData` and `ExtraDataList_CopyInventoryExtras`) cannot distinguish a reused block from a live `ExtraDataList`, and reading a vtable or lock word to test it already touches freed memory. It also misses `InventoryChanges::RemoveItem` freeing an empty-looking freed list a second time on Take.

Keeping freed `ExtraDataList` blocks in a quarantine pool while an item menu is open would stop both the crash and the double free, at the cost of hooking 46 heap delete sites (or every sized delete) and leaving stale rows on screen with empty item data that transfer the wrong stack instance.

Patching individual mods that unequip gear while looting covers only those mods. Any other script or console command can still free a list under an open menu.
