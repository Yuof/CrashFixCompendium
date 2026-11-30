// SandboxLocation test plugin, the part that matters. Never install this to play.
//
// It holds the window the crash needs: from the moment the NPC's sandbox marker is garbage-collected to the next
// visitor over her package, the NPC's AI steps are skipped. In normal play, a loading screen creates that window (a
// door, a fast travel, a cell border crossing): no AI step runs while cells attach and 3D loads. Without the skip, her
// own next step handles the invalid marker safely, because it clears her area pointer before its sandbox update frees
// the area.
//
// Three hooks, all on 1.6.1170:
// - the VM's call of DemoteReference in its handle flush (SkyrimSE+09A35E5 -> 1FF470): the watched marker is demoted
//   and garbage-collected, its handle becomes invalid -> the skip window starts;
// - the call of RunPackageStepHigh in the high-process update (SkyrimSE+06D3C53 -> 6F20A0): the watched NPC's step
//   is skipped while the window is active (at most 10 s);
// - vtable slot 11 of BGSProcedureSandbox (SkyrimSE+1855820 + 11 * 8, the InitActorAnimPose visitor's target): the
//   visit runs (and frees the area), then the window ends.
// The watched marker is the reference in the watched NPC's RefRadius area, read from its handle in each sandbox update.

std::atomic<bool>          g_hold{ false };
std::atomic<ULONGLONG>     g_holdAt{ 0 };
std::uint32_t              g_npc = 0x1A66C;    // Saffir
std::atomic<std::uint32_t> g_marker{ 0 };      // form id of the reference her area points at

std::uint64_t HDemote(void* a_manager, RE::TESObjectREFR* a_ref, void* a_owner, std::uint8_t a_flag)
{
	const bool watched = a_ref && a_ref->GetFormID() == g_marker.load();
	const auto demoted = g_demote(a_manager, a_ref, a_owner, a_flag);
	if (watched && demoted) {
		g_holdAt = GetTickCount64();
		g_hold = true;
	}
	return demoted;
}

void HRunPackageStepHigh(RE::AIProcess* a_process, RE::Actor* a_actor, float a_delta, float a_time)
{
	if (g_hold.load() && a_actor->GetFormID() == g_npc) {
		if (GetTickCount64() - g_holdAt.load() < 10000) {
			return;  // no step: nothing clears her pointer or re-resolves her area
		}
		g_hold = false;
	}
	g_runPackageStepHigh(a_process, a_actor, a_delta, a_time);
}

void HSandboxSlot11(void* a_procedure, void** a_context)
{
	g_slot11(a_procedure, a_context);  // finds the area invalid, resolves a new one, frees the old one
	auto* actor = ...;                 // the context's actor
	if (actor && actor->GetFormID() == g_npc) {
		g_hold = false;  // her next step runs and reads the pointer
	}
}
