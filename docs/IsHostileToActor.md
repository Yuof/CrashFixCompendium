# IsHostileToActor

Calling the Papyrus native `Actor.IsHostileToActor(Actor akActor)` with `None` as `akActor` crashes on the Papyrus VM thread. Skyrim's native thunk forwards the null actor pointer straight into `Actor::IsHostileToActor` without validating it, faulting as soon as the hostility check dereferences `akActor`. Crash Logger captures two variants depending on the target actor on which the method was called:

- `SkyrimSE.exe+067984C`, `mov rcx, [rsi+0xF8]` with `RSI = 0`, beneath `Actor::IsHostileToActor` and `BSScript::NativeFunction...::MarshallAndDispatch`.
- `SkyrimSE.exe+06797FB`, `mov rax, [rsi]` with `RSI = 0` under the same call stack, when called on a player teammate (such as a follower) or a commanded actor (such as a summon or reanimated corpse).

Nightfallstorm shipped this same guard in Papyrus Tweaks NG under `bFixIsHostileToActorCrash`. Open Papyrus, which replaces Papyrus Tweaks NG in load orders that migrate to it, omits the check.

## How to reproduce it
1. If Papyrus Tweaks NG is installed, set `bFixIsHostileToActorCrash = false` in `PapyrusTweaks.ini`.
2. Execute `Game.GetPlayer().IsHostileToActor(None)` from any Papyrus script.

Without the fix, that call crashes immediately every time. With the fix enabled, it returns `false` and writes a stack trace to the Papyrus log. To hit the `+06797FB` site instead, mark an NPC as a teammate via `SetPlayerTeammate(true)` and call `IsHostileToActor(None)` on that NPC.

[repro/hostilenone.py](repro/hostilenone.py) drives both paths through devbench after verifying that a hostile bandit still returns `true` against the player and `player.IsHostileToActor(player)` returns `false`.

## Where I met it
A player requested this guard on the mod page after switching from Papyrus Tweaks NG to Open Papyrus, where `bFixIsHostileToActorCrash` was not carried over.

## Why it crashes
Papyrus binds `Actor.IsHostileToActor` to a minimal native thunk in `SkyrimSE.exe` consisting of two register moves and a tail jump into `Actor::IsHostileToActor`, the engine's internal AI and detection predicate. When a script passes `None`, the VM marshals `akActor` into `R9` as `nullptr`. Both the console command and the condition function `IsHostileToActor` validate that each reference is non-null and an `Actor` before invoking `Actor::IsHostileToActor`, whereas the Papyrus thunk performs no check at all.

Inside `Actor::IsHostileToActor`, `IsCombatTarget(other)` merely compares pointers against active combat-group targets, so `nullptr` falls through into `Actor::IsHostileByAggression`. For an independent actor, `IsHostileByAggression` reads `other->currentProcess` at offset `0xF8` (`+067984C`, `RSI = 0`). When `self` is a player teammate or has a commanding actor, execution takes an earlier branch that invokes virtual `other->IsInCombat()`, reading `other`'s vtable pointer from address `0` (`+06797FB`, `RSI = 0`).

## The code, with the fix in
The vanilla Papyrus thunk in full:

```c
// Actor.IsHostileToActor native, SkyrimSE+9F5490 (Address Library 54944)
bool IsHostileToActor(VirtualMachine* vm, VMStackID stack, Actor* self, Actor* akActor)
{
    return Actor::IsHostileToActor(self, akActor);    // BUG: akActor can be nullptr (mov rdx, r9; mov rcx, r8; jmp)
}
```

`Actor::IsHostileToActor`, trimmed to the aggression call:

```c
// Actor::IsHostileToActor, SkyrimSE+679F10 (Address Library 37537)
bool Actor::IsHostileToActor(Actor* other)
{
    if (IsCombatTarget(other)) {                       // pointer comparison only
        return true;
    }
    int aggression = (int)GetActorValue(kAggression);
    if (IsHostileByAggression(this, other, aggression, -1)) {    // +679F6E
        ...
    }
    ...
}
```

`Actor::IsHostileByAggression`, showing both null dereferences:

```c
// Actor::IsHostileByAggression, SkyrimSE+6796B0 (Address Library 37534)
bool IsHostileByAggression(Actor* self, Actor* other, int aggression, char mode)
{
    if (aggression == -1 || other == self) {
        return false;
    }
    Actor* commander = self->IsPlayerTeammate() ? player : self->GetCommandingActor();
    if (commander) {
        if (other != player || ...) {
            if (!other->IsInCombat()) {                // +6797FB: BUG: reads vtable from nullptr
                return false;
            }
            ...
        }
        return true;
    }
    if (other->currentProcess == nullptr) {            // +67984C: BUG: reads nullptr + 0xF8
        ...
    }
    ...
}
```

What runs at the six-byte prologue of the Papyrus thunk (`src/fixes/IsHostileToActor.cpp`):

```cpp
bool Native(VM* a_vm, RE::VMStackID a_stackID, RE::Actor* a_self, RE::Actor* a_other)
{
    if (a_other) {
        return g_native(a_vm, a_stackID, a_self, a_other);
    }
    if (a_vm) {
        a_vm->TraceStack("Actor.IsHostileToActor: akActor is None. Crash Fix Compendium returned false.",
            a_stackID, RE::BSScript::ErrorLogger::Severity::kError);
    }
    return false;
}
```

## Why the fix looks like this
Guarding the Papyrus thunk places the null check at the sole entry point that omitted it, without adding instructions to internal AI or detection calls into `Actor::IsHostileToActor`. Returning `false` sends calling scripts down their non-hostile path, while `TraceStack` names the script and call stack in the Papyrus log where script authors expect `None` errors. `CrashFixCompendium.log` records milestone counts separately.

Papyrus Tweaks NG intercepts `Actor.IsHostileToActor` at VM registration time and forwards non-null arguments into the original native thunk, whereas `Install` hooks the thunk's machine-code prologue (chaining if another plugin already patched those bytes). When both plugins are active, Papyrus Tweaks NG catches `None` first and both coexist cleanly.

## What else I considered
Re-binding `Actor.IsHostileToActor` via SKSE's Papyrus registration interface avoids a code hook, at the cost of having to replicate the vanilla registration's non-wait dispatch flags and overwriting Papyrus Tweaks NG's callback instead of sitting behind it.

Adding a null check at the top of `Actor::IsHostileToActor` would run on every engine combat and detection tick even though only unvalidated Papyrus calls ever pass `nullptr`.
