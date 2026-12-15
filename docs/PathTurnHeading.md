# PathTurnHeading

Before moving an actor along a newly assigned path, `MovementAgentPathFollowerStandard` can rotate the actor in place toward the initial path direction. Whenever a two-node path starts and ends on the actor's own coordinates, `PathFollowerContext::GetDirectionToTarget` finds no direction vector and returns `false` without writing its output `NiPoint3`. Ignoring that boolean return, the path follower feeds the uninitialized stack vector straight into `NiPoint3::GetPolarAngle`. If the stale `x` float on the stack happens to decode as `NaN`, `GetPolarAngle`'s angle-wrapping loop spins forever and hangs the game with no crash log: a movement job thread stays pinned at `SkyrimSE.exe+0D17465` while the main thread waits on job completion. With Heading NaN Freeze Guard installed, the hang becomes a log entry:

- `bad vector (nan, 4.5905e-41) from SkyrimSE.exe+11B0D00`

Whatever an earlier call left on that worker thread's stack becomes the direction vector. In my load order, that stack slot consistently holds the same `SkyrimSE.exe` return address. Depending on where Windows ASLR maps `SkyrimSE.exe` at launch, roughly one launch in 256 places all-one exponent bits into the low half of that address and freezes on the first zero-length path, whereas the other 255 launches rotate the actor toward `90` or `270` degrees (due east or due west). A player log posted on Heading NaN Freeze Guard's mod page shows the same `SkyrimSE.exe+11B0D00` call site logging `bad vector (-nan, 4.0177e-41)` every few minutes, meaning a different stack layout can leave a `NaN` in that slot routinely. A sibling call in `NeedsTurnBeforeWalking` likewise ignores `BSPath::GetLookAheadDirection` returning `false` and compares the actor's heading against `(0, 0, 0)` (`270` degrees, due west). Both call sites are patched here.

## How to reproduce it
1. Load any save, run `coc Riverwood`, and `set gamehour to 12`.
2. Jump northward across exterior cells five cells at a time: `cow Tamriel 4 -7`, `4 -2`, `4 3`, `4 8`, `4 13`, `4 18`.
3. Walk forward for 30 seconds.

Streaming those exterior cells assigns fresh paths to newly loaded actors, and every run produces one to four degenerate two-node paths whose start and end match the actor's position. The diagnostic build in [repro/path_turn_count.cpp](repro/path_turn_count.cpp) logs every failed direction lookup along with the raw stack bytes. Without the fix, it logs that stale return address and the actor pivots to `90` or `270` degrees regardless of prior heading. With the fix, the actor holds its current heading. Reproducing the raw freeze without Heading NaN Freeze Guard requires landing on one of the 1-in-256 ASLR image bases that turn the return address into a `NaN`. Script: [repro/pathturn.py](repro/pathturn.py).

## Where I met it
Across two sessions while streaming exterior cells, Heading NaN Freeze Guard recorded `bad vector (-nan, 4.5904e-41)` once in the first session and `bad vector (nan, 4.5905e-41)` twice in the second, all originating from `SkyrimSE.exe+11B0D00`. Both launches happened to map `SkyrimSE.exe` at base addresses that turned the stale return address into a `NaN` with the logged sign bit.

Zero-length two-node paths come from sandbox wander packages as cells populate. Before selecting a wander destination, the package submits a close-point query through the movement system, starting at the sandbox center to locate the nearest reachable navmesh point to the actor. That query's path builder always emits a two-node path with both nodes placed at the query origin, and the path follower processes it like ordinary travel. When a sandbox is anchored to the actor's current position, both nodes sit right under the actor's feet. Along the roads north of Riverwood, traveling world-encounter NPCs (Stormcloak patrols, the Madwoman, Talsgar the Wanderer, M'aiq the Liar) hit this regularly. Wildlife sandboxing around an editor location receives the same two-node path at that editor marker while standing elsewhere, and the engine's blocked-actor recovery package submits one at the actor's feet.

## Why it freezes
`MovementAgentPathFollowerStandard` advances an actor along a `BSPath` sequence of nodes. On entering a new path, `FollowPath` calls `NeedsTurnBeforeWalking` to test whether the actor should pivot in place before walking, and if no turn idle animation applies, calls `PathFollowerContext::GetDirectionToTarget` to compute the target heading for state `3` (`PathFollowerStateTurnToAngle`).

