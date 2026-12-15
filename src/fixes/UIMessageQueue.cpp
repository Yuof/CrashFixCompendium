// Crashes in whatever reads a menu's name next ("Fader Menu", "HUD Menu", ...): the name has an invalid length or text.
// Cause: UIMessageQueue::AddMessage takes no lock while job threads queue UI messages too. Two threads reading the
// same pool count (+0x378) overwrite one pooled slot and both release its previous menu name, eventually freeing a
// string the UI still holds. ProcessCommands also resets poolUsed without a lock right after the UI drains the queue,
// freeing the data of any message another thread pushed in between.
// Fix: run both functions under one lock, and skip the pool reset in ProcessCommands for one frame whenever the queue
// already holds late messages. Entry jumps placed by other plugins are chained inside the lock.

#include "fix.h"
#include "hook.h"

namespace UIMessageQueue
{
	namespace
	{
		struct Target
		{
			REL::VariantID   id;
			std::string_view head;  // the instructions the entry jump replaces, the same on SE, AE and VR
			std::string_view name;
		};

		constexpr Target kAdd{
			REL::VariantID(13530, 13631, 0x175A10),
			"\x40\x56\x57\x41\x56"sv,  // push rsi / push rdi / push r14
			"UIMessageQueue::AddMessage"sv
		};
		constexpr Target kProcess{
			REL::VariantID(80059, 82167, 0xF1FBC0),
			"\x48\x89\x5C\x24\x10"sv,  // mov [rsp+10h],rbx
			"UIMessageQueue::ProcessCommands"sv
		};

		using AddMessage_t = void (*)(RE::UIMessageQueue*, const RE::BSFixedString&, RE::UI_MESSAGE_TYPE,
			RE::IUIMessageData*);
		using ProcessCommands_t = void (*)(RE::UIMessageQueue*);
		AddMessage_t      g_addMessage = nullptr;
		ProcessCommands_t g_processCommands = nullptr;

		std::recursive_mutex g_lock;
		std::uint64_t        g_kept = 0;  // frames whose pool stayed for a late message, under g_lock

		void AddMessageThunk(RE::UIMessageQueue* a_queue, const RE::BSFixedString& a_menu, RE::UI_MESSAGE_TYPE a_type,
			RE::IUIMessageData* a_data)
		{
			const std::scoped_lock lock{ g_lock };
			g_addMessage(a_queue, a_menu, a_type, a_data);
		}

		void ProcessCommandsThunk(RE::UIMessageQueue* a_queue)
		{
			const std::scoped_lock lock{ g_lock };
			if (const auto late = a_queue->messages.size(); late != 0) {  // the next frame reads them
				if (Milestone(++g_kept)) {
					logger::info("[UIMessageQueue] kept the message pool for {} message(s) queued after the UI read the "
								 "queue ({} times so far)"sv,
						late, g_kept);
				}
				return;
			}
			g_processCommands(a_queue);
		}

	}

	Result Install()
	{
		const auto add = EntryState(kAdd.id.address(), kAdd.head);
		const auto process = EntryState(kProcess.id.address(), kProcess.head);
		if (add == Entry::kUnknown || process == Entry::kUnknown) {
			return { Outcome::kFailed, std::format("{}: unexpected code at its entry, nothing patched",
										   add == Entry::kUnknown ? kAdd.name : kProcess.name) };
		}

		if (const auto why = HookEntry(kAdd.id.address(), kAdd.head, &AddMessageThunk, g_addMessage); !why.empty()) {
			return { Outcome::kFailed, std::format("{}: {}, nothing patched", kAdd.name, why) };
		}
		if (const auto why = HookEntry(kProcess.id.address(), kProcess.head, &ProcessCommandsThunk, g_processCommands);
			!why.empty()) {
			return { Outcome::kFailed, std::format("{}: {}; only {} runs under the lock", kProcess.name, why, kAdd.name) };
		}
		return { Outcome::kActive, std::format("{}{} and {}{} both run under one lock", kAdd.name,
									   ChainNote(add == Entry::kHooked), kProcess.name, ChainNote(process == Entry::kHooked)) };
	}

	const bool kRegistered = Register({
		.key = "UIMessageQueue",
		.oldDll = "UIMessageQueueRaceFix.dll",
		.install = Install,
		.trampoline = HookSize(kAdd.head) + HookSize(kProcess.head),
	});
}
