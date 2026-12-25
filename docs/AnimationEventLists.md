# AnimationEventLists

`SkyrimScript::AnimationCallbackMgr` stores Papyrus animation-event subscriptions in nested hash tables protected by a spinlock at `+0x10`, yet `Register` and `RegisterWait` release that spinlock right after finding the actor entry and mutate the event and listener tables unlocked. Two alias scripts registering on the same actor concurrently, or a registration overlapping script cleanup or actor 3D unload on another thread, race on bucket allocation, probe chains and the free-slot counter. Depending on which field loses the race, the collision surfaces in several ways:

- `SkyrimSE.exe+0999A80`, `cmp qword ptr [rcx+0x10], 0x00` in `ScriptAnimEvents::InsertB` (Address Library 53396) below `Alias::RegisterForAnimationEvent` (`SkyrimSE.exe+09FB732`), when two scripts subscribe to the same event name simultaneously. `RCX` points outside any module up to 96 GB past the bucket array, and `RAX` holds three times a 32-bit CRC32 hash (24 bytes per bucket).
- A fault in a sibling hash-table routine below `RegisterForAnimationEvent` (such as `SkyrimSE.exe+0999143`, `+099925F`, or `+0999E33`), or between `SkyrimSE.exe+099AA73` and `+099AC30` during script unregistration or actor unload.
- A freeze with no crash log when corrupted chain links trap a thread in `SkyrimSE.exe+0999E42`..`+0999E4F`, `+0997398` (actor teardown), or `+09988F0` (script unregistration, frequently sampled inside CRC32 at `+0CC8460`). Because the last two hold `manager->lock`, every subsequent animation-event call stalls behind them.

Most collisions neither fault nor hang immediately: one registration is silently overwritten, leaving the script deaf to that animation event (or permanently suspended inside `WaitForAnimationEvent`).

Even worse, two threads claiming the same empty bucket both decrement `table->free`, leaving the recorded entry count (`capacity - free`) higher than the actual number of entries. Saving the game afterward writes that inflated count into the save. On load, `SkyrimVM::Load` reads past the real table entries, interprets subsequent save bytes as multi-billion-element array lengths, balloons memory by tens of gigabytes for 5 to 25 seconds, and crashes or stalls at `SkyrimSE.exe+0996B00` (or `SkyrimSE.exe+09B7D87` when no other actor follows in the table).

## How to reproduce it
Reproducing the race deterministically does not require launching the full game. [repro/animation_lists.cpp](repro/animation_lists.cpp) is a standalone test binary that maps an unpacked `SkyrimSE.exe` at `0x140000000` and invokes the engine's unmodified registration, unregistration and `GraphDeleting` routines across two threads:

1. Reset the actor's callback tables, matching post-`SetRace` teardown.
2. Have thread 0 register four scripts with sub-microsecond jitter while thread 1 concurrently registers four scripts, unregisters scripts, or fires `GraphDeleting`.
3. Verify that every expected listener is present and `capacity - free` matches the live entry count on every table, then repeat.

In two-writer `scripts` mode without the fix, 2 to 5 rounds per 1,000 crash, roughly 1 in 7 drops a script, 2 to 3% corrupt `free`, and a thread typically hits an infinite chain loop within roughly 10,000 rounds. Concurrent `unload` hangs within seconds. With the fix active, zero rounds crash, drop a listener, corrupt a count, or hang, even though the test program scrubs freed memory with `0xDD` immediately.

Inside the running game, placing two copies of a player-alias script that re-registers after a race switch triggers one race attempt per third-person `player.setrace`, though at ~0.1% crash probability per switch an in-game loop is too infrequent to validate a fix on its own.

## Where I met it
Once, roughly one second after `player.setrace`. Both Stamina of Steeds and the Unofficial Skyrim Modders Patch shipped identical copies of `HorseSprintFix` on a player quest alias. After a race change wiped the player's subscriptions, both copies waited 1.0 second and registered four horse-riding events concurrently on separate Papyrus worker threads.

## Why it crashes
Papyrus animation callbacks live in a three-level hash-table hierarchy managed by `SkyrimScript::Internal::AnimationCallbacks`: a top-level actor map, a per-actor event-name map, and a per-event `CallbackList` of listening script handles.