`GetDirectionToTarget` returns `true` only when it writes a non-zero direction vector. First it calls `BSPath::GetLookAheadDirection`, which fails whenever the remaining path measures under `0.1` units. On failure it falls back to the XY displacement from the actor's position to the current target point, requiring `dx * dx + dy * dy > 0.01f`. At the start of a zero-length path located under the actor, that displacement is zero as well, so `GetDirectionToTarget` returns `false` without writing `*out`.

`FollowPath` discards the boolean return and passes its uninitialized stack `NiPoint3` to `NiPoint3::GetPolarAngle`. In my load order, prior work on that movement job thread leaves the return address `SkyrimSE.exe+4D0109` in those twelve bytes, placing the low 32 bits of the pointer into `x` and the high 32 bits into `y`.

Because 64-bit Windows maps `SkyrimSE.exe` near `0x7FF6xxxx0000`, `y` holds `0x00007FF6` or `0x00007FF7` (`4.59e-41` as a subnormal float), while `x` holds the low 32 bits of `base + 0x4D0109`. Whenever bits 23 through 30 of `x` are all set, which happens for one image base out of 256, `x` is an IEEE-754 `NaN`. `GetPolarAngle` passes `NaN` out of `atanf(x / y)` into `while (a < 0.0f) a += 2 * PI`. Because the loop branch treats an unordered `NaN` comparison as below zero and `NaN + 2 * PI` stays `NaN`, execution never exits `+0D17465`. On the other 255 image bases `x / y` has a massive finite magnitude, so `atanf` saturates to `90` or `270` degrees.

`NeedsTurnBeforeWalking` contains the matching bug one step earlier. After zero-initializing `direction = { 0, 0, 0 }`, it calls `BSPath::GetLookAheadDirection` without checking for `false`. When look-ahead fails, `direction` retains `(0, 0, 0)` (the delta between the final node and target point on these paths), which `GetPolarAngle` maps to `270` degrees (due west). Any actor facing more than `15` degrees off due west triggers an in-place turn, routing execution straight into `FollowPath`'s uninitialized read. Diagnostic runs show roughly one in ten `NeedsTurnBeforeWalking` calls failing look-ahead during normal exterior travel, including for actors standing far from the path origin whose turn check measures against west even though `GetDirectionToTarget` then aims toward the target.

## The code, with the fix in
`FollowPath` setting up an in-place turn when a path begins:

```c
// MovementAgentPathFollowerStandard::FollowPath, SkyrimSE+11B0870 (Address Library 90711)
case 1:                                                     // path start
    ...
    if (NeedsTurnBeforeWalking(this) && !StartTurnIdle(this)) {   // no turn idle picked
        NiPoint3 direction;                                 // uninitialized on the stack
        GetDirectionToTarget(&context, &direction);         // PATCHED: calls PathDirection; BUG: return value ignored
        turn.heading = NiPoint3::GetPolarAngle(&direction);
        turn.tolerance = 0.0873f;                           // 5 degrees
        state = 3;                                          // PathFollowerStateTurnToAngle
    }
```

`GetDirectionToTarget` returning `false` without writing `*out`:

```c
// PathFollowerContext::GetDirectionToTarget, SkyrimSE+1228E70 (Address Library 93210)
bool GetDirectionToTarget(PathFollowerContext* context, NiPoint3* out)
{
    float dx = context->target->x - context->position.x;
    float dy = context->target->y - context->position.y;
    ...
    if (!BSPath::GetLookAheadDirection(context->path, ..., &ahead)) {
        if (dx * dx + dy * dy > 0.01f) {                    // > 0.1 units from target
            *out = { dx, dy, -0.0f };
            return true;
        }
        return false;                                       // BUG for unchecked callers: *out left unwritten
    }
    ...                                                      // *out = look-ahead vector
    return true;
}
```

`GetPolarAngle` spinning on `NaN`:

```c
// NiPoint3::GetPolarAngle, SkyrimSE+0D17400 (Address Library 70172)
float GetPolarAngle(const NiPoint3* v)
{
    float a;
    if (v->y == 0.0f)
        return v->x > 0.0f ? PI / 2 : 3 * PI / 2;
    a = atanf(v->x / v->y);
    if (v->y < 0.0f)
        a += PI;
    while (a < 0.0f)                                        // NaN spins forever here (+0D17465)
        a += 2 * PI;
    while (a > 2 * PI)
        a -= 2 * PI;
    return a;
}
```

