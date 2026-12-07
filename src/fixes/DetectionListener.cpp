// SkyrimSE.exe+07AF998 after VCRUNTIME140.dll memmove (`dec dword ptr [rsi+0x38]`, gigabyte length in R8), or
// SkyrimSE.exe+07AF954 (`mov rcx, [rcx+rbp*8]`), on 1.6.1170 (AE 42710, SE 41632), with ActorKnowledge* in RSI and
// StandardDetectionListener* in RDI.
// Cause: ActorKnowledge::DispatchDetectionListeners holds a raw pointer into the knowledge's listener array across
// OnDetectionUpdate and OnRemoved. Starting combat inside OnDetectionUpdate can push a CombatGroupDetectionListener
// onto the same array and reallocate it. The loop then subtracts the new buffer base from the old pointer to index
// the listener being removed (or advances past the freed buffer when kept).
// Fix: replace DispatchDetectionListeners with a loop that re-finds each listener by pointer in the current array
// after its callbacks. Install verifies the function's 5-byte prologue before patching and leaves modified entries
// untouched. Concurrent writes from another thread are not covered.

#include "fix.h"
#include "hook.h"

#include <bit>
#include <span>

namespace DetectionListener
{
	namespace
	{
		constexpr REL::RelocationID kDispatch{ 41632, 42710 };
		constexpr REL::RelocationID kQueue{ 41633, 42712 };     // QueueDetectionUpdate
		constexpr REL::RelocationID kTlsIndex{ 528600, 415542 };
		constexpr REL::RelocationID kTable{ 509598, 382129 };   // {refresh, maxAge} per priority
		constexpr REL::RelocationID kClock{ 517597, 404125 };
		constexpr auto              kEntry = "\x4C\x8B\xDC\x53\x55"sv;  // mov r11, rsp; push rbx; push rbp (SE and AE)
		constexpr std::size_t       kContext = 0x768;          // the thread's allocator context slot in its TLS block
		constexpr std::uint32_t     kDetectionContext = 0x73;  // what the original writes there for the walk
		constexpr std::size_t       kMaxCalls = 64;            // listener calls per pass; a list holds a handful

		// ActorKnowledge+0x28: BSTArray<NiPointer<DetectionListener>>, read and written raw like the game does
		struct Listeners
		{
			RE::DetectionListener** data;      // 00
			std::uint32_t           capacity;  // 08
			std::uint32_t           pad0C;     // 0C
			std::uint32_t           size;      // 10
		};
		static_assert(offsetof(RE::ActorKnowledge, listeners) == 0x28 && offsetof(RE::ActorKnowledge, flags) == 0x40);

		const std::uint32_t* g_tlsIndex = nullptr;
		const float*         g_table = nullptr;
		const float*         g_clock = nullptr;
		using Queue_t = void (*)(RE::ActorKnowledge*, std::uint32_t);  // 4-byte float timestamp in edx
		using OnUpdate_t = int (*)(RE::DetectionListener*, RE::ActorKnowledge*);
		using OnRemoved_t = void (*)(RE::DetectionListener*, RE::ActorKnowledge*);
		Queue_t g_queue = nullptr;

		std::atomic<std::uint64_t> g_changed{ 0 }, g_capped{ 0 };

		std::uint32_t* Context()
		{
			const auto* blocks = reinterpret_cast<const std::uintptr_t*>(__readgsqword(0x58));
			return reinterpret_cast<std::uint32_t*>(blocks[*g_tlsIndex] + kContext);
		}

		void Dispatch(RE::ActorKnowledge* a_knowledge)
		{
			auto& list = *reinterpret_cast<Listeners*>(&a_knowledge->listeners);
			if (list.size == 0) {
				return;
			}
			auto* const context = Context();
			const auto  outer = *context;
			*context = kDetectionContext;
			a_knowledge->IncRefCount();
			const bool removeAll = (a_knowledge->flags.underlying() & 1) != 0;  // read once, like the original

			std::array<RE::DetectionListener*, kMaxCalls> called{};
			std::size_t n = 0;
			int priority = 0;
			for (;;) {
				const auto             seen = std::span{ called }.first(n);
				RE::DetectionListener* listener = nullptr;
				for (std::uint32_t i = 0; i < list.size && !listener; ++i) {
					if (list.data[i] && std::ranges::find(seen, list.data[i]) == seen.end()) {
						listener = list.data[i];
					}
				}
				if (!listener) {
					break;
				}
				if (n == kMaxCalls) {
					if (const auto c = ++g_capped; Milestone(c)) {
						logger::warn("[DetectionListener] a pass ended after {} listener calls, the rest run at the next update ({} so far)"sv,
							kMaxCalls, c);
					}
					break;
				}
				called[n++] = listener;
				listener->IncRefCount();
				const auto* const   data = list.data;
				const std::uint32_t size = list.size;

				auto** const vtbl = *reinterpret_cast<void***>(listener);
				const int    r = reinterpret_cast<OnUpdate_t>(vtbl[2])(listener, a_knowledge);
				const bool   keep = r != 0 && !removeAll;
				if (keep) {
					priority = std::max(priority, r);
				} else {
					reinterpret_cast<OnRemoved_t>(vtbl[4])(listener, a_knowledge);
				}
				if (list.data != data || list.size != size) {
					if (const auto c = ++g_changed; Milestone(c)) {
						logger::info("[DetectionListener] the list changed during a listener call (listener {}): {} -> {}, {} -> {} entries ({} so far)"sv,
							keep ? "kept" : "removed", static_cast<const void*>(data), static_cast<const void*>(list.data), size,
							list.size, c);
					}
				}
				if (!keep) {
					for (std::uint32_t j = 0; j < list.size; ++j) {
						if (list.data[j] == listener) {
							std::memmove(list.data + j, list.data + j + 1, (list.size - j - 1) * sizeof(void*));
							--list.size;
							listener->DecRefCount();  // the list's reference
							break;
						}
					}
				}
				listener->DecRefCount();  // this call's reference
			}
			if (priority != 0) {
				const float when = g_table[2 * priority] + *g_clock;
				g_queue(a_knowledge, std::bit_cast<std::uint32_t>(when));
			}
			a_knowledge->DecRefCount();
			*context = outer;
		}
	}

	Result Install()
	{
		const auto fn = kDispatch.address();
		if (Bytes(fn, kEntry.size()) != kEntry) {
			return { Outcome::kFailed, "DispatchDetectionListeners does not start with the game's code (another plugin's patch?), nothing patched" };
		}
		g_tlsIndex = reinterpret_cast<const std::uint32_t*>(kTlsIndex.address());
		g_table = reinterpret_cast<const float*>(kTable.address());
		g_clock = reinterpret_cast<const float*>(kClock.address());
		g_queue = reinterpret_cast<Queue_t>(kQueue.address());
		if (const auto why = JumpToDetour(fn, kEntry.size(), reinterpret_cast<std::uintptr_t>(&Dispatch));
			!why.empty()) {
			return { Outcome::kFailed, std::format("DispatchDetectionListeners: {}, nothing patched", why) };
		}
		return { Outcome::kActive, "replaced DispatchDetectionListeners" };
	}

	const bool kRegistered = Register({
		.key = "DetectionListener",
		.install = Install,
		.trampoline = kReplaceSize,
	});
}
