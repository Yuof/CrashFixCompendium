// The thread of my test plugin for PerkEntryLists (1.6.1170). It goes through the perk entries of twelve actors with the
// game's own function, without a pause, as every hit and every spell effect does once. It looks at the first entry of each
// list only: that is the one whose memory the heap overwrites at once when the list is freed. Never install this to play.

struct Visitor
{
	void**             table;
	unsigned long long entries, gone;
};

int VisitFirst(Visitor* a_self, void* a_entry)  // slot 0 of the visitor. 0 ends the walk, 1 goes on
{
	++a_self->entries;
	void* table = nullptr;  // the entry's class table: a class of SkyrimSE.exe, unless the entry's memory is gone
	a_self->gone += !Read(a_entry, table) || !InGame(table);
	return 0;
}

void Walk(void* const (&a_actors)[12], const std::atomic<bool>& a_stop)
{
	void*   table[]{ reinterpret_cast<void*>(&VisitFirst) };
	Visitor visitor{ table, 0, 0 };
	// Actor::ForEachPerkEntry(actor, entry point, visitor), Address Library 37702
	const auto forEach = reinterpret_cast<void (*)(void*, std::uint8_t, Visitor*)>(g_base + 0x68CE90);
	while (!a_stop) {
		for (auto* actor : a_actors) {
			for (std::uint8_t point = 0; point < 92; ++point) {
				forEach(actor, point, &visitor);
			}
		}
	}
	Log("%llu entries read, %llu of them in freed memory", visitor.entries, visitor.gone);
}

// Read copies the value with ReadProcessMemory, so that a bad address is counted instead of crashing this function.
// InGame: the address lies in SkyrimSE.exe. Without the fix the crash comes from ForEachPerkEntry itself.
