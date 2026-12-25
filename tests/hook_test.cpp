// Offline unit tests for hook.h: small functions in executable memory get hooked by "another plugin" and then by
// HookEntry, and run.
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

using namespace std::literals;

// the few CommonLib names hook.h uses
namespace REL
{
	inline void safe_write(std::uintptr_t a_at, const void* a_data, std::size_t a_size)
	{
		std::memcpy(reinterpret_cast<void*>(a_at), a_data, a_size);
	}

	struct Module
	{
		static Module  get() { return {}; }
		std::uintptr_t base() const { return reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)); }
	};

	struct VariantID
	{
		std::uintptr_t address() const { return 0; }
	};
	using RelocationID = VariantID;
}

namespace
{
	std::uint8_t* g_block = nullptr;  // executable, every piece within a jump's reach of the others
	std::size_t   g_used = 0;

	std::uint8_t* Take(std::size_t a_size)
	{
		auto* p = g_block + g_used;
		g_used += (a_size + 15) & ~std::size_t{ 15 };
		return p;
	}
}

namespace SKSE
{
	struct Trampoline
	{
		void* allocate(std::size_t a_size) { return Take(a_size); }
	};
	inline Trampoline GetTrampoline() { return {}; }
}

#include "hook.h"

namespace
{
	int g_failures = 0;

#define CHECK(cond)                                                       \
	do {                                                                  \
		if (!(cond)) {                                                    \
			std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
			++g_failures;                                                 \
		}                                                                 \
	} while (false)

	using Fn = int (*)(int);

	// f(x) = x + 4: mov [rsp+8],rbx / add ecx,1 (x3) / lea eax,[rcx+1] / ret. An add that a hook destroys changes the sum.
	constexpr auto kCode = "\x48\x89\x5C\x24\x08\x83\xC1\x01\x83\xC1\x01\x83\xC1\x01\x8D\x41\x01\xC3"sv;
	constexpr auto kHead = kCode.substr(0, 5);
	constexpr auto kLongHead = kCode.substr(0, 8);  // the jump covers 5 bytes, 3 more become NOPs

	std::uintptr_t Function()
	{
		auto* p = Take(kCode.size());
		std::memcpy(p, kCode.data(), kCode.size());
		return reinterpret_cast<std::uintptr_t>(p);
	}

	Fn g_original = nullptr;
	int Ours(int a_x) { return g_original(a_x) + 100; }

	Fn g_theirOriginal = nullptr;
	int Theirs(int a_x) { return g_theirOriginal(a_x) * 2; }

	// another plugin's hook: its stub runs a_moved bytes and resumes right behind them
	void TheirHook(std::uintptr_t a_entry, std::size_t a_moved, std::string_view a_kind)
	{
		auto* stub = Take(a_moved + kAbsJumpSize);
		WriteOriginal(stub, Bytes(a_entry, a_moved), a_entry);
		g_theirOriginal = reinterpret_cast<Fn>(stub);
		auto*      slot = Take(kAbsJumpSize);
		auto*      entry = reinterpret_cast<std::uint8_t*>(a_entry);
		const auto detour = reinterpret_cast<std::uintptr_t>(&Theirs);
		if (a_kind == "rel32") {  // write_branch<5>
			AbsJump(slot, detour);
			const auto patch = EntryJump(a_entry, reinterpret_cast<std::uintptr_t>(slot), 5);
			std::memcpy(entry, patch.data(), patch.size());
		} else if (a_kind == "rip") {  // write_branch<6>: jmp [rip+disp32] through a pointer elsewhere
			std::memcpy(slot, &detour, sizeof(detour));
			const auto disp = static_cast<std::int32_t>(slot - (entry + 6));
			entry[0] = 0xFF;
			entry[1] = 0x25;
			std::memcpy(entry + 2, &disp, sizeof(disp));
		} else {  // 14 bytes, the address behind the jump
			AbsJump(entry, detour);
		}
	}

	int Run(std::uintptr_t a_fn, int a_x)
	{
		FlushInstructionCache(GetCurrentProcess(), g_block, g_used);
		return reinterpret_cast<Fn>(a_fn)(a_x);
	}
}

