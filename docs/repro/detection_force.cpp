// DetectionListener test plugin, the part that matters: it forces the state the crash needs. Never install this to play.
//
// The standard listener's OnDetectionUpdate (vtable 18A38E0, slot 2 -> 70B2F0 on 1.6.1170) is wrapped. When the call
// runs inside DispatchDetectionListeners (the dispatch call at 7AF43B is wrapped too, so the plugin knows which
// knowledge this thread is walking) and returns 0, the wrapper moves the knowledge's listener list to a new block
// before it returns, the same way a push into a full list does: allocate twice the capacity from the game's memory
// manager, copy the entries, free the old block, store the new one. At most kForcedMoves per launch, one per dispatch.
// After the dispatch returns, it checks that the forced listener left the list and every other listener stayed.

constexpr int       kForcedMoves = 3;
constexpr uintptr_t kMmSingleton = 0x11BBA0, kMmAlloc = 0xCC40C0, kMmFree = 0xCC4510;   // AE ids 11141, 68115, 68117

struct List { void** data; uint32_t capacity; uint32_t pad; uint32_t size; };          // ActorKnowledge+0x28
List* ListOf(void* knowledge) { return reinterpret_cast<List*>(static_cast<uint8_t*>(knowledge) + 0x28); }

thread_local void* t_dispatching = nullptr;   // the knowledge this thread is walking
thread_local void* t_forced = nullptr;        // the listener whose list was moved in this dispatch
thread_local void* t_others[16] = {};
thread_local uint32_t t_otherCount = 0;
std::atomic<int> g_forced{ 0 };

void ForceMove(void* knowledge, void* listener)
{
	List* list = ListOf(knowledge);
	void* mm = reinterpret_cast<void* (*)()>(base + kMmSingleton)();
	const uint32_t capacity = list->capacity ? list->capacity * 2 : 4;
	void* block = reinterpret_cast<void* (*)(void*, size_t, int32_t, bool)>(base + kMmAlloc)(mm, size_t(capacity) * 8, 0, false);
	void* old = list->data;
	memcpy(block, old, size_t(list->size) * 8);
	t_otherCount = 0;
	for (uint32_t i = 0; i < list->size && t_otherCount < 16; ++i)
		if (list->data[i] != listener) t_others[t_otherCount++] = list->data[i];
	list->data = static_cast<void**>(block);
	list->capacity = capacity;
	reinterpret_cast<void (*)(void*, void*, bool)>(base + kMmFree)(mm, old, false);
	t_forced = listener;
	++g_forced;
}

// in place of the standard listener's OnDetectionUpdate
int OnDetectionUpdate(void* listener, void* knowledge)
{
	const int r = original(listener, knowledge);
	if (t_dispatching == knowledge && r == 0 && !t_forced && g_forced < kForcedMoves)
		ForceMove(knowledge, listener);   // the walk now holds a pointer into a freed block, as after a real push
	return r;
}

// in place of the dispatch call
void Dispatch(void* knowledge)
{
	t_dispatching = knowledge;
	originalDispatch(knowledge);
	t_dispatching = nullptr;
	if (t_forced) {
		const List* list = ListOf(knowledge);
		bool gone = true;
		uint32_t kept = 0;
		for (uint32_t i = 0; i < list->size; ++i) {
			if (list->data[i] == t_forced) gone = false;
			for (uint32_t j = 0; j < t_otherCount; ++j) if (list->data[i] == t_others[j]) ++kept;
		}
		Log("forced move: listener %s the list, %u of %u other listeners still in it -> %s",
			gone ? "left" : "STILL IN", kept, t_otherCount, gone && kept == t_otherCount ? "correct" : "WRONG");
		t_forced = nullptr;
	}
}
