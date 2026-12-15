// FreedSkeletonLookup: the part of my test plugin that forces the order. Never install this to play.
//
// The garbage collector's round robin calls one handler per queue from a table (SkyrimSE+31870E0, 8 pointers). The
// equipment queue's handler (slot 1, SkyrimSE+63CB70) deletes one BipedAnim per call and returns 0 when its queue is
// empty. The plugin replaces that slot. From the moment the repro script creates a flag file (just before it disables
// the NPCs) the replacement returns 0 (empty) until every queued BipedAnim's skeleton root has been freed, or 1.5 s
// have passed. Nothing sleeps and no lock is kept: the collector goes on with its other queues and the game keeps
// running. A hook on BSFlattenedBoneTree's destructor (XPMSSE's skeleton root class) records the freed roots.

uintptr_t g_freedRoots[64];                               // a ring of recently freed roots
bool WasFreed(uintptr_t root);                            // root is in the ring

uint64_t GateBipedQueue(uintptr_t queues)                 // the collector's queue object
{
	if (g_gateOn) {
		const uint32_t n = *(uint32_t*)(queues + 0x78);    // the equipment queue: count
		const uintptr_t* bipeds = *(uintptr_t**)(queues + 0x68);  // ... and items
		uint32_t freed = 0;
		for (uint32_t i = 0; bipeds && i < n; ++i)
			freed += WasFreed(*(uintptr_t*)(bipeds[i] + 0x08));    // BipedAnim::root
		const bool timeout = Now() >= g_gateEnd;
		if (!timeout && (n == 0 || freed < n))
			return 0;                                         // "nothing queued": the BipedAnims wait
		g_gateOn = false;
	}
	return g_bipedQueue(queues);                          // the game's handler
}

void GateArm()                                            // on the flag file
{
	void** slot = (void**)(g_base + 0x31870E8);
	if (!g_bipedQueue) {
		g_bipedQueue = (BipedQueue_t)*slot;                  // SkyrimSE+63CB70
		InterlockedExchangePointer(slot, (void*)&GateBipedQueue);
	}
	g_gateEnd = Now() + 1500ms;
	g_gateOn = true;
}
