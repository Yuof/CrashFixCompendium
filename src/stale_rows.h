#pragma once

// A menu row copies an InventoryEntryData with its own list nodes while keeping the owner's live ExtraDataList
// pointers. If the owner's inventory frees one of those lists while the menu is open, reading through the row's
// pointer reads freed memory. Rows are checked by pointer identity against the owner's current inventory lists,
// without dereferencing any row list. No game types appear here so offline tests run standalone.

#include <algorithm>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace StaleRows
{
	// Live ExtraDataList* -> owning TESBoundObject* in the inventory now
	using LiveLists = std::unordered_map<const void*, const void*>;

	inline bool RowIsLive(const void* a_object, std::span<const void* const> a_rowLists, const LiveLists& a_live)
	{
		return std::ranges::all_of(a_rowLists, [&](const void* a_list) {
			if (!a_list) {
				return true;
			}
			const auto it = a_live.find(a_list);
			return it != a_live.end() && it->second == a_object;
		});
	}

	// ContainerMenu adds a row for each weapon or shield a dead actor dropped, with a row-owned ExtraDataList that is
	// in no inventory. One single-list row passes per live dropped reference of the same base object.
	using DroppedRows = std::unordered_map<const void*, int>;

	struct DroppedRef
	{
		const void* object;
		bool        gone;  // disabled or deleted
	};

	inline DroppedRows CountDropped(bool a_ownerDead, std::span<const DroppedRef> a_refs)
	{
		DroppedRows dropped;
		if (a_ownerDead) {
			for (const auto& ref : a_refs) {
				if (ref.object && !ref.gone) {
					++dropped[ref.object];
				}
			}
		}
		return dropped;
	}

	inline bool TakeDroppedRow(DroppedRows& a_dropped, const void* a_object)
	{
		const auto it = a_dropped.find(a_object);
		if (it == a_dropped.end() || it->second == 0) {
			return false;
		}
		--it->second;
		return true;
	}

	// RE::UI_MESSAGE_TYPE values
	inline constexpr std::uint32_t kShow = 1;
	inline constexpr std::uint32_t kHide = 3;
	inline constexpr std::uint32_t kForceHide = 4;

	struct MessageStep
	{
		bool forget;
		bool check;
	};

	// kShow starts fresh in case a new menu reuses a closed menu's address. Closing messages clear state without checking.
	constexpr MessageStep ForMessage(std::uint32_t a_type)
	{
		if (a_type == kHide || a_type == kForceHide) {
			return { true, false };
		}
		return { a_type == kShow, true };
	}

	struct Key
	{
		std::uint32_t owner;
		const void*   object;

		bool operator==(const Key&) const = default;
	};

	// If the same (owner, object) comes back stale on the very next check after a refresh, the check does not match how
	// the menu builds that row. Stop acting on that menu instance until it closes instead of refreshing every frame.
	class LoopGuard
	{
	public:
		bool MayAct(const void* a_menu, std::span<const Key> a_stale)
		{
			if (_tripped.contains(a_menu)) {
				return false;
			}
			auto&      previous = _previous[a_menu];
			const bool again = std::ranges::any_of(a_stale, [&](const Key& a_key) {
				return std::ranges::find(previous, a_key) != previous.end();
			});
			if (again) {
				_tripped.insert(a_menu);
				_previous.erase(a_menu);
				return false;
			}
			previous.assign(a_stale.begin(), a_stale.end());
			return true;
		}

		void Reset(const void* a_menu)
		{
			_previous.erase(a_menu);
			_tripped.erase(a_menu);
		}

	private:
		std::unordered_map<const void*, std::vector<Key>> _previous;
		std::unordered_set<const void*>                   _tripped;
	};
}
