# LodSwapWait

When the player confirms fast travel on the world map, `MapMenu::ProcessMessage` switches terrain LOD back from map blocks to world blocks and spins inside `BGSTerrainUpdateManager::Update` until its terrain-update task queue is completely empty. Two object LOD task types in that queue can end up waiting on a `.bto` file that does not exist. Because `Update` neither marks such a task ready nor cancels it, the drain loop spins forever on a black screen with no crash log:

- In a freeze dump, the main thread sits inside `BGSTerrainUpdateManager::Update` (`SkyrimSE.exe+0513840`..`+0513942`) or one of its task virtuals, below `SkyrimSE.exe+050F212` (`BGSTerrainManager::SetMapMode`), `+098951C` (`MapMenu::ExitMapTerrain`), `+09888E8` (`MapMenu::ShutdownMapView`), and `+0984F09` (`MapMenu::ProcessMessage`).

The first failure mode is a vanilla bug in `BGSQueuedObjectUpgrade`: one of its four per-quadrant wait flags is never initialized when a child node already carries the "no `.bto` file" bit, leaving the flag to whatever stale byte previously occupied that heap allocation. Vanilla BSA files trigger it roughly half the time on affected routes, and higher Distant Object Detail settings widen the swap radius that exposes those blocks. The second failure mode is `BGSQueuedObjectDowngrade` queued for a parent block that has no `.bto` file of its own while at least one finer child block does (a layout produced by generated object LOD), which freezes deterministically.

Only map-confirmed fast travel flushes `BGSTerrainUpdateManager`'s queue synchronously. Load doors, save loads, and Papyrus `Game.FastTravel` all proceed with a wedged task still sitting in the queue, so the black-screen hang can occur long after the exterior walk that queued the stuck task.

## How to reproduce it
First case (vanilla game files, on Solstheim):

1. Set Distant Object Detail to Ultra (`fBlockLevel0Distance=60000`, `fBlockLevel1Distance=90000`).
2. Travel from Skyrim to Solstheim and discover Kagrumez.
3. Move from Kagrumez past the Temple of Miraak to Saering's Watch, continue west to the coast (`player.getpos y` around `80,000`), then head south along the shoreline until `y` drops below `74,000`.
4. Open the world map and fast travel back to Kagrumez.
5. Repeat steps 3 and 4.

The initial loop after arriving from Skyrim succeeds; without the fix, roughly half of subsequent loops freeze on the black fast-travel screen, whereas High detail (`35,000` / `70,000`) never reaches the offending block on that route. With the fix, every trip completes.

Second case (missing coarse `.bto` parent above a fine `.bto` child, in Skyrim):

1. Set Distant Object Detail to Ultra.
2. Extract `Tamriel.4.0.0.bto` from `Skyrim - Meshes1.bsa` and place it at `Data\Meshes\Terrain\Tamriel\Objects\Tamriel.4.12.40.bto`, where the enclosing 8×8 sea block has no `Tamriel.8.8.40.bto`.
3. Fast travel to Dawnstar (`y` ~`101,000`), swim north until `player.getpos y` reaches `114,000`, then return south to `98,000`.
4. Open the world map and fast travel to Dawnstar.

Without the fix, step 4 freezes every time; with the fix, it never freezes. [repro/lodswap.py](repro/lodswap.py) automates both routes.

## Where I met it
A player reported the Solstheim fast-travel hang back to Kagrumez on the mod page, noting that higher Distant Object Detail made it much more frequent. Reproducing that report also uncovered the second variant in my own generated object LOD north of Dawnstar, where a 4×4 coastal/sea block had a `.bto` mesh with no enclosing 8×8 `.bto`.

## Why it freezes
Beyond the active uGrids cells, Skyrim renders distant statics from pre-merged `.bto` meshes organized as a quadtree of `BGSTerrainNode` blocks: each 16×16-cell block (`Tamriel.16.0.32.bto`, covering cells `(0, 32)` through `(15, 47)`) subdivides into four 8×8 children, each of which subdivides into four 4×4 children. Finer levels render near the player and coarser levels further out; empty regions such as open water omit `.bto` files altogether.

Level transitions execute asynchronously through `BGSTerrainUpdateManager`'s queue. Crossing inside a block's swap threshold (`fBlockLevel1Distance` for level 16->8, `fBlockLevel0Distance` for level 8->4) queues a `BGSQueuedObjectUpgrade` that streams the four child `.bto` files and swaps them in for the parent. Retreating past that distance queues a `BGSQueuedObjectDowngrade` that loads the parent `.bto`, swaps it back in, and unloads the four children. Each frame, `Update` cancels invalid tasks, applies ready tasks, and leaves pending ones queued.

