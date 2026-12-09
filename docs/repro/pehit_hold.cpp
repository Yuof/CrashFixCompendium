// PackFreedObject test plugin, the part that matters: it forces the order the crash needs. Never install this to play.
//
// In normal play the window between a hit and Papyrus Extender's queued task is a fraction of a frame, and the hit
// reference is rarely freed inside it. The plugin holds that window open and has the game free the reference inside it:
// 1. SKSE's AddTask is wrapped. While a window is open, every task whose vtable lies in po3_PapyrusExtender.dll or
//    CrashFixCompendium.dll is kept back, in order. Every other mod's task runs as usual.
// 2. The two calls of Projectile::SpawnCollisionEffects (AE 44213, called at SkyrimSE+07EC2BA and +07E60D7, where
//    Papyrus Extender's hook sits too) are wrapped. An impact on a console-placed RockPileL01 opens a window.
// 3. Right after the impact, the plugin's own task hands the rock to GarbageCollector::Add (AE 36459), which is what
//    Papyrus Delete does with a temporary reference. Nothing else holds the rock, so the game frees it.
// 4. The rock's DeleteThis is wrapped. When it runs, or after kHoldMs, the kept tasks go to SKSE in their order.
// Without a fix, the first kept task that packs the rock crashes. With PackFreedObject the task packs an unbound
// object. A fix that holds the reference keeps the rock alive until its tasks have run.

constexpr uintptr_t kGcAdd = 0x63B120, kGcSingleton = 0x20F6A10;   // GarbageCollector::Add, its singleton (1.6.1170)
constexpr uint32_t  kRockBase = 0x226BA;                          // RockPileL01 (Skyrim.esm)
constexpr ULONGLONG kHoldMs = 2000;   // short: the kept tasks of a fixed build hold references, and a reference count has 10 bits

std::atomic<uintptr_t>    g_target{ 0 };   // the rock of the open window, 0 = no window
std::deque<TaskDelegate*> g_held;
ULONGLONG                 g_opened = 0;

bool IsRock(uintptr_t ref)   // a temporary (FF) RockPileL01: placed by the test, never a plugin's
{
	if (!ref || (*reinterpret_cast<uint32_t*>(ref + 0x14) >> 24) != 0xFF) return false;
	const auto base = *reinterpret_cast<uintptr_t*>(ref + 0x40);
	return base && *reinterpret_cast<uint32_t*>(base + 0x14) == kRockBase;
}

void Close(const char* why)
{
	std::deque<TaskDelegate*> out;
	EnterCriticalSection(&g_holdLock);
	out.swap(g_held);
	g_target.store(0);
	LeaveCriticalSection(&g_holdLock);
	Log("window %d closed: %s after %llu ms, releasing %zu held tasks", g_window, why, GetTickCount64() - g_opened, out.size());
	for (auto* t : out) g_addTaskOrig(t);   // in their order
}

void AddTaskHook(TaskDelegate* t)
{
	if (g_target.load() && HeldModule(t) >= 0) {   // the task's vtable in po3_PapyrusExtender.dll or CrashFixCompendium.dll
		EnterCriticalSection(&g_holdLock);
		if (g_target.load()) {
			g_held.push_back(t);
			++g_heldBy[HeldModule(t)];
			LeaveCriticalSection(&g_holdLock);
			return;
		}
		LeaveCriticalSection(&g_holdLock);
	}
	g_addTaskOrig(t);
}

struct GcTask final : TaskDelegate {   // not kept back: it runs at the next drain
	uintptr_t ref;
	explicit GcTask(uintptr_t r) : ref(r) {}
	void Run() override
	{
		auto* gc = *reinterpret_cast<void**>(g_base + kGcSingleton);
		reinterpret_cast<void (*)(void*, void*, bool)>(g_base + kGcAdd)(gc, reinterpret_cast<void*>(ref), true);
		DecRef(ref);   // the count taken when the task was made
	}
	void Dispose() override { delete this; }
};

uint64_t Spawn(int i, uint64_t proj, uint64_t collidee, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
	bool opened = false;
	if (IsRock(collidee) && !g_target.load()) {
		EnterCriticalSection(&g_holdLock);
		if (!g_target.load() && InstallDeleteThis(collidee)) {   // wraps slot 1 of the rock's BSHandleRefObject vtable
			g_opened = GetTickCount64();
			++g_window;
			g_target.store(collidee);
			opened = true;
		}
		LeaveCriticalSection(&g_holdLock);
	}
	const auto r = g_orig[i](proj, collidee, a3, a4, a5, a6);   // Papyrus Extender queues its hit tasks in here
	if (opened) {
		Log("window %d opened: rock %08X hit by projectile %p, held so far %d po3 / %d CFC", g_window,
			*reinterpret_cast<uint32_t*>(collidee + 0x14), reinterpret_cast<void*>(proj), g_heldBy[0], g_heldBy[1]);
		IncRef(collidee);
		g_addTaskOrig(new GcTask(collidee));
	}
	return r;
}

void DeleteThisHook(void* hro)   // runs when the rock's count reaches 0
{
	const uintptr_t ref = reinterpret_cast<uintptr_t>(hro) - 0x20;
	const bool watched = ref == g_target.load();
	OriginalDeleteThis(hro)(hro);   // frees it
	if (watched) {
		Log("window %d: target destroyed (DeleteThis) at %llu ms", g_window, GetTickCount64() - g_opened);
		Close("target destroyed");
	}
}

// a watchdog thread closes a window that outlives kHoldMs: something holds the rock
void Watchdog()
{
	for (;;) {
		Sleep(5);
		if (g_target.load() && GetTickCount64() - g_opened >= kHoldMs) {
			Close("timeout, target alive");
		}
	}
}
