// SkyrimSE.exe+069B1A7 (1.6.1170, `mov r9, [rbx+0x38]` with RBX = 0 in Character::GetHeading) below
// CombatProjectileAimController::GetOffsetAimPosition and CombatNavmeshSearchT on a pathing worker thread.
// Cause: Actor::UpdateCombat caches counted attacker and target pointers on CombatController while handleCount > 0 and
// zeroes both when handleCount returns to 0 (AE 33267). Concurrent firing-position searches on pathing threads call
// CanFireAtTarget, which tests handleCount > 0 and reads cachedAttacker unlocked, loading nullptr when UpdateCombat
// finishes in between. Ending combat also destroys CombatController (AE 33215) without waiting for active aim checks.
// Fix: patch ReleaseCachedActors to decrement handleCount without zeroing cachedAttacker/cachedTarget (next fill or
// ~CombatController releases them), and guard CanFireAtTarget / ~CombatController with a 50 ms bounded shared lock.

#include "fix.h"
#include "hook.h"

#include <shared_mutex>

namespace CombatCacheRace
{
	namespace
	{
		constexpr REL::VariantID kClear{ 32518, 33267, 0x510440 };            // lowers the counter, clears the pointers if it is 0
		constexpr REL::VariantID kDestroy{ 32468, 33215, 0x50D280 };          // CombatController's destructor
		constexpr REL::VariantID kProjectileCheck{ 43166, 44388, 0x788020 };  // CanFireAtTarget
		constexpr REL::VariantID kMeleeCheck{ 43156, 44378, 0x787420 };

		// push rbx / sub rsp,20h / add dword ptr [rcx+0C0h or 0C8h],-1 / mov rbx,rcx / jne to the end
		constexpr auto kClearCode = "\x40\x53\x48\x83\xEC\x20\x83\x81\xC0\x00\x00\x00\xFF\x48\x8B\xD9\x75"sv;
		constexpr auto kClearCode629 = "\x40\x53\x48\x83\xEC\x20\x83\x81\xC8\x00\x00\x00\xFF\x48\x8B\xD9\x75"sv;
		constexpr std::uint8_t kJmpShort = 0xEB;
		constexpr auto kDestroyHeadSE = "\x48\x8B\xC4\x55\x41\x56"sv;  // mov rax,rsp / push rbp / r14. VR too
		constexpr auto kDestroyHeadAE = "\x48\x8B\xC4\x57\x41\x56"sv;  // mov rax,rsp / push rdi / r14

		constexpr std::size_t kCheckSlot = 5;

		using Check_t = bool (*)(RE::CombatAimController*, const RE::NiPoint3*, const RE::NiPoint3*);
		Check_t g_projectileCheck = nullptr;
		Check_t g_meleeCheck = nullptr;
		void (*g_destroy)(RE::CombatController*) = nullptr;

		std::shared_timed_mutex& LockOf(const RE::CombatController* a_controller)
		{
			static std::array<std::shared_timed_mutex, 251> locks;  // two controllers may share one
			return locks[reinterpret_cast<std::uintptr_t>(a_controller) / 16 % locks.size()];
		}
		thread_local bool t_busy = false;  // this thread is in a check or a delete: no second lock

		// Neither side waits longer than this: whoever ends the combat may hold something that the check waits for
		constexpr auto kPatience = 50ms;

		// The delete sets the aim controllers' pointer to null, and a check that starts after it finds no attacker
		template <auto& Original>
		bool Check(RE::CombatAimController* a_aim, const RE::NiPoint3* a_from, const RE::NiPoint3* a_to)
		{
			const auto* controller = a_aim->combat_control;
			if (!controller || t_busy) {
				return Original(a_aim, a_from, a_to);
			}
			const std::shared_lock alive{ LockOf(controller), kPatience };
			t_busy = true;
			const bool result = Original(a_aim, a_from, a_to);
			t_busy = false;
			return result;
		}

		void Destroy(RE::CombatController* a_controller)
		{
			std::unique_lock alone{ LockOf(a_controller), std::defer_lock };
			if (!t_busy && !alone.try_lock_for(kPatience)) {
				static std::atomic<std::uint64_t> late = 0;
				if (const auto n = ++late; Milestone(n)) {
					logger::info("[CombatCacheRace] CombatController teardown timed out after 50 ms waiting on an active aim check ({} so far)"sv, n);
				}
			}
			const bool outer = std::exchange(t_busy, true);
			g_destroy(a_controller);
			t_busy = outer;
		}
	}

	Result Install()
	{
		const bool ae = REL::Module::IsAE();
		const bool moved = REL::Module::get().version() >= SKSE::RUNTIME_SSE_1_6_629;  // the counter is at +C8, not +C0
		auto&      projectile = RE::VTABLE_CombatProjectileAimController[0];
		auto&      melee = RE::VTABLE_CombatMeleeAimController[0];
		const auto clearCode = moved ? kClearCode629 : kClearCode;
		const auto destroyHead = ae ? kDestroyHeadAE : kDestroyHeadSE;
		const auto destroyState = EntryState(kDestroy.address(), destroyHead);
		if (Bytes(kClear.address(), clearCode.size()) != clearCode || destroyState == Entry::kUnknown ||
			!SlotIs(projectile, kCheckSlot, kProjectileCheck) || !SlotIs(melee, kCheckSlot, kMeleeCheck)) {
			return { Outcome::kFailed, "unexpected bytes on CombatController cache release or aim vtables, nothing patched" };
		}
		if (const auto why = HookEntry(kDestroy.address(), destroyHead, &Destroy, g_destroy); !why.empty()) {
			return { Outcome::kFailed, why };
		}
		REL::safe_write(kClear.address() + clearCode.size() - 1, &kJmpShort, sizeof(kJmpShort));
		const auto hook = [](const REL::VariantID& a_vtable, Check_t a_thunk, Check_t& a_original) {
			a_original = reinterpret_cast<Check_t>(Slot(a_vtable, kCheckSlot));
			REL::Relocation<std::uintptr_t>{ a_vtable }.write_vfunc(kCheckSlot, a_thunk);
		};
		hook(projectile, &Check<g_projectileCheck>, g_projectileCheck);
		hook(melee, &Check<g_meleeCheck>, g_meleeCheck);
		return { Outcome::kActive, std::format("kept CombatController cached actors populated across updates and guarded teardown{}",
									   ChainNote(destroyState == Entry::kHooked)) };
	}

	const bool kRegistered = Register({
		.key = "CombatCacheRace",
		.install = Install,
		.trampoline = HookSize(kDestroyHeadAE),
	});
}
