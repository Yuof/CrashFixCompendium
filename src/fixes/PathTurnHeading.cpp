// A freeze with no crash log: a job thread spins at SkyrimSE.exe+0D17465 (1.6.1170, NiPoint3::GetPolarAngle, AE 70172)
// called from MovementAgentPathFollowerStandard at +11B0CFB (logged by Heading NaN Freeze Guard as `bad vector (nan,
// ...) from SkyrimSE.exe+11B0D00`).
// Cause: before walking a path, the path follower can turn an NPC in place toward the path direction. When a two-node
// path starts and ends on the NPC's own position, PathFollowerContext::GetDirectionToTarget (AE 93210) returns false
// without writing its output vector, and the caller passes uninitialized stack bytes to GetPolarAngle (spinning on NaN,
// or turning east/west on other values). NeedsTurnBeforeWalking (AE 90761) likewise ignores BSPath::GetLookAheadDirection's
// false return and compares the NPC's facing against (0, 0, 0) (270 degrees, due west).
// Fix: pre-fill the turn direction with the NPC's current facing so a false return produces a zero-angle turn, and make
// the turn check's look-ahead fallback use the vector to the target point (or the NPC's facing when standing on it).

#include "fix.h"

#include <cmath>

namespace PathTurnHeading
{
	namespace
	{
		// SE and VR: standalone turn-in-place setup function. AE: inlined into MovementAgentPathFollowerStandard::FollowPath.
		constexpr REL::VariantID kTurnSetup{ 88340, 90711, 0x111AAC0 };
		constexpr REL::VariantID kPathDirection{ 90678, 93210, 0x118B530 };
		constexpr REL::VariantID kTurnCheck{ 88347, 90761, 0x111B840 };
		constexpr REL::VariantID kLookAhead{ 90677, 93209, 0x118B2E0 };
		constexpr std::size_t    kTurnSetupSpan = 0xAC, kTurnSetupSpanAE = 0x930;
		constexpr std::size_t    kTurnCheckSpan = 0x3E7, kTurnCheckSpanAE = 0x457;

		// In NeedsTurnBeforeWalking, RBX is the path follower and R9 points to its target field (+0xF4) across SE, AE, VR
		constexpr auto        kLoadPath = "\x48\x8B\x8B\x28\x01\x00\x00"sv;    // mov rcx, [rbx+128h] right before the call
		constexpr auto        kLoadTarget = "\x4C\x8D\x8B\xF4\x00\x00\x00"sv;  // lea r9, [rbx+0F4h]
		constexpr std::size_t kLoadTargetBack = 0x52;
		constexpr std::size_t kTargetField = 0xF4;
		constexpr std::size_t kStateField = 0x10;  // IMovementState* on the path follower

		struct PathContext
		{
			RE::NiPoint3 position;
			RE::NiPoint3 angles;  // z = heading
		};

		using PathDirection_t = bool (*)(const PathContext*, RE::NiPoint3*);
		PathDirection_t g_pathDirection = nullptr;

		using LookAhead_t = bool (*)(void*, const RE::NiPoint3*, float, const RE::NiPoint3*, RE::NiPoint3*);
		LookAhead_t g_lookAhead = nullptr;

		std::atomic<std::uint64_t> g_noDirection{ 0 };

		// Unit XY vector that GetPolarAngle converts back into a_heading (heading 0 = +Y)
		RE::NiPoint3 Facing(float a_heading) { return { std::sin(a_heading), std::cos(a_heading), 0.0f }; }

		float HeadingOf(const RE::NiPoint3* a_target)
		{
			const auto   follower = reinterpret_cast<std::uintptr_t>(a_target) - kTargetField;
			auto* const  state = *reinterpret_cast<RE::IMovementState* const*>(follower + kStateField);
			RE::NiPoint3 angles{};
			state->DoGetEulerAngles(angles);
			return angles.z;
		}

		bool PathDirection(const PathContext* a_context, RE::NiPoint3* a_direction)
		{
			*a_direction = Facing(a_context->angles.z);
			if (g_pathDirection(a_context, a_direction)) {
				return true;
			}
			if (const auto n = ++g_noDirection; Milestone(n)) {
				logger::info(
					"[PathTurnHeading] an NPC on its path's end point had no direction to turn to and keeps its facing ({} so far)"sv,
					n);
			}
			return false;
		}

		bool LookAhead(void* a_path, const RE::NiPoint3* a_toTarget, float a_at, const RE::NiPoint3* a_target,
			RE::NiPoint3* a_direction)
		{
			if (g_lookAhead(a_path, a_toTarget, a_at, a_target, a_direction)) {
				return true;
			}
			if (a_toTarget->x * a_toTarget->x + a_toTarget->y * a_toTarget->y > 0.01f) {
				*a_direction = { a_toTarget->x, a_toTarget->y, 0.0f };
			} else {
				*a_direction = Facing(HeadingOf(a_target));
			}
			return false;
		}
	}

	Result Install()
	{
		const bool ae = REL::Module::IsAE();
		const auto setup = kTurnSetup.address();
		const auto direction = FindCall(setup, ae ? kTurnSetupSpanAE : kTurnSetupSpan, kPathDirection.address());
		if (!direction.site) {
			return { Outcome::kFailed, std::format("the turn setup: {}, nothing patched", direction.Why()) };
		}
		const auto check = kTurnCheck.address();
		const auto lookAhead = FindCall(check, ae ? kTurnCheckSpanAE : kTurnCheckSpan, kLookAhead.address());
		if (!lookAhead.site) {
			return { Outcome::kFailed, std::format("the turn check: {}, nothing patched", lookAhead.Why()) };
		}
		if (Bytes(lookAhead.site - kLoadPath.size(), kLoadPath.size()) != kLoadPath ||
			Bytes(lookAhead.site - kLoadTargetBack, kLoadTarget.size()) != kLoadTarget) {
			return { Outcome::kFailed,
				"the turn check does not pass the path follower's target point, nothing patched" };
		}

		auto& trampoline = SKSE::GetTrampoline();
		g_pathDirection = reinterpret_cast<PathDirection_t>(trampoline.write_call<5>(direction.site, PathDirection));
		g_lookAhead = reinterpret_cast<LookAhead_t>(trampoline.write_call<5>(lookAhead.site, LookAhead));
		return { Outcome::kActive,
			std::format(
				"the path follower's turn in place (+0x{:X}) starts from the NPC's facing, its turn check (+0x{:X}) "
				"falls back to the target",
				direction.site - setup, lookAhead.site - check) };
	}

	const bool kRegistered = Register({
		.key = "PathTurnHeading",
		.install = Install,
		.trampoline = 2 * kAbsJumpSize,
	});
}
