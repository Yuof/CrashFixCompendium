# EffectListLock

`MagicTarget::UpdateActiveEffects` walks and mutates a target's active-effect list (`BSSimpleList<ActiveEffect*>`) without any lock, allowing two threads to update the same target simultaneously or mutate its list mid-walk. Every loaded actor owns such a list, as does every non-actor reference (activator, container, or furniture piece) struck by a spell carrying a script effect. Depending on which threads collide, the race terminates in several distinct ways:

- Silent termination with no crash log: the CRT aborts the process on a pure virtual call (`ucrtbase.dll` exception `0xC0000409` in Windows Event Viewer). A process dump shows `_purecall` on the main thread below `ActiveEffectReferenceEffectController::GetAttachRoot` (`SkyrimSE.exe+05CD3CA`) inside `ModelReferenceEffect::Update` (`SkyrimSE.exe+05C80AA`), or below `ReferenceEffectController::Start` (`SkyrimSE.exe+05CC6A0`) inside `ActiveEffect::ApplyVisuals` (`SkyrimSE.exe+05ACDB9`), after an orphaned hit-art visual outlives its `ActiveEffect`.
- `ScrambledBugs.dll+0004DDF`, `mov rax, [rcx]` in `HitEffectRaceCondition::ShouldUpdate` with an invalid pointer in `RCX`, called from `SkyrimSE.exe+05C35EC` (`MagicTarget::UpdateActiveEffects`), when a walk visits a destroyed `ActiveEffect` or freed list node. Scrambled Bugs replaces vanilla `ActiveEffect::ShouldUpdate` with the identical initial reads; without Scrambled Bugs, the same dereference faults at `SkyrimSE.exe+05ACC43`.
- `SkyrimSE.exe+05C4F1C`, `call [rax+0x10]` below `SkyrimSE.exe+05C37BC`, invoking `OnRemove` on an `ActiveEffect` that another thread already destroyed.
- `BugFixesSSE.dll+0035027`, `mov rax, [rcx]` with `RCX = 0` inside Bug Fixes SSE's `MagicEffectConditions.cpp`, called from `SkyrimSE.exe+05ACBAF`, after a concurrent thread cleared `effect->target` mid-evaluation.
- Execution at `0x000000000000` with `ScrambledBugs.dll+0004DE8` at `[RSP+0]` and `SkyrimSE.exe+05C35EC` below it (`R13` holds the `MagicTarget`, such as a `NonActorMagicTarget` on a hit world object): a variation of the second signature when freed effect memory happens to contain a zeroed vtable slot.
- `SkyrimSE.exe+05AC564`, `mov rax, [rax+0x10]` below `SkyrimSE.exe+05C2BD2` (`MagicTarget::HasMagicEffect`), when a condition scan encounters a destroyed effect while an external worker thread adds or dispels effects (reproduced under worker-thread stress).
- `SkyrimSE.exe+0838A30`, `mov r8, [rdx+0x40]` with `RDX = 0` during combat-AI spell checks, or `SkyrimSE.exe+05C5906`, `mov rdx, [rdx+0x48]` with `RDX = 0` below `MagicTarget::HasMagicEffectWithKeyword`, when the sole active effect on a target is removed between testing the head node and passing `node->item` to the visitor (reproduced in standalone multithreaded engine loops).
- An infinite loop freezing the magic job inside `PeakValueModifierEffect::EvaluateConditions` (`SkyrimSE.exe+05CB757`), when concurrent updates link same-archetype Fortify modifiers into a cycle (reproduced under worker-thread stress).
- Delayed heap-corruption crashes in unrelated code after two threads finish the same `ActiveEffect` concurrently and double-free its hit-effect array.

## How to reproduce it
1. Run `cow Tamriel 5 -3` outside Whiterun, enable `tgm`, and spawn an iron ore vein (`player.placeatme A2C46`).
2. From sixteen markers arranged around the vein, cast a missile spell carrying a script effect at the vein on the same frame (for example `dunDeadMensRespiteUnsealDoorSpell`, `000E482F`, which applies one script-archetype effect via a standard missile projectile without needing an attached Papyrus script).
3. Repeat the synchronized volley up to 250 times.

