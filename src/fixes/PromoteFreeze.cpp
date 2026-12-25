// Freeze while travelling, with no crash log. In a Crash Logger freezedump-*.log (1.6.1170), the background loader spins
// under BGSDynamicPersistenceManager::PromoteReference (SkyrimSE.exe+01FF343, AE 15330) inside SkyrimSE.exe+067615A or
// +076E5F6, while a job thread or the main thread spins under DemoteReference (+01FF4D7, AE 15331); when a job thread holds
// the second side, the main thread waits on the job group at +0646952.
// Cause: ABBA lock-order inversion on g_promoteLock (AE 400566). Promoting persistent references on a newly approached
// location holds g_promoteLock while restoring saved actor process levels under g_levelLock (AE 403799). Conversely,
// demoting an unloading actor to low process holds g_levelLock while clearing active CommandEffects, which calls
// DemoteReference and waits on g_promoteLock. The pending-level-change queue lock and TESObjectLoadedEvent's lock form the
// same cycle with g_promoteLock.
// Fix: when g_promoteLock's owner blocks in Sleep waiting for a static engine BSSpinLock, publish that awaited lock address.
// If the thread attempting to acquire g_promoteLock already owns that exact awaited lock, let it proceed without locking
// g_promoteLock while the owner remains asleep (BSSpinLock::Unlock is a no-op for non-owners). Object-embedded locks (such as
// cell locks) are excluded because their owner can free the containing object before waking the waiter.

#include "fix.h"
#include "hook.h"

namespace PromoteFreeze
{
	namespace
	{
		constexpr REL::VariantID kPromoteLock{ 514421, 400566, 0x1F891C0 };
		constexpr REL::VariantID kLevelLock{ 517269, 403799, 0x2FFD8C0 };
		constexpr REL::VariantID kLock{ 12210, 13663, 0x143380 };  // BSSpinLock::Lock

		// All four BGSDynamicPersistenceManager functions that acquire g_promoteLock via BSSpinLock::Lock
		constexpr REL::VariantID kTakers[]{
			REL::VariantID{ 15157, 15330, 0x1C2740 },  // PromoteReference
			REL::VariantID{ 15158, 15331, 0x1C2920 },  // DemoteReference
			REL::VariantID{ 15159, 15332, 0x1C2AF0 },  // ProcessQueuedDemotes
			REL::VariantID{ 15166, 15339, 0x1C3270 },  // Lock (used by quest aliases, locations and cells)
		};
		constexpr std::size_t kTakerSpan = 0x80;

		// On AE, BSSpinLock::Lock is inlined into the six process-level transition functions
		constexpr std::uint64_t kLevelAE[]{ 37501, 37502, 37621, 37622, 37623, 37624 };

		constexpr auto kLockHead = "\x48\x89\x6C\x24\x18"sv;           // mov [rsp+18h], rbp
		constexpr auto kSleep = "\xFF\x15"sv;                          // call [Sleep]
		constexpr auto kRetry = "\x33\xC0\xF0\x44\x0F\xB1"sv;          // xor eax, eax / lock cmpxchg [the lock's count], r32
		constexpr auto kCountInRdi = "\x77\x04"sv;                     // [rdi+4], r14d
		constexpr auto kRdiToArgument = "\x48\x8B\xD7"sv;              // mov rdx, rdi

		// BSSpinLock's members are private in CommonLib
		struct LockState
		{
			volatile std::uint32_t owner;
			volatile long          count;
		};
		static_assert(sizeof(LockState) == sizeof(RE::BSSpinLock));

		LockState*                    g_promote = nullptr;
		LockState*                    g_level = nullptr;
		std::atomic<const LockState*> g_ownerWaitsFor{ nullptr };  // the lock of the game that the promote lock's owner waits for
		std::atomic<std::uint64_t>    g_skipped{ 0 };

		bool Mine(const LockState* a_lock)
		{
			return a_lock->owner == GetCurrentThreadId();
		}

		// Called in place of Sleep in a loop that waits for a lock
		void SleepAt(DWORD a_ms, const LockState* a_lock)
		{
			const bool owner = Mine(g_promote) && InGame(reinterpret_cast<std::uintptr_t>(a_lock));  // not a lock inside an object
			if (owner) {
				g_ownerWaitsFor = a_lock;
			}
			Sleep(a_ms);
			if (owner) {
				g_ownerWaitsFor = nullptr;
			}
		}

