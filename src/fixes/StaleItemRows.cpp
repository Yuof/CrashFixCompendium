// SkyrimSE.exe+017933D (`call [rax+0x08]`, AE 12329) or a call into the heap above SkyrimSE.exe+015502D (AE 11592) on
// 1.6.1170, with Inventory3DManager and an item menu on the stack.
// Cause: rows in InventoryMenu, ContainerMenu, BarterMenu and GiftMenu copy the owner's InventoryEntryData and keep
// its live ExtraDataList pointers. Menu actions mark the rows invalid before changing an inventory, whereas outside
// changes (an unequip, a drop or RemoveAllItems) leave them live. When an unequip frees a list, hover previews, item
// cards and transfers read or double-free that memory.
// Fix: before each ProcessMessage and AdvanceMovie, compare each row's list pointers against its owner's current
// inventory without dereferencing them. Stale rows trigger ItemList::Update, which marks the list invalid at once and
// queues a refresh (or closes GiftMenu if its giver vanished). Install checks vtable slots 4 and 5 of all four menus
// and patches nothing if any slot holds unexpected game code.
// Barter vendor rows come from a temporary merchant merge and are skipped, while a dead actor's dropped-weapon rows
// pass as long as ExtraDroppedItemList holds that object.

#include "fix.h"
#include "hook.h"
#include "stale_rows.h"

namespace StaleItemRows
{
	namespace
	{
		constexpr REL::RelocationID kAdvanceMovie{ 80284, 82307 };  // IMenu::AdvanceMovie, slot 5 of all four menus

		using ProcessMessage_t = RE::UI_MESSAGE_RESULTS (*)(RE::IMenu*, RE::UIMessage&);
		using AdvanceMovie_t = void (*)(RE::IMenu*, float, std::uint32_t);

		StaleRows::LoopGuard                 g_guard;
		std::unordered_set<const RE::IMenu*> g_stopped;  // menus the guard stopped, logged once each
		std::atomic<std::uint64_t>           g_detections{ 0 };

		StaleRows::LiveLists LiveListsOf(RE::TESObjectREFR* a_owner)
		{
			StaleRows::LiveLists live;
			const auto*          changes = a_owner ? a_owner->GetInventoryChanges(true) : nullptr;
			if (!changes || !changes->entryList) {
				return live;
			}
			for (const auto* entry : *changes->entryList) {
				if (entry && entry->extraLists) {
					for (const auto* list : *entry->extraLists) {
						if (list) {
							live.emplace(list, entry->object);
						}
					}
				}
			}
			return live;
		}

		StaleRows::DroppedRows DroppedOf(RE::TESObjectREFR* a_owner, bool a_inContainer)
		{
			if (!a_inContainer || !a_owner || !a_owner->IsDead(false)) {
				return {};
			}
			std::vector<StaleRows::DroppedRef> refs;
			if (auto* extra = a_owner->extraList.GetByType<RE::ExtraDroppedItemList>()) {
				for (const auto& handle : extra->droppedItemList) {
					if (const auto ref = handle.get()) {
						refs.push_back({ ref->GetBaseObject(), ref->IsDisabled() || ref->IsDeleted() });
					}
				}
			}
			return StaleRows::CountDropped(true, refs);
		}

		struct Owner
		{
			RE::RefHandle                    handle;
			RE::NiPointer<RE::TESObjectREFR> ref;
			StaleRows::LiveLists             lists;
			StaleRows::DroppedRows           dropped;
		};