`NeedsTurnBeforeWalking` ignoring a failed look-ahead:

```c
// MovementAgentPathFollowerStandard::NeedsTurnBeforeWalking, SkyrimSE+11B4890 (Address Library 90761)
NiPoint3 toTarget = this->target - actorPosition;
NiPoint3 direction = { 0, 0, 0 };
BSPath::GetLookAheadDirection(this->path, &toTarget, this->pathPosition, &this->target, &direction);
                                                            // PATCHED: calls LookAhead; BUG: return value ignored
float difference = Wrap(actorAngles.z - NiPoint3::GetPolarAngle(&direction));
if (abs(difference) < 15 degrees && ...)
    return false;
...
```

Both call wrappers (`src/fixes/PathTurnHeading.cpp`):

```cpp
// Unit XY vector that GetPolarAngle converts back into a_heading (heading 0 = +Y)
RE::NiPoint3 Facing(float a_heading) { return { std::sin(a_heading), std::cos(a_heading), 0.0f }; }

bool PathDirection(const PathContext* a_context, RE::NiPoint3* a_direction)
{
    *a_direction = Facing(a_context->angles.z);             // seed with current facing
    if (g_pathDirection(a_context, a_direction)) {          // overwritten whenever a real direction exists
        return true;
    }
    if (const auto n = ++g_noDirection; Milestone(n)) {
        logger::info("[PathTurnHeading] an NPC on its path's end point had no direction to turn to and keeps its facing ({} so far)"sv, n);
    }
    return false;
}

bool LookAhead(void* a_path, const RE::NiPoint3* a_toTarget, float a_at, const RE::NiPoint3* a_target,
    RE::NiPoint3* a_direction)
{
    if (g_lookAhead(a_path, a_toTarget, a_at, a_target, a_direction)) {
        return true;
    }
    if (a_toTarget->x * a_toTarget->x + a_toTarget->y * a_toTarget->y > 0.01f) {
        *a_direction = { a_toTarget->x, a_toTarget->y, 0.0f };   // same fallback as GetDirectionToTarget
    } else {
        *a_direction = Facing(HeadingOf(a_target));             // already on target: current facing, zero delta
    }
    return false;
}
```

`HeadingOf` queries `IMovementState::DoGetEulerAngles` on the path follower's movement state, matching how `NeedsTurnBeforeWalking` reads `actorAngles.z`.

## Why the fix looks like this
Other callers of `GetDirectionToTarget`, including active path-following updates, check its boolean return and expect `*out` to remain untouched on `false`. Redirecting only the two unchecked `call` sites leaves every other caller's contract intact.

Pre-filling `*a_direction` with `Facing(a_context->angles.z)` before `GetDirectionToTarget` guarantees a valid fallback whenever `GetDirectionToTarget` returns `false`, while any valid path overwrites it immediately. Inside `TurnToAngle`, comparing the actor's heading against itself produces a `0`-degree delta, well within the `5`-degree tolerance, so the state finishes on that same update and transitions cleanly to path following.

Giving `LookAhead` the same `toTarget` displacement fallback as `GetDirectionToTarget` (and `Facing(HeadingOf(a_target))` once the actor is already within `0.1` units) makes `NeedsTurnBeforeWalking` evaluate the exact heading that a subsequent turn would target.

## What else I considered
Heading NaN Freeze Guard hooks `GetPolarAngle` globally and returns `0` whenever an input is `NaN`, stopping infinite loops from any caller and remaining worthwhile alongside this fix. On zero-length paths, however, returning `0` rotates actors due north during `NaN` launches and has no effect on the remaining launches where the uninitialized stack float is finite and snaps actors east or west.

Zeroing `direction` before `GetDirectionToTarget` would also eliminate the `NaN` hang, at the cost of turning every affected actor due west (`270` degrees) because `GetPolarAngle({0, 0, 0})` evaluates to `3 * PI / 2`.

Skipping state `3` (`TurnToAngle`) directly on a `false` return would require an assembly patch mid-switch inside `FollowPath`, whereas seeding the actor's current facing exits state `3` through vanilla code.
