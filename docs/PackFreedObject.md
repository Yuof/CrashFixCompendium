# PackFreedObject

Papyrus Extender delivers its custom events (`OnProjectileHit`, `OnHitEx`, `OnWeaponHit`, kills, magic effects applied and about fifteen more) through SKSE tasks queued from the engine hooks that detect them. Those tasks store reference and form arguments as raw pointers without incrementing a reference count. If the engine frees an object before the queued callback drains, `PackHandle` passes freed memory into `HandlePolicy::GetHandleForObject`, which dereferences the block's first qword as a vtable after the allocator has overwritten it with a free-list link. Crash Logger shows:

- `EXCEPTION_ACCESS_VIOLATION` at `SkyrimSE.exe+09A1DAC` (`53508+0x6C`), `call [rax+0x158]`, either faulting directly (`Tried to read memory at 0xFFFFFFFFFFFFFFFF` or `0x158`) or branching to a non-code address with `SkyrimSE.exe+09A1DB2` (the call's return address) near the top of the stack
- `po3_PapyrusExtender.dll+0130822` (`RE::BSScript::PackHandle`) as the caller, with `FunctionArguments<void, RE::TESObjectREFR const*, ...>` among the stack objects
- `RDX` = `RBP` = `R12` = `0x3D` (`ObjectReference`), `RBX` = `0xFFFF00000000`, the untyped object pointer in `RCX`, `RDI`, `R8` and `R15`, and `RAX` holding either `0` or a heap address inside the object's own 16 KB allocator page

`SkyrimSE.exe+09A1DAC` by itself only indicates an invalid pointer reaching `GetHandleForObject`. The signature of a freed object is `RAX` pointing into heap memory near `RCX` instead of a vtable inside `SkyrimSE.exe` or a loaded DLL. Any other SKSE plugin that caches a raw form or reference pointer and packs it into Papyrus after the object is destroyed faults at the same instruction.

## How to reproduce it
Triggering the crash requires freeing a hit target in the sub-frame gap between projectile impact and SKSE's task drain. A test plugin widens that window by holding back Papyrus Extender's SKSE tasks on impact and handing the target to the engine's garbage collector while letting all other tasks run normally. A script must also be registered for `OnProjectileHit` on the player (Dynamic Things Alternative registers one by default).

1. Install the test plugin ([repro/pehit_hold.cpp](repro/pehit_hold.cpp)). Never install it to play.
2. Run `coc Riverwood`, `set gamehour to 12`, and `tgm`.
3. Place an unreferenced temporary rock with `player.placeatme 226BA 1` (`RockPileL01`).
4. Step back and cast Firebolt at the rock.
5. On impact, the test plugin holds Papyrus Extender's newly queued tasks and passes the rock to `GarbageCollector::Add`, matching what Papyrus `Delete` does on a temporary reference.
6. Once the rock's destructor runs (or after a 2-second cap), the held tasks are released to SKSE in order.

Without the fix, the first held callback crashes at `SkyrimSE.exe+09A1DAC` under `po3_PapyrusExtender.dll+0130822` every time. With the fix, no crash occurs and the Papyrus handler still runs with an unbound script object, logging `Unable to call GetBaseObject - no native object bound` in the Papyrus log and `[PackFreedObject] an object of type 0x3D handed to Papyrus from po3_PapyrusExtender.dll+130822 had been freed (first qword 0x...): it arrives with nothing bound (1 so far)` in `CrashFixCompendium.log`. Firing an arrow instead of Firebolt exercises a second path where `OnWeaponHit` and `OnProjectileHit` both pack the freed rock. Script: [repro/pehit.py](repro/pehit.py).

## Where I met it
A player on the mod page reported recurring crashes during sustained Flames casts across multiple load orders and Papyrus Extender releases, always with `OnProjectileHit` on the stack. Crash Logger resolved the spell, projectile and player arguments while leaving the target pointer untyped. `RAX` and `RCX` sat `0x2920` bytes apart, which is 47 blocks of `0xE0` bytes. Because the allocator groups equal-sized allocations into 16 KB pages and `sizeof(Hazard)` is `0xE0`, that layout is consistent with an expired `Hazard` reference freed before the event ran.

## Why it crashes
Papyrus Extender hooks engine events such as projectile impacts (`Projectile::SpawnCollisionEffects`), packages their arguments, and queues event delivery onto SKSE's task interface. SKSE drains those callbacks later in the frame during `Job_Post_process`.

CommonLibSSE wraps each queued event argument in a `VMArg` specialization chosen by type traits:

- types convertible to `RE::TESObjectREFR*` are retained in an `NiPointer`, keeping the reference alive until delivery
- types convertible to `RE::TESForm*` store the 32-bit `FormID` and re-resolve it via `TESForm::LookupByID` when the callback runs
- all remaining types are copied by value

Papyrus Extender declares its event signatures with `const RE::TESObjectREFR*` and `const RE::TESForm*`. Because a pointer-to-const is not implicitly convertible to a pointer-to-non-const, both traits evaluate to `false` and fall back to the third specialization, storing raw pointers in the lambda. `RegistrationSetUnique` and `RegistrationMapUnique` likewise capture their target reference pointer raw.

Nothing in the queued callback holds a reference count on the target. If the last engine reference drops before `Job_Post_process` drains the queue, as with a garbage-collected temporary reference or an expired hazard, the allocator reclaims the block and writes its next-free pointer into offset `0x0` (or `0` at the tail of the free list).

At delivery time, `PackHandle` calls `policy->GetHandleForObject(0x3D, object)`. `GetHandleForObject` loads `EmptyHandle()` (`0xFFFF00000000`, `RBX`) and invokes `object->AsReference()` through vtable offset `0x158`. Reading offset `0x0` of the freed block loads the free-list link into `RAX`. When `RAX` is `0`, reading `[rax+0x158]` faults immediately. When `RAX` points to another free slot in the same 16 KB page, `call [rax+0x158]` reads whatever bytes sit `0x158` past that slot and either faults on a non-canonical target or jumps into non-code memory with `SkyrimSE.exe+09A1DB2` as the return address.

## The code, with the fix in
Papyrus Extender's projectile impact hook (`src/Game/HookedEventHandler.cpp`, 6.5.2), shortened:

```cpp
static void thunk(RE::Projectile* a_this, RE::TESObjectREFR* a_collidee, ...)
{
	func(a_this, a_collidee, ...);                             // engine impact handling
	...
	RE::TESObjectREFRPtr hitTarget{};                          // refcounted only until thunk() returns
	if (auto handle = a_collidee->CreateRefHandle()) {
		hitTarget = handle.get();
	}
	...
	if (aggressor) {
		GameEventHolder::GetSingleton()->projectileHit.QueueEvent(aggressor.get(), hitTarget.get(), source, projectile);
		                                                       // BUG: stores hitTarget.get() as an uncounted pointer
	}
}
```

The event declaration (`include/Serialization/EventHolder.h`) and CommonLibSSE's `VMArg` traits (`include/SKSE/Impl/RegistrationTraits.h`):

```cpp
SKSE::RegistrationSetUnique<const RE::TESObjectREFR*, const RE::TESForm*, const RE::BGSProjectile*> projectileHit{ "OnProjectileHit"sv };

template <class T>
using is_object_pointer = std::is_convertible<std::decay_t<T>, RE::TESObjectREFR*>;   // BUG: false for const RE::TESObjectREFR*

template <class T>
using is_form_pointer = std::is_convertible<std::decay_t<T>, RE::TESForm*>;           // BUG: false for const RE::TESForm*
```

CommonLibSSE's `PackHandle` (`src/RE/P/PackUnpack.cpp`), executed when the queued callback sends the event:

```cpp
void PackHandle(Variable* a_dst, const void* a_src, VMTypeID a_typeID)
{
	...
	auto handle = policy->GetHandleForObject(a_typeID, a_src);   // PATCHED: vtable slot 4, now GetHandleThunk
	BSTSmartPointer<Object> objectPtr;
	if (!vm->FindBoundObject(handle, classPtr->GetName(), objectPtr)) {
		if (vm->CreateObject(classPtr->GetName(), objectPtr) && objectPtr) {
			BindID(objectPtr, a_src, a_typeID);                  // calls GetHandleForObject a second time
		}
	}
	...
}
```

`HandlePolicy::GetHandleForObject` (decompiled):

```c
// SkyrimSE+9A1D40 (Address Library 53508), HandlePolicy vtable slot 4    PATCHED: slot 4 points to GetHandleThunk
VMHandle HandlePolicy::GetHandleForObject(HandlePolicy* this, VMTypeID typeID, const void* object)
{
	VMHandle handle = this->EmptyHandle();                     // 0xFFFF00000000
	if (typeID - 0x8B < 3) {                                   // 139..141: BGSBaseAlias, BGSRefAlias, BGSLocAlias
		if (!object) return handle;
		return ((BGSBaseAlias*)object)->aliasID << 32 | ((BGSBaseAlias*)object)->owningQuest->formID;
	}
	if (typeID == 0x8E) {                                      // 142: ActiveEffect
		...                                                    // target actor FormID and effect unique ID
	}
	if (!object) return handle;
	TESObjectREFR* ref = ((TESForm*)object)->AsReference();    // BUG (9A1DAC, call [rax+0x158]): freed block's first
	                                                           // qword is a heap free-list link, not a vtable
	if (ref) {
		ExtraDataList::GetUniqueIDs(&ref->extraList, &uniqueID, &ownerID);
		if (uniqueID) handle = 0x1000000000000 | uniqueID << 32 | ownerID;
	}
	if (handle != this->EmptyHandle()) return handle;
	return 0xFFFF00000000 | ((TESForm*)object)->formID;
}
```

The vtable wrapper and cached RTTI check (`src/fixes/PackFreedObject.cpp`):

```cpp
constexpr std::uint8_t ExpectedKind(RE::VMTypeID a_type)
{
	if (a_type < RE::BGSBaseAlias::VMTYPEID) {
		return kForm;
	}
	if (a_type <= RE::BGSLocAlias::VMTYPEID) {
		return kAlias;
	}
	return a_type == RE::ActiveEffect::VMTYPEID ? kEffect : 0;
}

std::uint8_t Classify(std::uintptr_t a_vtable)
{
	auto& slot = g_checked[(a_vtable * 0x9E3779B97F4A7C15ULL) >> (64 - kSlotBits)];
	if (const auto hit = slot.load(std::memory_order_relaxed); (hit & kAddressMask) == a_vtable) {
		return static_cast<std::uint8_t>(hit >> 56);
	}
	const auto module = ModuleOf(a_vtable);                    // RtlPcToFileHeader: 0 outside loaded modules
	if (!module) {
		return 0;                                              // heap or invalid pointer, never cached
	}
	const auto kinds = ClassifySeh(a_vtable, module);          // walks _RTTICompleteObjectLocator base classes
	slot.store(a_vtable | (std::uint64_t{ kinds } << 56), std::memory_order_relaxed);
	return kinds;
}

RE::VMHandle GetHandleThunk(RE::BSScript::IObjectHandlePolicy* a_this, RE::VMTypeID a_type, const void* a_object)
{
	if (const auto wanted = ExpectedKind(a_type); a_object && wanted) {
		const auto vtable = ReadQword(a_object);               // SEH-guarded in case the page was unmapped
		const auto kinds = vtable ? Classify(vtable) : 0;
		if (!(kinds & (wanted | kNoRtti))) {
			LogRejected(a_type, vtable, reinterpret_cast<std::uintptr_t>(_ReturnAddress()));
			return a_this->EmptyHandle();
		}
	}
	return g_original(a_this, a_type, a_object);
}
```

## Why the fix looks like this
Every native-to-Papyrus object handoff resolves its handle through `HandlePolicy`'s vtable slot 4, which is the sole reference to `GetHandleForObject` in the executable. Replacing that single slot covers all ~20 affected Papyrus Extender events, engine callers, and any other plugin that packs stale raw pointers.

A live polymorphic object starts with a vtable pointer inside `SkyrimSE.exe` or a plugin DLL, with an MSVC `_RTTICompleteObjectLocator` at `vtable[-1]` listing its base classes. A freed block holds `0` or a heap address outside every loaded module, which `RtlPcToFileHeader` rejects immediately without caching. Walking the RTTI base-class array also catches freed memory reallocated to an unrelated polymorphic type (such as a `NiNode` or `BSExtraData`) whose vtable lacks `TESForm`, `BGSBaseAlias` or `ActiveEffect`, while letting in-module vtables compiled without RTTI (`/GR-`) pass via `kNoRtti`.

Returning `EmptyHandle()` makes `PackHandle` create a fresh script instance and makes `BindID` skip binding a native handle to it, matching how Papyrus represents any deleted reference. Script calls on that variable log `no native object bound` and return default values rather than crashing the VM. `_ReturnAddress()` identifies the calling DLL and offset in `CrashFixCompendium.log` at the 1st, 10th, 100th rejection and so on.

Each cached vtable entry packs its 8-bit class mask and 48-bit address into one atomic 64-bit slot, keeping steady-state overhead to one guarded qword load and one array read per packed object. If a freed block has already been reallocated to a new live object of a matching base class before the task runs, `Classify` accepts it and Papyrus binds to that new object instead of crashing.

## What else I considered
Fixing the traits in CommonLibSSE so `is_object_pointer` and `is_form_pointer` strip `const` on the pointee, and storing `ObjectRefHandle` targets in `RegistrationSetUnique` and `RegistrationMapUnique`, keeps references alive across the queue window at the source. I submitted those changes as [powerof3/CommonLibSSE pull request #256](https://github.com/powerof3/CommonLibSSE/pull/256) and [alandtse/CommonLibSSE-NG pull request #632](https://github.com/alandtse/CommonLibSSE-NG/pull/632). Existing plugin binaries built against older CommonLib commits still ship the uncounted lambdas until rebuilt, and `PackFreedObject` covers those binaries as well as non-CommonLib plugins.

Hooking `Projectile::SpawnCollisionEffects` to hold the target reference across projectile impacts only protects `OnProjectileHit`, leaving the remaining hit, magic-effect, kill, furniture and crafting events in Papyrus Extender exposed.
