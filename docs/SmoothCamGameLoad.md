# SmoothCamGameLoad

SmoothCam 1.2 and newer query the HUD Scaleform movie on the main thread during the first save load of a session while the loading-screen thread advances and renders menus concurrently. SKSE dispatches `kPostLoadGame` from inside the save-load routine before `LoadingMenu` closes. SmoothCam constructs its camera inside that handler, and `Crosshair::Manager::ReadInitialCrosshairInfo` calls `GFxMovieView::GetVariable` six times on the HUD movie. Every lookup allocates temporary values from the movie's `GMemoryHeapPT`, which is created without internal locking. Concurrent allocations corrupt the heap's free lists, causing a later HUD allocation to fault or loop indefinitely. Crash Logger typically shows one of three sites:

- `SkyrimSE.exe+10EA1D2`, `mov [rcx], rax` (Address Library 87834), unlinking a small-bin entry whose pointers reference freed memory
- `SkyrimSE.exe+1162240`, `mov eax, [rbx+r8*4]` (89689), reading an off-by-one segment pointer in the bitmap allocator
- `SkyrimSE.exe+0FC74FB`, `mov rax, [rdx]` (82807), reading a corrupted ActionScript string-table entry

Because heap corruption surfaces on whichever thread allocates from the HUD heap next, the faulting stack often shows only engine Scaleform frames or another HUD mod such as moreHUD or Better Third Person Selection. An infinite loading screen is another symptom of the race when a thread spins on a circular free list.

## How to reproduce it
Both threads must enter the HUD allocator simultaneously, which happened on roughly 2% of ordinary first save loads in testing. A test build of SmoothCam widens the collision window to half a second by repeating the initial variable lookup:

```cpp
// Test build only: SmoothCam's Crosshair::Manager::ReadInitialCrosshairInfo, right before its first GetVariable.
// Never install this to play.
const auto end = GetTickCount64() + 500;
while (GetTickCount64() < end)
	menu->uiMovie->GetVariable(&va, "_root.HUDMovieBaseInstance.CrosshairInstance._x");
```

1. Install that modified SmoothCam DLL.
2. Launch the game and load a save.

Without the fix, every load crashes or hangs before `LoadingMenu` closes. With the fix, the save loads cleanly, crosshair and stealth-meter coordinates match an unmodified build, and `CrashFixCompendium.log` records `[SmoothCamGameLoad] SmoothCam read the HUD during a loading screen, menus locked meanwhile (1 so far)` at milestones 1, 10, 100 and so on. Script: [repro/smoothcamload.py](repro/smoothcamload.py).

## Where I met it
Twice on the first save load of a session: once inside the small-bin allocator on the next HUD update, and once inside the bitmap allocator. Both crashes most likely trace to this race, as SmoothCam had just finished initializing on the main thread before the first and sat directly on the stack of the second.

## Why it crashes
Each Scaleform movie allocates from its own heap instance. Although Scaleform heaps support an optional critical section (`useLocks` at `+0xC0`), Skyrim creates menu heaps with `useLocks` disabled and relies on two outer engine spinlocks to serialize menu work:

- `UI::ProcessMessages` (82082) acquires the global menu lock (412033) first and `UI::processMessagesLock` second
- `UI::AdvanceMenus` (82083) acquires `UI::processMessagesLock`
- `UI::DrawMenus` (82084) acquires the global menu lock

During a save load, the background loading-screen thread loops over all three calls, advancing and drawing open movies including `HUD Menu`. Meanwhile, the main thread loads the save and fires SKSE's `kPostLoadGame` callback while `LoadingMenu` is still active. Inside that callback, SmoothCam invokes `GFxMovieRoot::GetVariable` (83864, vtable slot `0x11`) six times on `HUD Menu` without holding either lock.

Small allocations pop nodes from doubly linked size bins by reading the bin head and splicing neighbor links. Two threads popping from one bin simultaneously can read the same head block and overwrite links already modified by the other thread, pointing the bin into unrelated memory. Larger allocations go through an unlocked bitmap allocator whose segment back-pointers break the same way. Plugins that dispatch work through SKSE's UI task queue run inside `UI::ProcessMessages` with both spinlocks held, whereas direct `GetVariable` calls from `kPostLoadGame` run completely unguarded.

## The code, with the fix in
SmoothCam's unlocked HUD query during `kPostLoadGame`:

```cpp
void Crosshair::Manager::ReadInitialCrosshairInfo() noexcept {
	auto menu = RE::UI::GetSingleton()->GetMenu(RE::InterfaceStrings::GetSingleton()->hudMenu);
	...
	menu->uiMovie->GetVariable(&va, "_root.HUDMovieBaseInstance.CrosshairInstance._x");   // BUG: neither menu lock held
	...                                                                                    // PATCHED: vtable slot 0x11 now
}                                                                                          // routes through GetVariable below
```

The loading-screen thread's render loop:

```c
// SkyrimSE+6D2120 (Address Library 39039)
void RunLoadingScreenUiLoop(void)
{
	while (stillLoading && !quitting) {
		...
		UI::ProcessMessages(ui);    // acquires global menu lock, then ui->processMessagesLock
		UI::AdvanceMenus(ui);       // acquires ui->processMessagesLock: advances HUD Menu
		...
		UI::DrawMenus(ui);          // acquires global menu lock: draws HUD Menu
		...
	}
}
```

Scaleform's movie-heap allocation entry:

```c
// SkyrimSE+102DA10 (Address Library 84499)
void* AllocMovieHeapBlock(MovieHeap* heap, size_t size)
{
	if (heap->useLocks) {                              // +0xC0: 0 on menu movie heaps
		EnterCriticalSection(&heap->lock);             // +0x98
		void* block = AllocFromHeap(heap->allocator, size);
		LeaveCriticalSection(&heap->lock);
		return block;
	}
	return AllocFromHeap(heap->allocator, size);       // BUG under concurrent callers: unlocked fast path
}                                                      // (AllocFromHeap = SkyrimSE+10EA0C0, Address Library 87834)
```

The replacement in `GFxMovieRoot` vtable slot `0x11` (`src/fixes/SmoothCamGameLoad.cpp`):

```cpp
bool GetVariable(const RE::GFxMovieView* a_this, RE::GFxValue* a_value, const char* a_path)
{
	if (reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - g_smoothCam >= g_smoothCamSize) {
		return g_getVariable(a_this, a_value, a_path);                 // caller outside SmoothCam.dll: fast pass-through
	}
	auto* ui = RE::UI::GetSingleton();
	if (!ui || OwnedByThisThread(ui->processMessagesLock) || !ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME)) {
		return g_getVariable(a_this, a_value, a_path);                 // already inside UI locks, or not on a loading screen
	}
	const RE::BSSpinLockGuard menuLock{ *g_menuLock };                 // engine lock order: global menu lock first,
	const RE::BSSpinLockGuard uiLock{ ui->processMessagesLock };       // then UI::processMessagesLock
	...                                                                // milestone-logged at 1, 10, 100, ...
	return g_getVariable(a_this, a_value, a_path);
}
```

## Why the fix looks like this
Acquiring both spinlocks in `UI::ProcessMessages`' exact order (`g_menuLock` followed by `ui->processMessagesLock`) serializes SmoothCam's HUD queries against `ProcessMessages`, `AdvanceMenus` and `DrawMenus` on the loading thread without risk of lock-order inversion. Checking `OwnedByThisThread(ui->processMessagesLock)` first ensures that any call already running inside `AdvanceMenus` or an SKSE UI task passes straight through instead of attempting to acquire `g_menuLock` out of order.

Range-checking `_ReturnAddress()` against `SmoothCam.dll`'s image bounds costs a single subtraction and comparison for all other `GetVariable` callers, and SmoothCam's six startup queries pause the loading thread for only a few microseconds once per session. If another plugin hooked slot `0x11` earlier, `Install` chains to that hook, and on Skyrim VR `Install` reports `kNotNeeded` because SmoothCam has no VR release.

## What it doesn't cover
Caller attribution inspects `_ReturnAddress()`. If a third plugin overwrites `GFxMovieRoot` vtable slot `0x11` after SKSE's `kPostLoad` phase, SmoothCam's calls enter through that wrapper's return address rather than `SmoothCam.dll` and bypass the lock guard.

## What else I considered
Deferring `ReadInitialCrosshairInfo` onto SKSE's UI task queue fixes the race inside SmoothCam itself, since UI tasks execute inside `UI::ProcessMessages` with both locks held. I submitted that change as SmoothCam [pull request #93](https://github.com/mwilsnd/SkyrimSE-SmoothCam/pull/93). Once a SmoothCam release incorporates it, `OwnedByThisThread(ui->processMessagesLock)` evaluates to `true` and this wrapper becomes a no-op.

Setting `useLocks` on the HUD movie heap would protect unlocked calls from any mod, at the cost of a critical-section enter/leave on every HUD Scaleform allocation and free for the entire session.
