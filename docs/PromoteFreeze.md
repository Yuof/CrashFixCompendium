# PromoteFreeze

Skyrim acquires two global spinlocks in opposite orders across threads, producing a classic ABBA deadlock with no timeout. While promoting persistent references for an approaching location, the background loader holds `BGSDynamicPersistenceManager`'s promote lock and waits inside `Actor::LoadGame` for the global process-level transition lock. At the same moment, a worker thread (or the main thread) holds that process-level lock while demoting an unloading actor and waits for the promote lock inside `BGSDynamicPersistenceManager::DemoteReference`. Neither spinlock times out, stalling the rest of the engine behind them.

Because nothing faults, no crash log is written. Once the main thread stays blocked for 45 seconds with the game window in the foreground, Crash Logger (1.28.0 or newer) writes a `freezedump-*.log` capturing every thread's stack. Two threads identify the deadlock:

- One thread inside `BGSDynamicPersistenceManager::PromoteReference` (`SkyrimSE.exe+01FF343`), spinning at `SkyrimSE.exe+067615A` on an actor's process-level lock or at `SkyrimSE.exe+076E5F6` on the pending level-change queue lock.
- A second thread inside `BGSDynamicPersistenceManager::DemoteReference` (`SkyrimSE.exe+01FF4D7`), typically called from `CommandEffect::ClearTargetImpl` (`SkyrimSE.exe+05B5CF9`).

When a job thread holds the second side, the main thread sits at `SkyrimSE.exe+0646952` waiting for the job group to finish. All of this is vanilla engine code requiring no mods.

## How to reproduce it
Because the two transitions rarely hit the exact overlap window naturally, a diagnostic plugin coordinates their timing:

1. Install [repro/promote_meeting.cpp](repro/promote_meeting.cpp).
2. Run `cow Tamriel 2 4` between Halted Stream Camp and Silent Moons Camp, wait briefly so the local bandits move and accumulate save-change records, then `cow Tamriel 14 25` to an empty coast cell.
3. Spawn two bandits, kill one, have the survivor reanimate the corpse, and move the caster to a distant cell so its process level drops to low.

[repro/promote_meeting.py](repro/promote_meeting.py) automates that loop. Whenever the reanimating bandit's level demotion is queued, the diagnostic plugin triggers background reference loading on one of the two camps (matching normal cell approach) and pauses the loader thread right after it acquires `g_promoteLock` until the demoting thread arrives at `g_promoteLock`. From that point forward both threads execute unmodified engine code. Without the fix, the game freezes on the first meeting; with the fix enabled, every round completes without freezing.

[repro/promote_freeze.cpp](repro/promote_freeze.cpp) exercises the deadlock outside the game by mapping an unpacked `SkyrimSE.exe` into a test harness and driving the engine's promote-lock routines, process-level transitions, and pending level-change queue lock concurrently across threads. Every opposing pair deadlocks without the fix and completes cleanly with it. Four additional test pairs use an external object-allocated lock; those remain blocked under the fix by design, for the memory-safety reason explained below.

## Where I met it
Once during a fast flight across the exterior map while the background loader was promoting location references as an unloading cell demoted an NPC commanding a reanimated minion (such as the necromancers outside Ustengrav).

## Why it freezes
Non-persistent references normally unload with their cell. When a quest, location, script, or magic effect needs a reference to remain resident, `BGSDynamicPersistenceManager::PromoteReference` marks it persistent and records the requester; when the final owner releases it, `DemoteReference` clears that dynamic persistence. A single global `BSSpinLock` (`g_promoteLock`) serializes all promotions and demotions.

Separately, actors transition between high, middle-high, middle-low, and low AI process levels according to distance from the player. Changing an actor's process level allocates or tears down most of its AI state, and a second global `BSSpinLock` (`g_levelLock`) allows only one process-level change across the entire game at a time.

Background location loading acquires the pair in one order:

1. As a cell of a location enters range, the background loader calls `PromoteReference`, acquiring `g_promoteLock`.
2. Before returning, `PromoteReference` restores any saved change record on that reference (`ApplySavedChanges` -> `Actor::LoadGame`), which restores the actor's saved process level and acquires `g_levelLock`.

Unloading an NPC that has raised or commanded another actor acquires them in reverse:

1. As the caster's cell unloads, `Actor::MoveToLow` demotes the caster to low process, acquiring `g_levelLock`.
2. Low-process actors carry no active magic effects, so `MoveToLow` dispels and clears them. Ending the reanimate `CommandEffect` releases its persistence hold on the zombie via `DemoteReference`, which waits for `g_promoteLock`.

