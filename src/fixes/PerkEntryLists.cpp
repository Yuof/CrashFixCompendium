// SkyrimSE.exe+0715926 (1.6.1170, `mov rdx, [rbx]` in AIProcess::ForEachPerkEntry, AE 40025), or an indirect call to
// an unmapped/non-code address with SkyrimSE.exe+03860D5 and +071592B next on the stack.
// Cause: an actor's active perk entries live in 92 unlocked arrays (AIPerkData, one per entry point). Background 3D
// loads clear and rebuild all 92 arrays while worker threads walk them, and process teardown frees
// MiddleHighProcessData and AIProcess before zeroing the pointers leading to them.
// Fix: replace the three perk-array writers under a writer-only mutex while leaving readers lock-free. Growing or
// emptying a published array publishes a copy of the 92-array block with release stores (size written last), and
// retired arrays plus unloaded process blocks are quarantined for at least 1 second before freeing.

#include "fix.h"
#include "hook.h"

#include <deque>

namespace PerkEntryLists
{
	namespace
	{
		constexpr REL::VariantID kAdd{ 38963, 40022, 0x68B1C0 };
		constexpr REL::VariantID kRemove{ 38964, 40023, 0x68B320 };
		constexpr REL::VariantID kClear{ 39037, 40104, 0x696670 };
		constexpr REL::VariantID kEndData{ 39032, 40099, 0x695C90 };     // MiddleHighProcessData's destructor
		constexpr REL::VariantID kEndProcess{ 38284, 39250, 0x653BF0 };  // empties an AIProcess before its delete
		constexpr REL::VariantID kDelete{ 102158, 109588, 0x138A1AC };   // operator delete

		constexpr auto kAddHeadSE = "\x48\x89\x54\x24\x10"sv;        // mov [rsp+10h],rdx. VR too
		constexpr auto kAddHeadAE = "\x48\x8B\xC4\x56\x57"sv;        // mov rax,rsp / push rsi / rdi
		constexpr auto kRemoveHead = "\x48\x89\x5C\x24\x08"sv;       // mov [rsp+8],rbx
		constexpr auto kClearHeadSE = "\x41\x56\x48\x83\xEC\x30"sv;  // push r14 / sub rsp,30h. VR too
		constexpr auto kClearHeadAE = "\x40\x57\x41\x56\x41\x57"sv;  // push rdi / r14 / r15

		constexpr std::size_t kPoints = RE::BGSEntryPoint::ENTRY_POINT::kTotal;

		struct List  // BSTArray<BGSPerkEntry*>
		{
			RE::BGSPerkEntry** entries;
			std::uint32_t      capacity;
			std::uint32_t      pad0C;
			std::uint32_t      size;
			std::uint32_t      pad14;
		};
		using Lists = std::array<List, kPoints>;
		static_assert(sizeof(Lists) == sizeof(RE::AIPerkData));

		// For the writers. Only the game's allocator runs under it. When memory runs out, that one unloads cells and comes back here
		std::recursive_mutex g_lock;

		// Readers take no lock: each write is whole, and they see the writes in this order
		template <class T>
		void Write(T& a_to, std::type_identity_t<T> a_value)
		{
			std::atomic_ref{ a_to }.store(a_value, std::memory_order_release);
		}

		// Frees the memory a second later or more: nobody goes through a list for that long. At most two blocks per call, so
		// that a call stays short. Called under the lock
		void FreeLater(void* a_memory)
		{
			static std::deque<std::pair<void*, std::uint64_t>> kept;
			const auto                                         now = GetTickCount64();
			kept.emplace_back(a_memory, now);
			for (int i = 0; i < 2 && now - kept.front().second > 1000; ++i) {
				RE::free(kept.front().first);
				kept.pop_front();
			}
		}

		// A copy to change and publish. Readers of the old block find it as it was
		Lists* Replace(Lists* a_lists)
		{
			FreeLater(a_lists);
			return std::construct_at(RE::malloc<Lists>(), *a_lists);
		}

		std::size_t PointOf(const RE::BGSPerkEntry* a_entry)
		{
			return a_entry && a_entry->GetType() == RE::PERK_ENTRY_TYPE::kEntryPoint ?
			           static_cast<std::size_t>(static_cast<const RE::BGSEntryPointPerkEntry*>(a_entry)->entryData.entryPoint.get()) :
			           kPoints;
		}

		void Add(RE::AIProcess* a_process, RE::BGSPerkEntry* a_entry)
		{
			const auto             point = PointOf(a_entry);
			const std::scoped_lock lock{ g_lock };
			auto* const            data = a_process->middleHigh;
			if (!data || point >= kPoints) {
				return;
			}
			auto& current = reinterpret_cast<Lists*&>(data->perkData);
			auto* lists = current ? current : RE::calloc<Lists>(1);
			auto* list = &(*lists)[point];
			if (list->size == list->capacity) {
				const auto capacity = std::max(8u, 2 * list->capacity);
				auto**     entries = RE::calloc<RE::BGSPerkEntry*>(capacity);
				if (list->size) {
					std::copy_n(list->entries, list->size, entries);
					FreeLater(list->entries);
					lists = Replace(lists);
					list = &(*lists)[point];
				}
				Write(list->entries, entries);
				list->capacity = capacity;
			}
			// Vanilla sort order: descending priority, then ascending rank, matching vanilla's binary-search tie position
			int low = 0, high = static_cast<int>(list->size) - 1;
			while (low <= high) {
				const int   middle = low + (high - low) / 2;
				const auto &added = a_entry->header, &other = list->entries[middle]->header;
				const auto  order = added.priority != other.priority ? other.priority <=> added.priority : added.rank <=> other.rank;
				if (order == 0) {
					low = middle;
					break;
				}
				(order < 0 ? high : low) = order < 0 ? middle - 1 : middle + 1;
			}
			for (auto i = static_cast<int>(list->size); i > low; --i) {
				Write(list->entries[i], list->entries[i - 1]);
			}
			Write(list->entries[low], a_entry);
			Write(list->size, list->size + 1);
			Write(current, lists);
		}

