# FreedSkeletonLookup

Unloading an actor queues its 3D skeleton and its equipment container (`BipedAnim`) for garbage collection independently. While tearing down a weapon slot, `BipedAnim::RemovePart` looks up the weapon type's sheath node starting from `BipedAnim::root`, an uncounted pointer to the actor's skeleton root. If another SKSE plugin still holds a smart pointer to an interior bone, the weapon's subtree stays attached after the collector has already freed the rest of the skeleton, and that sheath lookup dereferences the freed root. Crash Logger captures two forms of the fault:

- `SkyrimSE.exe+0E1868D call [rax+0x150]` inside `NiAVObject::LookupBoneNodeByName` on a job thread, above `BipedAnim::RemoveAllParts`, `BipedAnim::~BipedAnim`, and the garbage collector. `R15` names a sheath node such as `WeaponSword` or `WeaponAxe`. `ImmersiveEquipmentDisplays.dll` often appears on the stack because it hooks `RemoveAllParts` and calls through to the game.
- An access violation at an address outside any module, with `SkyrimSE.exe+0E18693` (the instruction immediately after that virtual call) next on the stack above the same callers, when the freed vtable slot happens to point into mapped non-code memory.

In the first signature, `RBX` holds the freed root and `RAX` holds its first eight bytes, an allocator free-list pointer spaced a multiple of `0x180` bytes from `RBX`. `NPC Pelvis [Pelv]` (or whichever interior bone survived) appears in the log with a null parent.

## How to reproduce it
Two conditions have to coincide: a plugin retaining a `NiPointer` to one bone of an unloading NPC, and the garbage collector freeing that NPC's skeleton before deleting its `BipedAnim`. Recoiling Buns 1.4.0 supplies the retained bone. Because queue ordering varies with frame timing, the repro uses a small test plugin to hold the `BipedAnim` queue until the skeleton root dies.

1. Install XPMSSE, Recoiling Buns 1.4.0, and the test plugin from [repro/biped_gate.cpp](repro/biped_gate.cpp), which tracks freed roots through `BSFlattenedBoneTree`'s destructor.
2. Run `coc WhiterunBanneredMare`, place six male Whiterun guards near the player (`player.placeatme 99CE5`), and equip each with an iron sword (`additem 12EB7 1`, `equipitem 12EB7`).
3. Arm the test plugin's flag file, then `disable` all six guards so their skeletons free before the collector processes their `BipedAnim` entries.
4. `enable` all six guards, pause a second so Recoiling Buns scans them again, and repeat from step 3.

[repro/bipedorder.py](repro/bipedorder.py) runs ten disable-enable cycles. Without the fix, every run crashes in one of the two forms above. With the fix, all ten cycles pass and `CrashFixCompendium.log` counts the skipped sheath lookups. Removing Recoiling Buns also prevents the crash, because the weapon subtree frees alongside the root.

## Where I met it
A player posted two crash logs on the mod page after an NPC carrying a hip-sheathed weapon walked through a load door right beside the player, with IED on the stack. Their load order included Recoiling Buns, which caches a reference to `NPC Pelvis` on every loaded actor within 1500 units and drops it only on its next periodic scan, up to half a second later.

## Why it crashes
Each `BipedAnim` holds an array of `BIPOBJECT` slots for worn or holstered items, storing the cloned 3D mesh in `partClone` (`+0x20`) and a raw, non-owning pointer to the skeleton root in `root` (`+0x08`). For a sheathed one-handed sword, `partClone` hangs beneath `WeaponSword`, a descendant of `NPC Pelvis`.

Skyrim's garbage collector drains several typed queues in round-robin slices. An unloaded actor's skeleton root dies as soon as its last `NiPointer` releases, whereas its `BipedAnim` waits for the equipment queue's turn. Neither queue synchronizes with the other.

During `BipedAnim` teardown, `RemovePart` detaches each slot's 3D. Whenever a weapon's `partClone` still has a non-null `parent` node, `RemovePart` calls `LookupBoneNodeByName` on `biped->root` to locate the weapon type's default sheath node and clear any extra attachments there.

Ordinarily an unloading skeleton tears down as a single tree. `NiNode::~NiNode` zeroes every child's `parent` pointer on destruction, leaving `partClone->parent` null by the time `BipedAnim` runs, so `RemovePart` skips `LookupBoneNodeByName` altogether. When an external plugin pins an interior bone such as `NPC Pelvis`, that bone and every descendant below it (including `WeaponSword` and `partClone`) remain alive and linked while `root` and every ancestor above `NPC Pelvis` are freed. `RemovePart` then sees a live `partClone->parent` and invokes `LookupBoneNodeByName` on the dead `biped->root` pointer. In Crash Logger's object dump, that pinned bone shows up as the rootless ancestor with no parent.

## The code, with the fix in
`BipedAnim::RemovePart`, shortened to the weapon branch:

