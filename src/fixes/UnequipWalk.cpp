// SkyrimSE.exe+0231AF8 (`mov rcx, [rbx]`, rbx = 0x8000000000000000), +0231AE5 (`mov rbx, [rdi+0x08]`), +0CC90CF
// (BSReadWriteLock::LockForRead under ExtraDataList::IsWorn) or +015F0D8 (in IsWorn) on 1.6.1170 (AE 16096), or a
// freeze spinning in that lock, after a visitor unequips an item inside InventoryChanges::VisitWornItems.
// Cause: VisitWornItems saves the next list node before calling its visitor. UnequipAll (AE 38899), UnequipItemSlot
// (AE 16114) and plugins such as Skyrim Outfit System SE Revived 0.6.0 (on every armor equip) unequip items inside
// that callback. If a mod removes another item during the unequip, the walk's next step reads freed memory.
// Fix: hook VisitWornItems to collect the worn entries first, then forward each entry still in entryList to the
// caller's visitor. When another plugin already hooks the entry, fall back to patching the calls in UnequipAll and
// UnequipItemSlot. Concurrent removals on another thread are not covered.

#include "fix.h"
#include "hook.h"

namespace UnequipWalk
{
	namespace
	{
		struct Caller
		{
			REL::RelocationID id;
			std::size_t       span;  // at least the caller's size
			std::string_view  name;
		};
		constexpr Caller kCallers[] = {
			{ REL::RelocationID(37943, 38899), 0xE0, "UnequipAll"sv },
			{ REL::RelocationID(15874, 16114), 0x40, "UnequipItemSlot"sv },
		};
		constexpr REL::RelocationID kVisitWornItems{ 15856, 16096 };
		constexpr auto              kHead = "\x48\x89\x5C\x24\x10"sv;  // mov [rsp+10h], rbx (SE and AE)

		using Visitor = RE::InventoryChanges::IItemChangeVisitor;
		using Walk_t = void (*)(RE::InventoryChanges*, Visitor*);
		Walk_t g_visitWornItems = nullptr;  // the game's walk: through the stub when the entry is hooked

		std::atomic<std::uint64_t> g_skipped{ 0 };

		struct Collector : Visitor
		{
			RE::BSContainer::ForEachResult Visit(RE::InventoryEntryData* a_entry) override
			{
				entries.push_back(a_entry);
				return RE::BSContainer::ForEachResult::kContinue;
			}

			std::vector<RE::InventoryEntryData*> entries;
		};

		void WalkThunk(RE::InventoryChanges* a_changes, Visitor* a_visitor)
		{
			Collector worn;
			g_visitWornItems(a_changes, &worn);
			for (auto* entry : worn.entries) {
				auto* list = a_changes->entryList;
				if (!list || std::ranges::find(*list, entry) == list->end()) {
					if (const auto n = ++g_skipped; Milestone(n)) {
						const auto* owner = a_changes->owner;
						logger::info("[UnequipWalk] skipped a removed entry on {:08X} ({} so far)"sv,
							owner ? owner->GetFormID() : 0, n);
					}
					continue;
				}
				if (a_visitor->Visit(entry) != RE::BSContainer::ForEachResult::kContinue) {
					break;
				}
			}
		}

		Result PatchCallers(std::uintptr_t a_target)
		{
			g_visitWornItems = reinterpret_cast<Walk_t>(a_target);
			std::string patched;
			std::size_t count = 0;
			for (const auto& caller : kCallers) {
				const auto call = FindCall(caller.id.address(), caller.span, a_target);
				if (!call.site) {
					logger::error("[UnequipWalk] failed: {} stays unpatched ({})"sv, caller.name, call.Why());
					continue;
				}
				SKSE::GetTrampoline().write_call<5>(call.site, WalkThunk);
				patched += std::format("{}{} (+0x{:X})", patched.empty() ? "" : ", ", caller.name,
					call.site - caller.id.address());
				++count;
			}
			if (count == 0) {
				return { Outcome::kFailed, "VisitWornItems' first bytes differ and no call to it found as expected, nothing patched" };
			}
			return { Outcome::kActive, std::format("VisitWornItems' first bytes differ (another plugin hooked it?): "
				"patched only its {} in {}", count == 1 ? "call" : "calls", patched) };
		}
	}

	Result Install()
	{
		const auto target = kVisitWornItems.address();
		if (Bytes(target, kHead.size()) != kHead) {
			return PatchCallers(target);
		}
		if (const auto why = HookEntry(target, kHead, &WalkThunk, g_visitWornItems); !why.empty()) {
			return { Outcome::kFailed, std::format("VisitWornItems: {}, nothing patched", why) };
		}
		return { Outcome::kActive, "hooked VisitWornItems: every caller's walk collects the worn entries first" };
	}

	const bool kRegistered = Register({
		.key = "UnequipWalk",
		.install = Install,
		// HookEntry, or a write_call<5> per caller when the entry is not the game's
		.trampoline = std::max(HookSize(kHead), std::size(kCallers) * kAbsJumpSize),
	});
}
