// skee64.dll+00D9830 (`mov rax, [rsi]`, RSI = 0) or +00D47E2 (`mov rax, [rcx]`, RCX = 0) in RaceMenu 0.4.20, and
// skee64.dll+0194822 (`mov rax, [rdi]`, RDI = 0) or +018B08D (`mov rax, [rcx]`, RCX = 0) in 0.5.0.0-beta, on a job
// thread under SKSETaskUpdateOverlays or SKSETaskRevertOverlays.
// Cause: RaceMenu's overlay tasks walk an actor's biped parts and pass Get3D() as the skeleton. While an NPC's 3D
// loads, TESNPC::Clone3D binds the biped and attaches worn parts before Set3D stores the model. A task running in
// that window passes a null skeleton to SKSETaskInstallOverlay's callback and OverlayInterface::ResetOverlay, and
// both call GetObjectByName on it.
// Fix: entry stubs on the install callback and ResetOverlay return at once when the skeleton is null, leaving
// VisitBipedNodes active for body morphs, overrides and dyes. Install matches both functions by masked byte patterns
// in skee64.dll (0.4.19.9 to 0.4.20 Steam and GOG, and 0.5.0.0-beta) and leaves any other build untouched.
// Skipping an update does not re-queue it: actors whose overlays come only from a queued update (save load, new game
// or first AddOverlays during a 3D load) get none until their next armor attach or 3D reload.

#include "fix.h"

#include <charconv>

namespace RaceMenuOverlayRoot
{
	namespace
	{
		// ?? = rip-relative offsets, call targets and the game offset of BSFixedString's constructor, which differ
		// between builds. Each entry starts with bytes that move freely (no rip-relative operand).
		struct Site
		{
			std::string_view pattern;
			std::size_t      moved;  // entry bytes copied into the stub (whole instructions, at least 5)
			bool             reset;  // ResetOverlay (the skeleton is the 5th argument) or the install callback (r8)
		};

		// The install callback in SKSETaskInstallOverlay::Run, from its entry through the BSFixedString for
		// "NPC Root [Root]": mov r11,rsp + one store, then the skeleton is read through r8 at +0x17.
		constexpr Site kCallback04{  // 0.4.19.9 to 0.4.20, Steam and GOG
			"4C 8B DC 49 89 5B 18 49 89 73 20 49 89 53 10 57 48 81 EC 90 00 00 00 49 8B 30 49 8D 43 10 49 89 43 A8 "
			"49 8D 53 B8 48 8D 05 ?? ?? ?? ?? C7 44 24 48 05 00 00 00 0F 10 44 24 40 49 89 43 B8 48 8B D9 49 8B 09 "
			"49 8D 43 B8 0F 11 44 24 58 49 89 43 F0 49 C7 43 10 00 00 00 00 E8 ?? ?? ?? ?? 48 8B BC 24 A8 00 00 00 "
			"48 85 FF 74 79 48 8B 05 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? ?? 48 05 ?? ?? ?? ?? 48 8D 8C 24 A0 00 00 00 48 89 "
			"05 ?? ?? ?? ?? FF D0",
			7, false
		};
		constexpr Site kCallback05{  // 0.5.0.0-beta
			"4C 8B DC 49 89 53 10 53 55 56 57 41 57 48 81 EC 90 00 00 00 48 8B E9 49 8B 38 49 C7 43 08 00 00 00 00 "
			"48 8D 05 ?? ?? ?? ?? 49 89 43 98 49 8D 43 08 49 89 43 A0 C7 44 24 60 05 00 00 00 8B 44 24 4C 89 44 24 "
			"64 49 8D 43 98 49 89 43 D0 49 8D 53 98 49 8B 09 E8 ?? ?? ?? ?? 48 8B B4 24 C0 00 00",
			7, false
		};
		// OverlayInterface::ResetOverlay (vtable slot 16 before 0.4.19.15, 18 since), from its entry through
		// GetObjectByName on the skeleton.
		constexpr Site kReset04{  // push rsi / push rdi / sub rsp,38h, then [rsp+70h] = the skeleton
			"40 56 57 48 83 EC 38 48 8B 05 ?? ?? ?? ?? 48 8B F1 48 05 ?? ?? ?? ?? 48 8D 4C 24 20 48 89 05 ?? ?? ?? ?? "
			"49 8B F9 FF D0 48 8B 4C 24 70 48 8D 54 24 20 48 8B 01 FF 90 50 01 00 00 48 85 C0 0F 84 ?? ?? ?? ??",
			7, true
		};
		constexpr Site kReset05{  // mov [rsp+8],rbx, then the prologue
			"48 89 5C 24 08 48 89 6C 24 18 56 57 41 55 41 56 41 57 48 83 EC 30 49 8B F9 48 8B DA 4C 8B F1 48 C7 44 24 "
			"68 00 00 00 00 BD 38 00 00 00 48 85 D2 74 33 44 8B 05 ?? ?? ?? ?? 65 48 8B 04 25 58 00 00 00 4A 8B 04 C0 "
			"8B 44 05 00 39 05 ?? ?? ?? ?? 0F 8F ?? ?? ?? ?? 48 8B",
			5, true
		};

