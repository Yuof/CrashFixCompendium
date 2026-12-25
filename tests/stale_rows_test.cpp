// Offline unit tests for stale_rows.h.
#include "stale_rows.h"

#include <cstdio>
#include <vector>

namespace
{
	int g_failures = 0;

#define CHECK(cond)                                                       \
	do {                                                                  \
		if (!(cond)) {                                                    \
			std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond); \
			++g_failures;                                                 \
		}                                                                 \
	} while (false)

	template <class... T>
	std::vector<const void*> lists(T... a_lists)
	{
		return { static_cast<const void*>(a_lists)... };
	}

	template <class... T>
	std::vector<StaleRows::Key> keys(T... a_keys)
	{
		return { a_keys... };
	}
}

int main()
{
	using StaleRows::CountDropped;
	using StaleRows::DroppedRef;
	using StaleRows::DroppedRows;
	using StaleRows::ForMessage;
	using StaleRows::Key;
	using StaleRows::LoopGuard;
	using StaleRows::QueueStale;
	using StaleRows::RowIsLive;
	using StaleRows::TakeDroppedRow;

	int objA = 0, objB = 0, l1 = 0, l2 = 0, menu1 = 0, menu2 = 0;

	CHECK(RowIsLive(&objA, {}, {}));
	CHECK(RowIsLive(&objA, lists(&l1, &l2), { { &l1, &objA }, { &l2, &objA } }));
	CHECK(!RowIsLive(&objA, lists(&l1), { { &l1, &objB } }));
	CHECK(!RowIsLive(&objA, lists(&l1, &l2), { { &l1, &objA } }));
	CHECK(RowIsLive(&objA, lists(nullptr, &l1), { { &l1, &objA } }));
	CHECK(!RowIsLive(&objA, lists(&l1), {}));

	LoopGuard g;
	const Key k1{ 7, &objA }, k2{ 7, &objB };
	CHECK(g.MayAct(&menu1, keys(k1)));
	CHECK(!g.MayAct(&menu1, keys(k1)));
	CHECK(!g.MayAct(&menu1, keys()));
	CHECK(!g.MayAct(&menu1, keys(k2)));
	g.Reset(&menu1);
	CHECK(g.MayAct(&menu1, keys(k1)));
	CHECK(g.MayAct(&menu1, keys()));
	CHECK(g.MayAct(&menu1, keys(k1)));
	CHECK(g.MayAct(&menu2, keys(k1)));
	CHECK(g.MayAct(&menu1, keys(k2)));

	int  sorted[3]{};
	auto queue = lists();
	CHECK(!QueueStale(queue, keys(k1)) && queue.empty());  // an empty queue rebuilds every row
	queue = lists(&sorted[1]);
	CHECK(!QueueStale(queue, keys()) && queue == lists(&sorted[1]));
	CHECK(QueueStale(queue, keys(Key{ 7, &sorted[2] }, Key{ 7, &sorted[0] }, Key{ 8, &sorted[0] })));
	CHECK(queue == lists(&sorted[0], &sorted[1], &sorted[2]));  // kept, sorted, each object once
	CHECK(!QueueStale(queue, keys(Key{ 7, &sorted[2] })) && queue.size() == 3);

	DroppedRows dropped{ { &objA, 2 } };
	CHECK(TakeDroppedRow(dropped, &objA));
	CHECK(TakeDroppedRow(dropped, &objA));
	CHECK(!TakeDroppedRow(dropped, &objA));
	CHECK(!TakeDroppedRow(dropped, &objB));

	const DroppedRef refs[]{ { &objA, false }, { &objA, true }, { &objB, false }, { nullptr, false } };
	CHECK(CountDropped(false, refs).empty());
	const auto counted = CountDropped(true, refs);
	CHECK(counted.size() == 2 && counted.at(&objA) == 1 && counted.at(&objB) == 1);

	CHECK(ForMessage(3).forget && !ForMessage(3).check);   // kHide
	CHECK(ForMessage(4).forget && !ForMessage(4).check);   // kForceHide
	CHECK(ForMessage(1).forget && ForMessage(1).check);    // kShow
	CHECK(!ForMessage(8).forget && ForMessage(8).check);   // kInventoryUpdate
	CHECK(!ForMessage(0).forget && ForMessage(0).check);   // kUpdate

	if (g_failures == 0) {
		std::printf("stale rows OK\n");
	}
	return g_failures == 0 ? 0 : 1;
}
