// SkyrimSE.exe+0231AF8 (`mov rcx, [rbx]`, rbx = 0x8000000000000000), +0231AE5 (`mov rbx, [rdi+0x08]`), +0CC90CF
// (BSReadWriteLock::LockForRead under ExtraDataList::IsWorn) or +015F0D8 (in IsWorn) on 1.6.1170 (AE 16096), or a
// freeze spinning in that lock, after a visitor unequips an item inside InventoryChanges::VisitWornItems.
// Cause: VisitWornItems saves the next list node before calling its visitor. UnequipAll (AE 38899), UnequipItemSlot
// (AE 16114) and plugins such as Skyrim Outfit System SE Revived 0.6.0 (on every armor equip) unequip items inside
// that callback. If a mod removes another item during the unequip, the walk's next step reads freed memory.
// Fix: hook VisitWornItems to collect the worn entries first, then forward each entry still in entryList to the
// caller's visitor. Concurrent removals on another thread are not covered.

#include "fix.h"
#include "hook.h"

namespace UnequipWalk
{
	namespace
	{
		constexpr REL::RelocationID kVisitWornItems{ 15856, 16096 };
		constexpr auto              kHead = "\x48\x89\x5C\x24\x10"sv;  // mov [rsp+10h], rbx (SE and AE)

		using Visitor = RE::InventoryChanges::IItemChangeVisitor;
		using Walk_t = void (*)(RE::InventoryChanges*, Visitor*);
		Walk_t g_visitWornItems = nullptr;  // the game's walk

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
		const bool hooked = EntryState(target, kHead) == Entry::kHooked;
		if (const auto why = HookEntry(target, kHead, &WalkThunk, g_visitWornItems); !why.empty()) {
			return { Outcome::kFailed, std::format("VisitWornItems: {}, nothing patched", why) };
		}
		return { Outcome::kActive, std::format("hooked VisitWornItems{}: every caller's walk collects the worn entries "
										   "first", ChainNote(hooked)) };
	}

	const bool kRegistered = Register({
		.key = "UnequipWalk",
		.install = Install,
		.trampoline = HookSize(kHead),
	});
}
