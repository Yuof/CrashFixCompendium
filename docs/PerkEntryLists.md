# PerkEntryLists

`AIProcess::ForEachPerkEntry` walks an actor's active perk-entry arrays without synchronization while background 3D loading or actor teardown frees and rebuilds those arrays on another thread. Combat damage, spell magnitude and duration, armor rating, and barter prices all query these arrays, whereas `Actor::Load3D` clears and repopulates them whenever an NPC's 3D loads. Crash Logger captures two forms of the race:

- `SkyrimSE.exe+0715926`, `mov rdx, [rbx]` in `AIProcess::ForEachPerkEntry` (Crash Logger's `FUN_1407158d0`, Address Library 40025). `RBX` is `0` when the array buffer was freed between reading `size` and loading `data`, or a bogus pointer once another allocation reuses that buffer.
- An indirect call to an address outside any loaded module, above `SkyrimSE.exe+03860D5` (`HandleEntryPointVisitor`) and `SkyrimSE.exe+071592B`. Freeing the array mid-walk overwrites its first slot with an allocator free-list link, which the visitor dereferences as a `BGSPerkEntry` vtable.

## How to reproduce it
1. Spawn twelve NPCs near the player, such as Storm Mages (`player.placeatme E0FCC`), and disable combat AI (`tcai`).
2. Every 300 ms, `disable` and `enable` three random mages so the background loader tears down and rebuilds their 3D.
3. From a background thread, invoke `Actor::ForEachPerkEntry` across all twelve mages continuously, amplifying the perk queries that vanilla combat and magic jobs issue at lower frequency.

[repro/perk_walk.cpp](repro/perk_walk.cpp) supplies the background reader thread, and [repro/perkreload.py](repro/perkreload.py) drives the reload loop. Without the fix, freed entries show up within seconds and the game crashes at `SkyrimSE.exe+0715926` within two minutes on nearly every run. With the fix enabled, the two-minute run finishes without crashing and the probe records zero freed entries.

## Where I met it
First in the `+03860D5` / `+071592B` form during a stress test that applied spell effects from a worker thread onto mages that were loading and unloading, since each applied effect evaluates its caster's perks. A separate crash report on an armor mod's page shows the `+0715926` signature inside armor-rating calculation, consistent with the same race.

## Why it crashes
Entry-point perk records modify specific gameplay formulas such as weapon damage or spell duration. Every loaded actor's `MiddleHighProcessData` holds a pointer at `+0x288` (`perkData`) to an `AIPerkData` block (`0x8A0` bytes) containing 92 `BSTArray<BGSPerkEntry*>` arrays, one per entry point. Formula evaluations iterate over the relevant array through `AIProcess::ForEachPerkEntry`.

Whenever an NPC's 3D finishes loading on a background loader thread, `Actor::Load3D` calls `MiddleHighProcessData::ClearPerkEntries` to free all 92 buffers and delete the `AIPerkData` block, after which `ApplyPerksFromBase` inserts each active entry one at a time via `AIProcess::AddPerkEntry`. Any array that outgrows its capacity reallocates and frees its previous buffer mid-build.

A concurrent reader inside `ForEachPerkEntry` is exposed at three points: `perkData` itself can be deleted before the reader loads `size` and `data`, an individual buffer can be freed between loading `size` and loading `data` (producing `RBX = 0`), or the buffer can be freed while the loop iterates across its elements.

Actor unloading introduces two outer lifetime gaps on the way to `perkData`. Teardown destroys and deletes `MiddleHighProcessData` (`0x338` bytes) and `AIProcess` (`0x140` bytes) *before* zeroing `process->middleHigh` or `actor->currentProcess`, leaving a brief window where a concurrent perk query follows a non-null pointer straight into freed process memory. During normal play, background I/O process-level demotions overlap Papyrus worker jobs, and main-thread teardowns run alongside combat jobs.

Engine Fixes' `bDoublePerkApply` fix, which prevents NPC perks from stacking twice on load, replaces `ApplyPerksFromBase` with a deferred task that clears and rebuilds `perkData` a second time per load (including on the player), doubling how often the arrays turn over.

## The code, with the fix in
`AIProcess::ForEachPerkEntry`, which the fix leaves unmodified and lock-free:

```c
// AIProcess::ForEachPerkEntry, SkyrimSE+7158D0 (Address Library 40025)
void ForEachPerkEntry(AIProcess* process, uint8_t entryPoint, PerkEntryVisitor* visitor)
{
    MiddleHighProcessData* data = process->middleHigh;
    if (!data) return;
    AIPerkData* lists = data->perkData;                      // +0x288: 92 BSTArray<BGSPerkEntry*> slots
    if (!lists || entryPoint >= 92) return;
    uint32_t size = lists->at[entryPoint].size;
    if (!size) return;
    BGSPerkEntry** it = lists->at[entryPoint].data;          // nullptr if ClearPerkEntries ran after reading size
    BGSPerkEntry** end = it + size;
    for (; it != end; ++it) {
        if (visitor->Visit(*it) != kContinue) break;         // BUG: +0715926 dereferences *it from freed memory
    }
}
```

All three array writers are replaced at their entry points:

```c
// MiddleHighProcessData::ClearPerkEntries, SkyrimSE+7213F0 (Address Library 40104)
// PATCHED: entry jumps to PerkEntryLists::Clear
void ClearPerkEntries(MiddleHighProcessData* data)
{
    if (!data->perkData) return;
    for (int i = 0; i < 92; ++i) {
        if (data->perkData->at[i].data) {
            Free(&data->perkData->at[i]);                    // BUG: frees buffer and zeroes data while readers walk it
            data->perkData->at[i].size = 0;
        }
    }
    delete data->perkData;                                   // BUG: deletes block before zeroing data->perkData
    data->perkData = nullptr;
}

// AIProcess::AddPerkEntry, SkyrimSE+7155E0 (Address Library 40022)
// PATCHED: entry jumps to PerkEntryLists::Add
void AddPerkEntry(AIProcess* process, BGSPerkEntry* entry)
{
    if (!process->middleHigh->perkData) process->middleHigh->perkData = new AIPerkData;
    BSTArray<BGSPerkEntry*>& list = process->middleHigh->perkData->at[entry->entryPoint];
    uint32_t index = ...;                                    // binary search: priority desc, rank asc
    MakeRoom(&list, index);                                  // BUG: reallocates full buffer and increments size early
    list.data[index] = entry;                                // BUG: size already exposes this slot before write
}

// AIProcess::RemovePerkEntry, SkyrimSE+715790 (Address Library 40023)
// PATCHED: entry jumps to PerkEntryLists::Remove
void RemovePerkEntry(AIProcess* process, BGSPerkEntry* entry);
```

Process-level demotion freeing `MiddleHighProcessData` before clearing `process->middleHigh`:

```c
// AIProcess::DemoteToLowProcess, SkyrimSE+6DDBA0
...
if (process->middleHigh) {
    MiddleHighProcessData::~MiddleHighProcessData(process->middleHigh);   // SkyrimSE+720830 (40099), calls ClearPerkEntries
    Delete(process->middleHigh, 0x338);                                   // PATCHED: calls PerkEntryLists::Delete
    process->middleHigh = nullptr;                                        // BUG without deferred free: cleared after delete
}
```

Writer replacements (`src/fixes/PerkEntryLists.cpp`, condensed, where `Write` performs an atomic release store):

```cpp
void Add(RE::AIProcess* a_process, RE::BGSPerkEntry* a_entry)
{
    const std::scoped_lock lock{ g_lock };                      // serializes writers only
    ...
    auto* lists = current ? current : RE::calloc<Lists>(1);
    auto* list = &(*lists)[point];
    if (list->size == list->capacity) {
        auto** entries = RE::calloc<RE::BGSPerkEntry*>(capacity);
        if (list->size) {                                       // published non-empty buffer: copy-on-write
            std::copy_n(list->entries, list->size, entries);
            FreeLater(list->entries);
            lists = Replace(lists);                             // clone 92-array block before swapping buffer
            list = &(*lists)[point];
        }
        Write(list->entries, entries);
        list->capacity = capacity;
    }
    ...                                                         // vanilla binary-search insertion index
    for (auto i = static_cast<int>(list->size); i > low; --i) {
        Write(list->entries[i], list->entries[i - 1]);
    }
    Write(list->entries[low], a_entry);
    Write(list->size, list->size + 1);                          // published last so every counted slot is populated
    Write(current, lists);
}

void Clear(RE::MiddleHighProcessData* a_data)
{
    const std::scoped_lock lock{ g_lock };
    if (auto* lists = reinterpret_cast<Lists*>(a_data->perkData)) {
        Write(a_data->perkData, nullptr);                       // detach first; active readers keep a live snapshot
        for (const auto& list : *lists) {
            if (list.entries) {
                FreeLater(list.entries);
            }
        }
        FreeLater(lists);
    }
}
```

`FreeLater` holds retired buffers and `AIPerkData` blocks in a timestamped queue for at least one second before returning them to `RE::free`. `Install` also redirects all 13 sized `operator delete` call sites for `MiddleHighProcessData` (`0x338`) and `AIProcess` (`0x140`) to `Delete`, which routes those blocks through `FreeLater` (tolerating prior hooks on the preceding destructor call, and leaving everything unpatched if any of the three writer prologues was already replaced).

## Why the fix looks like this
Perk walks run frequently across combat, magic, and UI threads, and visiting an entry evaluates condition functions that can call arbitrary game or plugin code and acquire engine locks. Holding a lock across `ForEachPerkEntry` would risk lock-order deadlocks and stall readers behind unrelated condition work. Keeping readers completely lock-free avoids both hazards.

Three writer invariants keep lock-free traversal valid: a buffer inside a published `AIPerkData` block never relocates in place, a published non-empty array never transitions to empty in place, and `size` is stored with release semantics after every slot up to `size` holds a valid `BGSPerkEntry*` (record forms that remain loaded for the session). Whenever an array outgrows its capacity or removes its sole remaining entry, `Replace` clones the `0x8A0`-byte `AIPerkData` block, updates the clone, and swaps `data->perkData` in one atomic store. Cloning the outer block prevents a reader that loads the array pointer twice (once for `begin`, once for `end`) from pairing an old base pointer with a newly reallocated end pointer.

Writers serialize on a `std::recursive_mutex` (`g_lock`) so a background 3D load and a Papyrus `AddPerk` call cannot race on the same actor. Recursion is required because an out-of-memory allocation inside `Add` can trigger cell eviction in the engine allocator, re-entering `Clear` on the same thread. Rebuilding an NPC's perks adds only a few microseconds and retains a few kilobytes for one extra second, while reader cost is unchanged.

## What it doesn't cover
Between `Clear` publishing `nullptr` and `ApplyPerksFromBase` finishing its insertions, concurrent queries observe no perks or a partial list on that NPC, matching vanilla timing. Two overlapping full rebuilds on the same NPC can still insert duplicate entries until the next rebuild, also matching vanilla.

## What else I considered
Quarantining freed array buffers without replacing the writers prevents heap reuse mid-walk, yet still crashes at `+0715926` with `RBX = 0` because vanilla `ClearPerkEntries` zeroes `data` before zeroing `size`.

Acquiring a reader-writer lock around `ForEachPerkEntry` would hold the shared lock across arbitrary perk condition evaluations, risking deadlock whenever a condition acquires a lock already held by a thread waiting to clear or add perks.