int main()
{
	g_block = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));

	{  // nobody else hooks it
		const auto fn = Function();
		CHECK(Run(fn, 1) == 5);
		CHECK(EntryState(fn, kLongHead) == Entry::kOriginal);
		CHECK(HookEntry(fn, kLongHead, &Ours, g_original).empty());
		CHECK(Run(fn, 1) == 105);
	}

	struct
	{
		std::string_view kind;
		std::size_t      moved;
	} const kinds[]{ { "rel32", 5 }, { "rel32", 8 }, { "rip", 8 }, { "abs", 14 } };
	for (const auto& [kind, moved] : kinds) {  // both hooks run, ours first, and the function behind them is whole
		const auto fn = Function();
		TheirHook(fn, moved, kind);
		CHECK(Run(fn, 1) == 10);
		CHECK(EntryState(fn, kLongHead) == Entry::kHooked);
		CHECK(HookEntry(fn, kLongHead, &Ours, g_original).empty());
		CHECK(Run(fn, 1) == 110);
	}

	{  // a plugin that hooks after us and resumes at entry+5 chains to us
		const auto fn = Function();
		CHECK(HookEntry(fn, kHead, &Ours, g_original).empty());
		g_theirOriginal = reinterpret_cast<Fn>(JumpTarget(fn));
		const auto patch = EntryJump(fn, [&] {
			auto* slot = Take(kAbsJumpSize);
			AbsJump(slot, reinterpret_cast<std::uintptr_t>(&Theirs));
			return reinterpret_cast<std::uintptr_t>(slot);
		}(), 5);
		std::memcpy(reinterpret_cast<void*>(fn), patch.data(), patch.size());
		CHECK(Run(fn, 1) == 210);
	}

	{  // other code at the entry stays untouched
		const auto fn = Function();
		*reinterpret_cast<std::uint8_t*>(fn) = 0x90;
		const std::string before{ Bytes(fn, kCode.size()) };
		g_original = nullptr;
		CHECK(EntryState(fn, kHead) == Entry::kUnknown);
		CHECK(!HookEntry(fn, kHead, &Ours, g_original).empty());
		CHECK(Bytes(fn, kCode.size()) == before);
		CHECK(!g_original);
	}

	{  // a call another plugin redirected is found at its usual offset, and only there
		auto*      caller = Take(32);
		const auto start = reinterpret_cast<std::uintptr_t>(caller);
		std::memset(caller, 0x90, 32);
		const auto game = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
		const auto redirect = EntryJump(start + 8, reinterpret_cast<std::uintptr_t>(Take(16)), 5);
		std::memcpy(caller + 8, redirect.data(), 5);
		caller[8] = 0xE8;
		CHECK(FindCall(start, 32, game).count == 0);
		CHECK(FindCallOrHook(start, 32, game, 8).site == start + 8);
		CHECK(FindCallOrHook(start, 32, game, 12).site == 0);
		CHECK(FindCallOrHook(start, 32, Rel32Target(start + 8), 12).site == start + 8);
	}

	{  // memory for a hook in another DLL is within a jump's reach below it
		const auto user32 = reinterpret_cast<std::uintptr_t>(LoadLibraryW(L"user32.dll"));
		const auto mem = reinterpret_cast<std::uintptr_t>(AllocNear(user32, 64));
		CHECK(mem != 0 && mem < user32 && user32 - mem < 0x7FFFFFFF);
	}

	{  // a function in another DLL is found if the DLL has its code exactly once, and hooked there
		const auto dll = reinterpret_cast<std::uintptr_t>(Take(0x300));
		reinterpret_cast<IMAGE_DOS_HEADER*>(dll)->e_lfanew = 0x40;
		auto& header = reinterpret_cast<IMAGE_NT_HEADERS64*>(dll + 0x40)->OptionalHeader;
		header.BaseOfCode = 0x200;
		header.SizeOfCode = 0x100;
		CHECK(FindInDll(dll, kCode) == 0);
		std::memcpy(reinterpret_cast<void*>(dll + 0x210), kCode.data(), kCode.size());
		CHECK(FindInDll(dll, kCode) == dll + 0x210);
		std::memcpy(reinterpret_cast<void*>(dll + 0x240), kCode.data(), kCode.size());
		CHECK(FindInDll(dll, kCode) == 0);
		CHECK(HookInDll(dll + 0x210, kHead, &Ours, g_original).empty());
		CHECK(Run(dll + 0x210, 1) == 105);
	}

	std::printf(g_failures ? "%d failed\n" : "ok\n", g_failures);
	return g_failures ? 1 : 0;
}
