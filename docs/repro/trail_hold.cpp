// PrecisionTrailList: the part of a test plugin that makes two additions to Precision's trail list meet, and checks the list.
// Never install this to play.
// Add stands in front of the function that adds a trail (std::vector::emplace_back, Precision.dll+38EC0 in 2.0.6 and +3D6C0
// in Redsand Particles 1.3.1) and calls whatever was there: Precision's own code, or the fix. A thread waits up to 4 ms for a
// second one, and then both proceed together. When the last of them exits, the list must have grown by exactly the trails
// that were added. A main thread that changed the list in that time would show up here too.

struct Trail { void *trail, *count; };         // std::shared_ptr<AttackTrail>
struct List { Trail *first, *last, *end; };    // PrecisionHandler::_attackTrails
void* (*g_next)(List*, Trail*);

SRWLOCK          g_group = SRWLOCK_INIT;       // guards the four below
int              g_inside, g_added;
std::ptrdiff_t   g_before;
void*            g_new[32];
std::atomic<int> g_arrived;

void* Add(List* a_list, Trail* a_trail)
{
	AcquireSRWLockExclusive(&g_group);
	if (g_inside++ == 0) {                     // the first of a group
		g_before = a_list->last - a_list->first;
		g_added = 0;
		g_arrived = 0;
	}
	g_new[g_added++ % 32] = a_trail->trail;
	ReleaseSRWLockExclusive(&g_group);

	++g_arrived;
	for (const auto end = Now() + 4ms; g_arrived < 2 && Now() < end;) {
		_mm_pause();
	}
	void* const result = g_next(a_list, a_trail);

	AcquireSRWLockExclusive(&g_group);
	if (--g_inside == 0) {                     // the last of the group
		const auto now = a_list->last - a_list->first;
		int        empty = 0, missing = 0;
		for (std::ptrdiff_t i = 0; i < now; ++i) {
			empty += !a_list->first[i].trail;
		}
		for (int k = 0; k < g_added; ++k) {
			missing += !Contains(a_list, g_new[k]);
		}
		if (now != g_before + g_added || empty || missing) {
			Log("WRONG: {} trails before, {} added, {} now, {} empty entries, {} of the added ones missing",
				g_before, g_added, now, empty, missing);
		}
	}
	ReleaseSRWLockExclusive(&g_group);
	return result;
}