		void SleepAtLevel(DWORD a_ms)
		{
			SleepAt(a_ms, g_level);
		}

		// Called in place of BSSpinLock::Lock for the promote lock
		void LockPromote(LockState* a_lock, std::uint32_t)
		{
			if (Mine(a_lock)) {
				_InterlockedIncrement(&a_lock->count);
				return;
			}
			for (std::uint32_t tries = 1; _InterlockedCompareExchange(&a_lock->count, 1, 0) != 0; ++tries) {
				if (const auto* awaited = g_ownerWaitsFor.load(); awaited && Mine(awaited)) {
					if (const auto n = ++g_skipped; Milestone(n)) {
						logger::info("[PromoteFreeze] skipped a wait that would have frozen the game ({}x)"sv, n);
					}
					return;
				}
				Sleep(tries < RE::BSSpinLock::kFastSpinThreshold ? 0 : 1);  // as the game waits
			}
			a_lock->owner = GetCurrentThreadId();
		}

		// Where a function that waits for a lock calls Sleep, or 0
		std::uintptr_t FindSleep(std::uintptr_t a_function)
		{
			for (auto at = a_function; at < a_function + 0x100; ++at) {
				if (Bytes(at, kSleep.size()) == kSleep && Bytes(at + 6, kRetry.size()) == kRetry) {
					return at;
				}
			}
			return 0;
		}
	}

	Result Install()
	{
		std::vector<std::uintptr_t> takers;
		for (const auto& taker : kTakers) {
			const auto call = FindCall(taker.address(), kTakerSpan, kLock.address());
			if (!call.site) {
				return { Outcome::kFailed, std::format("BGSDynamicPersistenceManager lock call: {}, nothing patched", call.Why()) };
			}
			takers.push_back(call.site);
		}

		g_promote = reinterpret_cast<LockState*>(kPromoteLock.address());
		g_level = reinterpret_cast<LockState*>(kLevelLock.address());

		const auto sleep = FindSleep(kLock.address());  // rdi holds the target BSSpinLock* here
		if (Bytes(kLock.address(), kLockHead.size()) != kLockHead || !sleep || Bytes(sleep + 12, kCountInRdi.size()) != kCountInRdi) {
			return { Outcome::kFailed, "unexpected bytes in BSSpinLock::Lock, nothing patched" };
		}
		std::vector<std::uintptr_t> levelSleeps;  // inlined g_levelLock wait loops on AE
		if (REL::Module::IsAE()) {
			for (const auto id : kLevelAE) {
				const auto at = FindSleep(REL::ID(id).address());
				if (!at || Rel32Target(at + 12) != reinterpret_cast<std::uintptr_t>(&g_level->count)) {
					return { Outcome::kFailed, "unexpected bytes in process-level transition spin loop, nothing patched" };
				}
				levelSleeps.push_back(at);
			}
		}

		// Patch Sleep call sites first: without g_ownerWaitsFor published, LockPromote behaves identically to BSSpinLock::Lock
		auto& trampoline = SKSE::GetTrampoline();
		auto* stub = static_cast<std::uint8_t*>(trampoline.allocate(kRdiToArgument.size() + kAbsJumpSize));
		std::memcpy(stub, kRdiToArgument.data(), kRdiToArgument.size());
		AbsJump(stub + kRdiToArgument.size(), reinterpret_cast<std::uintptr_t>(&SleepAt));
		trampoline.write_call<6>(sleep, reinterpret_cast<std::uintptr_t>(stub));
		for (const auto at : levelSleeps) {
			trampoline.write_call<6>(at, SleepAtLevel);
		}
		for (const auto at : takers) {
			trampoline.write_call<5>(at, LockPromote);
		}
		return { Outcome::kActive, "guarded BGSDynamicPersistenceManager promote lock against lock-order freezes" };
	}

	const bool kRegistered = Register({
		.key = "PromoteFreeze",
		.install = Install,
		.trampoline = kRdiToArgument.size() + (1 + std::size(kTakers)) * kAbsJumpSize +
		              (1 + std::size(kLevelAE)) * sizeof(std::uintptr_t),  // a write_call<6> takes a pointer
	});
}
