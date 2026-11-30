// SkyrimSE+070A2EE (1.6.1170, AE 39736), `call [rax+0x28]` reading 0x28 (rax = 0) on an AI job thread. An NPC on a
// sandbox package attempts to start a random conversation with another NPC; both actors are among the objects.
// Cause: the random-scene check calls the range test of the asker's sandbox area through HighProcessData+0x28, a raw
// pointer to the running sandbox's area object. A sandbox "near linked reference" stores its reference by handle.
// When that reference is deleted while the package remains active, the next visitor over the NPC's package (a 3D load,
// MoveToPackageLocation) finds the area invalid, resolves a new one and frees the old object without clearing
// HighProcessData+0x28. The next random-scene check then calls through freed memory.
// Fix: before the check runs, clear the asker's pointer when the object's vtable is not one of the three sandbox area
// classes. The check then uses its distance test, and the next sandbox update stores the current area again. AE calls
// the check from two sites, SE from one (its AI step calls the conversation check instead of inlining it). Install
// locates each call by its target inside its caller; if another plugin altered that site, that caller stays unpatched.
// A freed block reused by another live area still passes the vtable check: the check tests against that other area
// without crashing.

#include "fix.h"

namespace SandboxLocation
{
	namespace
	{
		struct Caller
		{
			REL::RelocationID id;
			std::size_t       span;  // at least the caller's size
			std::string_view  name;
			bool              aeOnly;
		};
		constexpr Caller kCallers[] = {
			{ REL::RelocationID(38337, 39316), 0x140, "conversation check"sv, false },
			// AE inlines the conversation check here; SE's 38606 calls 38337, so the patch above covers it
			{ REL::RelocationID(0, 39637), 0x2210, "package step"sv, true },
		};
		// AE: (asker, one target handle), called once per target. SE: (the target handle array, asker), loops internally.
		constexpr REL::RelocationID kRandomScene{ 38668, 39736 };
		constexpr std::ptrdiff_t    kAreaField = 0x28;  // HighProcessData: the running sandbox's area object

		using RandomSceneAE_t = std::uint32_t (*)(RE::Actor**, void*);
		using RandomSceneSE_t = std::uint32_t (*)(void*, RE::Actor**);
		std::uintptr_t g_randomScene = 0;
		std::uintptr_t g_areaVtables[3] = {};

		std::atomic<std::uint64_t> g_dropped{ 0 };

		// Separate non-inlined helper: SEH __try cannot share a function with C++ unwinding under /EHsc, and the freed
		// object's page may already be unmapped.
		__declspec(noinline) std::uintptr_t ReadVtable(const void* a_object)
		{
			__try {
				return *static_cast<const volatile std::uintptr_t*>(a_object);
			} __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ||
						GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR ?
							EXCEPTION_EXECUTE_HANDLER :
							EXCEPTION_CONTINUE_SEARCH) {
				return 0;
			}
		}

		void DropFreedArea(RE::Actor** a_asker)
		{
			auto* actor = a_asker ? *a_asker : nullptr;
			auto* process = actor ? actor->GetActorRuntimeData().currentProcess : nullptr;
			auto* high = process ? process->high : nullptr;
			if (!high) {
				return;
			}
			auto& field = *reinterpret_cast<void**>(reinterpret_cast<std::uint8_t*>(high) + kAreaField);
			void* area = field;
			if (!area) {
				return;
			}
			const auto vtable = ReadVtable(area);
			if (std::ranges::find(g_areaVtables, vtable) != std::end(g_areaVtables)) {
				return;
			}

			field = nullptr;
			if (const auto n = ++g_dropped; Milestone(n)) {
				logger::info("[SandboxLocation] cleared a freed sandbox area of {:08X} (vtable 0x{:X}): "
							 "distance test instead ({} so far)"sv,
					actor->GetFormID(), vtable, n);
			}
		}

		std::uint32_t RandomSceneThunkAE(RE::Actor** a_asker, void* a_targetHandle)
		{
			DropFreedArea(a_asker);
			return reinterpret_cast<RandomSceneAE_t>(g_randomScene)(a_asker, a_targetHandle);
		}

		std::uint32_t RandomSceneThunkSE(void* a_targetHandles, RE::Actor** a_asker)
		{
			DropFreedArea(a_asker);
			return reinterpret_cast<RandomSceneSE_t>(g_randomScene)(a_targetHandles, a_asker);
		}
	}

	Result Install()
	{
		g_areaVtables[0] = RE::VTABLE_BGSAIWorldLocationRefRadius[0].address();
		g_areaVtables[1] = RE::VTABLE_BGSAIWorldLocationPointRadius[0].address();
		g_areaVtables[2] = RE::VTABLE_BGSAIWorldLocationInteriorCell[0].address();

		const auto target = kRandomScene.address();
		std::uintptr_t sites[std::size(kCallers)] = {};
		for (std::size_t i = 0; i < std::size(kCallers); ++i) {
			const auto& caller = kCallers[i];
			if (caller.aeOnly && !REL::Module::IsAE()) {
				continue;
			}
			const auto call = FindCall(caller.id.address(), caller.span, target);
			sites[i] = call.site;
			if (!call.site) {
				logger::error("[SandboxLocation] failed: the {} stays unpatched ({})"sv, caller.name, call.Why());
			}
		}
		if (std::ranges::all_of(sites, [](std::uintptr_t a_site) { return a_site == 0; })) {
			return { Outcome::kFailed, "no call of the random-scene check as expected, nothing patched" };
		}

		g_randomScene = target;
		const auto thunk = REL::Module::IsAE() ? reinterpret_cast<std::uintptr_t>(&RandomSceneThunkAE) :
		                                         reinterpret_cast<std::uintptr_t>(&RandomSceneThunkSE);
		std::string patched;
		std::size_t patchedCount = 0;
		for (std::size_t i = 0; i < std::size(kCallers); ++i) {
			if (sites[i]) {
				SKSE::GetTrampoline().write_call<5>(sites[i], thunk);
				patched += std::format("{}{} (+0x{:X})", patched.empty() ? "" : ", ", kCallers[i].name,
					sites[i] - kCallers[i].id.address());
				++patchedCount;
			}
		}
		return { Outcome::kActive,
			std::format("patched the random-scene check's {} in the {}", patchedCount == 1 ? "call" : "calls",
				patched) };
	}

	const bool kRegistered = Register({
		.key = "SandboxLocation",
		.oldDll = "SandboxLocationCrashFix.dll",
		.install = Install,
		.trampoline = std::size(kCallers) * kAbsJumpSize,  // a write_call<5> per caller
	});
}
