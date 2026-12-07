# DetectionListener

`ActorKnowledge::DispatchDetectionListeners` iterates over an actor's detection-listener `BSTArray` using a raw element pointer and holds that pointer across each listener's virtual callbacks. If a callback appends a new listener while the array is at capacity, the array reallocates and frees its old buffer. Subtracting the new buffer base from the stale pointer (or advancing it on the keep branch) then crashes. Crash Logger shows one of two forms above `DispatchDetectionListeners` (Address Library 42710):

- `EXCEPTION_ACCESS_VIOLATION` in `VCRUNTIME140.dll` `memmove` (`vmovdqu`), returning to `SkyrimSE.exe+07AF998` (`dec dword ptr [rsi+0x38]`, `42710+0x168`), with `ActorKnowledge*` in `RSI`, `` `anonymous namespace'::StandardDetectionListener* `` in `RDI`, a large wrapped index in `RBX` and `RBP`, and a multi-gigabyte length in `R8`
- `EXCEPTION_ACCESS_VIOLATION` at `SkyrimSE.exe+07AF954` (`mov rcx, [rcx+rbp*8]`, `42710+0x124`), with `ActorKnowledge*` in `RSI`, the listener in `RDI` and the out-of-range index in `RBP`, when `data + index * 8` falls in unmapped memory

This happens when an NPC's detection reaction starts combat while its `ActorKnowledge` for the target already holds a full array. If `memmove` shifts part of the heap by 8 bytes before faulting on an unmapped page, another thread can crash on the overwritten heap memory first, so a simultaneous fault in another module is consistent with this bug.

## How to reproduce it
The steps fill one bandit's array to capacity with stale combat-group listeners behind its `StandardDetectionListener`, then let the bandit's own detection reaction push the 5th listener. They use vanilla console commands and Papyrus calls only.

1. Move to an open beach (`cow Tamriel 14 25`), set noon (`set gamehour to 12`) and enable god mode (`tgm`).
2. Place a bandit (`EncBandit01Melee1HNordM`, `01BCD8`) about 6000 units in front of the player. `PlaceAtMe` keeps the player's facing, so the bandit faces away. It is hostile but cannot detect the player, so its `StandardDetectionListener` attaches to its `ActorKnowledge` for the player as the first entry and stays registered.
3. After a few seconds, call `SetDontMove(true)` on the bandit, then `StartCombat(player)` and `StopCombat()` on it, three times in a row. Each `StartCombat` creates a new combat group, and each group appends its `CombatGroupDetectionListener` to the same array. The array now holds 4 entries at capacity 4.
4. Right away, move the bandit 400 units from the player and turn it to face the player.

On its next detection update the bandit sees the player, `ReactToDetection` starts combat, and the new combat group pushes a 5th listener while `DispatchDetectionListeners` iterates. Steps 3 and 4 have to land before that knowledge's next dispatch: a registered `StandardDetectionListener` returns priority 3, which schedules the next update one second later. The script sends them as one batch and repeats the cycle with a new bandit. Without the fix, the game crashes with one of the two signatures above within the first cycles. With the fix, it never crashes and every bandit fights the player. Script: [repro/detectionchurn.py](repro/detectionchurn.py).

A test plugin can also force the reallocation directly. It wraps `StandardDetectionListener::OnDetectionUpdate` and, when a call inside `DispatchDetectionListeners` returns `0`, reallocates the `ActorKnowledge` buffer the way a full-array push does: double the capacity via the engine's `MemoryManager`, copy the entries, free the old block and store the new pointer. With it installed, a three-way fight on the same beach between a bandit, a draugr (`EncDraugr01Melee1HHeadM09`, `055944`) and a wolf (`EncWolf`, `023ABE`) crashes on the first forced reallocation of an array with two or more entries. A single-entry array takes a fast path that clears slot 0 without using the computed index. Scripts: [repro/detectionfight.py](repro/detectionfight.py), [repro/detection_force.cpp](repro/detection_force.cpp).

## Where I met it
A player shared a crash log showing the `VCRUNTIME140.dll` `memmove` signature on a BSJobs worker thread, with an `ActorKnowledge*` in `RSI` and a `StandardDetectionListener*` in `RDI`.

## Why it crashes
Every high-process actor maintains an `ActorKnowledge` object per known target. It stores the observer's handle (`+0x10`), the target's handle (`+0x14`), the current `DetectionState` (`+0x20`) and `listeners` (`+0x28`), a `BSTArray<NiPointer<DetectionListener>>` with `data` at `+0x28`, `capacity` at `+0x30` and `size` at `+0x38`.

Two listener classes attach there:

- One `StandardDetectionListener` owned by the observer, attached by the AI update to each target the observer can react to. Its `OnDetectionUpdate` runs `ReactToDetection` (start combat, flee, warn a trespasser, inspect a corpse) and returns `0` once a reaction fires so `DispatchDetectionListeners` removes it.
- One `CombatGroupDetectionListener` per combat group tracking that target. Adding a target to a combat group pushes the group's listener onto every group member's `ActorKnowledge` for that target.

Nothing removes a `CombatGroupDetectionListener` explicitly. `RemoveDetectionListener` has two callers: the AI update that detaches the observer's own `StandardDetectionListener`, and a generic remove wrapper that nothing calls. A group's listener leaves the array only when its own `OnDetectionUpdate` returns `0`, because the group no longer tracks the target or the observer left the group. Every combat group the observer joins while the target is tracked therefore adds one entry until the next dispatch reaches it. The standard listener stays registered while the observer cannot detect the target, because its `OnDetectionUpdate` returns a non-zero priority as long as the detection level is below `0`.

After a detection check, `DispatchDetectionListeners` calls `OnDetectionUpdate` (vtable `+0x10`) on each entry. Non-zero return values keep the entry registered, and the maximum returned priority schedules the next `QueueDetectionUpdate`. A `0` return triggers `OnRemoved` (vtable `+0x20`) and erases the entry.

Across both virtual calls, `DispatchDetectionListeners` caches the current slot's address in `RBX`. When `StandardDetectionListener::OnDetectionUpdate` starts combat, `CombatGroup`'s add-target path looks up the observer's existing `ActorKnowledge` and pushes a `CombatGroupDetectionListener` onto the array currently being dispatched. Initial allocation capacity is 4 slots, so a 5th push (or any push at `size == capacity`) allocates a buffer twice as large, copies the pointers, frees the old block and updates `data`.

When `OnDetectionUpdate` returns `0`, the function computes the erase index as `(rbx - data) / 8` against the new `data` pointer, yielding the signed distance between the two heap blocks in 8-byte slots (the large value in `RBX` and `RBP`). With `size == 5`, the trailing element count `size - index - 1` wraps in 32-bit arithmetic, and `BSTArray::RemoveElements` multiplies it by 8 in 32 bits to form the multi-gigabyte `memmove` length in `R8`. Just before `RemoveElements`, `data[index]->DecRef()` at `SkyrimSE.exe+07AF954` faults directly whenever `data + index * 8` lands outside mapped memory.

If `OnDetectionUpdate` instead returns non-zero after a reallocation, `rbx += 8` continues iterating inside the freed buffer.

## The code, with the fix in
`ActorKnowledge::DispatchDetectionListeners`, as shipped (decompiled):

```c
// SkyrimSE+7AF830 (Address Library 42710)
void ActorKnowledge::DispatchDetectionListeners(ActorKnowledge* knowledge)
{
    if (knowledge->listeners.size == 0) return;
    ...                                                          // TLS allocator context 0x73, knowledge->IncRef()
    DetectionListener** it = knowledge->listeners.data;          // raw pointer into the current buffer
    bool removeAll = knowledge->flags & 1;
    int priority = 0;
    while (it != knowledge->listeners.data + knowledge->listeners.size) {
        DetectionListener* listener = *it;
        listener->IncRef();
        int r = listener->OnDetectionUpdate(knowledge);          // vtable +0x10: StartCombat can push + reallocate
        if (r != 0 && !removeAll) {
            priority = max(priority, r);
            it++;                                                // BUG: advances inside the freed buffer
        } else {
            listener->OnRemoved(knowledge);                      // vtable +0x20
            uint32_t pos = (it - knowledge->listeners.data);     // BUG (7AF912): old pointer minus new data
            if (knowledge->listeners.size == 1) {
                ...                                              // release slot 0, size = 0
            } else {
                knowledge->listeners.data[pos]->DecRef();        // 7AF954: faults when pos lands unmapped
                BSTArray::RemoveElements(&knowledge->listeners.size, knowledge->listeners.data,
                                         pos, pos + 1, knowledge->listeners.size - pos - 1, 8);   // memmove -> 7AF998
                knowledge->listeners.size--;
            }
            it = knowledge->listeners.data + pos;
        }
        listener->DecRef();
    }
    if (priority != 0)
        QueueDetectionUpdate(knowledge, kPriorityTable[priority].refresh + now);
    ...                                                          // knowledge->DecRef(), restore TLS context
}
```

`JumpToDetour` replaces the function's 5-byte prologue with a jump to `Dispatch` (`src/fixes/DetectionListener.cpp`, shortened):

```cpp
void Dispatch(RE::ActorKnowledge* a_knowledge)
{
    auto& list = *reinterpret_cast<Listeners*>(&a_knowledge->listeners);
    if (list.size == 0) {
        return;
    }
    ...                                                          // TLS allocator context 0x73, a_knowledge->IncRefCount()
    const bool removeAll = (a_knowledge->flags.underlying() & 1) != 0;
    std::array<RE::DetectionListener*, kMaxCalls> called{};
    std::size_t n = 0;
    int priority = 0;
    for (;;) {
        const auto             seen = std::span{ called }.first(n);
        RE::DetectionListener* listener = nullptr;
        for (std::uint32_t i = 0; i < list.size && !listener; ++i) {
            if (list.data[i] && std::ranges::find(seen, list.data[i]) == seen.end()) {
                listener = list.data[i];
            }
        }
        if (!listener || n == kMaxCalls) {
            break;
        }
        called[n++] = listener;
        listener->IncRefCount();
        auto** const vtbl = *reinterpret_cast<void***>(listener);
        const int    r = reinterpret_cast<OnUpdate_t>(vtbl[2])(listener, a_knowledge);
        const bool   keep = r != 0 && !removeAll;
        if (keep) {
            priority = std::max(priority, r);
        } else {
            reinterpret_cast<OnRemoved_t>(vtbl[4])(listener, a_knowledge);
            for (std::uint32_t j = 0; j < list.size; ++j) {      // re-find in the current buffer
                if (list.data[j] == listener) {
                    std::memmove(list.data + j, list.data + j + 1, (list.size - j - 1) * sizeof(void*));
                    --list.size;
                    listener->DecRefCount();                     // array's reference
                    break;
                }
            }
        }
        listener->DecRefCount();                                 // local reference
    }
    if (priority != 0) {
        g_queue(a_knowledge, std::bit_cast<std::uint32_t>(g_table[2 * priority] + *g_clock));
    }
    ...                                                          // DecRefCount, restore TLS context
}
```

## Why the fix looks like this
Because the stale pointer breaks both the keep branch (`it++`) and the erase branch (`it - data`), `Dispatch` replaces the loop rather than patching a single instruction. On each iteration it picks the first pointer in `list.data` not yet visited in `called`, and after `OnRemoved` it scans the current `list.data` by pointer identity before shifting elements. Same-thread appends, mid-pass erasures and buffer reallocations all resolve against the live buffer, and newly appended entries still run in the current pass as in vanilla.

Vtable call order, reference counting, the thread's TLS allocator context (`0x73`) and the trailing `QueueDetectionUpdate` call with the highest returned priority match the engine implementation. The added work is a linear scan over a few pointers per callback, capped at 64 callbacks per dispatch so a hypothetical self-appending listener cannot loop forever (any remainder runs on the next update). One edge case differs: a listener removed and re-added within a single dispatch pass runs once rather than twice.

`Install` resolves `DispatchDetectionListeners`, `QueueDetectionUpdate`, the TLS slot index, the priority table and the AI clock through Address Library, and checks the function's 5-byte prologue (`mov r11, rsp`, `push rbx`, `push rbp`) before writing the entry jump. If another plugin already patched the entry, `Install` logs an error and leaves it untouched. Because `ActorKnowledge::listeners` has no lock of its own, concurrent writes from a second thread during a callback remain uncovered.

## What else I considered
Pre-reserving extra capacity before the loop would prevent a single push from reallocating, without fixing mid-callback removals that shift elements underneath `it` or pushes that exceed the reserved slack.

Re-looking up the pointer only on the erase branch fixes `pos` when `OnDetectionUpdate` returns `0`, while leaving `it++` on the keep branch walking through freed memory after a reallocation.

Snapshotting the pointer array up front and iterating the copy would still invoke `OnDetectionUpdate` on an entry that an earlier callback in the same pass had already removed.

Deferring `StartCombat` out of `StandardDetectionListener::OnDetectionUpdate` would alter combat-start timing and leave any other callback path that mutates `listeners` exposed.