`manager->lock` (`+0x10`) is intended to serialize all three levels. However, `SkyrimScript::AnimationCallbackMgr::Register` acquires `manager->lock` only inside `FindOrCreate` while looking up or inserting the actor node, releasing it before looking up the event name or inserting into `CallbackList`. While `Form` and `ActiveMagicEffect` `RegisterForAnimationEvent` natives synchronize on the VM, the `Alias` native carries the non-wait dispatch flag and runs directly on Papyrus worker jobs, allowing up to six alias scripts to enter `Register` simultaneously. Background loading threads can also enter the manager under `manager->lock` at the same time to strip handles when a magic effect ends (`+997EF0`) or wipe an unloading actor's subscriptions on `GraphDeleting` (`+996DD0`). Regular animation playback does not race here because actor animation graphs finish updating before the frame's Papyrus jobs run.

An empty hash table starts with `entries == nullptr` and `capacity == 0`. On the first insertion, `SkyrimScript::CallbackList::GrowMap` allocates eight 24-byte buckets and stores `table->entries` before writing `table->capacity = 8`. A second thread entering `ScriptAnimEvents::InsertB` between those two stores observes a non-null `entries` pointer while `capacity` is still `0`, masking the 32-bit hash with `0 - 1` and indexing `entries + 24 * hash` far out of bounds (`+0999A80`).

A thread arriving slightly later sees `capacity == 8` before `GrowMap`'s loop finishes zeroing each bucket's `next` pointer, chasing uninitialized memory. And when two threads hash to the same empty bucket in `InsertA` or `InsertB`, both observe `entry->next == nullptr`, overwrite the same slot, corrupt the probe chain, and execute `--table->free` twice.

Two engine subsystems trust `table->free` verbatim:

