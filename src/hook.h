#pragma once

#include "fix.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

// Function entry hooks. The entry gets a 5-byte jump to a slot, and the slot jumps to the detour. With 5 bytes, a
// plugin that hooks the same entry later with its own 5-byte jump and resumes the game's code at entry+5 doesn't land
// in the middle of this jump (MiniMap Menu 4.2.6 does this with AddMessage).
// An entry that already holds another plugin's jump is chained: the detour runs first, and its original is that jump's
// target, so the other plugin's code still runs.

constexpr std::size_t kEntryJumpSize = 5;

enum class Entry
{
	kOriginal,  // the function's own code
	kHooked,    // another plugin's jump
	kUnknown
};

// Where the jump at a_at leads: jmp rel32 or jmp [rip+disp32], as write_branch<5> / <6>, MinHook and SafetyHook write
// them. 0 = no jump.
inline std::uintptr_t JumpTarget(std::uintptr_t a_at)
{
	const auto* code = reinterpret_cast<const std::uint8_t*>(a_at);
	if (code[0] == 0xE9) {
		return Rel32Target(a_at);
	}
	if (code[0] == 0xFF && code[1] == 0x25) {
		std::int32_t disp;
		std::memcpy(&disp, code + 2, sizeof(disp));
		return *reinterpret_cast<const std::uintptr_t*>(a_at + 6 + disp);
	}
	return 0;
}

inline Entry EntryState(std::uintptr_t a_entry, std::string_view a_head)
{
	if (Bytes(a_entry, a_head.size()) == a_head) {
		return Entry::kOriginal;
	}
	return JumpTarget(a_entry) ? Entry::kHooked : Entry::kUnknown;
}

// For a fix's status line
inline std::string_view ChainNote(bool a_chained)
{
	return a_chained ? " (chained to another plugin's hook)" : "";
}

constexpr std::size_t kReplaceSize = kAbsJumpSize;  // trampoline bytes for JumpToDetour

constexpr std::size_t HookSize(std::string_view a_head)  // the memory HookEntry takes
{
	return a_head.size() + 2 * kAbsJumpSize;
}

// a_size: the end of the last instruction the jump covers. Its bytes after the jump become NOPs.
// a_slot: kAbsJumpSize bytes within a jump's reach of the entry.
// Returns an empty string, or the reason that nothing was patched.
inline std::string WriteEntryJump(std::uintptr_t a_entry, std::size_t a_size, std::uintptr_t a_detour, std::uint8_t* a_slot)
{
	AbsJump(a_slot, a_detour);
	const auto patch = EntryJump(a_entry, reinterpret_cast<std::uintptr_t>(a_slot), a_size);
	if (patch.empty()) {
		return "the jump's slot is out of reach";
	}
	REL::safe_write(a_entry, patch.data(), patch.size());
	return {};
}

// For a detour that replaces the function and never calls it: nothing to chain, so the caller checks for the game's
// bytes first.
inline std::string JumpToDetour(std::uintptr_t a_entry, std::size_t a_size, std::uintptr_t a_detour)
{
	return WriteEntryJump(a_entry, a_size, a_detour,
		static_cast<std::uint8_t*>(SKSE::GetTrampoline().allocate(kAbsJumpSize)));
}

// For a detour that calls the original function. a_head = the function's first whole instructions, at least 5 bytes,
// none of them rip-relative. They run in a stub that then jumps to entry + a_head.size(). In front of another
// plugin's jump only 5 bytes change: that plugin may resume the function right behind them.
// a_mem: HookSize(a_head) executable bytes within a jump's reach, for a function outside SkyrimSE.exe (AllocNear).
// Otherwise they come from SKSE's trampoline, and the fix's .trampoline counts them.
// a_original is set before the entry changes.
template <class F>
std::string HookEntry(std::uintptr_t a_entry, std::string_view a_head, F a_detour, F& a_original,
	std::uint8_t* a_mem = nullptr)
{
	const auto state = EntryState(a_entry, a_head);
	if (state == Entry::kUnknown) {
		return "unexpected code at its entry";
	}
	if (!a_mem) {
		a_mem = static_cast<std::uint8_t*>(SKSE::GetTrampoline().allocate(HookSize(a_head)));
	}
	const bool hooked = state == Entry::kHooked;
	if (hooked) {
		a_original = reinterpret_cast<F>(JumpTarget(a_entry));
	} else {
		WriteOriginal(a_mem, a_head, a_entry);
		a_original = reinterpret_cast<F>(a_mem);
	}
	return WriteEntryJump(a_entry, hooked ? kEntryJumpSize : a_head.size(), reinterpret_cast<std::uintptr_t>(a_detour),
		a_mem + a_head.size() + kAbsJumpSize);
}