When one thread reaches step 2 of the first path at the same instant another thread reaches step 2 of the second, each holds the spinlock the other is spinning on.

Reanimated minions are the most direct trigger, not the only one. Process-level transitions can invoke Papyrus cleanup that promotes or demotes script-held references, while cell teardown holds `g_promoteLock` as it moves resident actors to low process.

Two other engine spinlocks form the same cycle with `g_promoteLock`:

- The main thread holds the pending level-change queue lock across its entire batch pass, while `PromoteReference` acquires that lock whenever saved data moves an actor to a different cell.
- Firing a 3D load or unload event holds `TESObjectLoadedEvent`'s spinlock across all listeners (including `SkyrimVM`'s deferred reference promotions and demotions), while an exterior cell sweep holding `g_promoteLock` fires the same event as distant large references unload.

## The code, with the fix in
The background loader's promotion path:

```c
// BGSDynamicPersistenceManager::PromoteReference, SkyrimSE+1FF290 (Address Library 15330)
bool PromoteReference(BGSDynamicPersistenceManager* manager, TESObjectREFR* ref, TESForm* owner)
{
    if (!ref->GetAllowPromoteToPersistent()) return false;
    g_promoteLock.Lock();                                        // PATCHED: calls LockPromote
    if (!ref->IsPersistent()) ref->SetPersistent(true);
    AddOwner(&ref->extraList, owner);
    if (!ref->IsPersistentInItsPlugin()) {
        if (!ApplySavedChanges(ref))                             // calls Actor::LoadGame -> SetSavedLevel below
            ref->formFlags &= ~0x200000;
    }
    ...                                                          // removes actor from g_demoteQueue if queued
    g_promoteLock.Unlock();
    return true;
}

// SkyrimSE+6760D0 (Address Library 37502)
bool SetSavedLevel(Actor* actor, int level)
{
    if (g_levelLock.owner == GetCurrentThreadId()) {             // BSSpinLock::Lock inlined by the compiler
        ++g_levelLock.count;
    } else {
        for (int tries = 1; !TryTake(&g_levelLock.count); ++tries)
            Sleep(tries < 10000 ? 0 : 1);                        // PATCHED: calls SleepAtLevel. BUG: holds g_promoteLock here
        g_levelLock.owner = GetCurrentThreadId();
    }
    ...
}
```

The opposing process-demotion path:

```c
// Actor::MoveToLow, SkyrimSE+6826D0 (Address Library 37622)
bool Actor::MoveToLow()
{
    ...                                                          // acquires inlined g_levelLock
    DeleteDataAboveLow(currentProcess);                          // clears active effects via ClearTargetImpl
    ...
}

// CommandEffect::ClearTargetImpl, SkyrimSE+5B5C60 (Address Library 34253)
void CommandEffect::ClearTargetImpl()
{
    NiPointer<Actor> creature = commandedActor.get();
    NiPointer<Actor> commander = caster.get();
    ...
    if (creature && creature != commander)
        manager->DemoteReference(creature, GetForm(0x294), false);
    ...
}

// BGSDynamicPersistenceManager::DemoteReference, SkyrimSE+1FF470 (Address Library 15331)
bool DemoteReference(BGSDynamicPersistenceManager* manager, TESObjectREFR* ref, TESForm* owner, bool now)
{
    bool demoted = false;
    g_promoteLock.Lock();                                        // PATCHED: calls LockPromote. BUG: holds g_levelLock here
    if (ref->Is(FormType::ActorCharacter) && !now && !IsLoadingSave())
        g_demoteQueue.push_back({ ref->GetHandle(), owner });    // drained at the start of the next frame
    else
        ...
    g_promoteLock.Unlock();
    return demoted;
}
```

Both hooks in `src/fixes/PromoteFreeze.cpp` (condensed), where `SleepAt` intercepts `Sleep` inside spin-wait loops and `LockPromote` intercepts the four `BSSpinLock::Lock` calls on `g_promoteLock`:

```cpp
void SleepAt(DWORD a_ms, const LockState* a_lock)
{
    const bool owner = Mine(g_promote) && InGame(a_lock);        // caller owns g_promoteLock and awaits a static exe lock
    if (owner) {
        g_ownerWaitsFor = a_lock;
    }
    Sleep(a_ms);
    if (owner) {
        g_ownerWaitsFor = nullptr;
    }
}

void LockPromote(LockState* a_lock, std::uint32_t)
{
    if (Mine(a_lock)) {                                          // re-entrant acquisition on the owning thread
        _InterlockedIncrement(&a_lock->count);
        return;
    }
    for (std::uint32_t tries = 1; _InterlockedCompareExchange(&a_lock->count, 1, 0) != 0; ++tries) {
        if (const auto* awaited = g_ownerWaitsFor.load(); awaited && Mine(awaited)) {
            ...                                                  // milestone-logged at 1, 10, 100, ...
            return;                                              // proceeds while g_promoteLock's owner sleeps on us
        }
        Sleep(tries < 10000 ? 0 : 1);
    }
    a_lock->owner = GetCurrentThreadId();
}
```