[repro/effectlistvolley.py](repro/effectlistvolley.py) runs this setup directly with no diagnostic DLL required. Setting `dur=3` extends the effect duration to three seconds so each incoming hit also dispels the prior active instance before inserting its replacement.

Without the fix, default-duration volleys crash within minutes on every run (predominantly via the silent `_purecall` abort), while `dur=3` crashes in some runs only and exposes the `+05C35EC` / `ScrambledBugs.dll+0004DDF` and `+05C4F1C` forms. With the fix active, all volleys complete cleanly. Value-modifier projectiles such as Firebolt do not reproduce the object path because `NonActorMagicTarget` rejects non-script archetypes before touching the effect list.

## Where I met it
A player reported the `ScrambledBugs.dll+0004DDF` crash while travelling between towns, where the per-frame walk faulted on a wild horse whose head list node pointed to a deleted `ActiveEffect`. Separate player logs showed the `BugFixesSSE.dll+0035027` and null-vtable `+05C35EC` signatures on world objects struck by spells, including an iron ore vein.

## Why it crashes
Each `ActiveEffect` represents one applied magic effect from a spell, potion, ability, or enchantment on a `MagicTarget`, stored in an intrusive-head singly linked list (`BSSimpleList<ActiveEffect*>`, where the first node is embedded directly in the list header).

On actors, the list resides in `MiddleHighProcessData`. Once per frame, the magic worker job iterates nearby actors and calls `MagicTarget::UpdateActiveEffects`, invoking `ShouldUpdate` and `Update` on each entry and unlinking, freeing, and queuing task-pool deletion for expired effects.

Non-actor references (`NonActorMagicTarget`) have no per-frame update pass. Instead, `NonActorMagicTarget::AddTarget` inserts the incoming effect and immediately runs `UpdateActiveEffects(this, 1.0f)` on the calling thread. Because projectile simulation runs across parallel worker jobs, two projectiles striking the same object in one frame execute `AddTarget` and `UpdateActiveEffects` concurrently on the same list, causing four distinct corruptions:

- An effect spawns its visual `ReferenceEffect` ("hit art") on its first `Update`. Two threads updating a newly added effect simultaneously create two `ReferenceEffect` instances while storing only one in the effect's hit-effect array. When the effect expires, only the tracked visual is detached; the orphaned visual remains in `ProcessLists::magicEffects` and calls a virtual method on the destroyed `ActiveEffect` controller on the next main-thread frame (`_purecall`).
- `AddTarget` dispels existing instances of the same spell before inserting the new one via `ActiveEffect::Dispel`, which ticks the effect immediately outside the walk. When that overlaps the other thread's `UpdateActiveEffects` walk, both threads finalize the effect and free its hit-effect array.
- Thread A advances across a `BSSimpleList` node while thread B unlinks, zeroes, and frees that node.
- Inserting at the head copies the embedded head node into a newly allocated second node, whereas removing the head copies the second node back into the embedded head. When those two operations interleave, a destroyed `ActiveEffect*` remains linked in the list until the next projectile strike walks into it.

Actor effect lists suffer the same races across several thread pairs. Background 3D loading applies racial and base abilities via `AddTarget` on a loader thread while the per-frame magic job already walks that actor's list without waiting for `Load3D` to finish. Main-thread beam spells (such as Sparks) apply hits alongside the magic job, multiple missile jobs or NPC animation-event casts can strike the same actor on one frame, and re-entrant single-thread walks occur whenever an effect's `Update` triggers an AI package or outfit switch that re-enters `UpdateActiveEffects` and frees the outer loop's `next` node. Although `MagicTarget` sets an "updating" bit in `flags`, only the dispel helpers check it.

Two archetypes mutate two targets' lists in a single operation: `Reanimate` dispels and inspects effects on the corpse's list before inserting the reanimation effect into the caster's list, while `Command Daedra` transfers the active summoning effect from the creature's previous master's list into the new caster's list.