- During save serialization, `ScriptAnimEvents::SaveActorCallbacks` writes `capacity - free` as the serialized entry count before writing the live entries. Because `free` was decremented twice for one slot, the save header announces one entry more than it writes, misaligning `SkyrimVM::Load` on reload.
- On `GraphDeleting` during a race change, the wipe routine (`+998410`) removes the actor node only when `free == capacity`. With a leaked decrement, `free` never reaches `capacity`, leaving the stale actor node bound to the destroyed animation graph so future registrations on that actor never fire until a save is loaded. (Changing the player's race while in first person triggers a separate vanilla bug where `Set3D` sends `GraphDeleting` only to the first-person graph rather than third-person graph 0, which this fix does not address.)

## The code, with the fix in
`SkyrimScript::AnimationCallbackMgr::Register` releasing `manager->lock` before mutating the inner maps:

```c
// SkyrimScript::AnimationCallbackMgr::Register, SkyrimSE+997B30 (Address Library 53366)
// PATCHED: entry hooked by AnimationEventLists::Listen
bool Register(Manager* manager, const ActorEvent* event, VMHandle script)
{
    NiPointer<ActorEvents> actor;
    if (!FindOrCreate(manager, event->actor, &actor)) return false;     // +9984F0: acquires and releases manager->lock
    NiPointer<CallbackList> list;
    if (!Find(&actor->events, event->name, &list)) {                    // BUG: unlocked lookup on actor->events
        list = new CallbackList(actor->policy, actor->formID, event->name);
        InsertA(&actor->events, event->name, list);                     // BUG: unlocked insert into actor->events
    }
    InsertB(list, script);                                              // BUG: unlocked insert into list->scripts
    return true;
}
```

The out-of-bounds probe in `ScriptAnimEvents::InsertB` when `entries` is visible before `capacity`:

```c
// ScriptAnimEvents::InsertB, SkyrimSE+999A30 (Address Library 53396)
uint32_t hash = Hash(script);
if (list->scripts.entries) {                                            // non-null after GrowMap's first store
    Entry* entry = &list->scripts.entries[hash & (list->scripts.capacity - 1)];   // capacity == 0 -> full 32-bit hash
    if (entry->next) ...                                                // faults at +0999A80
}
```

`SkyrimScript::CallbackList::GrowMap` publishing `entries` ahead of `capacity` and bucket initialization:

```c
// SkyrimScript::CallbackList::GrowMap, SkyrimSE+99A4A0 (Address Library 53408)
void GrowMap(Table* table)
{
    uint32_t capacity = table->capacity ? table->capacity * 2 : 8;
    Entry* old = table->entries;
    table->entries = Allocate(capacity * sizeof(Entry));
    table->capacity = capacity;                                         // BUG: capacity is still 0 between these two stores
    table->free = capacity;
    table->lastFree = capacity;
    for (uint32_t i = 0; i < capacity; ++i) {
        table->entries[i].next = nullptr;                               // BUG: bucket links uninitialized until loop completes
    }
    ...                                                                 // rehashes old entries and frees old buffer
}
```

Unlocked free-count decrement in `ScriptAnimEvents::InsertA` and save serialization in `SaveActorCallbacks`:

```c
// ScriptAnimEvents::InsertA, SkyrimSE+999010 (Address Library 53379)
if (!entry->next) {                                                     // BUG: two threads both observe an empty bucket
    entry->key = name;
    entry->value = list;
    entry->next = table->end;
    --table->free;                                                      // BUG: decremented twice for a single occupied slot
}

// ScriptAnimEvents::SaveActorCallbacks, SkyrimSE+998AF0 (Address Library 53376)
Write(actor->events.capacity - actor->events.free);                     // save announces too many lists when free underflows
for (Entry& entry : actor->events) WriteList(entry.value);              // writes only the lists actually present
```

The latent-wait registration sibling (`PlayAnimationAndWait`, `WaitForAnimationEvent`, `PlaySyncedAnimationAndWaitSS`) shares the same unlocked tail:

```c
// SkyrimScript::AnimationCallbackMgr::RegisterWait, SkyrimSE+997960 (Address Library 53365)
// PATCHED: entry hooked by AnimationEventLists::Wait
bool RegisterWait(Manager* manager, const BSTArray<ActorEvent>* events, IVirtualMachine* vm, uint32_t stack);
```

Both entry wrappers (`src/fixes/AnimationEventLists.cpp`):

```cpp
bool Listen(Manager* a_manager, const void* a_event, RE::VMHandle a_script)
{
    const RE::BSSpinLockGuard lock{ a_manager->lock };                  // re-entrant spinlock at manager + 0x10
    return g_listen(a_manager, a_event, a_script);
}

bool Wait(Manager* a_manager, const void* a_events, void* a_vm, std::uint32_t a_stack)
{
    const RE::BSSpinLockGuard lock{ a_manager->lock };
    return g_wait(a_manager, a_events, a_vm, a_stack);
}
```

## Why the fix looks like this
Every other method on `AnimationCallbackMgr` (actor lookup, handle removal, event dispatch, serialization and `GraphDeleting` teardown) already holds `manager->lock` (`+0x10`) for its entire duration. Acquiring that spinlock across `Register` and `RegisterWait` serializes concurrent registrations both against each other and against background unloads and script cleanups, whereas a private mutex in this plugin would still leave `GraphDeleting` and handle removal racing against in-flight insertions.

Because `BSSpinLock` tracks an owning thread ID and recursion count, `FindOrCreate` re-enters `manager->lock` inside `g_listen` and `g_wait` without deadlocking. No new lock-order edge is introduced: `FindOrCreate` already acquired `manager->lock` before touching the actor's animation graph, and the `GraphDeleting` wipe already runs heap operations, `BSFixedString` refcounting, and VM handle refcounting under `manager->lock`.

Guarding `RegisterWait` alongside `Register` is required even though latent waiters do not race each other on alias jobs: before a waiter finishes inserting itself into a newly created `CallbackList`, a concurrent script-removal pass under `manager->lock` sees an empty `CallbackList` and prunes it from the actor's table, stranding the waiter on an orphaned list that never receives events. `Install` chains cleanly if another plugin already hooked either entry point. Saves written after an earlier collision already hold a mismatched entry count on disk and cannot be repaired by this runtime guard.

## What else I considered
Removing duplicate mods that ship `HorseSprintFix` eliminates one specific trigger while leaving unrelated alias scripts (such as follower mount listeners and combat-arts scripts registering on `OnPlayerLoadGame` or race transitions) exposed to the same unlocked tables.

Reordering `GrowMap` so `capacity` is written after zeroing the buckets and before publishing `entries` closes only the `+0999A80` `capacity == 0` fault while leaving bucket collisions, chain corruption, and double `--table->free` decrements intact.