		void Check(RE::IMenu* a_menu, RE::ItemList* a_list, std::string_view a_name)
		{
			if (!a_list || a_list->updatePending) {
				return;
			}
			const bool isContainer = a_name == RE::ContainerMenu::MENU_NAME;
			const bool isBarter = a_name == RE::BarterMenu::MENU_NAME;
			const bool isGift = a_name == RE::GiftMenu::MENU_NAME;

			auto*      player = RE::PlayerCharacter::GetSingleton();
			const auto playerHandle = player->GetHandle().native_handle();

			std::vector<Owner>          owners;
			std::vector<StaleRows::Key> stale;
			std::vector<const void*>    rowLists;
			std::size_t                 staleRows = 0;
			for (const auto* item : a_list->items) {
				const auto* row = item ? item->data.objDesc : nullptr;
				if (!row || !row->extraLists || (isBarter && item->data.owner != playerHandle)) {
					continue;
				}
				rowLists.clear();
				for (const auto* list : *row->extraLists) {
					rowLists.push_back(list);
				}
				auto owner = std::ranges::find(owners, item->data.owner, &Owner::handle);
				if (owner == owners.end()) {
					auto ref = RE::TESObjectREFR::LookupByHandle(item->data.owner);
					auto lists = LiveListsOf(ref.get());
					auto dropped = DroppedOf(ref.get(), isContainer);
					owner = owners.insert(owners.end(),
						{ item->data.owner, std::move(ref), std::move(lists), std::move(dropped) });
				}
				if (StaleRows::RowIsLive(row->object, rowLists, owner->lists) ||
					(rowLists.size() == 1 && StaleRows::TakeDroppedRow(owner->dropped, row->object))) {
					continue;
				}
				++staleRows;
				if (const StaleRows::Key key{ item->data.owner, row->object };
					std::ranges::find(stale, key) == stale.end()) {
					stale.push_back(key);
				}
			}

			if (!g_guard.MayAct(a_menu, stale)) {
				if (!stale.empty() && g_stopped.insert(a_menu).second) {
					logger::warn("[StaleItemRows] {}: the same rows are stale again right after a refresh, stopped "
								 "checking this menu until it closes"sv,
						a_name);
				}
				return;
			}
			if (stale.empty()) {
				return;
			}

			const auto refOf = [&](RE::RefHandle a_handle) {
				return std::ranges::find(owners, a_handle, &Owner::handle)->ref.get();
			};
			const bool ownerGone = std::ranges::any_of(stale, [&](const auto& a_key) { return !refOf(a_key.owner); });
			if (ownerGone && isGift) {
				// Sets updatePending at once (GiftMenu ignores a player refresh) until kHide lands
				a_list->Update(player);
				RE::UIMessageQueue::GetSingleton()->AddMessage(a_name, RE::UI_MESSAGE_TYPE::kHide, nullptr);
				logger::info("[StaleItemRows] {}: the owner of stale rows is gone, closed the menu"sv, a_name);
				return;
			}

			for (const auto& key : stale) {
				auto* owner = refOf(key.owner);
				RE::SendUIMessage::SendInventoryUpdateMessage(owner ? owner : player,
					static_cast<const RE::TESBoundObject*>(key.object));
			}
			auto* firstOwner = refOf(stale[0].owner);
			a_list->Update(firstOwner ? firstOwner : player);

			if (const auto n = ++g_detections; Milestone(n)) {
				const auto* first = static_cast<const RE::TESBoundObject*>(stale[0].object);
				logger::info("[StaleItemRows] stale rows in {}: {} row(s), first {} ({:08X}) of {:08X}, refreshed "
							 "({} so far)"sv,
					a_name, staleRows, first->GetName(), first->GetFormID(),
					firstOwner ? firstOwner->GetFormID() : 0, n);
			}
		}

		template <class Menu>
		struct Hooks
		{
			static inline ProcessMessage_t originalProcess = nullptr;
			static inline AdvanceMovie_t   originalAdvance = nullptr;

			static void Run(RE::IMenu* a_menu)
			{
				Check(a_menu, static_cast<Menu*>(a_menu)->GetRuntimeData().itemList, Menu::MENU_NAME);
			}

			static RE::UI_MESSAGE_RESULTS ProcessMessage(RE::IMenu* a_menu, RE::UIMessage& a_message)
			{
				const auto step = StaleRows::ForMessage(std::to_underlying(a_message.type.get()));
				if (step.forget) {
					g_guard.Reset(a_menu);
					g_stopped.erase(a_menu);
				}
				if (step.check) {
					Run(a_menu);
				}
				return originalProcess(a_menu, a_message);
			}

			static void AdvanceMovie(RE::IMenu* a_menu, float a_interval, std::uint32_t a_currentTime)
			{
				Run(a_menu);
				originalAdvance(a_menu, a_interval, a_currentTime);
			}

			static std::string CheckSlots(std::uint64_t a_seId, std::uint64_t a_aeId)
			{
				if (!SlotIs(Menu::VTABLE[0], 4, REL::RelocationID{ a_seId, a_aeId })) {
					return std::format("{} slot 4 holds an unknown function, nothing patched", Menu::MENU_NAME);
				}
				if (!SlotIs(Menu::VTABLE[0], 5, kAdvanceMovie)) {
					return std::format("{} slot 5 holds an unknown function, nothing patched", Menu::MENU_NAME);
				}
				return {};
			}

			static void Install()
			{
				REL::Relocation<std::uintptr_t> vtbl{ Menu::VTABLE[0] };
				originalProcess = reinterpret_cast<ProcessMessage_t>(vtbl.write_vfunc(4, ProcessMessage));
				originalAdvance = reinterpret_cast<AdvanceMovie_t>(vtbl.write_vfunc(5, AdvanceMovie));
			}
		};
	}

	Result Install()
	{
		const std::string errors[]{
			Hooks<RE::InventoryMenu>::CheckSlots(50969, 51848),
			Hooks<RE::ContainerMenu>::CheckSlots(50197, 51126),
			Hooks<RE::BarterMenu>::CheckSlots(50001, 50945),
			Hooks<RE::GiftMenu>::CheckSlots(50670, 51565),
		};
		for (const auto& error : errors) {
			if (!error.empty()) {
				return { Outcome::kFailed, error };
			}
		}

		Hooks<RE::InventoryMenu>::Install();
		Hooks<RE::ContainerMenu>::Install();
		Hooks<RE::BarterMenu>::Install();
		Hooks<RE::GiftMenu>::Install();
		return { Outcome::kActive, "hooked ProcessMessage and AdvanceMovie of 4 item menus" };
	}

	const bool kRegistered = Register({
		.key = "StaleItemRows",
		.install = Install,
	});
}
