// SkyrimSE.exe+09A1DAC (`call [rax+0x158]` in HandlePolicy::GetHandleForObject, AE 53508) or +09A1DB2 on 1.6.1170,
// called from a plugin's PackHandle (po3_PapyrusExtender.dll+0130822 under OnProjectileHit) with a non-vtable RAX.
// Cause: the object handed to Papyrus has already been freed. Papyrus Extender queues its events (hits, projectile and
// magic hits, kills, magic effects applied, furniture, crafting and more) as SKSE tasks that store reference and form
// pointers without a reference count, so an object freed before the task drains is packed from freed memory.
// Fix: wrap HandlePolicy::GetHandleForObject (vtable slot 4, its only reference in the exe) and verify through MSVC
// RTTI that the object's vtable belongs to TESForm, BGSBaseAlias or ActiveEffect. Freed objects return EmptyHandle()
// and arrive in Papyrus unbound like a deleted reference, while a freed block already reused by a live object of a
// matching base class passes through as that new object.

#include "fix.h"

#include <rttidata.h>

namespace PackFreedObject
{
	namespace
	{
		using GetHandle_t = RE::VMHandle (*)(RE::BSScript::IObjectHandlePolicy*, RE::VMTypeID, const void*);
		GetHandle_t g_original = nullptr;

		enum Kind : std::uint8_t
		{
			kForm = 1 << 0,
			kAlias = 1 << 1,
			kEffect = 1 << 2,
			kNoRtti = 1 << 3,  // inside a loaded module without readable RTTI (/GR-): let it through
		};

		constexpr std::uint8_t ExpectedKind(RE::VMTypeID a_type)
		{
			if (a_type < RE::BGSBaseAlias::VMTYPEID) {
				return kForm;
			}
			if (a_type <= RE::BGSLocAlias::VMTYPEID) {
				return kAlias;
			}
			return a_type == RE::ActiveEffect::VMTYPEID ? kEffect : 0;
		}

		int OnFault(DWORD a_code)
		{
			return a_code == EXCEPTION_ACCESS_VIOLATION || a_code == EXCEPTION_IN_PAGE_ERROR ?
			           EXCEPTION_EXECUTE_HANDLER :
			           EXCEPTION_CONTINUE_SEARCH;
		}

		std::uintptr_t ReadQword(const void* a_at)
		{
			__try {
				return *static_cast<const volatile std::uintptr_t*>(a_at);
			} __except (OnFault(GetExceptionCode())) {
				return 0;
			}
		}

		std::uintptr_t ModuleOf(std::uintptr_t a_at)
		{
			void* base = nullptr;
			return reinterpret_cast<std::uintptr_t>(RtlPcToFileHeader(reinterpret_cast<void*>(a_at), &base));
		}

		std::uint8_t ClassifySeh(std::uintptr_t a_vtable, std::uintptr_t a_module)
		{
			__try {
				const auto* col = *reinterpret_cast<const _RTTICompleteObjectLocator* const*>(a_vtable - sizeof(void*));
				if (!col || col->signature != COL_SIG_REV1 ||
					reinterpret_cast<std::uintptr_t>(col) - static_cast<std::uint32_t>(col->pSelf) != a_module) {
					return kNoRtti;
				}
				const auto*  chd = COL_PCHD_IB(*col, a_module);
				const auto*  bases = CHD_PBCA_IB(*chd, a_module)->arrayOfBaseClassDescriptors;
				std::uint8_t kinds = 0;
				for (unsigned long i = 0; i < chd->numBaseClasses && i < 64; ++i) {
					const char*            name = BCD_PTD_IB(*CHD_PBCD_IB(bases[i], a_module), a_module)->name;
					const std::string_view n{ name, strnlen(name, 64) };
					if (n == ".?AVTESForm@@"sv || n == ".?AVTESForm@RE@@"sv) {
						kinds |= kForm;
					} else if (n == ".?AVBGSBaseAlias@@"sv || n == ".?AVBGSBaseAlias@RE@@"sv) {
						kinds |= kAlias;
					} else if (n == ".?AVActiveEffect@@"sv || n == ".?AVActiveEffect@RE@@"sv) {
						kinds |= kEffect;
					}
				}
				return kinds;
			} __except (OnFault(GetExceptionCode())) {
				return kNoRtti;
			}
		}

		// Direct-mapped lock-free cache: each atomic word packs (kinds << 56) | vtable (user-mode addresses use 48 bits).
		constexpr int                                   kSlotBits = 12;
		constexpr std::size_t                           kSlots = std::size_t{ 1 } << kSlotBits;
		constexpr std::uint64_t                         kAddressMask = (std::uint64_t{ 1 } << 56) - 1;
		std::array<std::atomic<std::uint64_t>, kSlots> g_checked{};

		std::uint8_t Classify(std::uintptr_t a_vtable)
		{
			auto& slot = g_checked[(a_vtable * 0x9E3779B97F4A7C15ULL) >> (64 - kSlotBits)];
			if (const auto hit = slot.load(std::memory_order_relaxed); (hit & kAddressMask) == a_vtable) {
				return static_cast<std::uint8_t>(hit >> 56);
			}
			const auto module = ModuleOf(a_vtable);
			if (!module) {
				return 0;  // outside every loaded module: heap or invalid pointer, never cached
			}
			const auto kinds = ClassifySeh(a_vtable, module);
			slot.store(a_vtable | (std::uint64_t{ kinds } << 56), std::memory_order_relaxed);
			return kinds;
		}

		std::atomic<std::uint64_t> g_rejected{ 0 };

		void LogRejected(RE::VMTypeID a_type, std::uintptr_t a_vtable, std::uintptr_t a_caller)
		{
			const auto n = ++g_rejected;
			if (!Milestone(n)) {
				return;
			}
			std::string where = std::format("0x{:X}", a_caller);
			if (const auto module = ModuleOf(a_caller)) {
				char path[MAX_PATH]{};
				if (GetModuleFileNameA(reinterpret_cast<HMODULE>(module), path, MAX_PATH)) {
					where = std::format("{}+{:X}", std::filesystem::path(path).filename().string(), a_caller - module);
				}
			}
			logger::info("[PackFreedObject] an object of type 0x{:X} handed to Papyrus from {} had been freed "
						 "(first qword 0x{:X}): it arrives with nothing bound ({} so far)"sv,
				a_type, where, a_vtable, n);
		}

		RE::VMHandle GetHandleThunk(RE::BSScript::IObjectHandlePolicy* a_this, RE::VMTypeID a_type, const void* a_object)
		{
			if (const auto wanted = ExpectedKind(a_type); a_object && wanted) {
				const auto vtable = ReadQword(a_object);
				const auto kinds = vtable ? Classify(vtable) : 0;
				if (!(kinds & (wanted | kNoRtti))) {
					LogRejected(a_type, vtable, reinterpret_cast<std::uintptr_t>(_ReturnAddress()));
					return a_this->EmptyHandle();
				}
			}
			return g_original(a_this, a_type, a_object);
		}
	}

	Result Install()
	{
		REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE_SkyrimScript__HandlePolicy[0] };
		g_original = reinterpret_cast<GetHandle_t>(vtbl.write_vfunc(4, GetHandleThunk));
		return { Outcome::kActive,
			"HandlePolicy::GetHandleForObject checks that the object is still one before Papyrus gets it" };
	}

	const bool kRegistered = Register({
		.key = "PackFreedObject",
		.install = Install,
	});
}