Read-only list scans have a narrower race. `HasMagicEffectWithKeyword`, `VisitEffects`, and an inlined loop inside `AddTarget` test `head->item != nullptr` once before entering their loop and reload `node->item` when invoking `visitor.Accept`. If another thread removes the target's sole effect between those two loads, `Accept` receives `nullptr`. Five concurrent visitors omit a null check: `FindEffectKeywordOnTargetFunctor`, `__ResetElapsedTimeMatchingEffects` (beam re-hit timer reset inside `AddTarget`), and three `VisitEffects` callbacks (`__MagicCastOnTarget`, `__CheckSummonedActorEffect`, and `__MagicMenuAddActiveEffectVisitor`).

Hit-art visuals race along two additional paths of their own:

- Worker-thread walks do not instantiate hit art inline; they enqueue `ActiveEffect::ApplyVisuals` onto `BSTaskPool`. If another thread ends and deletes the `ActiveEffect` before `ApplyVisuals` executes (possible in the same frame because `BSTaskPool`'s two-buffer flush drains the newer half first when a late update enqueues task `0x37`), `ApplyVisuals` writes into the freed hit-effect list and spawns an unstoppable visual that outlives its effect.
- One-shot hit visuals often finish before their parent effect. On the main thread, `ProcessLists::UpdateTempEffectsOnMain` ticks all `magicEffects` and calls `Detach` -> `RemoveHitEffect` on finished visuals, mutating and freeing nodes in the effect's hit-art list at the same time the magic job finishes the effect and tears down that same list.

## The code, with the fix in
Main-thread temporary-effect updates and hit-art detachment (condensed):

```c
// ProcessLists::UpdateTempEffectsOnMain, SkyrimSE+772150 (Address Library 41390)
void UpdateTempEffectsOnMain(ProcessLists* lists, float delta)
{
    ...
    UpdateTempEffects(&lists->globalTempEffects, &delta);                // +0xE8: decals and non-magic visuals
    ...
    lists->magicEffectsLock.owner = GetCurrentThreadId();                // +0x120: skipped for the frame if contended
    UpdateTempEffects(&lists->magicEffects, &delta);                     // +0x108: magic hit art
    lists->magicEffectsLock.owner = 0;
    ...
}

// UpdateTempEffects, SkyrimSE+777220 (Address Library 41463)
void UpdateTempEffects(BSTArray<NiPointer<BSTempEffect>>* effects, float* delta)
{
    for (...) {
        if (!art->Update(*delta)) {                                      // virtual call: dispatches to ArtThunk on hit-art classes
            DetachThunk(art);                                            // PATCHED: was art->Detach(). BUG: parent effect can finish concurrently
            ...                                                          // removes expired visual from array
        }
    }
}

// ModelReferenceEffect::Detach, SkyrimSE+5CCA70 (Address Library 34764)
void ModelReferenceEffect::Detach(ModelReferenceEffect* art)
{
    art->DetachImpl();
    if (art->controller) {
        art->controller->RemoveHitEffect(art);                           // BUG: mutates parent effect's hit-art list unlocked
        ...
    }
    art->controller = nullptr;
}
```

Object `AddTarget`, shared `AddEffect`, and `ActiveEffect::Dispel`:

```c
// NonActorMagicTarget::AddTarget, SkyrimSE+5CAD30 (Address Library 34716)
bool NonActorMagicTarget::AddTarget(AddTargetData* data)
{
    bool added = MagicTarget::AddTarget(this, data);                     // calls AddEffect below
    if (added) {
        UpdateActiveEffects(this, 1.0f);                                 // ticks the entire list immediately on the caller's thread
    }
    return added;
}

// AddEffect, SkyrimSE+5C4580 (Address Library 34547)
// PATCHED: entry jumps to AddThunk
bool AddEffect(MagicTarget* target, AddTargetData* data)
{
    ...                                                                  // evaluates conditions and resistance
    DispelOlder(target, data->magicItem, ...);                           // calls Dispel on existing effects from the same spell
    MagicTarget* owner = target;
    if (data->effect->baseEffect->archetype == kReanimate && data->caster) {
        owner = data->caster->AsMagicTarget();                           // reanimate effects reside on the caster's list
    }
    BSSimpleList<ActiveEffect*>* list = owner->GetActiveEffectList();
    ActiveEffect* effect = ...;
    effect->target = owner;
    effect->OnAdd(target);
    InsertSorted(list, effect, Compare);                                 // BUG: unlocked mutation against concurrent walks/inserts
    return true;
}

// ActiveEffect::Dispel, SkyrimSE+5AC880 (Address Library 34061)
// PATCHED: entry jumps to DispelThunk
void Dispel(ActiveEffect* effect, bool now)
{
    if (effect->flags & kDispelled) return;
    effect->flags |= kDispelled;
    if (now || ...) {
        effect->Update(0.0f);                                            // finalizes effect immediately; races concurrent walk
    }
}
```

Per-target walk and node unlinking:

```c
// MagicTarget::UpdateActiveEffects, SkyrimSE+5C3530 (Address Library 34527)
// PATCHED: entry jumps to UpdateThunk
void MagicTarget::UpdateActiveEffects(MagicTarget* target, float delta)
{
    BSSimpleList<ActiveEffect*>* list = target->GetActiveEffectList();
    target->flags |= kUpdating;                                          // checked only by dispel functions
    for (node = list; node; node = next) {
        next = node->next;                                               // BUG: node can be unlinked and freed before next iteration
        ActiveEffect* effect = node->item;
        if (!effect) continue;
        if (ShouldUpdate(effect)) {                                      // reads effect->flags and effect->spell
            effect->Update(delta);                                       // BUG: concurrent Update spawns duplicate hit art
        }
        ...                                                              // marks dispelled effects finished
        if (effect->flags & kFinished) {
            if (node == list) next = list;                               // head unlink shifts successor into head; re-visit head
            Unlink(target, effect, true);
        }
    }
    target->flags &= ~kUpdating;
    while (Entry* entry = target->queue) {                               // drains deferred dispels
        target->queue = entry->next;                                     // BUG: unlocked pop against concurrent enqueue
        ...
        free(entry);
    }
}

// Unlink, SkyrimSE+5C4E30 (Address Library 34548)
void Unlink(MagicTarget* target, ActiveEffect* effect, bool now)
{
    if (!now) { effect->flags |= kFinished; return; }
    BSSimpleList<ActiveEffect*>* list = target->GetActiveEffectList();
    ...                                                                  // unlinks node from chain
    // PATCHED: 21-byte `node->next = nullptr; Clear(node)` sequence NOPed so concurrent readers can advance past `node`
    DeleteThunk(node, 0x10);                                             // PATCHED: was operator delete; routes into 4,096-slot quarantine ring
    target->EffectRemoved(effect);
    effect->OnRemove();
    QueueDelete(TaskQueueInterface::GetSingleton(), effect);             // zeroes effect->target and enqueues BSTaskPool task 0x37
}
```

Two additional `0x10`-byte node-delete call sites are redirected to `DeleteThunk`: `SkyrimSE+5C6520` (Address Library 34605, transferring a command effect between masters) and `SkyrimSE+5AFF00` (Address Library 34118, unlinking a node from an effect's hit-art list).

Queued effect destruction inside `BSTaskPool::HandleTask` and double-read visitor traversal:

```c
// BSTaskPool::HandleTask, SkyrimSE+656F30 (Address Library 36991)
case 0x37:
    ClearTarget(effect);                                                 // detaches hit visuals and clears target link
    if (effect) {
        DestroyThunk(effect, 1);                                         // PATCHED: runs ~ActiveEffect(), stamps kDestroyed, quarantines memory
    }
    break;

// MagicTarget::HasMagicEffectWithKeyword, SkyrimSE+5C2C10 (Address Library 34518); VisitEffects shares this loop shape
bool HasMagicEffectWithKeyword(MagicTarget* target, BGSKeyword* keyword, MagicItem** item)
{
    FindEffectKeywordOnTargetFunctor visitor{ keyword };                 // PATCHED: vtable slot 1 wrapped by AcceptThunk<0>
    node = target->GetActiveEffectList();
    bool keepGoing = node && node->item;                                 // first load of head->item
    while (node && keepGoing) {
        keepGoing = visitor.Accept(node->item);                          // BUG: second load passes nullptr if sole effect was just removed
        node = node->next;
    }
    ...
}
```

Six further entry points mutate active effects outside `UpdateActiveEffects` and are hooked under the same per-target lock:

- `ActiveEffect::ApplyVisuals` (`SkyrimSE+5ACCC0`, Address Library 34065): deferred task instantiating hit art.
- `SkyrimSE+5C5060` (Address Library 34551): pushes deferred dispels onto `target->queue` (used by `RemoveSpell` during active walks).
- `SkyrimSE+5C3940` (Address Library 34528): initializes newly applied spell effects in batch (potions and critical-hit spells).
- `SkyrimSE+5C3C00` (Address Library 34531): evaluates potion-addiction conditions across the drinker's active effects and dispels superseded ones.
- `MagicTarget::DispelEffectsWithArchetype` (`SkyrimSE+5C2780`, Address Library 34510): dispels effects matching an archetype (such as breaking invisibility on attack).
- `MiddleHighProcessData::~MiddleHighProcessData` (`SkyrimSE+720830`, Address Library 40099): drains and frees an actor's effect list during process-level demotion or unload.

In addition, `MagicTarget::VisitEffects` (`SkyrimSE+5C4380`, Address Library 34540) wraps caller visitors to skip null items, `AcceptThunk` wraps vtable slot 1 on `FindEffectKeywordOnTargetFunctor` and `__ResetElapsedTimeMatchingEffects`, `CommandThunk` wraps `CommandSummonedEffect::Start` (vtable slot `0x14`, `SkyrimSE+5B6470`, Address Library 34265), and `ArtThunk` wraps `Update` (vtable slot `0x28`) on `ModelReferenceEffect`, `ShaderReferenceEffect`, and `SummonPlacementEffect`.

Core lock and quarantine routines (`src/fixes/EffectListLock.cpp`, condensed):

```cpp
using Turn = std::unique_lock<std::recursive_timed_mutex>;

Turn Take(const RE::MagicTarget* target, bool wait = true, int tries = 100)
{
    if (!target) {
        return {};
    }
    struct Slot
    {
        std::recursive_timed_mutex lock;
        std::atomic<bool>          stuck = false;                        // skips 50 ms wait for subsequent callers while a holder stalls
    };
    static constinit std::array<Slot, 1021> slots{};                     // sharded by MagicTarget address

    auto& [lock, stuck] = slots[reinterpret_cast<std::uintptr_t>(target) / 16 % slots.size()];
    Turn turn{ lock, std::defer_lock };
    while (!turn.try_lock() && --tries) {                                // short spin (~50 us max) before sleeping or deferring
        for (int i = 0; i < 10; ++i) _mm_pause();
    }
    if (turn) {
        stuck = false;
    } else if (wait && !stuck) {
        stuck = !turn.try_lock_for(50ms);
    }
    return turn;
}

void UpdateThunk(RE::MagicTarget* target, float delta)
{
    const bool wait = delta >= 1.0f;                                     // per-frame actor ticks defer if still busy after spinning
    const Turn turn = Take(target, wait);
    if ((turn || wait) && !(target->flags & kUpdating)) {                // blocks re-entrant single-thread walks
        g_update(target, delta);
    }
}

bool AddThunk(RE::MagicTarget* target, RE::MagicTarget::AddTargetData* data)
{
    const bool own = data->caster && data->effect->baseEffect->HasArchetype(kReanimate);
    const Turn turn = Take(target);
    const Turn casters = Take(own ? data->caster->AsMagicTarget() : nullptr);
    return g_add(target, data);
}

void CommandThunk(RE::ActiveEffect* effect)
{
    auto* from = ...;                                                    // previous commanding actor
    auto* to = ...;                                                      // new caster of Command Daedra
    const Turn first = Take(std::min(from, to));                         // address-ordered to prevent two-caster ABBA deadlock
    const Turn second = Take(std::max(from, to));
    g_command(effect);
}

void DispelThunk(RE::ActiveEffect* effect, bool now)
{
    const auto* target = effect->target;
    const Turn  turn = Take(target);
    if (target && effect->target == target) {
        g_dispel(effect, now);
    } else {
        effect->flags.set(RE::ActiveEffect::Flag::kDispelled);           // required so caller loops checking kDispelled terminate
    }
}

void ShowThunk(RE::ActiveEffect* effect)                                 // ApplyVisuals
{
    const Turn turn = Take(effect->target);
    if (effect->castingSource != kDestroyed) {                           // drops visual tasks arriving after task 0x37 destroyed the effect
        g_show(effect);
    }
}

void DeleteThunk(void* memory, std::size_t)
{
    static constinit std::array<std::atomic<void*>, 4096> kept{};
    static constinit std::atomic<std::size_t>             next = 0;
    if (auto* old = kept[next++ % kept.size()].exchange(memory)) {
        RE::free(old);
    }
}

void FreeThunk(RE::MiddleHighProcessData* data)
{
    auto& list = data->activeEffects;
    const RE::MagicTarget* target = ...;                                 // resolved from the first non-null effect
    if (target) {
        const Turn turn = Take(target);
        while (auto* node = list) {                                      // drains list under target lock without zeroing unlinked nodes
            list = node->next;
            if (node->effect) QueueDelete(TaskQueueInterface::GetSingleton(), node->effect);
            DeleteThunk(node, 0);
        }
    } else {
        DeleteThunk(std::exchange(list, nullptr), 0);
    }
    g_free(data);                                                        // runs outside the target lock with activeEffects already null
}

void DestroyThunk(RE::ActiveEffect* effect, std::uint32_t)
{
    if (!InGame(*reinterpret_cast<std::uintptr_t*>(effect))) {           // third-party ActiveEffect subclass (potentially custom heap)
        delete effect;
        return;
    }
    const bool made = effect->spell && effect->spell->Is(RE::FormType::AlchemyItem) && effect->spell->IsDynamicForm();
    auto*      potion = made ? RE::TESForm::LookupByID<RE::AlchemyItem>(0x3EAE3) : nullptr;
    effect->~ActiveEffect();
    effect->castingSource = kDestroyed;                                  // sentinel 5 (vanilla uses 0..4)
    if (potion && !potion->effects.empty()) {
        effect->spell = potion;                                          // replaces deleted player-brewed potion with base Potion of Minor Healing
        effect->effect = potion->effects[0];
    }
    DeleteThunk(effect, 0);
}

Turn g_over;                                                             // main-thread lock handoff across hit-art Update -> Detach

template <int N>
bool ArtThunk(RE::ReferenceEffect* art, float delta)
{
    if (processLists->magicEffectsLock.owner != GetCurrentThreadId() || ...) {
        return g_art<N>(art, delta);                                     // save-load Update(0) or effectless post-load visuals run unlocked
    }
    const auto* target = controller->effect->target;
    Turn        turn = Take(target, false, 1);                           // single non-blocking try
    if ((target && !turn) || g_art<N>(art, delta)) {                     // contended or still alive: keep visual for next frame
        return true;
    }
    g_over = std::move(turn);                                            // visual finished: hold lock across upcoming DetachThunk call
    return false;
}

void DetachThunk(RE::BSTempEffect* art)
{
    art->Detach();
    g_over = {};
}
```

## Why the fix looks like this
Skyrim's frame scheduler executes seven sequential job lists, and none of the sibling jobs in the magic job's list touch active effects. Contention comes from four sources: the main thread (`UpdateTempEffectsOnMain` and immediate beam-spell hits), background loader threads (`Load3D` ability application and save-change restoration), parallel projectile jobs striking the same target, and parallel NPC animation jobs casting or dispelling effects.

Sharding 1,021 `std::recursive_timed_mutex` slots by `MagicTarget*` serializes all mutations on a given target while keeping independent actors contention-free. Hooking the three hit-art vtables (`ModelReferenceEffect`, `ShaderReferenceEffect`, `SummonPlacementEffect`) rather than `UpdateTempEffects`'s inner call site avoids touching `globalTempEffects`, which can hold over a thousand decals in cities. When a hit art expires (`Update` returns `false`), `ArtThunk` transfers ownership of the lock into `g_over` until `DetachThunk` finishes `art->Detach()`, keeping `Update` and `RemoveHitEffect` atomic while allowing plugins that hook `ReferenceEffect::Update` (such as Illuminated) to observe the still-attached visual exactly as in vanilla.

During save loading, a background thread restores active effects and calls `ReferenceEffect::Update(0.0f)` directly without calling `Detach`. Because that caller does not hold `ProcessLists::magicEffectsLock`, `ArtThunk` checks `magicEffectsLock.owner == GetCurrentThreadId()` (and verifies an `ActiveEffectReferenceEffectController` vtable) so save-load and effectless post-load ticks bypass locking altogether.

`Reanimate` mutates both the corpse's list and the caster's list, so `AddThunk` acquires both locks. `Command Daedra` runs inside the summoned creature's `UpdateActiveEffects` walk (already holding the creature's lock) and acquires the old and new masters' locks ordered by pointer address, preventing a deadlock if two casters command each other's summons simultaneously.

Uncontended lock acquisition adds 20 to 30 nanoseconds in cache. Measured end-to-end in game by toggling the fix every second frame across three cities and two fights (an ordinary fight and a twelve-mage battle), total overhead across all threads combined is 4 to 12 microseconds per frame (under 0.1% of a 60 fps frame).

Because an effect's `Update` can invoke scripts or heavy engine work taking milliseconds, work that repeats every frame avoids blocking when contended: `ArtThunk` tries once and defers the visual tick to the next frame if busy, while per-frame actor walks (`delta < 1.0f`) spin for up to ~50 microseconds before deferring to the next frame. One-shot mutations (`AddTarget`, `Dispel`, `NonActorMagicTarget` walks with `delta == 1.0f`, and multi-second sleep/wait ticks) sleep on the mutex until the current holder finishes. Re-entrant calls from an effect casting another spell onto its own target succeed via recursion, except nested `UpdateActiveEffects` walks on a target whose `kUpdating` flag is already set, which are skipped so the outer walk retains intact iteration state.

The 50-millisecond timeout prevents deadlocks when an `ActiveEffect::Update` acquires an outer engine lock while another thread holding that outer lock attempts to modify effects on the same target:

- Expiring a bound weapon calls `ActorEquipManager::UnequipObject` (acquiring the equip lock), whereas unequipping enchanted armor holds the equip lock while dispelling its enchantments.
- Summon effects trigger process-level transitions under `g_levelLock`, whereas demoting an actor to low process holds `g_levelLock` while clearing its effects.
- Beam hits hold the projectile-manager lock on the main thread while an updating effect can launch a projectile.
- Effect start/finish notifications hold their event-sink lock across plugin listeners that may add or dispel effects in response.

If a wait hits 50 ms, `stuck` marks the slot so subsequent callers also bypass waiting until a later acquisition succeeds cleanly, avoiding cascading frame stalls.

When `DispelThunk` wakes to find `effect->target` already cleared by a concurrent removal, it still sets `kDispelled` so caller loops that re-scan until `kDispelled` appears (such as `DispelEffectsWithArchetype`) do not spin forever. `ShowThunk` cannot rely on `effect->target == nullptr` because zero-duration effects legitimately detach before their `ApplyVisuals` task runs and still display their one-shot visual; instead, `DestroyThunk` stamps `castingSource = 5` (`kDestroyed`, outside vanilla's `0..4` range and untouched by post-dispel flag writes) so `ShowThunk` drops visual tasks only after `~ActiveEffect()` has executed.

During `MiddleHighProcessData` teardown (`FreeThunk`), draining `activeEffects` under the actor's lock before calling `~MiddleHighProcessData` avoids holding the target lock across Havok or perk teardown and prevents `data->activeEffects` from dangling while nodes are freed.

Condition functions (`HasMagicEffect`, HUD widget scanners, and other read-only callers) remain lock-free so condition checks never stall behind an actor's effect update or invert lock orders. Two invariants keep lock-free readers memory-safe: unlinked `BSSimpleList` nodes retain their `item` and `next` pointers (via the 21-byte `NOP` in `Unlink` and non-destructive draining in `FreeThunk`) and sit in `DeleteThunk`'s 4,096-entry ring buffer before returning to the heap, while destroyed native `ActiveEffect` allocations pass through the same 4,096-entry ring after their destructor runs. Nodes unlinked from an effect's own hit-art list (`Address Library 34118`) enter `DeleteThunk` as well while keeping vanilla's zeroing intact, so a background cell-load thread restoring saved effects without a lock terminates its hit-art walk cleanly if the main thread detaches a visual at the same moment. Keeping destroyed `ActiveEffect` memory quarantined also absorbs post-dispel flag writes from engine loops such as `DispelEffectsWithArchetype`, which stamp `kFinished` onto `effect->flags` after `Dispel` returns even if another thread already destroyed the effect. For effects sourced from player-brewed potions (dynamic `AlchemyItem` forms deleted alongside their last active effect), `DestroyThunk` re-points `effect->spell` and `effect->effect` to base-game Potion of Minor Healing (`0x0003EAE3`) so a late lock-free reader never chases a freed dynamic form. Third-party `ActiveEffect` subclasses (vtable outside `SkyrimSE.exe`) call `delete` normally in case their DLL uses a private allocator.

## What it doesn't cover
An effect applied at the exact instant an empty-list actor demotes out of middle-high process is dropped, matching vanilla behavior.

Multi-effect dispel loops such as `DispelAllSpells` can skip one effect if another thread removes the head entry mid-iteration; the skipped effect expires normally on its own timer.

## What else I considered
Using a single global mutex eliminates the 1,021-slot table at the cost of stalling spell application on one actor behind unrelated effect walks on every other actor. Keying locks by list pointer instead of `MagicTarget*` would require dereferencing `actor->currentProcess->middleHigh->activeEffects` on every hit-art tick *before* holding any lock, racing process teardown.

A custom atomic thread-ID spinlock cuts uncontended lock latency by roughly two thirds, saving well under 0.1% of a frame in exchange for custom sleep/wakeup plumbing. Omitting the 50 ms timeout simplifies `Take` at the risk of hard deadlocks across the four engine lock inversions above.

Delaying the magic job list until `UpdateTempEffectsOnMain` finishes eliminates hit-art contention without `ArtThunk`, at the price of stalling the entire worker pool behind main-thread visual updates every frame. Deferring contended calls into an asynchronous command queue breaks callers such as `DispelEffectsWithArchetype` that mutate `effect->flags` immediately after `Dispel` returns.

Hooking `UpdateTempEffects`'s virtual call site directly instead of the three `ReferenceEffect` vtables routes every city decal through the hook, adding 5 to 20 microseconds per frame (more than the rest of the fix combined). Detaching expired visuals inside `ArtThunk` avoids patching `Detach`, at the cost of handing already-detached visuals to outer `Update` hooks (such as Illuminated) and double-invoking `Detach` hooks.

Locking list links alone without serializing `ActiveEffect::Update` prevents list corruption while leaving duplicate first-tick hit-art creation (`_purecall`) intact. Validating `ActiveEffect*` pointers heuristically before dereferencing them cannot distinguish a reused heap block from a live effect, and disabling `hitEffectRaceCondition` in Scrambled Bugs simply moves `+0004DDF` back to `SkyrimSE.exe+05ACC43`.