		std::atomic<std::uint64_t> g_skippedOverlays{ 0 }, g_skippedResets{ 0 };

		void OnSkipOverlay()
		{
			if (const auto n = ++g_skippedOverlays; Milestone(n)) {
				logger::info("[RaceMenuOverlayRoot] skipped a RaceMenu overlay on an actor whose skeleton is not set yet ({} so far)"sv, n);
			}
		}

		void OnSkipReset()
		{
			if (const auto n = ++g_skippedResets; Milestone(n)) {
				logger::info("[RaceMenuOverlayRoot] skipped a RaceMenu overlay reset on an actor whose skeleton is not set yet ({} so far)"sv, n);
			}
		}

		// "4C 8B ?? ..." -> bytes, -1 for ??
		std::vector<std::int16_t> Parse(std::string_view a_pattern)
		{
			std::vector<std::int16_t> out;
			for (std::size_t i = 0; i + 1 < a_pattern.size(); i += 3) {
				if (a_pattern[i] == '?') {
					out.push_back(-1);
					continue;
				}
				std::uint8_t b = 0;
				std::from_chars(a_pattern.data() + i, a_pattern.data() + i + 2, b, 16);
				out.push_back(b);
			}
			return out;
		}

		// The last copy of the pattern in skee64.dll's code sections (0 if none); a_count = how many
		std::uintptr_t Find(std::uintptr_t a_base, std::string_view a_pattern, int& a_count)
		{
			const auto  pattern = Parse(a_pattern);
			const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
				a_base + reinterpret_cast<const IMAGE_DOS_HEADER*>(a_base)->e_lfanew);
			const auto*    section = IMAGE_FIRST_SECTION(nt);
			std::uintptr_t found = 0;
			for (WORD s = 0; s < nt->FileHeader.NumberOfSections; ++s, ++section) {
				if (!(section->Characteristics & IMAGE_SCN_MEM_EXECUTE)) {
					continue;
				}
				const auto* code = reinterpret_cast<const std::uint8_t*>(a_base + section->VirtualAddress);
				const auto  size = static_cast<std::size_t>(section->Misc.VirtualSize);
				for (std::size_t i = 0; i + pattern.size() <= size; ++i) {
					std::size_t k = 0;
					while (k < pattern.size() && (pattern[k] < 0 || code[i + k] == pattern[k])) {
						++k;
					}
					if (k == pattern.size()) {
						found = reinterpret_cast<std::uintptr_t>(code + i);
						++a_count;
					}
				}
			}
			return found;
		}

		// Executable memory within rel32 reach of a_near (a_near - 2 GB .. a_near), searched downward, or nullptr.
		// Not SKSE's trampoline: that one sits next to SkyrimSE.exe, out of a jump's reach from skee64.dll.
		std::uint8_t* AllocNear(std::uintptr_t a_near, std::size_t a_size)
		{
			SYSTEM_INFO info{};
			GetSystemInfo(&info);
			const std::uintptr_t gran = info.dwAllocationGranularity;
			const std::uintptr_t low = a_near > 0x7FF00000 ? a_near - 0x7FF00000 : gran;
			for (std::uintptr_t at = (a_near & ~(gran - 1)) - gran; at > low; at -= gran) {
				MEMORY_BASIC_INFORMATION mbi{};
				if (!VirtualQuery(reinterpret_cast<void*>(at), &mbi, sizeof(mbi))) {
					break;
				}
				if (mbi.State != MEM_FREE) {  // on below this allocation (the loop steps one granule down from its base)
					if (const auto base = reinterpret_cast<std::uintptr_t>(mbi.AllocationBase); base && base < at) {
						at = base & ~(gran - 1);
					}
					continue;
				}
				if (auto* p = VirtualAlloc(reinterpret_cast<void*>(at), a_size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)) {
					return static_cast<std::uint8_t*>(p);
				}
			}
			return nullptr;
		}

		template <std::size_t N>
		std::size_t Put(std::uint8_t* a_at, const std::uint8_t (&a_bytes)[N])
		{
			std::memcpy(a_at, a_bytes, N);
			return N;
		}

		std::size_t Put64(std::uint8_t* a_at, std::uintptr_t a_value)
		{
			std::memcpy(a_at, &a_value, 8);
			return 8;
		}

