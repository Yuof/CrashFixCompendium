// "Tried to execute memory at 0x000000000000" from SkyrimSE.exe+03271A0 (BGSTextureSet::ToShaderTextureSet, AE 21361)
// on 1.6.1170, under BSTaskPool::HandleTask (AE 36991), with TESTexture* in RCX and BGSTextureSet* in R15.
// Cause: RaceMenu 0.5.0.0-beta declares the set-texture-set queue function (AE 36987) with BSTextureSet* instead of
// BGSTextureSet*, so an implicit upcast passes form + 0x30. ToShaderTextureSet adds 0x30 again, lands on textures[2]
// (a TESTexture), and calls slot 0x25 past the end of TESTexture's 7-slot vtable, jumping to 0.
// Fix: an entry hook on the queue function steps the pointer back by 0x30 whenever its vtable is BGSTextureSet's
// BSTextureSet secondary vtable, passing genuine BGSTextureSet* pointers through unchanged.

#include "fix.h"
#include "hook.h"

namespace RaceMenuTextureSet
{
	namespace
	{
		constexpr REL::RelocationID kQueue{ 36012, 36987 };       // queues task 0x61: a texture set onto a geometry
		constexpr auto              kHeadSE = "\x40\x53\x48\x81\xEC\xB0\x00\x00\x00"sv;  // push rbx, sub rsp, 0B0h
		constexpr auto              kHeadAE = "\x48\x81\xEC\xA8\x00\x00\x00"sv;          // sub rsp, 0A8h
		constexpr std::size_t       kBase = 0x30;  // BGSTextureSet's BSTextureSet base
		static_assert(sizeof(RE::TESBoundObject) == kBase);

		using Queue_t = void (*)(void*, RE::NiAVObject*, RE::BGSTextureSet*);
		Queue_t        g_queue = nullptr;
		std::uintptr_t g_baseVtable = 0;

		std::atomic<std::uint64_t> g_fixed{ 0 };

		void Queue(void* a_pool, RE::NiAVObject* a_geometry, RE::BGSTextureSet* a_set)
		{
			if (a_set && *reinterpret_cast<const std::uintptr_t*>(a_set) == g_baseVtable) {
				a_set = reinterpret_cast<RE::BGSTextureSet*>(reinterpret_cast<std::uintptr_t>(a_set) - kBase);
				if (const auto n = ++g_fixed; Milestone(n)) {
					logger::info("[RaceMenuTextureSet] a texture set came in as its BSTextureSet base, passed on as the form {:08X} ({} so far)"sv,
						a_set->GetFormID(), n);
				}
			}
			g_queue(a_pool, a_geometry, a_set);
		}
	}

	Result Install()
	{
		const auto fn = kQueue.address();
		const auto head = REL::Module::IsAE() ? kHeadAE : kHeadSE;
		if (Bytes(fn, head.size()) != head) {
			return { Outcome::kFailed, "the set-texture-set queue function does not start with the game's code (another plugin's patch?), nothing patched" };
		}
		g_baseVtable = RE::VTABLE_BGSTextureSet[1].address();
		if (const auto why = HookEntry(fn, head, &Queue, g_queue); !why.empty()) {
			return { Outcome::kFailed, std::format("set-texture-set queue: {}, nothing patched", why) };
		}
		return { Outcome::kActive, "hooked the set-texture-set queue" };
	}

	const bool kRegistered = Register({
		.key = "RaceMenuTextureSet",
		.install = Install,
		.trampoline = HookSize(kHeadSE),
	});
}
