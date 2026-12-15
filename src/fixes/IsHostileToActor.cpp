// SkyrimSE.exe+067984C (`mov rcx, [rsi+0xF8]`, RSI = 0) or +06797FB (`mov rax, [rsi]`, RSI = 0, when called on a
// player teammate or commanded actor) on 1.6.1170 under Actor::IsHostileToActor (AE 37537) on a Papyrus VM thread.
// Cause: a script passes None as akActor to Actor.IsHostileToActor. The Papyrus native (AE 54944) forwards the null
// pointer to Actor::IsHostileToActor without checking, and the hostility check dereferences it.
// Fix: return false and log a Papyrus stack error when akActor is null, matching Nightfallstorm's check in Papyrus
// Tweaks NG (bFixIsHostileToActorCrash, which runs first when both are enabled).

#include "fix.h"
#include "hook.h"

namespace IsHostileToActor
{
	namespace
	{
		using VM = RE::BSScript::Internal::VirtualMachine;

		constexpr REL::VariantID kNative{ 54147, 54944, 0x9923F0 };
		constexpr auto           kHead = "\x49\x8B\xD1\x49\x8B\xC8"sv;  // mov rdx, r9 / mov rcx, r8 (SE, AE, VR)

		using Native_t = bool (*)(VM*, RE::VMStackID, RE::Actor*, RE::Actor*);
		Native_t g_native = nullptr;

		std::atomic<std::uint64_t> g_catches{ 0 };

		bool Native(VM* a_vm, RE::VMStackID a_stackID, RE::Actor* a_self, RE::Actor* a_other)
		{
			if (a_other) {
				return g_native(a_vm, a_stackID, a_self, a_other);
			}
			if (a_vm) {
				a_vm->TraceStack("Actor.IsHostileToActor: akActor is None. Crash Fix Compendium returned false.",
					a_stackID, RE::BSScript::ErrorLogger::Severity::kError);
			}
			if (const auto n = ++g_catches; Milestone(n)) {
				logger::info("[IsHostileToActor] a script called Actor.IsHostileToActor with None: returned false, "
							 "the Papyrus log names the script ({} so far)"sv,
					n);
			}
			return false;
		}
	}

	Result Install()
	{
		const auto target = kNative.address();
		const bool hooked = EntryState(target, kHead) == Entry::kHooked;
		if (const auto why = HookEntry(target, kHead, &Native, g_native); !why.empty()) {
			return { Outcome::kFailed, std::format("Actor.IsHostileToActor: {}, nothing patched", why) };
		}
		return { Outcome::kActive,
			std::format("wrapped Actor.IsHostileToActor{}: None as akActor returns false", ChainNote(hooked)) };
	}

	const bool kRegistered = Register({
		.key = "IsHostileToActor",
		.install = Install,
		.trampoline = HookSize(kHead),
	});
}
