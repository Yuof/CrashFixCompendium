// SkyrimSE.exe+10EA1D2 `mov [rcx], rax`, SkyrimSE.exe+1162240 `mov eax, [rbx+r8*4]` or SkyrimSE.exe+0FC74FB
// `mov rax, [rdx]` while the first save of a session loads, often with another mod's HUD code on the stack, or a
// loading screen that never ends.
// Cause: SmoothCam constructs its camera on SKSE's kPostLoadGame message and reads crosshair variables from the HUD
// movie on the main thread while the loading-screen thread advances and draws menus. Because menu movie heaps are
// created without internal locks, concurrent allocations corrupt their free lists. Upstream: SmoothCam pull request #93.
// Fix: while LoadingMenu is open, SmoothCam's GFxMovieView::GetVariable calls acquire the engine's global menu lock and
// UI::processMessagesLock in the engine's lock order. Other callers run unchanged, and VR stays off (no VR SmoothCam).

#include "fix.h"
#include "hook.h"

#include <intrin.h>

namespace SmoothCamGameLoad
{
	namespace
	{
		// GFxMovieRoot's vtable. SE has no id at the table itself: it starts 0xD8 after this one.
		constexpr REL::VariantID     kMovieVtable{ 291794, 242614, 0 };
		constexpr REL::VariantOffset kMovieVtableAt{ 0xD8, 0, 0 };
		constexpr REL::VariantID     kGetVariable{ 81794, 83864, 0 };  // GFxMovieRoot::GetVariable
		constexpr REL::VariantID     kMenuLock{ 525557, 412033, 0 };   // UI::ProcessMessages and UI::DrawMenus take it
		constexpr std::size_t        kGetVariableSlot = 0x11;

		using GetVariable_t = bool (*)(const RE::GFxMovieView*, RE::GFxValue*, const char*);
		GetVariable_t   g_getVariable = nullptr;
		RE::BSSpinLock* g_menuLock = nullptr;
		std::uintptr_t  g_smoothCam = 0;
		std::size_t     g_smoothCamSize = 0;

		std::atomic<std::uint64_t> g_reads{ 0 };

		bool OwnedByThisThread(const RE::BSSpinLock& a_lock)
		{
			return *reinterpret_cast<const volatile std::uint32_t*>(&a_lock) == GetCurrentThreadId();
		}

		bool GetVariable(const RE::GFxMovieView* a_this, RE::GFxValue* a_value, const char* a_path)
		{
			if (reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - g_smoothCam >= g_smoothCamSize) {
				return g_getVariable(a_this, a_value, a_path);
			}
			auto* ui = RE::UI::GetSingleton();
			// A thread that holds the UI's lock is inside the game's menu work: already safe, and the menu lock would
			// come second there, the wrong order
			if (!ui || OwnedByThisThread(ui->processMessagesLock) || !ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME)) {
				return g_getVariable(a_this, a_value, a_path);
			}
			const RE::BSSpinLockGuard menuLock{ *g_menuLock };
			const RE::BSSpinLockGuard uiLock{ ui->processMessagesLock };
			if (const auto n = ++g_reads; Milestone(n)) {
				logger::info("[SmoothCamGameLoad] SmoothCam read the HUD during a loading screen, menus locked meanwhile ({} so far)"sv, n);
			}
			return g_getVariable(a_this, a_value, a_path);
		}
	}

	Result Install()
	{
		if (REL::Module::IsVR()) {
			return { Outcome::kNotNeeded, "SmoothCam has no VR build" };
		}
		g_smoothCam = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(L"SmoothCam.dll"));
		if (!g_smoothCam) {
			return { Outcome::kNotNeeded, "SmoothCam not installed" };
		}
		const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(g_smoothCam);
		g_smoothCamSize = reinterpret_cast<const IMAGE_NT_HEADERS64*>(g_smoothCam + dos->e_lfanew)->OptionalHeader.SizeOfImage;

		REL::Relocation<std::uintptr_t> vtable{ kMovieVtable, kMovieVtableAt };
		const auto                      slot = reinterpret_cast<const std::uintptr_t*>(vtable.address())[kGetVariableSlot];
		if (slot != kGetVariable.address() && InGame(slot)) {
			return { Outcome::kFailed, "GFxMovieRoot's GetVariable slot holds an unknown function, nothing patched" };
		}
		const bool chained = slot != kGetVariable.address();
		g_menuLock = reinterpret_cast<RE::BSSpinLock*>(kMenuLock.address());
		g_getVariable = reinterpret_cast<GetVariable_t>(slot);
		vtable.write_vfunc(kGetVariableSlot, GetVariable);
		return { Outcome::kActive,
			std::format("SmoothCam's HUD reads during loading screens take the menu locks{}", ChainNote(chained)) };
	}

	const bool kRegistered = Register({
		.key = "SmoothCamGameLoad",
		.oldDll = "SmoothCamGameLoadFix.dll",
		.install = Install,
	});
}
