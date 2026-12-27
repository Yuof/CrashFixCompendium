// Exception 0xC0000374 (heap corruption) on 1.6.1170 below SkyrimSE.exe+011BDC1 <- +022844B <- +022ABB3
// (InventoryChanges::RemoveItem, AE 16059, recursively), or a TBB free-list spin hang in EngineFixes.dll when a script
// removes an equipped bound weapon carrying extra data.
// Cause: RemoveItem calls ActorEquipManager::UnequipObject (AE 38901) on a worn stack while retaining its ExtraDataList*
// pointer. Unequipping a weapon with kBoundWeapon already invokes Actor::RemoveItem (AE 38920) and frees that
// ExtraDataList, yet UnequipObject still returns false whenever the list held extras beyond ExtraWorn (such as tempering
// health, poison or a unique ID). RemoveItem then recurses with the freed ExtraDataList*, observes GetCount() == 0, and
// deletes the 0x20-byte block a second time.
// Fix: redirect RemoveItem's call to UnequipObject and verify by pointer identity whether the ExtraDataList remains in the
// actor's InventoryChanges afterward, returning true when unequipping (or an unequip hook) already removed it.

#include "fix.h"
#include "hook.h"

namespace RemoveWornItem
{
	namespace
	{
		constexpr REL::VariantID kRemoveItem{ 15821, 16059, 0x1EC200 };     // InventoryChanges::RemoveItem
		constexpr REL::VariantID kUnequipObject{ 37945, 38901, 0x6411A0 };  // ActorEquipManager::UnequipObject
		constexpr std::size_t    kSpan = 0x3153;                            // RemoveItem's size on AE, the smallest

		// Returns whether the unequip freed a_extra
		using Unequip_t = bool (*)(RE::ActorEquipManager*, RE::Actor*, RE::TESBoundObject*, RE::ExtraDataList*,
			std::uint32_t, const RE::BGSEquipSlot*, bool, bool, bool, bool, const RE::BGSEquipSlot*);
		Unequip_t g_unequip = nullptr;  // what the call reached before

		std::atomic<std::uint64_t> g_gone{ 0 };

		// Compares addresses only: a_extra may be freed
		bool HasList(RE::Actor* a_actor, const RE::TESBoundObject* a_object, const RE::ExtraDataList* a_extra)
		{
			const auto* changes = a_actor->GetInventoryChanges(true);
			if (!changes || !changes->entryList) {
				return false;
			}
			for (const auto* entry : *changes->entryList) {
				if (entry && entry->object == a_object && entry->extraLists &&
					std::ranges::find(*entry->extraLists, a_extra) != entry->extraLists->end()) {
					return true;
				}
			}
			return false;
		}

		bool UnequipThunk(RE::ActorEquipManager* a_manager, RE::Actor* a_actor, RE::TESBoundObject* a_object,
			RE::ExtraDataList* a_extra, std::uint32_t a_count, const RE::BGSEquipSlot* a_slot, bool a_queue, bool a_force,
			bool a_sounds, bool a_now, const RE::BGSEquipSlot* a_replace)
		{
			const bool freed = g_unequip(a_manager, a_actor, a_object, a_extra, a_count, a_slot, a_queue, a_force,
				a_sounds, a_now, a_replace);
			if (freed || !a_extra || HasList(a_actor, a_object, a_extra)) {
				return freed;
			}
			if (const auto n = ++g_gone; Milestone(n)) {
				logger::info("[RemoveWornItem] {:08X} was removed from {:08X} while it was unequipped ({} so far)"sv,
					a_object->GetFormID(), a_actor->GetFormID(), n);
			}
			return true;
		}
	}

	Result Install()
	{
		const auto start = kRemoveItem.address();
		const auto at = REL::Relocate<std::size_t>(0x2805, 0x27E7, 0x283A);
		const auto call = FindCallOrHook(start, kSpan, kUnequipObject.address(), at);
		if (!call.site) {
			return { Outcome::kFailed, std::format("{}, nothing patched", call.Why()) };
		}
		const bool hooked = Redirected(call.site);
		g_unequip = reinterpret_cast<Unequip_t>(SKSE::GetTrampoline().write_call<5>(call.site, UnequipThunk));
		return { Outcome::kActive, std::format("patched RemoveItem's UnequipObject call (+0x{:X}){}: prevents double-freeing "
											   "an ExtraDataList removed during unequip", call.site - start, ChainNote(hooked)) };
	}

	const bool kRegistered = Register({
		.key = "RemoveWornItem",
		.install = Install,
		.trampoline = kAbsJumpSize,  // the call's write_call<5>
	});
}
