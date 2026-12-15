// SkyrimSE.exe+0E1868D (1.6.1170, `call [rax+0x150]` in NiAVObject::LookupBoneNodeByName, AE 76207) or a jump to a
// non-code address returning to +0E18693, on a garbage-collector job thread with a weapon sheath node in R15.
// Cause: a plugin holding a bone reference (such as Recoiling Buns 1.4.0 on NPC Pelvis) keeps an unloaded actor's
// weapon branch alive after the collector has freed the rest of the skeleton. When BipedAnim removes the weapon, it
// looks up the sheath node from BipedAnim::root, an uncounted pointer to the freed skeleton root.
// Fix: walk parent pointers upward from the weapon clone's parent before calling LookupBoneNodeByName, and return
// nullptr if the chain does not reach BipedAnim::root. A root freed on another thread after the walk is not covered.

#include "fix.h"
#include "hook.h"

namespace FreedSkeletonLookup
{
	namespace
	{
		constexpr REL::VariantID kRemovePart{ 15496, 15661, 0x1D6690 };  // BipedAnim::RemovePart
		constexpr auto           kHead = "\x44\x89\x4C\x24\x20"sv;       // mov [rsp+20h], r9d (SE, AE, VR)
		constexpr std::size_t    kAtSE = 0xFA, kAtAE = 0xF9, kAtVR = 0x1D1;
		constexpr std::size_t    kSpan = 0x200;
		constexpr REL::VariantID kLookupBoneNodeByName{ 74481, 76207, 0xD8A900 };

		// mov r8b, 1; mov rdx, rax; mov rcx, [r13+8]: passes biped->root as the lookup root
		constexpr auto kBeforeCall = "\x41\xB0\x01\x48\x8B\xD0\x49\x8B\x4D\x08"sv;

		static_assert(offsetof(RE::BipedAnim, root) == 0x08);
		static_assert(offsetof(RE::BIPOBJECT, partClone) == 0x20);
		static_assert(offsetof(RE::NiAVObject, parent) == 0x30);
		static_assert(offsetof(RE::NiObjectNET, name) == 0x10);

		using RemovePart_t = void (*)(RE::BipedAnim*, RE::BIPOBJECT*, std::uint64_t, std::uint64_t);
		using Lookup_t = RE::NiAVObject* (*)(RE::NiAVObject*, const RE::BSFixedString&, bool);
		RemovePart_t g_removePart = nullptr;
		Lookup_t     g_lookup = nullptr;

		struct Removal
		{
			const RE::BipedAnim* biped;
			const RE::BIPOBJECT* part;
		};
		thread_local Removal tl_removal{};

		std::atomic<std::uint64_t> g_skipped{ 0 };

		void RemovePart(RE::BipedAnim* a_biped, RE::BIPOBJECT* a_part, std::uint64_t a_r8, std::uint64_t a_r9)
		{
			const auto outer = tl_removal;
			tl_removal = { a_biped, a_part };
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
						return g_lookup(a_root, a_name, a_search);
					}
					top = node;
				}
				if (const auto n = ++g_skipped; Milestone(n)) {
					logger::warn(
						"[FreedSkeletonLookup] a weapon's branch outlived its skeleton and now ends at '{}': sheath node lookup skipped ({} so far)"sv,
						top && top->name.c_str() ? top->name.c_str() : "", n);
				}
				return nullptr;
			}
			return g_lookup(a_root, a_name, a_search);
		}
	}

	Result Install()
	{
		const auto start = kRemovePart.address();
		const auto at = REL::Module::IsVR() ? kAtVR : REL::Module::IsAE() ? kAtAE : kAtSE;
		const auto call = FindCallOrHook(start, kSpan, kLookupBoneNodeByName.address(), at);
		if (!call.site) {
			return { Outcome::kFailed, std::format("the sheath node lookup: {}, nothing patched", call.Why()) };
		}
		if (Bytes(call.site - kBeforeCall.size(), kBeforeCall.size()) != kBeforeCall) {
			return { Outcome::kFailed, "the sheath node lookup does not start at the skeleton root, nothing patched" };
		}

		const bool entryHooked = EntryState(start, kHead) == Entry::kHooked;
		if (const auto why = HookEntry(start, kHead, &RemovePart, g_removePart); !why.empty()) {
			return { Outcome::kFailed, std::format("the weapon part removal: {}, nothing patched", why) };
		}
		const bool callHooked = Redirected(call.site);
		g_lookup = reinterpret_cast<Lookup_t>(SKSE::GetTrampoline().write_call<5>(call.site, Lookup));
		return { Outcome::kActive,
			std::format(
				"wrapped the part removal{} and its sheath node lookup (+0x{:X}){}: a weapon whose branch outlived its skeleton skips the lookup",
				ChainNote(entryHooked), call.site - start, ChainNote(callHooked)) };
	}

	const bool kRegistered = Register({
		.key = "FreedSkeletonLookup",
		.install = Install,
		.trampoline = HookSize(kHead) + kAbsJumpSize,
	});
}
