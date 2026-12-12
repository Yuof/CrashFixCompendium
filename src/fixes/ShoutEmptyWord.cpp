// SkyrimSE+093BA03 (1.6.1170), `mov rax, [r14]` with r14 = 0 in MagicMenu::ProcessMessage: the unlock key on a mod's
// shout with fewer than three words.
// Cause: the helper that returns a shout's last known word index skips empty slots as if they were known. A one-word
// shout with its word learned answers 2, and the Magic menu calls into the empty slots.
// Fix: wrap the helper and cap its answer at the shout's last real word. It still skips an empty slot in front of a
// word (some dragon shouts).

#include "fix.h"
#include "hook.h"

namespace ShoutEmptyWord
{
	namespace
	{
		constexpr REL::VariantID kLastKnownWord{ 22900, 23357, 0x339360 };
		constexpr auto              kHead = "\x48\x89\x5C\x24\x08"sv;  // mov [rsp+8],rbx (SE and AE)

		using LastKnownWord_t = std::int32_t (*)(const RE::TESShout*);
		LastKnownWord_t g_lastKnownWord = nullptr;

		std::int32_t LastKnownWord(const RE::TESShout* a_shout)
		{
			const auto& slots = a_shout->variations;

			std::int32_t last = RE::TESShout::VariationIDs::kTotal - 1;
			while (last >= 0 && !slots[last].word) {
				--last;
			}
			return std::min(g_lastKnownWord(a_shout), last);
		}
	}

	Result Install()
	{
		const auto target = kLastKnownWord.address();
		const bool hooked = EntryState(target, kHead) == Entry::kHooked;
		if (const auto why = HookEntry(target, kHead, &LastKnownWord, g_lastKnownWord); !why.empty()) {
			return { Outcome::kFailed, std::format("the shout word helper: {}, nothing patched"sv, why) };
		}
		return { Outcome::kActive, std::format("wrapped the shout word helper{}: its answer ends at a shout's last word",
									   ChainNote(hooked)) };
	}

	const bool kRegistered = Register({
		.key = "ShoutEmptyWord",
		.install = Install,
		.trampoline = HookSize(kHead),
	});
}
