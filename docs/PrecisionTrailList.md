# PrecisionTrailList

Precision - Accurate Melee Collisions stores active weapon trails in a single unlocked `std::vector`, `PrecisionHandler::_attackTrails`. Each melee swing appends its trail on the worker thread updating the attacker's animation graph, and the engine runs up to six NPC animation jobs in parallel. When two NPCs swing in the same frame, concurrent `emplace_back` calls race on that vector and fail in one of three ways (offsets shown for Precision 2.0.6 first, followed by the custom build bundled with Redsand Particles 1.3.1):

- `Precision.dll+0038800`, `mov [r8], r9` (`+003D000`), or a few instructions later at `+003880B` (`+003D00B`), below `PrecisionHandler::ProcessEvent` on an NPC animation job. `R8` or `RAX` points just past a mapped heap block inside `std::vector::_Emplace_reallocate`.
- `Precision.dll+0041C36`, `cmp byte ptr [rcx+0x55], r12b` with `RCX = 0` inside `AttackTrail::Update` on the main thread (`+008E7E3`, `cmp byte ptr [rcx+0x248], 0x00` in Redsand's build), after a racing append left a null slot inside the vector.
- A delayed crash in `ntdll.dll` or an unrelated mod, after the unbounded copy in the first failure mode overwrites neighboring heap allocations without hitting an unmapped page.

Many collisions do not crash immediately: one of the two `AttackTrail` pointers is overwritten in place and leaked for the rest of the session.

The same race is tracked upstream in [Precision issue #7](https://github.com/ersh1/Precision/issues/7).

## How to reproduce it
Left alone, two NPCs rarely hit their swing frame simultaneously, so the repro synchronizes a group of fighters:

1. Spawn two opposing rows of ten one-handed bandits (`player.placeatme 1BCD8`) and start combat between them.
2. Once per second, dispatch `sendanimevent attackStart` to all twenty bandits in a single frame.

[repro/trailfight.py](repro/trailfight.py) drives that setup. Pairing it with the diagnostic plugin [repro/trail_hold.cpp](repro/trail_hold.cpp) holds each thread entering `emplace_back` for up to 4 ms so concurrent swings overlap deterministically, then verifies the vector length and contents afterward. Without the fix, roughly one in four overlaps corrupts `_attackTrails`, soon crashing on the main thread in `AttackTrail::Update`. With the fix enabled, every appended trail remains intact.

[repro/trail_list.cpp](repro/trail_list.cpp) reproduces the same race outside the game by mapping `Precision.dll` into a standalone process and calling Precision's unmodified `emplace_back` across worker threads. With two threads, roughly one round in ten faults (primarily inside `_Emplace_reallocate`) and another one or two in ten silently drop a trail. With the fix applied, every round preserves all trails regardless of thread count.

## Where I met it
During a fight between a follower and two bandits when both bandits swung on the same frame, faulting at the reallocation site.

## Why it crashes
Precision represents the visual arc behind a weapon swing as an `AttackTrail` instance updated every frame until it fades. `PrecisionHandler::_attackTrails` is a standard `std::vector<std::shared_ptr<AttackTrail>>` consisting of three pointers: `first`, `last`, and `end` (buffer capacity).

Melee swings fire from animation graph notifications. During job list 3, up to six worker threads advance nearby NPC animation graphs concurrently. When a graph crosses `weaponSwing`, the worker thread notifies listeners directly; `PrecisionHandler::ProcessEvent` builds the `AttackCollision` and calls `_attackTrails.emplace_back` inside that job.

When spare capacity exists (`last != end`), `emplace_back` constructs the `std::shared_ptr` at `*last` and increments `last`. Two threads reading the same `last` write into the same slot (leaking one trail) and then both increment `last`, advancing it one slot past what was initialized. On the next main-thread pass, `AttackTrail::Update` reads that zeroed slot and dereferences `RCX = 0`.

When the vector is full (`last == end`), `_Emplace_reallocate` allocates a larger buffer, moves existing elements over, and frees the old buffer. To do so, it reads the vector bounds twice: once before `operator new` to compute the new size, and `list->first` a second time after `operator new` as the source pointer for its move loop, terminating when `from == oldEnd`. If a second thread completes its own reallocation while the first is inside `operator new`, `list->first` now points to the second thread's newly allocated buffer, whereas `oldEnd` still points into the freed buffer. Because `from == oldEnd` never becomes true, the loop sweeps 16 bytes at a time past the second buffer, zeroes them as moved-from smart pointers, and writes them past the end of its own buffer until either address crosses into unmapped memory.

Redsand Particles appends up to two trails per swing, increasing how frequently concurrent swings collide.

## The code, with the fix in
The fix patches `Precision.dll` rather than `SkyrimSE.exe`. In Precision's `AttackCollision::AttackCollision` (called from `PrecisionHandler::ProcessEvent`):

```cpp
// AttackCollision::AttackCollision in AttackCollision.cpp
if (bShowTrail) {
	PrecisionHandler::GetSingleton()->_attackTrails.emplace_back(        // BUG: unlocked append across parallel animation jobs
		std::make_shared<AttackTrail>(attackCollisionNode.get(), actorHandle, cell, weaponItem, bIsLeftHand, ...));
}
```

Inside `emplace_back`'s reallocation slow path (`Precision.dll+386A0`, condensed):

```cpp
// Precision.dll+386A0, std::vector<std::shared_ptr<AttackTrail>>::_Emplace_reallocate
Entry* Grow(List* list, Entry* oldEnd, Entry* added)
{
	size_t count = list->last - list->first;                             // first read of list bounds
	Entry* buffer = operator new(NewCapacity(count + 1) * sizeof(Entry));
	buffer[count] = move(*added);

	Entry* to = buffer;
	Entry* from = list->first;                                           // second read: points to another thread's new buffer
	if (oldEnd == list->last) {
		...                                                              // uncontended fast move
	} else {
		for (; from != oldEnd; ++from, ++to) {                           // oldEnd belongs to the freed buffer and is never reached
			*to = move(*from);                                           // faults writing at +38800 or reading at +3880B
		}
		...
	}
	...                                                                  // frees old list->first and publishes new pointers
}
```

`emplace_back`'s fast path (`Precision.dll+38EC0`):

```cpp
// Precision.dll+38EC0. PATCHED: entry hooked by PrecisionTrailList::Add
Entry* end = list->last;
if (end == list->end) return Grow(list, end, added);
*end = move(*added);                                                     // BUG: concurrent writers overwrite the same slot
++list->last;                                                            // BUG: both increment last, exposing an empty slot
```

The wrapper (`src/fixes/PrecisionTrailList.cpp`):

```cpp
void* Add(void* a_list, void* a_trail)
{
	const std::lock_guard lock{ g_lock };
	return g_add(a_list, a_trail);                                       // Precision's emplace_back
}
```

## Why the fix looks like this
Skyrim's frame scheduler executes its job lists sequentially, waiting for each list to finish before starting the next. NPC animation graphs run in job list 3. Every other access to `_attackTrails` in Precision runs outside that phase:

- `PrecisionHandler::Update` advances active trails and erases expired ones on the main thread after all job lists have completed.
- `PrecisionHandler::Clear` empties `_attackTrails` either before save load (when no job lists are running) or on physics-world transitions such as load doors (dispatched from job list 4).
- Redsand's custom build runs an extra trail update right after the camera update during the player tick, which finishes before job list 2 begins.

Because appends cannot overlap `Update` or `Clear`, serializing `emplace_back` alone closes the race. `AttackTrail` construction, including its NIF load, already finishes before `emplace_back` is called, so `g_lock` is held only across the pointer store (or vector growth).

Custom builds of Precision relocate functions to different RVAs, so `Install` scans `Precision.dll`'s `.text` section for `emplace_back`'s 60-byte instruction sequence and hooks it only when a unique match is found (leaving unrecognized or already-fixed builds untouched).

## What else I considered
Fixing Precision directly alongside the spinlocks protecting its other containers is the clean long-term solution, submitted upstream as [pull request #8](https://github.com/ersh1/Precision/pull/8). Once an upstream release ships that lock, this hook becomes redundant (acquiring an uncontended mutex around the same few instructions unless turned off).

[PrecisionTrailFix](https://github.com/servaltullius/PrecisionTrailFix) addresses the same crash in a standalone DLL by staging new trails into a side queue and flushing them on the main thread. It matches stock Precision 2.0.4, 2.0.5, and 2.0.6 by build stamp, leaving custom rebuilds such as Redsand Particles unpatched. Both plugins can remain installed together safely.

Disabling weapon trails in Precision's INI avoids the crash at the cost of losing swing visuals.