`BGSQueuedObjectUpgrade` stores four file pointers (`files[4]`) alongside four boolean bytes (`waitFor[4]` at `+0x38`). When constructing the task, `QueueObjectUpdate` looks up each child's `.bto`; if none exists, it sets `waitFor[i] = false` and caches `kNoFile` (`0x100`) in the child's `nodeState`. However, if a child *already* has `kNoFile` set, `QueueObjectUpdate` branches straight to the next loop iteration without writing `waitFor[i]`. Because `new BGSQueuedObjectUpgrade` zeroes `files[]` while leaving `waitFor[]` uninitialized, `waitFor[i]` retains whatever stale byte was in that heap block. Any non-zero byte causes `BGSQueuedObjectUpgrade::IsReady` to wait forever on `files[i] == nullptr`.

Normally `BGSQueuedObjectDowngrade` clears `kNoFile` on children when unloading them, hiding the bug. Same-worldspace loading screens break that cleanup: while `LoadScreenUp` is true, each block request unloads ancestor layers, clearing `kSplit` on the parent without clearing `kNoFile` on sibling children, and only re-sets `kSplit` if the requested fine block actually loads a file. Fast travelling back to Kagrumez hits `DLC2SolstheimWorld.16.16.-16.bto`, three of whose children are open sea, by requesting `4.16.-8` (also open sea, no `.bto`). Nothing loads, leaving `16.16.-16` unsplit while its three sea children keep `kNoFile` from the previous visit:

1. Walking west past Saering's Watch moves out of `16.16.-16`'s swap radius. Because the node is neither split nor shown, the engine runs `BGSQueuedObjectInitialLoad` rather than `BGSQueuedObjectDowngrade`, preserving the three children's `kNoFile` bits.
2. Heading south re-enters the swap radius, queuing a `BGSQueuedObjectUpgrade` that skips all three `kNoFile` children and leaves three `waitFor` bytes uninitialized.

For `BGSQueuedObjectDowngrade`, loading any fine child sets `kSplit` (`0x40`) up its ancestor chain regardless of whether those ancestors have `.bto` files of their own. When the player moves away, `QueueObjectUpdate` allocates a `BGSQueuedObjectDowngrade` for the `kSplit` parent and calls `QueueLoad(&task->file, node, ...)` while ignoring its return code. If the parent has no `.bto`, `task->file` remains `nullptr`, which `BGSQueuedObjectDowngrade::IsReady` treats identically to an in-flight stream forever. Stock BSAs never ship a fine `.bto` beneath a fileless parent, whereas LOD generators do whenever an object only defines level-4 LOD meshes without level-8 or level-16 counterparts.

## The code, with the fix in
The synchronous drain loop during map fast travel:

```c
// BGSTerrainManager::SetMapMode, SkyrimSE+50F1B0 (Address Library 31818)
void SetMapMode(BGSTerrainManager* manager, bool mapMode, bool flushUpdates)
{
    if (!manager->hasLOD) return;
    manager->mapMode = mapMode;
    if (mapMode) {
        ...
        SwitchToMapLayersRecurse(manager->rootNode);
        return;
    }
    ...
    SwitchFromMapLayersRecurse(manager->rootNode);
    if (flushUpdates) {                                  // true only when confirming fast travel from MapMenu
        while (g_updateManager->queue.size() != 0) {     // SkyrimSE+315B6B0
            Update(g_updateManager);                     // spins forever if any queued task can never become ready
        }
    }
}
```

Per-frame queue processing in `BGSTerrainUpdateManager::Update`:

```c
// BGSTerrainUpdateManager::Update, SkyrimSE+513840 (Address Library 31915)
void Update(BGSTerrainUpdateManager* manager)
{
    for (uint32_t i = 0; i < manager->queue.size();) {
        BGSQueuedTerrainUpdate* task = manager->queue[i];
        if (!task->IsStillValid()) {
            task->Cancel();
        } else if (task->IsReady()) {
            task->Apply();
        } else {
            ++i;                                         // kept in queue for next pass
            continue;
        }
        delete task;
        manager->queue.erase(i);
    }
    ...
}
```

Task creation in `QueueObjectUpdate`, showing the one-byte `jne` target adjustment (`SkyrimSE+51406B`, `75 41` -> `75 2A`):

