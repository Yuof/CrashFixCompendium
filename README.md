# Crash Fix Compendium

SKSE plugin for Skyrim Special Edition (SE 1.5.97 and Anniversary Edition runtimes) and Skyrim VR 1.4.15: small fixes
for rare crashes in one DLL, each with its own on/off switch. On VR, `DisabledAttacker`, `PrecisionTrailList`,
`RaceMenuOverlayRoot`, `ShadowMapStackAlign` and `SmoothCamGameLoad` stay off: the first four patch the SE and AE builds
of Precision, RaceMenu and Engine Fixes, and SmoothCam has no VR build.

| Key | Crash |
|---|---|
| `StartupHook` | An SKSE mod installs a hook while the start-up loading screen runs |
| `PathIdle` | An NPC saved while waiting to play a start, stop or turn animation crashes the save on load |
| `IsInCombat` | IsInCombat asked about an object during a console command |
| `UIMessageQueue` | Two threads queue a menu message at once and release its name twice |
| `SkinnedDecal` | Two hits give one tree or actor its first decals at the same moment |
| `FreeCamera` | The player's combat group updated on two threads while the free camera is on |
| `DisabledAttacker` | Precision 2.0.6 (including custom builds such as Redsand Particles): an attacker disabled or removed in the middle of a swing |
| `ShadowMapStackAlign` | Engine Fixes 7.0.15 to the 7.0.21 beta and alandtse's fork before 7.16.2: its ShadowMap fix runs with a misaligned stack |
| `TrespassPursue` | A house or shop owner starts escorting someone out and the escort reads a setting the game never set. The fix makes the owner follow someone he lost sight of until they leave, instead of giving up at random |
| `DecalVertexTable` | A footprint, blood or hit mark lands on a mesh with unused vertices, and the game makes its table for the mesh's vertices too small |
| `FootIkRaycast` | More than 50 characters are loaded nearby, and the game moves its foot-IK table to a bigger block while other characters' animation still uses the old one |
| `ShoutEmptyWord` | The unlock key in the Magic menu on a shout with fewer than three words: the game steps into an empty word slot |
| `NifStringIndex` | A mesh in which a block names a string past the end of the file's string list: the game reads whatever follows the list as the string |
| `AudioFormat` | A sound file the game can't read (32-bit float, ADPCM, an .mp3 renamed) or whose header says 0 channels: XAudio2 gets a voice with 0 channels |
| `RagdollWorldLock` | The game switches an NPC's ragdoll joint on or off before that joint is in the physics world. Most likely cause: two game functions change the physics world's counter of changes in progress without taking its lock |
| `SkseStackLookup` | A save while a script holds a ModEvent, UICallback or SpawnerTask handle. SKSE's check of that script's stack reads two pointers laid out as in Skyrim LE: the read faults, or it returns an arbitrary value and the handle is dropped |
| `PathFollowerRace` | A crash during fast travel or while far-away NPCs move. One thread clears an NPC's path while another thread moves the NPC along it, because the path follower's update reads the path without its lock |
| `TrapBodyEntry` | A trap (falling rocks, a spike bed) disabled or moved by a script while it touches someone. The game keeps the trap's entry and reads the freed collision in the next trap update |
| `SandboxLocation` | An NPC starts a random conversation after the marker it sandboxes around was deleted. The game freed the NPC's sandbox area and kept a pointer to it |
| `UnequipWalk` | A crash or freeze when a script or the console unequips an actor's items, or when a mod such as Skyrim Outfit System SE Revived unequips conflicting armor during an equip. Removing a second item during that unequip frees memory the worn-item walk reads next |
| `StaleItemRows` | A crash in the inventory, container, barter or gift menu when hovering, taking, selling or dropping items while a script or mod unequips or removes an item in the background |
| `RaceMenuOverlayRoot` | RaceMenu 0.4.19.9 to 0.4.20 and 0.5.0.0-beta: a crash when adding or resetting body overlays on an actor. The overlay task runs on a job thread while the actor's 3D is still loading and searches a skeleton the game hasn't set yet |
| `DetectionListener` | A crash when an NPC reacts to someone it detects, typically by starting a fight. The reaction adds a listener to the array the game is walking, reallocating it, and the game removes an entry at an index computed from the old buffer |
| `RaceMenuTextureSet` | RaceMenu 0.5.0.0-beta: a crash when re-applying a TextureSet override. RaceMenu passes the texture set's `BSTextureSet` base (`+0x30`) instead of the `BGSTextureSet` form |
| `PackFreedObject` | A crash when a plugin hands Papyrus an object the game has already freed, typically a queued hit, projectile or kill event from powerofthree's Papyrus Extender. Its queued task stores the target as a bare pointer without a reference count, and the engine can free the object before the task runs |
| `SmoothCamGameLoad` | SmoothCam 1.2 and newer: a crash, or a loading screen that never ends, when the first save of a session loads. SmoothCam reads the crosshair's position from the HUD movie while the loading screen's thread is still drawing it, and the movie's memory has no lock of its own |
| `CollisionMaterialIndex` | A crash when an object lands on, or an actor or projectile touches, a modded mesh whose collision names a material the mesh does not have. The game multiplies that material number into an address far past the mesh's material table and reads there |
| `FreedSkeletonLookup` | A crash when an armed NPC unloads while another mod still holds one of its bones, such as Recoiling Buns. The game frees the skeleton before the NPC's equipment and then looks up a weapon node on the freed skeleton |
| `IsHostileToActor` | A script calls `Actor.IsHostileToActor` with None, and the game passes the missing actor to its hostility check and dereferences it. Papyrus Tweaks NG includes the same fix, whereas its successor Open Papyrus does not |
| `PathTurnHeading` | A freeze, or an NPC that turns toward a random side before walking. When a path starts and ends where the NPC stands, the turn setup reads an uninitialized direction from leftover stack memory |
| `PerkEntryLists` | A crash when an NPC loads or unloads during combat, spellcasting or trading. The game rebuilds the NPC's active perk list while still reading it |
| `AnimationEventLists` | A crash, freeze, broken animation scripts or corrupted save when two scripts start listening to one actor's animations at once, such as after changing race or transforming |
| `NoAudioDevice` | A crash at startup on a PC with no active sound output, such as unplugged speakers or headphones |
| `CombatCacheRace` | A crash in combat while an archer or mage looks for a spot to shoot or cast from, or leaves combat during that search |
| `PrecisionTrailList` | Precision 2.0.6 (including custom builds such as Redsand Particles): a crash in combat, or shortly afterward in unrelated code, when two NPCs swing at the same moment and append weapon trails to one list without a lock |
| `PromoteFreeze` | A freeze while travelling when an unloading NPC with a raised or commanded creature overlaps background loading of NPCs in a nearby location. Two threads acquire the reference-promotion and process-level locks in opposite orders |
| `LodSwapWait` | A black-screen freeze with no crash log after confirming fast travel on the world map, especially at higher Distant Object Detail settings. The map exit loop waits forever for an object LOD file that does not exist |
| `EffectListLock` | A crash during magic or shout combat, often with no crash log, when multiple hits or background loads modify a target's unlocked active-effect list concurrently or hit visuals finish as an effect ends |
| `BindingDirection` | A crash in combat with BFCO when two NPCs start an attack at the same moment. Resolving a shared animation binding temporarily resets its direction flag while another actor's thread reads it |
| `RemoveWornItem` | A crash or freeze when a script removes an equipped bound weapon that carries extra data such as tempering or poison. Unequipping the bound weapon already removes it and frees its extra data, and the outer removal frees that data a second time |

