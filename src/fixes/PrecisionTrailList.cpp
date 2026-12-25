// Precision.dll+0038800 (2.0.6; +003D000 in the build bundled with Redsand Particles 1.3.1): `mov [r8], r9` writing past a
// mapped heap block while PrecisionHandler::_attackTrails reallocates, below PrecisionHandler::ProcessEvent on an NPC
// animation job. Or a null read on an empty slot (+0041C36, Redsand +008E7E3) in AttackTrail::Update, or a later crash in
// unrelated code from heap corruption.
// Cause: AttackCollision's constructor appends to _attackTrails, an unlocked std::vector, on the attacker's animation worker
// thread. Up to six NPC animation jobs run concurrently, so two attackers swinging in the same frame race inside
// emplace_back.
// Fix: locate _attackTrails.emplace_back in Precision.dll by its machine code (covering stock 2.0.6 and custom builds such as
// Redsand Particles) and serialize appends under a mutex. Precision iterates and clears _attackTrails only during main-thread
// or post-animation phases when no NPC animation job runs. Upstream issue #7, PR: https://github.com/ersh1/Precision/pull/8.

#include "fix.h"
#include "hook.h"

namespace PrecisionTrailList
{
	namespace
	{
		// std::vector<std::shared_ptr<AttackTrail>>::emplace_back up to its tail jump into _Emplace_reallocate. Appears once in
		// Precision 2.0.6 (+38EC0, Precision.pdb) and once in Redsand Particles 1.3.1's custom build (+3D6C0).
		constexpr auto kAdd =
			"\x4C\x8B\xC2\x4C\x8B\xC9"              // mov r8,rdx / mov r9,rcx
			"\x48\x8B\x51\x08\x48\x3B\x51\x10"      // mov rdx,[rcx+8] / cmp rdx,[rcx+10h]
			"\x74\x2B"                              // je, to that jump
			"\x33\xC9\x48\x89\x0A\x48\x89\x4A\x08"  // xor ecx,ecx / mov [rdx],rcx / mov [rdx+8],rcx
			"\x49\x8B\x00\x48\x89\x02"              // mov rax,[r8] / mov [rdx],rax
			"\x49\x8B\x40\x08\x48\x89\x42\x08"      // mov rax,[r8+8] / mov [rdx+8],rax
			"\x49\x89\x08\x49\x89\x48\x08"          // mov [r8],rcx / mov [r8+8],rcx
			"\x49\x8B\x41\x08\x48\x8D\x48\x10"      // mov rax,[r9+8] / lea rcx,[rax+10h]
			"\x49\x89\x49\x08\xC3\xE9"sv;           // mov [r9+8],rcx / ret / jmp
		constexpr auto kHead = kAdd.substr(0, 6);

		using Add_t = void* (*)(void* a_list, void* a_trail);
		Add_t      g_add = nullptr;
		std::mutex g_lock;

		void* Add(void* a_list, void* a_trail)
		{
			const std::lock_guard lock{ g_lock };
			return g_add(a_list, a_trail);
		}
	}

	Result Install()
	{
		const auto module = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(L"Precision.dll"));
		if (!module) {
			return { Outcome::kNotNeeded, "Precision not installed" };
		}
		const auto add = FindInDll(module, kAdd);
		if (!add) {
			return { Outcome::kNotNeeded, "unrecognized weapon trail list code in Precision.dll" };
		}
		if (const auto why = HookInDll(add, kHead, &Add, g_add); !why.empty()) {
			return { Outcome::kFailed, std::format("weapon trail list: {}, nothing patched", why) };
		}
		return { Outcome::kActive, std::format("serialized weapon-trail appends at Precision.dll+0x{:X}", add - module) };
	}

	const bool kRegistered = Register({
		.key = "PrecisionTrailList",
		.install = Install,
	});
}
