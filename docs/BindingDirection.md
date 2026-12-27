# BindingDirection

Havok behavior graphs bind node fields to graph variables through `hkbVariableBindingSet` descriptors. Each `Binding` carries a direction flag (`0` = copy variable into node, `1` = copy node output into variable). Because `hkbVariableBindingSet` lives on the shared behavior resource, every actor playing that behavior file shares a single binding-set instance, yet the engine re-resolves its bindings whenever an actor clones and enters a node. During resolution, the engine resets `binding->flags` to `0`, looks up `"hkb.RoleAttribute"`, and writes `1` afterward if the member is an output. When another NPC thread reads that shared binding in the window between the two writes, an output binding on `hkbStateMachine::isActive` is misread as an input, copying `1` into the newly cloned state machine so `hkbStateMachine::Activate` skips initialization. With BFCO - Attack Behavior Framework installed, that uninitialized state machine faults on the same frame:

- `SkyrimSE.exe+0ADE8D7`, `mov rax, [rax+0x58]` with `RAX = 0` and `RCX = 7FFF` in `hkbStateMachine::GetActiveChild`
- `SkyrimSE.exe+0AD6D1C`, `cmp byte ptr [rdi+0x42], 0x02` with an invalid pointer in `RDI`

Crash Logger lists a BFCO attack `hkbStateMachine` (such as `Bfco_Attack123Temp_Behavior`) in the registers or stack. State machines whose behavior asset defines a valid default start state (`0`) do not crash on this race; instead, they silently play state `0` rather than the state requested by their input variable.

## How to reproduce it
1. Install BFCO and generate behaviors with Pandora or Nemesis.
2. Spawn two opposing groups of 15 one-handed bandits (`player.placeatme 1BCD8`) in combat.
3. Once per second, dispatch `sendanimevent attackStart` to all 30 bandits in the same frame so they advance combo stages concurrently across worker threads.

Even with 30 synchronized attackers, unassisted fights hit the narrow two-store window infrequently. [repro/attackfight.py](repro/attackfight.py) drives the combat loop, while the diagnostic plugin [repro/binding_hold.cpp](repro/binding_hold.cpp) coordinates two threads: an NPC entering a state machine without a start state pauses briefly before copying bindings while another NPC resolving the same `hkbVariableBindingSet` pauses between the two `binding->flags` stores, logging the direction flag read and the resulting `isActive` byte. Without the fix, the probe logs `direction 0, isActive 0 -> 1` and the game crashes within the first few overlaps; with the fix, the observed direction is always `1`.

[repro/binding_direction.cpp](repro/binding_direction.cpp) reproduces the crash standalone without launching the game by mapping an unpacked `SkyrimSE.exe` into memory and running the engine's node-clone, binding-copy, `Activate`, and `GetActiveChild` routines across threads against a shared binding set.

## Where I met it
During a 30-bandit stress test for another fix that dispatched `attackStart` across all fighters once per second.

## Why it crashes
In Havok's behavior runtime, `hkbStateMachine` tracks whether it has been entered via `isActive`. When an actor transitions into a state-machine node, the engine clones the template node for that actor and executes four steps in sequence: copy input variables into the clone, call `Activate`, copy output fields back to variables, and query the active child generator.

BFCO alternates light combo swings between two state machines sharing one `hkbVariableBindingSet`. One input binding writes the target combo stage into `startStateId`; a second output binding copies `isActive` out to `BFCO_IsNumLightAttacking` after each tick. Advancing from one combo stage to the next activates the incoming state machine *before* deactivating the outgoing one, so `BFCO_IsNumLightAttacking` is still `1` during entry. BFCO's power and ranged attack graphs use the same layout.

Havok never caches the resolved state of an `hkbVariableBindingSet`. On every node clone, `ResolveBinding` looks up each bound member path by name and inspects `"hkb.RoleAttribute"` for the output flag (`0x10`). Right before calling `FindAttribute`, `ResolveBinding` unconditionally writes `binding->flags = 0`, overwriting it with `1` only after `FindAttribute` returns an output role.

Because up to six NPC animation jobs run concurrently, thread B can reset `binding->flags = 0` on the shared binding set right after thread A finished resolving it and right before thread A runs its pre-activation input copy (`CopyBinding` with `out = 0`). Seeing `flags == 0`, thread A treats the `isActive` output binding as an input and copies `BFCO_IsNumLightAttacking` (`1`) straight into the fresh clone's `isActive`.

`hkbStateMachine::Activate` immediately returns if `isActive` is already `true`, never reading the bound `startStateId` variable and leaving the clone at the default start state serialized in its behavior file. BFCO's file sets that default start state to `0` while numbering its attack states `1` through `20`, because the real state ID is meant to come from the input variable. Because state `0` does not exist, `currentStateIndexAndEntered` remains at its unfound sentinel (`-1`, packed into 15 bits as `0x7FFF` in `RCX`). Moments later, `GetActiveChild` indexes `machine->states.data[0x7FFF]` far past the end of the state array. Reading a zeroed pointer there faults immediately at `+0ADE8D7` (`RAX = 0`); reading non-zero heap bytes hands a bogus generator pointer to the caller, faulting at `+0AD6D1C` when entered.