// Executable memory within rel32 reach of a_near (a_near - 2 GB .. a_near), searched downward, or nullptr. For hooks
// in another plugin's DLL: SKSE's trampoline sits next to SkyrimSE.exe, out of a jump's reach from there.
inline std::uint8_t* AllocNear(std::uintptr_t a_near, std::size_t a_size)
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

// A function in another plugin's DLL, found by the start of its code. 0 unless the DLL has this code exactly once.
inline std::uintptr_t FindInDll(std::uintptr_t a_module, std::string_view a_code)
{
	const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
		a_module + reinterpret_cast<const IMAGE_DOS_HEADER*>(a_module)->e_lfanew);
	const auto code = Bytes(a_module + nt->OptionalHeader.BaseOfCode, nt->OptionalHeader.SizeOfCode);
	const auto at = code.find(a_code);
	if (at == code.npos || code.find(a_code, at + 1) != code.npos) {
		return 0;
	}
	return reinterpret_cast<std::uintptr_t>(code.data()) + at;
}

// HookEntry for a function in another plugin's DLL
template <class F>
std::string HookInDll(std::uintptr_t a_entry, std::string_view a_head, F a_detour, F& a_original)
{
	auto* mem = AllocNear(a_entry, HookSize(a_head));
	if (!mem) {
		return "no memory within a jump's reach";
	}
	auto why = HookEntry(a_entry, a_head, a_detour, a_original, mem);
	if (!why.empty()) {
		VirtualFree(mem, 0, MEM_RELEASE);
	}
	return why;
}

inline std::uintptr_t Slot(const REL::VariantID& a_vtable, std::size_t a_slot)
{
	return reinterpret_cast<const std::uintptr_t*>(a_vtable.address())[a_slot];
}

inline bool InGame(std::uintptr_t a_at)
{
	const auto base = REL::Module::get().base();
	const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(
		base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
	return a_at >= base && a_at < base + nt->OptionalHeader.SizeOfImage;
}

// The slot holds the function, or another plugin's hook of the slot (outside SkyrimSE.exe) that calls on into it.
// A fix that hooks the function's entry, or chains behind the slot's current value, works with such a hook in front.
inline bool SlotIs(const REL::VariantID& a_vtable, std::size_t a_slot, const REL::VariantID& a_fn)
{
	const auto at = Slot(a_vtable, a_slot);
	return at == a_fn.address() || !InGame(at);
}

// The call no longer goes to a function in SkyrimSE.exe: another plugin redirected it
inline bool Redirected(std::uintptr_t a_site)
{
	return !InGame(Rel32Target(a_site));
}

// For a call that gets redirected with write_call. FindCall, or when no call to a_target is left, the one at
// a_start + a_at if another plugin redirected it. write_call returns that plugin's target, so a fix that calls on to
// what write_call returned is chained.
// a_at: the call's offset in the builds I read. A build that has it elsewhere gets no chaining, only "no call".
inline CallSearch FindCallOrHook(std::uintptr_t a_start, std::size_t a_span, std::uintptr_t a_target, std::size_t a_at)
{
	const auto found = FindCall(a_start, a_span, a_target);
	const auto at = a_start + a_at;
	if (found.count == 0 && *reinterpret_cast<const std::uint8_t*>(at) == 0xE8 && Redirected(at)) {
		return { at, 1 };
	}
	return found;
}
