// Counting build for PathTurnHeading: replaces the fix's PathDirection in src/fixes/PathTurnHeading.cpp. It logs
// every turn without a direction with what the game read from the stack, and with kFix = false it hands that value on
// unchanged, as the game does without the fix. Never install this to play.

constexpr bool kFix = false;
std::atomic<std::uint64_t> g_none{ 0 };

bool PathDirection(const PathContext* a_context, RE::NiPoint3* a_direction)
{
	const RE::NiPoint3 stack = *a_direction;   // what the stack holds where the game keeps the direction
	if (kFix) {
		*a_direction = Facing(a_context->angles.z);
	}
	const bool found = g_pathDirection(a_context, a_direction);
	if (!found) {
		const auto& p = a_context->position;
		logger::info("[PTH-TEST] setup #{} no direction at {:.2f},{:.2f},{:.2f} heading {:.4f}: stack ({}, {}, {}) bits {:08X} {:08X}, read as ({}, {}, {})"sv,
			++g_none, p.x, p.y, p.z, a_context->angles.z, stack.x, stack.y, stack.z, std::bit_cast<std::uint32_t>(stack.x),
			std::bit_cast<std::uint32_t>(stack.y), a_direction->x, a_direction->y, a_direction->z);
	}
	return found;
}
