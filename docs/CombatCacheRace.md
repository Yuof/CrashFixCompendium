# CombatCacheRace

When a ranged or magic fighter searches the navmesh for a firing position, a pathing worker thread evaluates line-of-sight candidates through a cloned aim controller that reads `CombatController::cachedAttacker` unlocked while `Actor::UpdateCombat` clears that cache on another thread. Crash Logger reports:

- `SkyrimSE.exe+069B1A7`, `mov r9, [rbx+0x38]` with `RBX = 0` in `Character::GetHeading`, below `CombatProjectileAimController::GetOffsetAimPosition` (`+07F83BC`) and `CombatProjectileAimController::CanFireAtTarget` (`+07F71A7`), with `CombatProjectileAimController` and `CombatNavmeshSearchT<CombatPathingGoalPolicyFindAttackLocation, ...>` on a `BSWin32TaskletManager` worker thread

Ending combat on that actor triggers a second unlocked race at the exact same fault site when `Actor::StopCombat` destroys the `CombatController` mid-search. Both paths are covered here.

## How to reproduce it
Because `UpdateCombat` has to clear the cache in the narrow instruction gap between testing `handleCount` and loading `cachedAttacker`, the repro widens that gap with a diagnostic plugin.

1. Install [repro/combat_cache_hold.cpp](repro/combat_cache_hold.cpp).
2. Spawn two opposing groups of six Storm Mages (`player.placeatme E0FCC`) roughly 800 units apart so they engage with ranged spells.

[repro/magefight.py](repro/magefight.py) stages both groups (and optionally cycles `StopCombat` / `StartCombat` every 250 ms to exercise controller teardown). Because NPCs launch full attack-location searches only a few times per minute, the diagnostic plugin clones each fighter's aim controller the way `CombatPathBuilder` does, dispatches `CanFireNow` checks onto `PathingTaskData::Process`, and sleeps 2 ms between testing `handleCount` and reading `cachedAttacker` (or 15 ms before reading `aim->combat_control` in teardown mode). Without the fix, the game crashes at `SkyrimSE.exe+069B1A7` seconds after combat starts. With the fix, the fight completes without crashing in both modes.

## Where I met it
Once during a twelve-mage battle outside Whiterun with process affinity restricted to four CPU cores.

## Why it crashes
`CombatController` stores its owning actor and target persistently as `ActorHandle` IDs (`attackerHandle` at `+0x28`, `targetHandle` at `+0x2C`). Because resolving handles repeatedly during a combat tick is expensive, `Actor::UpdateCombat` resolves both once at entry (`HoldCachedActors`), stores smart pointers in `cachedAttacker` (`+0xD0`) and `cachedTarget` (`+0xD8`), and increments `handleCount` (`+0xC8`). At the end of `UpdateCombat`, `ReleaseCachedActors` decrements `handleCount` and, upon hitting `0`, zeroes both pointers and releases their reference counts.

Across the combat subsystem, readers follow a single convention: if `handleCount != 0`, read `cachedAttacker` / `cachedTarget` directly, otherwise resolve `attackerHandle` / `targetHandle`. That invariant holds whenever the reader executes synchronously inside `Actor::UpdateCombat`, which covers nearly every caller.

Asynchronous navmesh searches violate that assumption. When an archer or mage repositions, `CombatNavmeshSearchT` runs on a background `BSWin32TaskletManager` pathing thread alongside the frame's actor updates. For each candidate point, the search calls `CanFireAtTarget` on a cloned `CombatAimController` whose raw `combat_control` pointer (`+0x28`) still references the live `CombatController`. Inside `GetOffsetAimPosition`, the pathing thread tests `controller->handleCount != 0` and loads `controller->cachedAttacker` a few instructions later with no lock. If `UpdateCombat` finishes on another thread between those two loads, `GetOffsetAimPosition` reads `nullptr` and passes it straight to `Character::GetHeading`, faulting at `+069B1A7` (`RBX = 0`).

Leaving combat creates a second lifetime hazard for the same reader. `Actor::StopCombat` invokes `CombatController::~CombatController`, which zeroes `aim->combat_control` on registered aim controllers and frees the `0xE0`-byte `CombatController` without waiting for pathing threads. An in-flight `CanFireAtTarget` call either sees `combat_control` vanish mid-check (ending at `+069B1A7`) or reads freed controller memory.

## The code, with the fix in
`CombatController::ReleaseCachedActors` at the end of `Actor::UpdateCombat`, where a one-byte branch patch (`jne` -> `jmp`) leaves the cached smart pointers populated when `handleCount` returns to `0`:

```c
// CombatController::ReleaseCachedActors, SkyrimSE+55B900 (Address Library 33267)
void ReleaseCachedActors(CombatController* controller)
{
    if (--controller->handleCount == 0) {                    // PATCHED: jne -> jmp skips zeroing cached pointers
        Actor* attacker = controller->cachedAttacker;
        if (attacker) {
            controller->cachedAttacker = nullptr;            // BUG: races pathing thread after it saw handleCount != 0
            attacker->DecRefCount();
        }
        Actor* target = controller->cachedTarget;
        if (target) {
            controller->cachedTarget = nullptr;              // BUG: same race on cachedTarget
            target->DecRefCount();
        }
    }
}
```

`CombatController::HoldCachedActors` at the start of `Actor::UpdateCombat` runs unchanged, atomically swapping new smart pointers over the retained ones and releasing the prior references:

```c
// CombatController::HoldCachedActors, SkyrimSE+55B8A0 (Address Library 33266)
void HoldCachedActors(CombatController* controller)
{
    if (controller->handleCount == 0) {
        GetSmartPointer(&controller->attackerHandle, &controller->cachedAttacker);
        GetSmartPointer(&controller->targetHandle, &controller->cachedTarget);
    }
    ++controller->handleCount;
}
```

The unlocked reader on the pathing thread inside `CombatProjectileAimController::GetOffsetAimPosition`:

```c
// CombatProjectileAimController::GetOffsetAimPosition, SkyrimSE+7F8320 (Address Library 44397)
void GetOffsetAimPosition(CombatProjectileAimController* aim, const NiPoint3* from, float heading, NiPoint3* out)
{
    NiPoint3 offset;
    if (!FUN_1407f8480(aim, &offset, ...)) { *out = *from; return; }
    CombatController* controller = aim->combat_control;
    Actor* attacker = nullptr;
    ActorHandle handle = 0;
    if (controller) {
        if (controller->handleCount == 0)
            handle = controller->attackerHandle;
        else
            attacker = controller->cachedAttacker;           // nullptr without fix when UpdateCombat ended mid-read
    }
    ...                                                      // resolves handle when non-zero
    float turn = Character::GetHeading(attacker) - heading;  // faults at +069B1A7 when attacker == nullptr
    ...
}
```

Vtable slot 5 (`CanFireAtTarget`) on `CombatProjectileAimController` and `CombatMeleeAimController` plus the entry hook on `CombatController::~CombatController` (`SkyrimSE+558500`, Address Library 33215, `src/fixes/CombatCacheRace.cpp`):

```cpp
template <auto& Original>
bool Check(RE::CombatAimController* a_aim, const RE::NiPoint3* a_from, const RE::NiPoint3* a_to)
{
    const auto* controller = a_aim->combat_control;
    if (!controller || t_busy) {
        return Original(a_aim, a_from, a_to);
    }
    const std::shared_lock alive{ LockOf(controller), kPatience };  // shared across concurrent aim checks (50 ms cap)
    t_busy = true;
    const bool result = Original(a_aim, a_from, a_to);
    t_busy = false;
    return result;
}

void Destroy(RE::CombatController* a_controller)
{
    std::unique_lock alone{ LockOf(a_controller), std::defer_lock };
    if (!t_busy && !alone.try_lock_for(kPatience)) {                // waits up to 50 ms for active checks to finish
        ...                                                         // milestone-logged at 1, 10, 100, ...
    }
    const bool outer = std::exchange(t_busy, true);
    g_destroy(a_controller);
    t_busy = outer;
}
```

`t_busy` is `thread_local`, preventing self-deadlock if a destructor or chained hook triggers a nested check on the same thread. `Install` chains cleanly if another plugin (such as Wait Your Turn) already hooked `~CombatController`.

## Why the fix looks like this
The `handleCount != 0 ? cached : handle` pattern appears at 393 sites across 279 engine functions. Leaving `cachedAttacker` and `cachedTarget` populated when `handleCount` drops to `0` fixes every late reader with a one-byte patch: normal callers outside `UpdateCombat` see `handleCount == 0` and resolve the handles as before, while an in-flight reader that observed `handleCount != 0` loads a valid, reference-counted `Actor*` instead of `nullptr`.

Retaining those two `NiPointer` references between ticks is safe. The next `HoldCachedActors` call overwrites both smart pointers (releasing the previous references), and `~CombatController` releases them when combat ends. Because the garbage collector calls `StopCombat` before deleting an actor, an actor cannot keep itself alive through its own controller. At most, an opponent targeting an unloading actor holds that target's allocation until the opponent's next combat tick.

Controller teardown still frees the `CombatController` struct itself, so `Destroy` coordinates against active `CanFireAtTarget` calls through a sharded `std::shared_timed_mutex` table (`251` shards). Ordinary `CanFireAtTarget` calls finish in well under a millisecond, so `Destroy` waits only on the rare occasion an NPC exits combat mid-raycast. Bounding both sides to `50 ms` prevents deadlock if a thread calling `StopCombat` already holds a physics or world lock that `CanFireAtTarget`'s Havok raycast needs. On timeout, teardown proceeds rather than hanging the game.

## What it doesn't cover
Two other pathing policies, `CombatPathingGoalPolicySearch` and `CombatPathingGoalPolicySearchWander`, dereference `actor->combatController` directly from pathing threads rather than going through `CanFireAtTarget` and do not participate in the `Destroy` lock.

## What else I considered
Incrementing `handleCount` across `CanFireAtTarget` keeps the cached pointers alive without patching `ReleaseCachedActors`, at the cost of making `handleCount` non-zero outside `Actor::UpdateCombat`. Several engine routines on other job threads assume `handleCount == 0` outside `UpdateCombat` and dereference cached pointers without null checks when `handleCount > 0`, shifting the crash into those callers.

Releasing the smart pointers' reference counts in `ReleaseCachedActors` while leaving raw dangling `Actor*` values in `cachedAttacker` and `cachedTarget` breaks SKSE plugins (such as Follower Tactics) that assign `cachedTarget` as a `NiPointer<Actor>`, causing them to decrement an unowned reference count and free live actors prematurely.

Holding an exclusive lock across `ReleaseCachedActors` and `CanFireAtTarget` would stall `Actor::UpdateCombat` behind Havok physics raycasts on every combat tick.
