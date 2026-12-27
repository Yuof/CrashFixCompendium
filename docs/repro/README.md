# Repro scripts

These are the scripts I ran to reproduce the crashes. They are cut out of my test harness, so they don't run on their own: they drive a running game through [devbench](https://github.com/alandtse/devbench), an SKSE plugin that takes commands from outside the game. Read them as exact step lists. Every step is a console command or a Papyrus call you can also make by hand.

The helpers they use:

| Call | What it does |
|---|---|
| `g.console(cmd)`, `g.ask(cmd)` | run a console command (`ask` returns the console's answer) |
| `g.goto(cell)` | `coc <cell>` and wait for the loading screen to end |
| `g.travel(g.con(cmd))` | a console command that changes the cell, then the same wait |
| `g.call(script, function, *args, on=form)` | call a Papyrus function on a form, e.g. `ObjectReference.Disable` |
| `g.tool("scenario", steps=..., repeat=n)` | run a list of steps inside the game, frame-accurate, `n` times |
| `g.tool("inspect", kind="refs", ...)` | list references near the player |
| `g.until(what, test, timeout, every)` | poll `test` until it is true, fail the run after `timeout` seconds |
| `g.running()` | whether SkyrimSE.exe still runs |
| `g.scene()` | the player's cell, worldspace and position |
| `g.menus()` | the names of the open menus |
| `g.health()` | devbench's status, which holds the game's frame counter and arrives even while the main thread is stuck |
| `skse_log_since_save()` | the lines skse64.log got since the step's save |
| `g.tool("input", ...)`, `g.tool("menu", ...)`, `g.tool("gfx", ...)` | press a key, open a menu, read or call into a menu's Flash movie |
| `g.wait_hours(h)` | the wait menu, `h` hours |
| `g.spawn(base)` | `PlaceAtMe` of an actor base at the player |
| `g.place_at(base, x, y, z)` | `PlaceAtMe` of a base, created disabled, then `SetPosition` to x, y, z and `Enable` |
| `walk(seconds)` | hold the forward key |
| `check(name, ok, detail)` | record a step's result; a failed check ends the run |
| `c.stage()` | `cow Tamriel 14 25` (a beach) unless the player is there, then `set gamehour to 12` |
| `c.reset_player()` | the player back to the same spot on that beach, facing north, health and stamina topped up |
| `c.equip(loadout)` | `UnequipAll`, then the loadout's weapons (`"sword+shield"`: an iron sword and a shield) added and equipped, weapon drawn |
| `c.set_pov("3p")` | third-person camera |
| `c.spawn()` | a bandit placed 100 units in front of the player, facing it, with a sword and shield, `SetDontMove` |
| `c.face(ref)` | the `SetAngle` step that turns the player toward `ref` |
| `c.scen(steps)` | run those steps as one `g.tool("scenario", ...)` |
| `documents(path)` | that path under the Documents folder |
| `c.remove(ref)` | `StopCombat`, `SetRestrained`, two seconds, then `Disable` and `Delete` |

`0x14` is the player, `0x3B` the X marker, `0x38` the GameHour global, `0x1C789` Firebolt.

| File | Fix |
|---|---|
| [treedecal.py](treedecal.py), [treedecal_widen.cpp](treedecal_widen.cpp) | SkinnedDecal |
| [walkway.py](walkway.py) | DecalVertexTable |
| [swingdisable.py](swingdisable.py) | FreeCamera, DisabledAttacker |
| [trespass.py](trespass.py), [trespass_force.cpp](trespass_force.cpp) | TrespassPursue |
| [gatesweep.py](gatesweep.py) | FootIkRaycast |
| [shoutunlock.py](shoutunlock.py) | ShoutEmptyWord |
| [mknif.py](mknif.py), [nifstring.py](nifstring.py) | NifStringIndex |
| [longwait.py](longwait.py) | UIMessageQueue |
| [mkwav.py](mkwav.py), [uisound.py](uisound.py) | AudioFormat |
| [ragfight.py](ragfight.py), [ragdoll_force.cpp](ragdoll_force.cpp), [counter_watch.cpp](counter_watch.cpp), [world_busy.cpp](world_busy.cpp) | RagdollWorldLock |
| [LateHookRaceProbe.cpp](LateHookRaceProbe.cpp) | StartupHook |
| [fasttravel.py](fasttravel.py), [path_follower_force.cpp](path_follower_force.cpp) | PathFollowerRace |
| [trapbody.py](trapbody.py), [trapbody_force.cdb](trapbody_force.cdb) | TrapBodyEntry |
| [sandboxloc.py](sandboxloc.py), [zzTestSbF1.psc](zzTestSbF1.psc), [sandbox_hold.cpp](sandbox_hold.cpp) | SandboxLocation |
| [unequipwalk.py](unequipwalk.py) | UnequipWalk |
| [stalerows.py](stalerows.py), [stalerows_watch.cdb](stalerows_watch.cdb), [sellbow.py](sellbow.py), [listreuse.cpp](listreuse.cpp) | StaleItemRows |
| [overlayswap.py](overlayswap.py) | RaceMenuOverlayRoot |
| [detectionchurn.py](detectionchurn.py), [detectionfight.py](detectionfight.py), [detection_force.cpp](detection_force.cpp) | DetectionListener |
| [txstapply.py](txstapply.py) | RaceMenuTextureSet |
| [pehit.py](pehit.py), [pehit_hold.cpp](pehit_hold.cpp) | PackFreedObject |
| [smoothcamload.py](smoothcamload.py) | SmoothCamGameLoad |
| [collisionmaterial.py](collisionmaterial.py), [collision_material_count.cpp](collision_material_count.cpp) | CollisionMaterialIndex |
| [bipedorder.py](bipedorder.py), [biped_gate.cpp](biped_gate.cpp) | FreedSkeletonLookup |
| [hostilenone.py](hostilenone.py) | IsHostileToActor |
| [pathturn.py](pathturn.py), [path_turn_count.cpp](path_turn_count.cpp) | PathTurnHeading |
| [perkreload.py](perkreload.py), [perk_walk.cpp](perk_walk.cpp) | PerkEntryLists |
| [animation_lists.cpp](animation_lists.cpp) | AnimationEventLists |
| [audio_swap.cpp](audio_swap.cpp) | NoAudioDevice |
| [magefight.py](magefight.py), [combat_cache_hold.cpp](combat_cache_hold.cpp) | CombatCacheRace |
| [trailfight.py](trailfight.py), [trail_hold.cpp](trail_hold.cpp), [trail_list.cpp](trail_list.cpp) | PrecisionTrailList |
| [promote_meeting.py](promote_meeting.py), [promote_meeting.cpp](promote_meeting.cpp), [promote_freeze.cpp](promote_freeze.cpp) | PromoteFreeze |
| [lodswap.py](lodswap.py) | LodSwapWait |
| [effectlistvolley.py](effectlistvolley.py) | EffectListLock |
| [attackfight.py](attackfight.py), [binding_hold.cpp](binding_hold.cpp), [binding_direction.cpp](binding_direction.cpp) | BindingDirection |
| [boundremove.py](boundremove.py) | RemoveWornItem |

The `.cpp` files are test plugins, or the part of one that matters. `animation_lists.cpp`, `binding_direction.cpp` and `promote_freeze.cpp` are standalone executables that map `SkyrimSE.exe` and drive its functions directly, and `trail_list.cpp` does the same with `Precision.dll` and its trail list. The `.cdb` files are scripts for the Windows debugger (cdb / WinDbg) attached to the game.