Because `BSSpinLock::Unlock` checks `owner == GetCurrentThreadId()` before decrementing `count`, a thread that bypassed `LockPromote` leaves the sleeping owner's lock state untouched on exit.

## Why the fix looks like this
Once the two threads deadlock, `g_promoteLock`'s owner is parked inside `Sleep` waiting for a spinlock held by the second thread and cannot touch any `BGSDynamicPersistenceManager` state until that second thread releases its lock. Letting the second thread execute its `PromoteReference` / `DemoteReference` critical section while the first thread remains asleep breaks the cycle safely without mutating data concurrently: as soon as the second thread finishes and releases `g_levelLock` (or the queue / event lock), the sleeping owner wakes and resumes exclusively.

Because `BSSpinLock` records only its current owner and not what that owner awaits, `SleepAt` publishes the awaited `LockState*` in `g_ownerWaitsFor` across `Sleep`. Unrelated threads contending on `g_promoteLock` do not own `g_ownerWaitsFor` and continue spinning normally.

Recording the awaited lock address covers all three static partner locks with one mechanism: `BSSpinLock::Lock` handles the pending level-change queue lock and `TESObjectLoadedEvent`'s lock, while patching the six inlined `g_levelLock` spin loops covers the process-level transitions. Only contended iterations execute `SleepAt`, and `LockPromote` performs the same atomic compare-exchange as vanilla `BSSpinLock::Lock` on the uncontended fast path.

`InGame(a_lock)` restricts `g_ownerWaitsFor` to spinlocks residing inside `SkyrimSE.exe`'s static data segment. Heap-allocated locks embedded inside objects such as `TESObjectCELL` are intentionally excluded: an unloading thread that owns a cell lock may delete that cell before releasing it, which would leave `g_promoteLock`'s sleeping owner spinning on freed memory.

Whenever `LockPromote` breaks a cycle, `CrashFixCompendium.log` records `[PromoteFreeze] skipped a wait that would have frozen the game` at milestones (1x, 10x, 100x, and so on).

## What it doesn't cover
Two threads operating on the same `TESObjectCELL` or quest alias lock can still deadlock when cell teardown or quest alias filling holds its object lock alongside `g_promoteLock`.

`ProcessLists`'s actor-array reader-writer lock (`BSReadWriteLock`) can also stand in for `g_levelLock` if a distant necromancer's reanimate effect expires under a shared read lock at the exact instant the background loader promotes an actor back into a loaded cell; because `BSReadWriteLock` tracks a reader count rather than individual reader thread IDs, `LockPromote` cannot verify ownership and keeps waiting.

Other functions that inline `BSSpinLock::Lock` (such as `ActorEquipManager` routines) are not patched, so `g_ownerWaitsFor` remains null if `g_promoteLock`'s owner ever blocks inside one of them. Three-thread lock cycles (`A -> B -> C -> g_promoteLock`) remain uncovered for the same reason. In all of these cases vanilla freezes identically.

Two rare benign races remain when a deadlock is broken while `g_promoteLock`'s owner was mid-operation before calling into `ApplySavedChanges`: if the owner was demoting a reference that the bypassing thread simultaneously re-promotes, the reference can still unload and leave a script handle resolving to `None`; and if the owner was draining `g_demoteQueue` while the bypassing thread removes an entry from that array, one neighboring queued actor can remain resident until a later sweep.

## What else I considered
Enforcing a single global lock order by acquiring `g_levelLock` ahead of `g_promoteLock` inside `PromoteReference` fails because quest code enters `PromoteReference` already holding `g_promoteLock` and `SkyrimVM` enters it under event-source locks, introducing new lock-order cycles while serializing every reference promotion behind unrelated actor level transitions.

Routing actor demotions into a lock-free side queue inside `DemoteReference` would fix `CommandEffect::ClearTargetImpl` alone while leaving Papyrus promotions/demotions and cell-unload teardowns exposed.

Temporarily releasing `g_promoteLock` before sleeping on `g_levelLock` would expose half-applied quest updates and cell teardowns to arbitrary third threads, violating the invariants `g_promoteLock` guards.

Tracking multi-hop wait chains across every thread in the process would cover three-thread cycles, at the cost of instrumenting every spinlock wait globally rather than only `g_promoteLock`'s owner.
