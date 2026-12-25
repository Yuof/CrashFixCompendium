# NoAudioDevice

When XAudio2 initialization finds no active audio output device at game startup, `BSAudioManager::Start` destroys the uninitialized `BSXAudio2Audio` backend on the main thread before writing the silent `BSNullImplAudio` fallback into `g_audio`, while the newly launched audio thread is already running its update loop and reading `g_audio` unlocked. Crash Logger captures the fault before the main menu appears:

- `SkyrimSE.exe+0CB56DA`, `call [rax+0x30]` with `RAX = 0`, in `BSAudioManager::UpdateSounds` under `BSAudioManagerThread::ThreadProc`

Only the audio thread's own frames appear on the stack (`+0CB56DA`, `+0CB6F21`, `+0CD0DBD`). Systems with at least one active Windows playback endpoint never execute the fallback swap.

## How to reproduce it
1. Unplug or disable every audio playback endpoint in Windows Sound settings until no active output device remains.
2. Launch the game.

Unassisted, roughly one launch in 400 faults because the audio thread must read `g_audio` during the handful of main-thread instructions between `Destroy` and `g_audio = silent`. Installing the diagnostic plugin [repro/audio_swap.cpp](repro/audio_swap.cpp) pauses the main thread for 50 ms inside that gap: every launch crashes at `SkyrimSE.exe+0CB56DA` without the fix, and none crash with it.

## Where I met it
Twice during startup on a machine whose speakers had been unplugged while no monitor or virtual playback device was enabled.

## Why it crashes
Skyrim implements `BSAudio` with two concrete backends: `BSXAudio2Audio` for XAudio2 output and `BSNullImplAudio` as a no-op silent backend. A single global pointer `g_audio` (`SkyrimSE+31CA5B8`) holds the active instance.

During startup, `BSAudioManager::Start` instantiates `BSXAudio2Audio`, stores it in `g_audio`, spawns `BSAudioManagerThread`, posts `SOUND_MSG::Init` with a completion semaphore, and blocks on `WaitForSingleObject`. On the audio thread, `BSXAudio2Audio::Init` returns `false` when Windows exposes no playback device, sets `PlatformInitFailed` on `BSAudioManager::flags` (`+0x16C`), and signals the semaphore.

Once that semaphore is signaled, both threads execute concurrently without further coordination:

- Seeing `PlatformInitFailed`, the main thread destroys the `BSXAudio2Audio` block via `creator->Destroy(old)`, allocates a `BSNullImplAudio` replacement, and only then overwrites `g_audio`.
- Having finished draining `ProcessMessages`, the audio thread immediately calls `BSAudioManager::UpdateSounds`, which loads `g_audio` and invokes virtual `PostGameSoundUpdates` (`vtable + 0x30`) at `+0CB56DA`.

Throughout the window between `Destroy(old)` and `g_audio = silent`, `g_audio` dangles. Once the allocator zeroes or reclaims the freed 120-byte block's vtable word, loading `[rcx]` yields `RAX = 0` and `call [rax+0x30]` faults.

## The code, with the fix in
`BSAudioManager::Start` on the main thread, with the 4-byte `Destroy` call patched to a multi-byte NOP (`41 FF 50 10` -> `0F 1F 40 00` at `SkyrimSE+CB0C1F`):

```c
// BSAudioManager::Start, SkyrimSE+CB0780 (Address Library 67657)
void BSAudioManager::Start(BSAudioManager* manager, BSAudioInit* init)
{
    ...                                                  // spawn BSAudioManagerThread

    HANDLE done = CreateSemaphoreA(nullptr, 0, 1, nullptr);
    ...                                                  // queue SOUND_MSG::Init carrying &done
    WaitForSingleObject(done, INFINITE);
    CloseHandle(done);

    if (manager->flags & PlatformInitFailed) {
        BSAudio* old = g_audio;                          // SkyrimSE+31CA5B8
        IBSTCreator<BSAudio>* creator = FindCreator(old->GetSystemName());
        if (creator != nullptr) {
            // PATCHED: 4-byte NOP replaces creator->Destroy(old) (+CB0C1F), keeping old valid until g_audio = silent
        }

        BSAudio* silent = nullptr;
        creator = FindCreator("NULL");                   // BSNullImplAudio factory key
        if (creator != nullptr) {
            silent = creator->Create();
        }
        g_audio = silent;
        silent->Init(&init->wnd);
    }
    ...
    manager->flags |= ManagerInitialized;
}
```

The audio thread signaling `done` and proceeding straight into `UpdateSounds`:

```c
// BSAudioManagerThread::ThreadProc, SkyrimSE+CB6EB0 (Address Library 67746)
uint32_t BSAudioManagerThread::ThreadProc(BSAudioManagerThread* thread)
{
    ...
    while (thread->unk60 != 1) {
        gBSAudioManager->ProcessMessages();              // handles SOUND_MSG::Init below
        Sleep(0);
        gBSAudioManager->UpdateSounds();
        Sleep(thread->sleepTime);                        // 1 ms
    }
    ...
}

// BSAudioManager::HandleMessage, SkyrimSE+CB3B10 (Address Library 67726): SOUND_MSG::Init
    if (g_audio->Init(&manager->initSettings.wnd)) {
        manager->flags |= PlatformInitialized;
    } else {
        manager->flags |= PlatformInitFailed;
    }
    ReleaseSemaphore(done, 1, nullptr);                  // unblocks BSAudioManager::Start on main thread
```

The virtual call at the tail of `UpdateSounds` that faults when `g_audio` points to the freed backend:

```c
// BSAudioManager::UpdateSounds, SkyrimSE+CB5420 (Address Library 67727)
void BSAudioManager::UpdateSounds(BSAudioManager* manager)
{
    ...
    g_audio->PostGameSoundUpdates();                     // +0CB56DA: BUG without NOP when g_audio was destroyed
    manager->UpdateMovingSounds();
    if (g_audio->audioListener != nullptr) {
        g_audio->audioListener->vfunc_0x18();
    }
    ...
}
```

## Why the fix looks like this
Leaving the uninitialized `BSXAudio2Audio` instance allocated guarantees that `g_audio` always points to a live `BSAudio` object, whether an audio tick reads the pre-swap `BSXAudio2Audio` pointer or the post-swap `BSNullImplAudio` pointer. Neither thread blocks.

Calling `UpdateSounds` against an uninitialized `BSXAudio2Audio` is benign: `PostGameSoundUpdates` is an empty stub on both `BSXAudio2Audio` and `BSNullImplAudio`, and `audioListener` (`+0x10`) remains `nullptr` so listener callbacks are skipped.

Retaining that instance costs 120 bytes (`0x78`) once on launches with no playback device. Nothing else leaks: `BSXAudio2Audio::~BSXAudio2Audio` frees only the 120-byte struct and never releases the COM `IXAudio2` interface created during `Init`, which remained loaded in vanilla as well.

## What else I considered
Assigning `g_audio = silent` before calling `Destroy(old)` narrows the race window without closing it, because `UpdateSounds` can still load `old` right before the store and invoke `PostGameSoundUpdates` right after `Destroy(old)`.

Blocking the audio thread after `PlatformInitFailed` until the main thread finishes installing `BSNullImplAudio` closes the race cleanly, at the cost of two code hooks and an extra synchronization object to reclaim 120 bytes once per headless launch.

Guarding `g_audio` with a lock would add lock acquisition overhead to every 1 ms audio tick for an entire session solely to cover a one-time startup fallback.