```c
// QueueObjectUpdate, SkyrimSE+513EA0 (Address Library 31918)
bool QueueObjectUpdate(BGSTerrainUpdateManager* manager, BGSTerrainNode* node)
{
    ...                                                  // early-out if node already has a queued update
    if (LoadScreenUp) {                                  // SkyrimSE+315B6A0
        UnloadObjectsRecurse(node);
        for (BGSTerrainNode* up = node->parent; up && up->GetLODLevel() <= node->manager->maxLevel; up = up->parent) {
            up->UnloadLayers(kObjects);                  // clears kSplit/kShown/kNoFile on `up`, leaving sibling children's kNoFile set
        }
    }
    BGSTerrainNode* coarse = ...;                        // shown parent, or nearest ancestor with loaded objects
    if (node->nodeState & kNotLoaded) {                  // 0x20
        if (coarse == nullptr) {
            ...                                          // queues BGSQueuedObjectInitialLoad when a file exists
        } else if (!(node->nodeState & kNoFile)) {
            auto* task = new BGSQueuedObjectUpgrade;     // zeroes files[], leaves waitFor[] (+0x38) uninitialized
            task->node = coarse;
            for (int i = 0; i < 4; ++i) {
                BGSTerrainNode* finer = &coarse->children[i];
                if (finer->nodeState & kNoFile) {        // 0x100
                    task->waitFor[i] = false;            // PATCHED: vanilla jumped past this store without clearing waitFor[i]
                    continue;
                }
                const bool missing = QueueLoad(&task->files[i], finer, ...) == 1;
                task->waitFor[i] = !missing;
                if (missing) {
                    finer->nodeState = finer->nodeState & ~(kNotLoaded | kSplit | kShown) | kNoFile;
                }
            }
            if (!task->waitFor[0] && !task->waitFor[1] && !task->waitFor[2] && !task->waitFor[3]) {
                task->cancelled = true;
            }
            manager->queue.push_back(task);
        }
    }
    if (node->nodeState & kSplit) {                      // 0x40
        auto* task = new BGSQueuedObjectDowngrade;
        task->node = node;
        QueueLoad(&task->file, node, ...);               // BUG: return value ignored; task->file stays nullptr when no .bto exists
        manager->queue.push_back(task);
    }
    ...
}
```

Both readiness checks:

```c
// BGSQueuedObjectUpgrade::IsReady, SkyrimSE+513280 (Address Library 31894)
bool IsReady(BGSQueuedObjectUpgrade* task)
{
    for (int i = 0; i < 4; ++i) {
        if (task->waitFor[i] && !(task->files[i] && IsLoaded(task->files[i]))) {
            return false;                                // stale non-zero waitFor[i] with files[i] == nullptr never clears
        }
    }
    return true;
}

// BGSQueuedObjectDowngrade::IsReady, SkyrimSE+5135D0 (Address Library 31903)
bool IsReady(BGSQueuedObjectDowngrade* task)
{
    return task->file && IsLoaded(task->file);           // permanently false when task->file == nullptr
}
```

And the 28-byte replacement of `BGSQueuedObjectDowngrade::IsStillValid`:

```c
// BGSQueuedObjectDowngrade::IsStillValid, SkyrimSE+514870 (Address Library 31933)
bool IsStillValid(BGSQueuedObjectDowngrade* task)
{
    if ((task->node->nodeState & kSplit) && !task->cancelled) {
        return task->file != nullptr;                    // PATCHED: was `return true`
    }
    return false;
}
```

## Why the fix looks like this
Both patches fix the broken task states directly while leaving `SetMapMode`'s drain loop untouched, so legitimate in-flight `.bto` streams still finish loading before fast travel begins.

Redirecting `QueueObjectUpdate`'s `kNoFile` branch by 23 bytes lands directly on the existing `mov [r12+r14+0x38], cl` instruction (where `CL` is already `0`), clearing `waitFor[i]` and letting the trailing `if (!waitFor[0] && ...)` check auto-cancel an all-empty upgrade task just like an initial lookup miss.

For `BGSQueuedObjectDowngrade`, requiring `task->file != nullptr` inside `IsStillValid` lets `Update` cancel and delete fileless downgrades on the next tick, keeping the loaded finer blocks visible because no coarser mesh exists to replace them. While the player lingers past the swap threshold, the terrain manager re-queues and drops that no-op downgrade roughly once per second. Rewriting `IsStillValid` takes 28 bytes: one byte longer than the original 27-byte body, absorbed from the `0xCC` alignment padding after the `ret`.

## What it doesn't cover
Terrain-mesh downgrades (`BGSQueuedTerrainDowngrade` for `.btr` land meshes) ignore `QueueLoad`'s return code in the same fashion, which would only trigger if a worldspace shipped a fine `.btr` tile inside a completely fileless parent `.btr` block (absent from both vanilla worldspaces and standard terrain LOD output; `BGSQueuedTerrainUpgrade` already treats a null `.btr` pointer as ready).

## What else I considered
Bounding `SetMapMode`'s `while` loop with an iteration or time cap would break out of the black screen while leaving the wedged task stuck in `g_updateManager->queue`, preventing further LOD swaps on that block and hitting the timeout again on every subsequent map fast travel until the worldspace unloads.

Hooking the inlined `BGSQueuedObjectUpgrade` allocation to zero `+0x38` before the loop works equally well, at the cost of a trampoline jump where a one-byte relative-branch edit suffices. Likewise, mid-function hooking `QueueObjectUpdate` to skip queuing a fileless `BGSQueuedObjectDowngrade` saves one short allocation per second with identical visual results.

[LOD Refresh Bug Fix](https://www.nexusmods.com/skyrimspecialedition/mods/187070) 1.0.4 reloads terrain LOD after fast travels spanning more than five cells, clearing stale `kNoFile` flags as a side effect, yet leaves shorter fast travels, save reloads, and the missing-parent `.bto` downgrade hang exposed.