```c
// BipedAnim, SkyrimSE+212730 (Address Library 15661)
void RemovePart(BipedAnim* biped, BIPOBJECT* part, bool clear, int a4)         // wrapped at entry to record (biped, part)
{
    ...
    NiAVObject* clone = part->partClone;                                        // +0x20
    if (clone && part->item && part->item->formType == WEAP && clone->parent   // +0x30
        && !clone->parent->AsFadeNode() && weapon->animType != 8) {
        NiNode* parent = clone->parent;
        NiAVObject* sheath = NiAVObject::LookupBoneNodeByName(
            biped->root, SheathNodeName(weapon->animType), true);              // PATCHED: calls Lookup; BUG: biped->root can already be freed
        for (child : parent->children)
            Detach(child);                                                      // detaches clone and siblings on parent
        if (actor && sheath && sheath != parent && shieldSlot != -1 && part != shield part)
            for (child : sheath->children)
                Detach(child);                                                  // skipped when sheath is null
    } else {
        Detach(clone);
    }
    ...
}
```

`LookupBoneNodeByName` inspects extra data on `root` and then dispatches virtual `GetObjectByName`, where the freed vtable faults:

```c
// NiAVObject, SkyrimSE+E18620 (Address Library 76207)
NiAVObject* LookupBoneNodeByName(NiAVObject* root, const BSFixedString& name, bool search)
{
    if (!root)
        return nullptr;
    ...                                         // bone-table check in root's extra data
    if (search)
        return root->GetObjectByName(name);     // +0E1868D: call [rax+0x150] on freed root
    ...
}
```

The entry wrapper on `RemovePart` and the call replacement for `LookupBoneNodeByName` (`src/fixes/FreedSkeletonLookup.cpp`):

```cpp
void RemovePart(RE::BipedAnim* a_biped, RE::BIPOBJECT* a_part, std::uint64_t a_r8, std::uint64_t a_r9)
{
    const auto outer = tl_removal;
    tl_removal = { a_biped, a_part };              // active slot on this thread
    g_removePart(a_biped, a_part, a_r8, a_r9);
    tl_removal = outer;
}

RE::NiAVObject* Lookup(RE::NiAVObject* a_root, const RE::BSFixedString& a_name, bool a_search)
{
    const auto [biped, part] = tl_removal;
    if (part && part->partClone && a_root && a_root == biped->root) {
        const RE::NiAVObject* top = nullptr;
        for (const RE::NiAVObject* node = part->partClone->parent; node; node = node->parent) {
            if (node == a_root) {
                return g_lookup(a_root, a_name, a_search);   // clone still sits under a_root: safe to search
            }
            top = node;
        }
        if (const auto n = ++g_skipped; Milestone(n)) {      // log 1st, 10th, 100th ...
            logger::warn(
                "[FreedSkeletonLookup] a weapon's branch outlived its skeleton and now ends at '{}': sheath node lookup skipped ({} so far)"sv,
                top && top->name.c_str() ? top->name.c_str() : "", n);
        }
        return nullptr;
    }
    return g_lookup(a_root, a_name, a_search);
}
```

## Why the fix looks like this
Walking `parent` pointers upward from `part->partClone->parent` reads only live nodes in the surviving branch, starting from the exact pointer `RemovePart` just checked. Because `NiNode::~NiNode` zeroes its children's `parent` fields on teardown, any freed ancestor terminates that upward chain cleanly at `nullptr`. Reaching `a_root` by address equality proves `biped->root` still heads the live tree without dereferencing `a_root` beforehand, so vanilla `LookupBoneNodeByName` runs unchanged. Hitting `nullptr` first means the branch was severed from the skeleton root, so `Lookup` returns `nullptr` without touching `a_root`.

`RemovePart` already handles a `nullptr` return from `LookupBoneNodeByName`, which is what vanilla returns when a skeleton lacks that sheath bone. Detachment of `partClone` and any siblings on `clone->parent` still runs, while only the secondary pass over a separate default sheath bone is skipped.

Because `LookupBoneNodeByName` takes only `root` and the bone name, a lightweight `thread_local` wrapper on `RemovePart` exposes the active `BIPOBJECT` to `Lookup`. `Install` chains cleanly behind any prior entry hook on `RemovePart` (such as IED's) or call hook on `LookupBoneNodeByName`.

Logging `top->name` records the highest surviving node in the severed chain (`NPC Pelvis [Pelv]` under Recoiling Buns), making it straightforward to identify which bone an external plugin retained.

## What it doesn't cover
Child `NiAVObject` nodes do not own reference counts on their parents, so climbing to `a_root` proves only that `root` was alive during those pointer hops. If a concurrent thread drops the skeleton root's final reference in the tiny window between the parent walk and `LookupBoneNodeByName`, `LookupBoneNodeByName` can still fault. Both reported crashes and the repro free the skeleton before `RemovePart` begins, which the parent walk catches.

## What else I considered
Patching the bone-holding plugin eliminates one trigger. Recoiling Buns could retain a `NiPointer` to the actor's 3D root alongside `NPC Pelvis` so the whole skeleton stays alive until its next scan. I reported that to its author, though any other plugin caching a raw bone `NiPointer` can cause the exact same severance without appearing anywhere on the crash stack.

Draining the collector's `BipedAnim` queue ahead of actor 3D teardown would close the lifetime mismatch at the collector level, at the cost of reordering time-sliced queues shared across unrelated engine systems.

Validating `biped->root` directly before the call is not viable once the block has returned to the allocator and been overwritten or unmapped.
