// SkyrimSE+070DB20 (1.6.1170), null + 0x8 under Actor::CalculateCurrentHitTargetForWeaponSwing, with Precision 2.0.6.
// Cause: Precision queues a melee hit and runs it on a later update (PendingHit::Run). An attacker disabled or
// unloaded in between has no AI process, and Run reads through it.
// Fix: wrap PendingHit::Run in Precision.dll and drop a hit whose attacker has no process.
// Upstream: https://github.com/ersh1/Precision/pull/6. Only the released 2.0.6 build gets the patch (PE timestamp);
// any other build stays untouched.

#include "fix.h"
#include "hook.h"

namespace DisabledAttacker
{
	namespace
	{
		constexpr std::uint32_t  kTimestamp = 0x6A967CB2;  // Precision.dll 2.0.6 (Nexus 72347)
		constexpr std::uintptr_t kRun = 0x5CA50;           // PendingHit::Run (Precision.pdb)

		constexpr auto           kHead = "\x48\x8B\xC4\x48\x89\x58\x10"sv;  // mov rax,rsp / mov [rax+10h],rbx

		struct PendingHit
		{
			RE::NiPointer<RE::Actor> attacker;  // first member in 2.0.6
		};

		using Run_t = void (*)(PendingHit*);
		Run_t g_run = nullptr;

		std::atomic<std::uint64_t> g_skipped{ 0 };

		void RunThunk(PendingHit* a_hit)
		{
			const auto* attacker = a_hit->attacker.get();
			if (attacker && attacker->GetActorRuntimeData().currentProcess) {
				g_run(a_hit);
				return;
			}

			if (const auto n = ++g_skipped; Milestone(n)) {
				logger::info(
					"[DisabledAttacker] pending hit of {:08X} dropped: "
					"the attacker has no AI process ({} so far)"sv,
					attacker ? attacker->GetFormID() : 0, n);
			}
		}
	}

	Result Install()
	{
		const auto module = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(L"Precision.dll"));
		if (!module) {
			return { Outcome::kNotNeeded, "Precision not installed" };
		}

		const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
		const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(module + dos->e_lfanew);
		if (nt->FileHeader.TimeDateStamp != kTimestamp) {
			return { Outcome::kNotNeeded, "this fix only covers the Precision 2.0.6 build" };
		}

		const auto target = module + kRun;
		auto*      mem = AllocNear(module, HookSize(kHead));
		if (!mem) {
			return { Outcome::kFailed, "no memory within jump reach of Precision.dll, nothing patched" };
		}
		const bool hooked = EntryState(target, kHead) == Entry::kHooked;
		if (const auto why = HookEntry(target, kHead, &RunThunk, g_run, mem); !why.empty()) {
			VirtualFree(mem, 0, MEM_RELEASE);
			return { Outcome::kFailed, std::format("PendingHit::Run: {}, nothing patched", why) };
		}
		return { Outcome::kActive, std::format("wrapped Precision 2.0.6 PendingHit::Run{}", ChainNote(hooked)) };
	}

	const bool kRegistered = Register({
		.key = "DisabledAttacker",
		.oldDll = "DisabledAttackerCrashFix.dll",
		.install = Install,
	});
}
