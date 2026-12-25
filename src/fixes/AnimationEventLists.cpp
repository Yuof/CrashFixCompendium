// SkyrimSE.exe+0999A80 (1.6.1170, `cmp qword ptr [rcx+0x10], 0` in ScriptAnimEvents::InsertB, AE 53396) below
// Alias::RegisterForAnimationEvent, a nearby table fault (+0999143, +099925F, +0999E33, +099AA73..+099AC30), a spin
// hang in table traversal (+0999E42..+0999E4F, +0997398, +09988F0), or an unloadable save faulting at +0996B00 or
// +09B7D87 under SkyrimVM::Load.
// Cause: SkyrimScript::AnimationCallbackMgr::Register (AE 53366) and RegisterWait (AE 53365) acquire manager->lock
// (+0x10) only while looking up the actor entry, then mutate the actor's event map and per-event listener maps
// unlocked. Concurrent alias registrations (or an actor unload / script removal on another thread) race on table
// growth, bucket links, and the free-slot counter serialized into saves.
// Fix: hold the manager's re-entrant BSSpinLock (+0x10) across both registration functions.

#include "fix.h"
#include "hook.h"

namespace AnimationEventLists
{
	namespace
	{
		constexpr REL::VariantID kListen{ 52464, 53366, 0x931470 };  // for RegisterForAnimationEvent
		constexpr REL::VariantID kWait{ 52463, 53365, 0x9312A0 };    // for PlayAnimationAndWait and WaitForAnimationEvent

		constexpr auto kListenHeadSE = "\x40\x57\x48\x83\xEC\x30"sv;  // push rdi / sub rsp,30h. VR too
		constexpr auto kListenHeadAE = "\x48\x8B\xC4\x55\x56"sv;      // mov rax,rsp / push rbp / rsi
		constexpr auto kWaitHead = "\x48\x8B\xC4\x57\x41\x54"sv;      // mov rax,rsp / push rdi / r12

		struct Manager
		{
			std::byte      pad00[0x10];
			RE::BSSpinLock lock;  // 10, every other function that uses the tables takes it
		};

		using Listen_t = bool (*)(Manager*, const void* a_event, RE::VMHandle a_script);
		using Wait_t = bool (*)(Manager*, const void* a_events, void* a_vm, std::uint32_t a_stack);
		Listen_t g_listen = nullptr;
		Wait_t   g_wait = nullptr;

		bool Listen(Manager* a_manager, const void* a_event, RE::VMHandle a_script)
		{
			const RE::BSSpinLockGuard lock{ a_manager->lock };
			return g_listen(a_manager, a_event, a_script);
		}

		bool Wait(Manager* a_manager, const void* a_events, void* a_vm, std::uint32_t a_stack)
		{
			const RE::BSSpinLockGuard lock{ a_manager->lock };
			return g_wait(a_manager, a_events, a_vm, a_stack);
		}
	}

	Result Install()
	{
		const auto listenHead = REL::Module::IsAE() ? kListenHeadAE : kListenHeadSE;
		const auto listen = EntryState(kListen.address(), listenHead);
		const auto wait = EntryState(kWait.address(), kWaitHead);
		if (listen == Entry::kUnknown || wait == Entry::kUnknown) {
			return { Outcome::kFailed, "unexpected prologue on animation-event registration, nothing patched" };
		}
		auto why = HookEntry(kListen.address(), listenHead, &Listen, g_listen);
		if (why.empty()) {
			why = HookEntry(kWait.address(), kWaitHead, &Wait, g_wait);
		}
		if (!why.empty()) {
			return { Outcome::kFailed, why };
		}
		return { Outcome::kActive, std::format("wrapped animation-event registration under the callback manager lock{}",
									   ChainNote(listen == Entry::kHooked || wait == Entry::kHooked)) };
	}

	const bool kRegistered = Register({
		.key = "AnimationEventLists",
		.install = Install,
		.trampoline = HookSize(kListenHeadSE) + HookSize(kWaitHead),
	});
}
