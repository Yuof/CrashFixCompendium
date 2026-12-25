// PromoteFreeze: brings the two halves of the freeze together. This is the part of a test plugin (1.6.1170) that matters, for
// promote_meeting.py. It hooks three calls, takes no lock itself, and changes nothing about them.
// When the level change of the one who raised the dead is queued, the plugin asks the game to load the references of a place,
// the way the game does it when a cell of that place comes into range. The loader thread promotes them. With the promote lock
// in its hands, and just before it asks for the level lock, it waits at a gate until the other thread stands in front of the
// promote lock. From there on both threads run the game's own code.
// Not shown: the plugin reads the location from the script's file, and after each round it gives the place's references back
// (+294AA0, on the main thread), so that the next round loads them again.
// Never install this to play.

struct Lock { volatile uint32_t owner, count; };
Lock& PromoteLock() { return *reinterpret_cast<Lock*>(g_base + 0x20FC1A8); }
Lock& LevelLock() { return *reinterpret_cast<Lock*>(g_base + 0x31994D0); }
bool  Mine(const Lock& a_lock) { return a_lock.owner == GetCurrentThreadId(); }

template <class... A>
uint64_t Game(uint32_t a_function, A... a_args) { return reinterpret_cast<uint64_t (*)(A...)>(g_base + a_function)(a_args...); }

std::atomic<uint64_t> g_place;  // the location whose references the game loads, once
std::atomic<int>      g_gate;   // 1 the load is asked for, 2 the loader thread waits at the gate, 0 open

void WaitWhile(int a_state)
{
	for (const auto end = GetTickCount64() + 1000; g_gate == a_state && GetTickCount64() < end;) SwitchToThread();
	g_gate.compare_exchange_strong(a_state, 0);  // nobody came, such as when the main thread needs the promote lock for something else first
}

// In place of the call of BSSpinLock::Lock at +76E5F1, in ProcessLists::QueueLevelChange
void LockPendingChanges(Lock* a_lock, uint32_t a_pauses)
{
	if (const uint64_t place = Mine(PromoteLock()) ? 0 : g_place.exchange(0)) {  // the script moves the one who raised the dead
		g_gate = 1;
		Game(0x294900, place);  // queues the loading of the place's references for the loader thread
		WaitWhile(1);
	}
	Game(0x1AF7D0, a_lock, a_pauses);
}

// In place of the call at +686ED9, in Actor::LoadGame: gives the actor the process level it had when it was saved
uint64_t SetSavedLevel(uint64_t a_actor, uint64_t a_level)
{
	int asked = 1;
	if (Mine(PromoteLock()) && g_gate.compare_exchange_strong(asked, 2)) {  // the loader thread
		WaitWhile(2);
	}
	return Game(0x6760D0, a_actor, a_level);
}

// In place of the call at +5B5CF4, in CommandEffect::ClearTargetImpl
uint64_t DemoteReference(uint64_t a_manager, uint64_t a_creature, uint64_t a_owner, uint64_t a_now)
{
	if (Mine(LevelLock()) && g_gate.exchange(0) == 2) {
		Sleep(20);  // the gate is open, and the loader thread asks for the level lock
	}
	return Game(0x1FF470, a_manager, a_creature, a_owner, a_now);
}
