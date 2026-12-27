# Changelog

## Unreleased
- New fix: Precision Trail List (switch `PrecisionTrailList`, on by default). Fixes a crash in combat when two NPCs swing
  their weapons at the same moment with Precision 2.0.6 (including custom builds such as Redsand Particles). The same bug can
  also crash the game shortly afterward in unrelated code.
- New fix: Promote Freeze (switch `PromoteFreeze`, on by default). Fixes a freeze while travelling when an unloading NPC
  with a raised or commanded creature overlaps background loading of NPCs in a nearby location.
- New fix: LOD Swap Wait (switch `LodSwapWait`, on by default). Fixes a black-screen freeze with no crash log after
  confirming fast travel on the world map, especially at higher Distant Object Detail settings or with generated object LOD.
- New fix: Effect List Lock (switch `EffectListLock`, on by default). Fixes crashes during magic or shout combat (often with
  no crash log, or attributed to Scrambled Bugs or Bug Fixes SSE) when multiple projectiles hit the same target at once, an
  actor's active effects change during loading or updates, or hit visuals finish as an effect ends.
- New fix: Binding Direction (switch `BindingDirection`, on by default). Fixes a crash in combat with BFCO when two NPCs
  start an attack at the same moment.
- New fix: Remove Worn Item (switch `RemoveWornItem`, on by default). Fixes a crash or freeze when a script removes an
  equipped bound weapon that carries extra data such as tempering or poison.

## 1.19.0
- New fix: Perk Entry Lists (switch `PerkEntryLists`, on by default). Fixes a crash when an NPC loads or unloads while
  the game checks its perks for damage, spells or prices.
- New fix: Animation Event Lists (switch `AnimationEventLists`, on by default). Fixes a crash, freeze or corrupted save
  when two scripts start listening to the same actor's animations at once, such as after changing race or transforming.
  Also prevents animation scripts on that actor from silently stopping until reload. Cannot repair a save that is
  already damaged.
- New fix: No Audio Device (switch `NoAudioDevice`, on by default). Fixes a crash at startup on PCs with no active
  sound output, such as unplugged speakers or headphones.
- New fix: Combat Cache Race (switch `CombatCacheRace`, on by default). Fixes a crash in combat while an archer or mage
  looks for a spot to shoot or cast from, or leaves combat during that search.
- Disabled Attacker: now also works with custom builds of Precision, including the one bundled with Redsand Particles.
- Stale Item Rows: fixes a crash right after selling, dropping, unequipping or storing an item when a mod automatically
  unequips another item at the same time, such as worn arrows when a bow is sold.

## 1.18.0
- New fix: SmoothCam Game Load (switch `SmoothCamGameLoad`, on by default). A crash, or a loading screen that never
  ends, with SmoothCam when the first save of a session loads. SmoothCam reads the crosshair's position from the HUD
  while the loading screen's thread is still drawing it, and the HUD's memory has no lock of its own. The fix makes
  the loading screen wait for that read. Off on VR: SmoothCam has no VR build.
- New fix: Collision Material Index (switch `CollisionMaterialIndex`, on by default). A crash when an object lands on,
  or an actor or projectile touches, a modded mesh whose collision names a material the mesh does not have. The game
  read that material from unrelated memory. The fix uses the mesh's first material instead.
- New fix: Freed Skeleton Lookup (switch `FreedSkeletonLookup`, on by default). A crash when an armed NPC unloads
  while another mod still holds one of its bones, such as Recoiling Buns. The game frees the skeleton first and then
  looks up a weapon node on that freed skeleton while removing the weapon. The fix skips that lookup when the weapon
  no longer hangs under the skeleton.
- New fix: Is Hostile To Actor (switch `IsHostileToActor`, on by default). A crash when a script calls
  `Actor.IsHostileToActor` with None and the game dereferences the missing actor. The fix returns false and writes an
  error naming the script to the Papyrus log. Papyrus Tweaks NG includes this fix while its successor Open Papyrus
  does not, and both can stay enabled together.
- New fix: Path Turn Heading (switch `PathTurnHeading`, on by default). A freeze, or an NPC that turns to a random side
  before walking, when given a path that starts and ends where it stands. The game turned the NPC toward an
  uninitialized direction left on the stack. The NPC now keeps its facing, and the turn check falls back to the path's
  target instead of due west.