		void Remove(RE::AIProcess* a_process, RE::BGSPerkEntry* a_entry)
		{
			const auto             point = PointOf(a_entry);
			const std::scoped_lock lock{ g_lock };
			auto* const            data = a_process->middleHigh;
			if (!data || !data->perkData || point >= kPoints) {
				return;
			}
			auto&       current = reinterpret_cast<Lists*&>(data->perkData);
			auto&       list = (*current)[point];
			auto* const end = list.entries + list.size;
			if (auto* at = std::find(list.entries, end, a_entry); at != end) {
				if (list.size == 1) {  // on 1.5.97 and VR, begin() and end() return null when size == 0 in two separate reads
					auto* lists = Replace(current);
					(*lists)[point].size = 0;
					Write(current, lists);
					return;
				}
				for (; at + 1 != end; ++at) {
					Write(*at, at[1]);
				}
				Write(list.size, list.size - 1);  // the last slot keeps its entry, for a reader that has the old size
			}
		}

		void Clear(RE::MiddleHighProcessData* a_data)
		{
			const std::scoped_lock lock{ g_lock };
			if (auto* lists = reinterpret_cast<Lists*>(a_data->perkData)) {
				Write(a_data->perkData, nullptr);
				for (const auto& list : *lists) {
					if (list.entries) {
						FreeLater(list.entries);
					}
				}
				FreeLater(lists);
			}
		}

		// The delete of an actor's process data or process. Its end has cleared the pointer that leads on to the entries, and
		// that stays readable
		void Delete(void* a_memory, std::size_t)
		{
			const std::scoped_lock lock{ g_lock };
			FreeLater(a_memory);
		}

		// call a_end / mov edx,a_size / mov rcx,reg / call delete: the addresses of the second call. Another plugin may have
		// redirected the first one, that changes nothing here
		void FindDeletes(std::vector<std::uintptr_t>& a_found, const REL::VariantID& a_end, char a_size0, char a_size1)
		{
			const auto             text = REL::Module::get().segment(REL::Segment::textx);
			const std::string_view code{ reinterpret_cast<const char*>(text.address()), text.size() };
			const char             size[]{ '\xBA', a_size0, a_size1, 0, 0, '\x48', '\x8B' };
			for (auto i = code.find({ size, sizeof(size) }); i != code.npos; i = code.find({ size, sizeof(size) }, i + 1)) {
				const auto at = text.address() + i;
				const auto end = at - (code[i - 1] == '\x90' ? 6 : 5);  // some have a nop in between
				if (Bytes(end, 1) == "\xE8"sv && (Rel32Target(end) == a_end.address() || Redirected(end)) &&
					Bytes(at + 8, 1) == "\xE8"sv && Rel32Target(at + 8) == kDelete.address()) {
					a_found.push_back(at + 8);
				}
			}
		}

		constexpr std::size_t kDeletes = 3 + 10;  // the same on 1.5.97, 1.6.1170, 1.7.104 and VR
	}

	Result Install()
	{
		const bool ae = REL::Module::IsAE();
		const auto hooks = [&](const auto& a_each) {
			a_each(kAdd, ae ? kAddHeadAE : kAddHeadSE, reinterpret_cast<std::uintptr_t>(&Add));
			a_each(kRemove, kRemoveHead, reinterpret_cast<std::uintptr_t>(&Remove));
			a_each(kClear, ae ? kClearHeadAE : kClearHeadSE, reinterpret_cast<std::uintptr_t>(&Clear));
		};
		bool known = true;
		hooks([&](const auto& a_id, std::string_view a_head, auto) {
			known &= EntryState(a_id.address(), a_head) == Entry::kOriginal;
		});
		std::vector<std::uintptr_t> deletes;
		FindDeletes(deletes, kEndData, '\x38', '\x03');     // sizeof 338h
		FindDeletes(deletes, kEndProcess, '\x40', '\x01');  // sizeof 140h
		if (!known || deletes.size() != kDeletes) {
			return { Outcome::kFailed, "unexpected code where the game changes the perk entries, nothing patched" };
		}
		std::string why;
		hooks([&](const auto& a_id, std::string_view a_head, auto a_detour) {
			if (why.empty()) {
				why = JumpToDetour(a_id.address(), a_head.size(), a_detour);
			}
		});
		if (!why.empty()) {
			return { Outcome::kFailed, why };
		}
		for (const auto site : deletes) {
			SKSE::GetTrampoline().write_call<5>(site, Delete);
		}
		return { Outcome::kActive, "serialized perk-entry writers with 1 s deferred reclamation for lock-free readers" };
	}

	const bool kRegistered = Register({
		.key = "PerkEntryLists",
		.install = Install,
		.trampoline = 3 * kReplaceSize + kAbsJumpSize,
	});
}
