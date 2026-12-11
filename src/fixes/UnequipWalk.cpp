// SkyrimSE.exe+0231AF8 (`mov rcx, [rbx]`, rbx = 0x8000000000000000), +0231AE5 (`mov rbx, [rdi+0x08]`), +0CC90CF
// (BSReadWriteLock::LockForRead under ExtraDataList::IsWorn) or +015F0D8 (in IsWorn) on 1.6.1170 (AE 16096), or a
// freeze spinning in that lock, after a visitor unequips an item inside InventoryChanges::VisitWornItems.
// Cause: VisitWornItems saves the next list node before calling its visitor. UnequipAll (AE 38899), UnequipItemSlot
// (AE 16114) and plugins such as Skyrim Outfit System SE Revived 0.6.0 (on every armor equip) unequip items inside
// that callback. If a mod removes another item during the unequip, the walk's next step reads freed memory.
// Fix: hook VisitWornItems to collect the worn entries first, then forward each entry still in entryList to the
// caller's visitor. The game's visitors that only read go straight to the game's walk. Concurrent removals on another
// thread are not covered.

#include "fix.h"
#include "hook.h"

namespace UnequipWalk
{
	namespace
	{
		constexpr REL::VariantID kVisitWornItems{ 15856, 16096, 0x1F5D90 };
		constexpr auto           kHead = "\x48\x89\x5C\x24\x10"sv;  // mov [rsp+10h], rbx (SE, AE and VR)

		// The vtables of the game's visitors that only read. The inventory menu runs them for every row (armor perks that
		// test worn keywords), and searching a big inventory again for each worn item takes seconds there.
		constexpr REL::VariantID kReaders[]{
			REL::VariantID(232779, 188607, 0x15BF638),  // CountObjectsWithKeywordFunctor
			REL::VariantID(232791, 188625, 0x15BF7A0),  // GetWornMaskVisitor
			REL::VariantID(232793, 188629, 0x15BF7F0),  // WornHasKeywordVisitor
			REL::VariantID(241892, 195854, 0x1617760),  // ShouldRunDefaultWornVisitor
			REL::VariantID(244421, 196995, 0),          // WarmthCalcFunc (not in Skyrim VR 1.4.15)
			REL::VariantID(261357, 207867, 0x16D63C0),  // UpdateArmorWornVisitor
			REL::VariantID(261408, 207908, 0x16D7A08),  // ArmorRatingVisitor
			REL::VariantID(261409, 207910, 0x16D7A40),  // GetClothingValueVisitor
		};
		std::uintptr_t g_readers[std::size(kReaders)]{};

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
			if (std::ranges::find(g_readers, *reinterpret_cast<const std::uintptr_t*>(a_visitor)) != std::end(g_readers)) {
				g_visitWornItems(a_changes, a_visitor);
				return;
			}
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
		std::ranges::transform(kReaders, g_readers, [](const auto& a_id) { return a_id.address(); });
		const bool hooked = EntryState(target, kHead) == Entry::kHooked;
		if (const auto why = HookEntry(target, kHead, &WalkThunk, g_visitWornItems); !why.empty()) {
			return { Outcome::kFailed, std::format("VisitWornItems: {}, nothing patched", why) };
		}
		return { Outcome::kActive, std::format("hooked VisitWornItems{}: a walk that can unequip collects the worn "
										   "entries first", ChainNote(hooked)) };
	}

	const bool kRegistered = Register({
		.key = "UnequipWalk",
		.install = Install,
		.trampoline = HookSize(kHead),
	});
}