`AudioFormatScan` (off by default, in the INIs' `[Reports]` section) is not a fix: it lists every sound file in Data,
loose and in uncompressed .bsa archives, that the game won't play, so the file behind an `AudioFormat` line can be
found.

Each fix's own comment in `src/fixes/<Key>.cpp` explains the bug and the patch. How to reproduce each crash, its
cause in the game's code and why the fix is what it is: [docs/](docs/README.md). What changed in each version:
[CHANGELOG.md](CHANGELOG.md).

## Switches
`SKSE/Plugins/CrashFixCompendium.ini` ships with the mod and holds the defaults; an update replaces it.
`CrashFixCompendium_Custom.ini` beside it is the player's: the plugin generates it on the first start with every line
commented out, adds a commented line for each new fix, and never changes anything else. An active line overrides the
shipped file. `CrashFixCompendium.log` has one status line per fix.

## Adding a fix
One `src/fixes/<Key>.cpp` ending with its `Register` call (its key, the old standalone DLL, its `Install`, and the
trampoline bytes it allocates: `SKSE::Init` reserves their sum once), and one line in the shipped INI. The build finds
the new file by itself. `ctest --preset release` then runs `Tools/check_source.py`, which checks the fix files and the
INI against each other.

## Requirements
- [SKSE64](https://skse.silverlock.org/), or SKSEVR on Skyrim VR
- [Address Library for SKSE Plugins](https://www.nexusmods.com/skyrimspecialedition/mods/32444), or
  [VR Address Library for SKSEVR](https://www.nexusmods.com/skyrimspecialedition/mods/58101) on Skyrim VR

## Building
Visual Studio 2022 or newer (C++; the preset uses the newest one installed), CMake 3.24+,
[vcpkg](https://github.com/microsoft/vcpkg) with `VCPKG_ROOT` set.

```
git clone --recurse-submodules https://github.com/Yuof/CrashFixCompendium
cd CrashFixCompendium
cmake --preset release
cmake --build --preset release
```

The DLL is `build/Release/CrashFixCompendium.dll`. `ctest --preset release` runs the offline tests of the switches and
the code helpers, and the checks of the source.

## License
[GPL-3.0-or-later](LICENSE), as required by [CommonLibSSE NG](https://github.com/alandtse/CommonLibVR) (GPL-3.0-or-later
with its modding exceptions), which this plugin links statically.