		constexpr std::uint8_t kLoadCallback[]{ 0x49, 0x8B, 0x00 };               // mov rax,[r8]: the skeleton
		constexpr std::uint8_t kLoadReset[]{ 0x48, 0x8B, 0x44, 0x24, 0x28 };      // mov rax,[rsp+28h]: the 5th argument
		constexpr std::uint8_t kTest[]{ 0x48, 0x85, 0xC0, 0x74 };                 // test rax,rax / jz skip (rel8 follows)
		// skip: entered with rsp 8 mod 16 (as at the function's entry), so 28h aligns it for the call
		constexpr std::uint8_t kSkipHead[]{ 0x48, 0x83, 0xEC, 0x28, 0x48, 0xB8 };        // sub rsp,28h / mov rax,imm64
		constexpr std::uint8_t kSkipTail[]{ 0xFF, 0xD0, 0x48, 0x83, 0xC4, 0x28, 0xC3 };  // call rax / add rsp,28h / ret

		// The entry becomes `jmp stub` (+ NOPs to the moved size). The stub runs the moved entry bytes and jumps back
		// when the skeleton is set, else counts the skip and returns before the function has done anything.
		std::size_t Emit(std::uint8_t* a_stub, std::uintptr_t a_entry, const Site& a_site)
		{
			std::size_t n = a_site.reset ? Put(a_stub, kLoadReset) : Put(a_stub, kLoadCallback);
			n += Put(a_stub + n, kTest);
			a_stub[n++] = static_cast<std::uint8_t>(a_site.moved + kAbsJumpSize);
			WriteOriginal(a_stub + n, Bytes(a_entry, a_site.moved), a_entry);
			n += a_site.moved + kAbsJumpSize;
			n += Put(a_stub + n, kSkipHead);
			n += Put64(a_stub + n, reinterpret_cast<std::uintptr_t>(a_site.reset ? &OnSkipReset : &OnSkipOverlay));
			return n + Put(a_stub + n, kSkipTail);
		}
	}

	Result Install()
	{
		const auto module = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(L"skee64.dll"));
		if (!module) {
			return { Outcome::kNotNeeded, "RaceMenu (skee64.dll) is not loaded" };
		}

		const Site* sites04[2]{ &kCallback04, &kReset04 };
		const Site* sites05[2]{ &kCallback05, &kReset05 };
		std::uintptr_t at04[2]{}, at05[2]{};
		int            count04[2]{}, count05[2]{};
		for (int i = 0; i < 2; ++i) {
			at04[i] = Find(module, sites04[i]->pattern, count04[i]);
			at05[i] = Find(module, sites05[i]->pattern, count05[i]);
		}
		const bool is04 = count04[0] == 1 && count04[1] == 1 && !count05[0] && !count05[1];
		const bool is05 = count05[0] == 1 && count05[1] == 1 && !count04[0] && !count04[1];
		if (!is04 && !is05) {
			if (count04[0] + count04[1] + count05[0] + count05[1] == 0) {
				return { Outcome::kNotNeeded, "skee64.dll is not a RaceMenu build this fix covers (0.4.19.9 to 0.4.20, 0.5.0.0-beta), nothing patched" };
			}
			return { Outcome::kFailed, std::format("skee64.dll matches the fix's patterns {} / {} / {} / {} times, not once each of one build, nothing patched",
											count04[0], count04[1], count05[0], count05[1]) };
		}
		const auto* const* sites = is04 ? sites04 : sites05;
		const auto*        at = is04 ? at04 : at05;

		auto* stub = AllocNear(module, 0x1000);
		if (!stub) {
			return { Outcome::kFailed, "no memory within jump reach of skee64.dll, nothing patched" };
		}
		std::uint8_t* stubs[2]{ stub, nullptr };
		const auto    used = Emit(stubs[0], at[0], *sites[0]);
		stubs[1] = stub + ((used + 15) & ~std::size_t{ 15 });
		const auto used2 = Emit(stubs[1], at[1], *sites[1]);
		const std::vector<std::uint8_t> jumps[2]{
			EntryJump(at[0], reinterpret_cast<std::uintptr_t>(stubs[0]), sites[0]->moved),
			EntryJump(at[1], reinterpret_cast<std::uintptr_t>(stubs[1]), sites[1]->moved),
		};
		if (jumps[0].empty() || jumps[1].empty()) {
			VirtualFree(stub, 0, MEM_RELEASE);
			return { Outcome::kFailed, "the stub landed out of jump reach of skee64.dll, nothing patched" };
		}
		FlushInstructionCache(GetCurrentProcess(), stub, (stubs[1] - stub) + used2);
		for (int i = 0; i < 2; ++i) {
			REL::safe_write(at[i], jumps[i].data(), jumps[i].size());
		}
		return { Outcome::kActive, std::format("RaceMenu {} overlay callback and ResetOverlay patched at skee64.dll+{:X} and +{:X}",
									   is04 ? "0.4.x" : "0.5.0", at[0] - module, at[1] - module) };
	}

	const bool kRegistered = Register({
		.key = "RaceMenuOverlayRoot",
		.install = Install,
	});
}