- UI Message Queue: a message another thread queues right after the UI drains the queue no longer loses its data.
  The message pool is now kept for one frame while the queue still holds messages.

## 1.17.0
- Skyrim VR 1.4.15 support, contributed by Asciim0v (#1). On VR the plugin needs VR Address Library for SKSEVR.
  Disabled Attacker, RaceMenu Overlay Root and Shadow Map Stack Align stay off on VR: they patch the SE and AE builds
  of Precision, RaceMenu and Engine Fixes.
- Built with CommonLibSSE NG 20.0.0, which has the right layout of VR's inventory and container menus. Stale Item Rows
  needs it on VR.

## 1.16.0
- New fix: Pack Freed Object (switch `PackFreedObject`, on by default). A crash when a plugin hands Papyrus an object
  the game has already freed, typically a hit, projectile or kill event from powerofthree's Papyrus Extender, which
  keeps the object as a bare pointer until its queued event runs. The fix checks the object's class before Papyrus
  gets it. A freed object arrives with nothing bound, as a deleted reference does.
- Fixes now work together with other plugins that hook the same function or call. The fix runs first and passes on
  to the other plugin. Before, most of these fixes turned themselves off in that case. Detection Listener and Nif
  String Index replace their function and still turn themselves off.

## 1.15.0
- Unequip Walk: now guards the worn-item walk itself instead of two of its callers, covering walks run by other mods
  too. Skyrim Outfit System SE Revived 0.6.0 unequips conflicting armor inside that walk on every armor equip, which
  crashed or froze when another mod removed a second item during the unequip.

## 1.14.0
- New fix: RaceMenu Texture Set (switch `RaceMenuTextureSet`, on by default). A crash with RaceMenu 0.5.0.0-beta when
  re-applying a TextureSet override to an actor. RaceMenu passes the texture set's `BSTextureSet` base (`+0x30`)
  instead of the form to the deferred task. The fix steps the pointer back to the `BGSTextureSet` form.

## 1.13.0
- New fix: Detection Listener (switch `DetectionListener`, on by default). A crash when an NPC reacts to someone it
  detects, typically by starting a fight. The reaction adds a listener to the array the game is walking, reallocating
  it, and the game removes an entry at an index computed from the old buffer. The fix re-finds each listener by
  pointer after calling it.

## 1.12.0
- New fix: RaceMenu Overlay Root (switch `RaceMenuOverlayRoot`, on by default). A crash in RaceMenu when adding or
  resetting body overlays on an actor. The overlay task runs on a job thread while the actor's 3D is still loading,
  after the biped holds its parts and before the skeleton is set. The fix skips RaceMenu's overlay install callback
  and `ResetOverlay` while the skeleton is null, leaving body morphs, overrides and dyes untouched (0.4.19.9 to 0.4.20
  Steam and GOG, and 0.5.0.0-beta).

## 1.11.0
- New fix: Stale Item Rows (switch `StaleItemRows`, on by default). A crash when an item is hovered or taken in the
  inventory, container, barter or gift menu. If a script or mod unequips, drops or removes an item while the menu is
  open, the item's `ExtraDataList` can be freed while the row still holds its pointer. The fix checks each row's list
  pointers before messages and frames and refreshes stale rows through the menu's own update.

## 1.10.0
- New fix: Unequip Walk (switch `UnequipWalk`, on by default). A crash when `UnequipAll` or `UnequipItemSlot` runs on
  an actor. Both unequip items from inside the walk over the inventory, and a mod that removes another item during an
  unequip frees the walk's next node. The fix collects the worn items first, then unequips each one still in the
  inventory.
- Shadow Map Stack Align: alandtse's Engine Fixes fork 7.16.2 fixes the misaligned stack itself. This fix then
  stays inactive. Its log line for that case no longer lists the bytes it found.

## 1.9.0
- New fix: Sandbox Location (switch `SandboxLocation`, on by default). A crash when an NPC starts a random
  conversation. The NPC's sandbox ran around a marker that a mod deleted. The game freed the NPC's sandbox area while
  keeping a pointer to it. The fix clears a stale pointer before the random-scene check uses it, so the check falls
  back to its distance test.

## 1.8.0
- New fix: Trap Body Entry (switch `TrapBodyEntry`, on by default). A crash in the trap update after a trap was
  disabled or moved by a script while it touched an actor. For a solid body (falling rocks) the game removes the
  trap's entry only when it still finds the body's reference, and Disable clears that link first. For a phantom (spike
  beds) it never removes it. The fix removes the entry when the trap's collision leaves the physics world.

## 1.7.0
- New fix: Path Follower Race (switch `PathFollowerRace`, on by default). A crash during a fast travel or while
  far-away actors move. One thread cleared a far-away actor's path while another thread moved the actor along it. The
  game's 1.7.104 build fixes this itself: the path follower's update takes the lock that the path's writers take. This
  fix does the same on the builds before 1.7.104, and also adds flying actors.

## 1.6.2
- Reverted some changes.

## 1.6.1
- UI Message Queue: no longer crashes the game before the main menu with MiniMap Menu (Nexus 149508)
  MiniMap Menu's hook resumes the game's code 5 bytes into `AddMessage`, which was the middle of this fix's 18-byte jump.
  The jump is now 5 bytes. MiniMap Menu's hook still overrides my code (and all other mods hooking this) here,
  so this fix won't run with MiniMap Menu enabled.
- Disabled Attacker, Nif String Index, Shout Empty Word, Ragdoll World Lock and UI Message Queue hook their functions
  with SafetyHook. The jump at each function's entry is now 5 bytes, so a plugin that hooks the same function later
  the usual way no longer crashes the game.

## 1.6.0
- New fix: SKSE Stack Lookup (switch `SkseStackLookup`, on by default). A crash while saving, or a mod event that
  never arrives. Before a save, SKSE checks that each script holding a ModEvent, UICallback or SpawnerTask handle is
  still running. That check reads the script's stack with Skyrim LE's layout. The fix makes it check only that the
  stack exists. An SKSE without that check is left alone.

## 1.5.0
- New fix: Ragdoll World Lock (switch `RagdollWorldLock`, on by default). A crash while an NPC's ragdoll follows its
  animation. The game switched a ragdoll joint on or off before the joint was in the physics world. The most likely
  cause is a counter in the physics world that two game functions change without taking the world's lock: one for the
  loaded area's bound, one for a ragdoll's saved pose. A lost write leaves the counter wrong, and from then on the
  world queues every change. Both functions now take the lock when it is free and queue their change when another
  thread holds it. They never wait for it.

## 1.4.0
- New fix: Audio Format (switch `AudioFormat`, on by default). A sound file in a format the game can't read (a
  32-bit float or ADPCM .wav, an .mp3 or .ogg renamed, a cut-off file) or whose header says 0 channels made the game
  crash when the sound started. Such a sound now stays silent and the log gives its id.