Active state machines face the inverse corruption on subsequent frames. Once per frame, `CopyBinding` runs without re-resolving the set first. For one frame after a combo transition, `BFCO_IsNumLightAttacking` drops to `0` when the outgoing machine deactivates last and writes out `isActive = 0`. If another actor happens to clear `binding->flags` during that frame's input pass, `0` is copied into the active attack's `isActive`, causing both `Update` and `Deactivate` to ignore the stuck machine.

## The code, with the fix in
`ResolveBinding`, patched in place to compute the role before storing `binding->flags` once:

```c
// ResolveBinding, SkyrimSE+AE5790 (Address Library 59474)
void ResolveBinding(hkbVariableBindingSet* set, hkbVariableBindingSet::Binding* binding, hkbBindable* node)
{
    const hkClassMember* member = nullptr;
    int* array = nullptr;
    uint8_t type;
    char* found = FindMember(node, binding->bindingPath, &type, &binding->memberClass, &member, &array);
    if (found == nullptr) {
        binding->memberOffset = -1;
        return;
    }
    ...                                                  // computes deterministic memberOffset and arrayElementOffset
    binding->memberType = type;
                                                         // PATCHED: 4-byte `binding->flags = 0` replaced with NOP
    const hkVariant* role = FindAttribute(member, "hkb.RoleAttribute");
    const bool output = role != nullptr && (role->object->flags & 0x10) != 0;
    binding->flags = output;                             // PATCHED: single store via setne (1 = node-to-variable)
    if (output) {
        set->needsValueAtActivation = true;              // +0x24: marks set as having at least one output binding
    }
}
```

`CopyBinding`, called with `out = 0` before `Activate` and `out = 1` afterward:

```c
// CopyBinding, SkyrimSE+B048E0 (Address Library 60016)
void CopyBinding(Variables* variables, hkbVariableBindingSet::Binding* binding, bool enable, hkbBindable* node, uint8_t out)
{
    ...                                                  // resolves target graph variable
    if (out != (binding->flags & 1)) {                   // BUG without fix: observes 0 on an output during concurrent resolve
        return;
    }
    char* member = MemberOf(binding, node);
    ...
    if (out == 0) {
        *(bool*)member = *variable != 0;                 // writes isActive = 1 from the still-active previous swing
    } else {
        *variable = *(bool*)member;
    }
}
```

And the resulting skipped initialization and out-of-bounds read on `hkbStateMachine`:

```c
// hkbStateMachine::Activate, SkyrimSE+AD7F70 (Address Library 59334)
void hkbStateMachine::Activate(const hkbContext& context)
{
    if (isActive) {
        return;                                          // returns early without setting currentStateIndex
    }
    ...
    SetCurrentState(this, GetStartState(this, context), true, context, false);
    ...
    isActive = true;
}

// hkbStateMachine::GetActiveChild, SkyrimSE+ADE8A0 (Address Library 59402)
hkReferencedObject* GetActiveChild(hkbStateMachine* machine)
{
    if (machine->activeTransitions.size > 0) {
        return machine->activeTransitions.data[machine->activeTransitions.size - 1].effect;
    }
    StateInfo* state = machine->states.data[machine->currentStateIndexAndEntered >> 1];    // index 0x7FFF
    return state->generator;                             // faults at +0ADE8D7 when state == nullptr, else returns an invalid pointer
}
```

## Why the fix looks like this
Writing `binding->flags` once with its final `0` or `1` value eliminates the transient wrong-direction window completely. Before any actor uses a behavior asset for the first time, `flags` holds the serialized byte from disk (`0`), which is fine because every actor runs `ResolveBinding` on its own thread before calling `CopyBinding`. All other fields written by `ResolveBinding` (`memberOffset`, `arrayElementOffset`, `memberClass`, `memberType`) are invariant across clones of the same node class and safe under concurrent identical stores.

Replacing the initial 4-byte clear with a multi-byte `NOP` and rewriting the 22 bytes after `FindAttribute` to store `setne [rbx+0x24]` leaves the 5-byte `call FindAttribute` instruction at its original address, preserving compatibility with any plugin that hooks it. No lock, trampoline, or per-frame overhead is added, and every behavior file in Data benefits automatically.

## What else I considered
NOPing only the initial 4-byte clear without rewriting the post-call branch is smaller, yet leaves input bindings trusting whatever byte the serialized `.hkx` file stored in `binding->flags`; vanilla `.hkx` files store `0`, whereas third-party behavior compilers are under no obligation to zero uninitialized runtime flags.

Wrapping `ResolveBinding` and `CopyBinding` in a lock would add synchronization to every node activation and every per-frame variable copy across all animated actors.

Adding a dummy state `0` to BFCO's attack state machines would prevent the `+0ADE8D7` out-of-bounds read while still dropping the combo attack whenever the race fires and leaving every other behavior graph that binds `isActive` vulnerable.
