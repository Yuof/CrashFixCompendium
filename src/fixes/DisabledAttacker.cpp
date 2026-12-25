// SkyrimSE.exe+070DB20 (1.6.1170, `mov rax, [rcx+0x08]` with RCX = 0 in Actor::CalculateCurrentHitTargetForWeaponSwing)
// called from Precision.dll's PendingHit::Run.
// Cause: Precision queues melee hits and executes them on a later update in PendingHit::Run. If an attacker is disabled
// or unloaded before that update, its AIProcess pointer is null and PendingHit::Run dereferences it twice.
// Fix: locate PendingHit::Run in Precision.dll by its 38-byte prologue (covering stock Precision 2.0.6 and custom
// builds such as Redsand Particles) and drop queued hits whose attacker lacks an AIProcess. Upstream PR:
// https://github.com/ersh1/Precision/pull/6.

#include "fix.h"
#include "hook.h"

namespace DisabledAttacker
{
	namespace
	{
		// PendingHit::Run's prologue, up to its stack frame's size. Once in Precision 2.0.6 (+5CA50, Precision.pdb) and
		// once in Redsand Particles 1.3.1's build of it (+7D080).
		constexpr auto kRun =
			"\x48\x8B\xC4\x48\x89\x58\x10"              // mov rax,rsp / mov [rax+10h],rbx
			"\x48\x89\x70\x18\x48\x89\x78\x20"          // mov [rax+18h],rsi / mov [rax+20h],rdi
			"\x55\x41\x54\x41\x55\x41\x56\x41\x57"      // push rbp, r12, r13, r14, r15
			"\x48\x8D\xA8\xB8\xFD\xFF\xFF"              // lea rbp,[rax-248h]
			"\x48\x81\xEC\x20\x03\x00\x00"sv;           // sub rsp,320h
		constexpr auto kHead = kRun.substr(0, 7);

		struct PendingHit
		{
			RE::NiPointer<RE::Actor> attacker;  // first member in every Precision release
		};

		using Run_t = void (*)(PendingHit*);
		Run_t g_run = nullptr;

		std::atomic<std::uint64_t> g_skipped{ 0 };

		std::string_view Code(std::uintptr_t a_module)
		{
			const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(a_module);
			const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(a_module + dos->e_lfanew);
			return Bytes(a_module + nt->OptionalHeader.BaseOfCode, nt->OptionalHeader.SizeOfCode);
		}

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

		const auto code = Code(module);
		const auto at = code.find(kRun);
		if (at == code.npos || code.find(kRun, at + 1) != code.npos) {
			return { Outcome::kNotNeeded, "unrecognized PendingHit::Run prologue in Precision.dll" };
		}

		const auto target = reinterpret_cast<std::uintptr_t>(code.data()) + at;
		auto*      mem = AllocNear(module, HookSize(kHead));
		if (!mem) {
			return { Outcome::kFailed, "no memory within jump reach of Precision.dll, nothing patched" };
		}
		if (const auto why = HookEntry(target, kHead, &RunThunk, g_run, mem); !why.empty()) {
			VirtualFree(mem, 0, MEM_RELEASE);
			return { Outcome::kFailed, std::format("PendingHit::Run: {}, nothing patched", why) };
		}
		return { Outcome::kActive, std::format("wrapped PendingHit::Run at Precision.dll+{:X}", target - module) };
	}

	const bool kRegistered = Register({
		.key = "DisabledAttacker",
		.oldDll = "DisabledAttackerCrashFix.dll",
		.install = Install,
	});
}
