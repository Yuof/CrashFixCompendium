# DisabledAttacker

In Precision - Accurate Melee Collisions 2.0.6 (and custom builds derived from it, such as the `Precision.dll` bundled with Redsand Particles), disabling or unloading an attacker between queueing a melee hit and executing `PendingHit::Run` crashes on a null `AIProcess`:

- `SkyrimSE.exe+070DB20`, `mov rax, [rcx+0x08]` with `RCX = 0`, in `Actor::CalculateCurrentHitTargetForWeaponSwing` above `Precision.dll`'s `PendingHit::Run`, `HitRefs::Update`, and `AttackCollisions::Update`

## How to reproduce it
Hitting the race by hand is timing-sensitive because the disable has to land in the few frames between Precision queueing a collision and draining `PendingHit::Run`:

1. Engage a melee bandit and wait for a weapon swing to connect.
2. Disable the bandit immediately as the swing lands ([repro/swingdisable.py](repro/swingdisable.py) without `tfc` times the `Disable` call to the swing).

Even timed to the animation, roughly 1% of disables land inside the queue window. Invoking `PendingHit::Run` directly from a test plugin with a `PendingHit` whose attacker has no `AIProcess` reproduces it deterministically: without the fix it crashes at `SkyrimSE.exe+070DB20` every time, whereas with the fix it drops the hit and logs `[DisabledAttacker] pending hit of FF001FA0 dropped: the attacker has no AI process (1 so far)`.

## Where I met it
In quests and combat scripts that disable or delete actors mid-fight: one deleted an attacking bandit mid-swing, and another hid every NPC in a hall while one of them was swinging.

## Why it crashes
Precision does not apply weapon hits inside the physics collision callback. Instead, it pushes a `PendingHit` record onto a queue and processes queued hits on a subsequent update pass in `PendingHit::Run`.

`PendingHit::Run` calls `Actor::CalculateCurrentHitTargetForWeaponSwing(attacker)`, which reads through `attacker->currentProcess` without a null check. Whenever a script or console command disables or unloads the attacker after the collision was queued, `currentProcess` is cleared to `nullptr` and `+070DB20` faults. Immediately afterward, `PendingHit::Run`'s hitstop logic dereferences `currentProcess->high` a second time without checking `currentProcess`.

## The code, with the fix in
No bytes in `SkyrimSE.exe` are modified. Instead, `PendingHit::Run` in `Precision.dll` is hooked at its prologue (`src/fixes/DisabledAttacker.cpp`):

```cpp
struct PendingHit
{
    RE::NiPointer<RE::Actor> attacker;                 // offset 0x0 in Precision's PendingHit
};

void RunThunk(PendingHit* a_hit)
{
    const auto* attacker = a_hit->attacker.get();
    if (attacker && attacker->GetActorRuntimeData().currentProcess) {
        g_run(a_hit);                                  // live AIProcess: forward to Precision
        return;
    }

    if (const auto n = ++g_skipped; Milestone(n)) {    // log 1st, 10th, 100th ...
        logger::info(
            "[DisabledAttacker] pending hit of {:08X} dropped: "
            "the attacker has no AI process ({} so far)"sv,
            attacker ? attacker->GetFormID() : 0, n);
    }
}
```

In Precision's own source, the equivalent three-line guard at the top of `PendingHit::Run` is:

```cpp
void PendingHit::Run()
{
	if (!attacker || !attacker->GetActorRuntimeData().currentProcess) {   // proposed upstream
		return;                                                           // proposed upstream
	}                                                                     // proposed upstream

	if (bOnlyFX) {
		RunFXOnly();
		return;
	} else if (attackCollision && attackCollision->bIsRecoiling) {
		// Don't do anything, a hit with caused by a recoil is already queued
		return;
	}
	...
	// calls Actor::CalculateCurrentHitTargetForWeaponSwing(attacker) (reads attacker->currentProcess)
	// and applies hitstop (reads attacker->currentProcess->high)
}
```

## Why the fix looks like this
Once an attacker has unloaded or lost its `AIProcess`, no actor state remains to deal the hit or receive recoil and hitstop, so dropping the queued `PendingHit` at entry covers both unchecked `currentProcess` reads without altering live hits.

Because mods such as Redsand Particles 1.3.1 bundle their own compiled `Precision.dll` where `PendingHit::Run` sits at `Precision.dll+7D080` rather than stock 2.0.6's `+5CA50`, `Install` scans `Precision.dll`'s `.text` section for `PendingHit::Run`'s 38-byte prologue up to `sub rsp, 320h` and patches it only on a unique match (chaining if another plugin already hooked the entry, and allocating its trampoline page via `AllocNear` within 32-bit `rel32` reach of `Precision.dll` because SKSE's default trampoline sits near `SkyrimSE.exe`). On Skyrim VR, or on an unrecognized `Precision.dll` build, `Install` leaves the DLL untouched. If a future Precision build incorporates the upstream guard while keeping the same prologue, running the null check twice is harmless.

## What else I considered
Fixing `PendingHit::Run` inside Precision itself is submitted upstream as Precision [pull request #6](https://github.com/ersh1/Precision/pull/6). Shipping the guard here avoids maintaining custom rebuilds of `Precision.dll` and Redsand Particles until an upstream release merges it.

Guarding `Actor::CalculateCurrentHitTargetForWeaponSwing` in `SkyrimSE.exe` would stop `+070DB20` only for `PendingHit::Run` to fault a few lines later when its hitstop block reads `attacker->currentProcess->high`.
