// SkyrimSE+0231AF8 (`mov rcx, [rbx]`, rbx = 0x8000000000000000) or +0231AE5 (`mov rbx, [rdi+0x08]`) on 1.6.1170
// (AE 16096): InventoryChanges::VisitWornItems reads a freed list node under UnequipAll or UnequipItemSlot.
// Cause: UnequipAll (AE 38899) and UnequipItemSlot (AE 16114) unequip items inside VisitWornItems. The walk saves the
// next node before calling the visitor. A mod that removes another item during that unequip frees that saved node.
// Fix: redirect both VisitWornItems calls to collect the worn entries first, then pass each entry still in entryList
// to the game's visitor. Install locates each call by its target inside its caller and leaves altered sites unpatched.
// If a freed entry's block is reused for a new entry on the same list before its turn, the visitor receives that live
// entry without crashing.

#include "fix.h"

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

		using Visitor = RE::InventoryChanges::IItemChangeVisitor;
		using Walk_t = void (*)(RE::InventoryChanges*, Visitor*);
		Walk_t g_visitWornItems = nullptr;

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
	}

	Result Install()
	{
		const auto target = kVisitWornItems.address();
		g_visitWornItems = reinterpret_cast<Walk_t>(target);

		std::string patched;
		std::size_t count = 0;
		for (const auto& caller : kCallers) {
			const auto call = FindCall(caller.id.address(), caller.span, target);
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
			return { Outcome::kFailed, "no VisitWornItems call found as expected, nothing patched" };
		}
		return { Outcome::kActive,
			std::format("patched VisitWornItems {} in {}", count == 1 ? "call" : "calls", patched) };
	}

	const bool kRegistered = Register({
		.key = "UnequipWalk",
		.install = Install,
		.trampoline = std::size(kCallers) * kAbsJumpSize,  // a write_call<5> per caller
	});
}
