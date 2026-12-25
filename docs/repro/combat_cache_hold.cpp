// The parts of my test plugin for CombatCacheRace that matter (1.6.1170). It adds checks of its own to the game's path
// threads, because a real search for a place to attack from is rare, and it holds each check open at one of two places.
// Never install this to play.

// Replaces the load of the attacker (SkyrimSE+7F836C), which follows the test of the counter. HOLD_READ: the combat update
// of this fighter gets 2 ms to end in between. Without the fix the pointer is null afterwards
uint8_t* LoadAttacker(uint8_t* a_controller)
{
	if (HOLD_READ && t_added) {
		Sleep(2);
	}
	return *reinterpret_cast<uint8_t* volatile*>(a_controller + 0xD0);
}

// Replaces the load of the combat controller, a few instructions earlier (SkyrimSE+7F8359). HOLD_READ: waits up to 8 ms for the
// fighter's next combat update, so that the test of the counter finds it running. HOLD_DELETE: the fighter gets 15 ms to
// leave combat
uint8_t* LoadController(uint8_t* a_aim)
{
	auto* field = reinterpret_cast<uint8_t* volatile*>(a_aim + 0x28);
	if (HOLD_READ && t_added && *field) {
		auto* counter = reinterpret_cast<volatile uint32_t*>(*field + 0xC8);
		for (const auto until = Now() + 8ms; !*counter && *field && Now() < until;) {
			_mm_pause();
		}
	}
	if (HOLD_DELETE && t_added) {
		Sleep(15);
	}
	return *field;
}

// Replaces the call at the start of Actor::UpdateCombat (SkyrimSE+6B6F13). It copies the fighter's aim controller as the game
// does before a search: slot 9 clones it, the copy gets a reference, flag 2 on, flag 1 off
void AtUpdateStart(uint8_t* a_controller)
{
	HoldCachedActors(a_controller);  // SkyrimSE+55B8A0, the call that was here
	auto* aim = *reinterpret_cast<uint8_t**>(a_controller + 0x70);
	if (!aim || !HasSlotFor(a_controller)) {
		return;
	}
	auto* copy = (*reinterpret_cast<uint8_t* (***)(void*)>(aim))[9](aim);
	_InterlockedIncrement(reinterpret_cast<volatile long*>(copy + 8));
	auto& flags = *reinterpret_cast<uint32_t*>(copy + 0x3C);
	flags = (flags | 2) & ~1u;
	Offer(a_controller, copy, PositionOf(a_controller));  // for the next path task. Releases the previous copy
}

// Slot 2 of PathingTaskData's vtable: the work of a path thread. After the game's own task, the same thread calls slot 6 on
// up to three cloned aim controllers to test whether a shot from a random nearby point would be clear
uint64_t Process(void* a_task, void* a2, void* a3, void* a4)
{
	const auto result = g_process(a_task, a2, a3, a4);
	for (int i = 0; i < 3; ++i) {
		if (auto* offer = Take()) {
			float place[3];
			RandomPlaceNear(offer->position, 300.0f, place);
			t_added = true;
			(*reinterpret_cast<bool (***)(void*, const float*)>(offer->copy))[6](offer->copy, place);
			t_added = false;
			Done(offer);
		}
	}
	return result;
}

// HasSlotFor, Offer, Take and Done manage a table with one copy per fighter. A copy whose fighter has left combat (its pointer at
// +0x28 is null) is released by the path thread.