- New switch: Audio Format Scan (`AudioFormatScan`, off by default). Lists in the log every sound file in Data, loose
  and in uncompressed .bsa archives, that the game won't play, with the id Audio Format logs.

## 1.3.0
- New fix: Shout Empty Word (switch `ShoutEmptyWord`, on by default). Pressing the unlock key in the Magic menu on a
  mod's shout that has fewer than three words made the game crash.
- New fix: Nif String Index (switch `NifStringIndex`, on by default). A mesh in which a block names a string past
  the end of the file's string list made the game crash while the mesh loads. The block now gets an empty string
  and the log shows the file.

## 1.2.0
- New fix: Foot IK Raycast (switch `FootIkRaycast`, on by default). As soon as more than 50 characters were loaded
  around you (a busy city gate, a crowd), the game moved its shared foot-placement table in memory while other
  characters' animations were still reading the old one and crashed.

## 1.1.0
- New fix: Decal Vertex Table (switch `DecalVertexTable`, on by default). A mesh with leftover, unused vertices (e.g.
  Capital Whiterun Expansion's scaffolding walkway) plus a decal landing on it (a footprint, a fire scorch mark) made
  the game write into memory that belongs to something else. The crash then came later, anywhere, blaming unrelated
  game code - or right away.

## 1.0.0
- First release: nine fixes in one DLL, each with its own switch - `StartupHook`, `PathIdle`, `IsInCombat`,
  `UIMessageQueue`, `SkinnedDecal`, `FreeCamera`, `DisabledAttacker`, `ShadowMapStackAlign`, `TrespassPursue`.
