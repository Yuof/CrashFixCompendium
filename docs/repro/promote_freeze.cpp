// PromoteFreeze: the freeze without the game. This program maps an unpacked SkyrimSE.exe into its own memory at the exe's own
// address and runs the game's functions around the promote lock on several threads: the four that take it, the six that change an
// actor's process level under the level lock, and the game's lock function on the lock of pending level changes. Their code is
// unchanged except for what the fix patches, and the fix is the real source file. The actors are stand-ins: each level function
// finds an actor that already has the level, takes its lock, gives it back and returns.
//   cl /O2 /EHsc /std:c++20 /MT /I ..\..\src promote_freeze.cpp
//   promote_freeze.exe <SkyrimSE.exe> <se|ae|vr> <ids.txt> [seconds] [speed]
//     ids.txt   "<Address Library id> <hex offset>" per line, for the ids in src/fixes/PromoteFreeze.cpp. Empty for VR
//     seconds   how long the threads run at full speed at the end, 10 if left out
//     speed     only that part
// 1 every pair: one thread has the promote lock and asks for another lock, the other thread the other way round. With the fix,
//   without it, and with each of its patches left out. A pair is frozen when both threads only sleep at their locks. It is then
//   let go. The pairs with a lock that isn't part of the exe stay frozen with the fix too: the game has such locks in objects,
//   and the thread that proceeds could delete the object.
// 2 full speed: six threads mix all of it. It counts the moments in which two threads were in the promote lock's part at once, and
//   compares the entries that went into the game's queue with the ones that came out.
#define NOMINMAX
#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

using namespace std::literals;

extern "C" int _tls_index;
__declspec(thread) char g_tls[0x3000];  // the game writes to its own thread-local memory at +768h

constexpr std::uintptr_t kBase = 0x140000000;
enum class Runtime { kSE, kAE, kVR } g_runtime;
std::map<std::uint64_t, std::uint32_t> g_ids;
std::uint8_t* g_near;       // executable memory within a jump's reach of the exe
std::size_t   g_nearUsed;
std::uint8_t* Near(std::size_t a_size) { return g_near + std::exchange(g_nearUsed, g_nearUsed + ((a_size + 15) & ~std::size_t{ 15 })); }

// ---- the few CommonLib names that the fix uses
namespace REL
{
	inline void safe_write(std::uintptr_t a_at, const void* a_data, std::size_t a_size) { std::memcpy(reinterpret_cast<void*>(a_at), a_data, a_size); }
	struct Module
	{
		static Module  get() { return {}; }
		static bool    IsAE() { return g_runtime == Runtime::kAE; }
		std::uintptr_t base() const { return kBase; }
	};
	struct VariantID
	{
		explicit constexpr VariantID(std::uint64_t a_se, std::uint64_t a_ae, std::uint64_t a_vr) : se(a_se), ae(a_ae), vr(a_vr) {}
		std::uintptr_t address() const { return kBase + (g_runtime == Runtime::kVR ? static_cast<std::uint32_t>(vr) : g_ids.at(g_runtime == Runtime::kAE ? ae : se)); }
		std::uint64_t  se, ae, vr;
	};
	struct ID
	{
		explicit constexpr ID(std::uint64_t a_id) : id(a_id) {}
		std::uintptr_t address() const { return kBase + g_ids.at(id); }
		std::uint64_t  id;
	};
}
namespace SKSE
{
	struct Trampoline
	{
		void* allocate(std::size_t a_size) { return Near(a_size); }
		template <std::size_t N, class F>
		void write_call(std::uintptr_t a_at, F a_to)
		{
			auto* slot = Near(14);
			if constexpr (N == 5) {
				constexpr std::uint8_t jump[]{ 0xFF, 0x25, 0, 0, 0, 0 };
				std::memcpy(slot, jump, sizeof(jump));
				std::memcpy(slot + sizeof(jump), &a_to, sizeof(a_to));
			} else {  // call [slot]
				static_assert(N == 6);
				std::memcpy(slot, &a_to, sizeof(a_to));
			}
			const auto rel = static_cast<std::int32_t>(reinterpret_cast<std::uintptr_t>(slot) - (a_at + N));
			std::memcpy(reinterpret_cast<void*>(a_at + N - 4), &rel, sizeof(rel));
		}
	};
	inline Trampoline& GetTrampoline() { static Trampoline t; return t; }
}
void WINAPI Waits(DWORD a_ms);
namespace RE
{
	class BSSpinLock  // as in CommonLibSSE-NG
	{
	public:
		enum { kFastSpinThreshold = 10000 };
		void Lock(std::uint32_t = 0)
		{
			const auto me = GetCurrentThreadId();
			if (owner == me) {
				_InterlockedIncrement(&count);
				return;
			}
			for (std::uint32_t n = 0; _InterlockedCompareExchange(&count, 1, 0);) Waits(++n < kFastSpinThreshold ? 0 : 1);
			owner = me;
		}
		void Unlock()
		{
			if (owner != GetCurrentThreadId()) return;
			if (count == 1) {
				owner = 0;
				_mm_mfence();
				_InterlockedCompareExchange(&count, 0, 1);
			} else {
				_InterlockedDecrement(&count);
			}
		}

	private:
		volatile std::uint32_t owner;
		volatile long          count;
	};
}
// Every wait at one of the locks goes through here: the game's (its import of Sleep), the fix's and BSSpinLock's above
thread_local int           t_who = 0;
std::atomic<std::uint64_t> g_sleeps[6];
void WINAPI Waits(DWORD a_ms)
{
	++g_sleeps[t_who];
	Sleep(a_ms);
}
std::atomic<std::uint64_t> g_logged;
namespace logger
{
	template <class... A>
	void info(std::format_string<A...>, A&&...) { ++g_logged; }
}

#define Sleep Waits
#include "../../src/fixes/PromoteFreeze.cpp"
#undef Sleep

namespace
{
	using namespace PromoteFreeze;

	template <class T>
	T& At(std::uintptr_t a_at) { return *reinterpret_cast<T*>(a_at); }
	std::uintptr_t RipTarget(std::uintptr_t a_displacement) { return a_displacement + 4 + At<std::int32_t>(a_displacement); }

	bool Map(const char* a_exe)
	{
		std::ifstream     file(a_exe, std::ios::binary);
		std::vector<char> b(std::istreambuf_iterator<char>(file), {});
		if (b.size() < 0x1000) return false;
		const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(b.data() + reinterpret_cast<const IMAGE_DOS_HEADER*>(b.data())->e_lfanew);
		if (!VirtualAlloc(reinterpret_cast<void*>(kBase), nt->OptionalHeader.SizeOfImage, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)) return false;
		std::memcpy(reinterpret_cast<void*>(kBase), b.data(), nt->OptionalHeader.SizeOfHeaders);
		const auto* s = IMAGE_FIRST_SECTION(nt);
		for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
			std::memcpy(&At<char>(kBase + s[i].VirtualAddress), b.data() + s[i].PointerToRawData, std::min(s[i].SizeOfRawData, s[i].Misc.VirtualSize));
		}
		for (std::uintptr_t at = kBase - 0x10000; !g_near && at > kBase - 0x40000000; at -= 0x10000) {
			g_near = static_cast<std::uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(at), 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
		}
		return g_near;
	}

	// ---- stand-ins
	constexpr REL::VariantID kChangers[]{  // the functions that take the level lock
		REL::VariantID{ 36501, 37501, 0x5EC420 }, REL::VariantID{ 36502, 37502, 0x5EC800 }, REL::VariantID{ 36613, 37621, 0x5F7BC0 },
		REL::VariantID{ 36614, 37622, 0x5F8480 }, REL::VariantID{ 36615, 37623, 0x5F8BF0 }, REL::VariantID{ 36616, 37624, 0x5F91A0 },
	};
	using Change_t = std::uintptr_t (*)(std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t);

	std::uintptr_t One() { return 1; }
	void*          g_table[0x200];                              // a class table: every function returns 1
	alignas(16) std::uint8_t g_actor[std::size(kChangers) + 1][0x400];  // one per level function, the last one gets promoted and demoted
	alignas(16) std::uint8_t g_process[std::size(kChangers) + 1][0x400];
	alignas(16) std::uint8_t g_saves[0x1000];                   // BGSSaveLoadGame: nothing is loading
	struct Entry { std::uint64_t handle; std::uintptr_t owner; };
	Entry g_queue[0x10000];

	void Replace(std::uintptr_t a_function, void* a_with)
	{
		At<std::uint16_t>(a_function) = 0xB848;  // mov rax, a_with / jmp rax
		std::memcpy(&At<char>(a_function + 2), &a_with, 8);
		At<std::uint16_t>(a_function + 10) = 0xE0FF;
	}

	struct QueueState { Entry* data; std::uint32_t capacity, pad; std::uint32_t size; };
	QueueState& Queue() { return At<QueueState>(kPromoteLock.address() + 8); }

	using Taker_t = std::uintptr_t (*)(void*, void*, std::uintptr_t, std::uintptr_t);
	Taker_t TakerAt(std::size_t a_i) { return reinterpret_cast<Taker_t>(kTakers[a_i].address()); }
	void    Helper() { std::uint64_t guard; TakerAt(3)(&guard, nullptr, 0, 0); }
	void    HelperOff() { reinterpret_cast<void (*)(void*)>(kTakers[3].address() + 0x30)(nullptr); }  // the next function, on every build

	void ChangeLevel(std::size_t a_j)
	{
		const auto change = reinterpret_cast<Change_t>(kChangers[a_j].address());
		std::uint64_t remove = 0;
		if (a_j == 0) change(reinterpret_cast<std::uintptr_t>(g_actor[0]), reinterpret_cast<std::uintptr_t>(&remove), 0, 0);
		else change(reinterpret_cast<std::uintptr_t>(g_actor[a_j]), 2, 0, 0);  // 2: the level that "from a save" is asked for
	}
	std::atomic<std::uint64_t> g_pushed, g_popped;
	void RunQueue();
	void Take(std::size_t a_i, std::uintptr_t a_owner)
	{
		switch (a_i) {
		case 0: TakerAt(0)(nullptr, std::end(g_actor)[-1], a_owner | 1, 0); break;  // an owner that never gets into the queue
		case 1:
			if (Queue().size > std::size(g_queue) / 2) RunQueue();  // a full one would grow, and there is no memory manager here
			TakerAt(1)(nullptr, std::end(g_actor)[-1], a_owner & ~std::uintptr_t{ 1 }, 0);
			++g_pushed;
			break;
		case 2: TakerAt(2)(nullptr, nullptr, 0, 0); break;
		default: Helper(); HelperOff();
		}
	}

	bool Prepare()
	{
		const auto promote = kTakers[0].address();  // the same instructions on every build
		if (At<std::uint16_t>(promote + 0x22) != 0x0D8B || At<std::uint16_t>(promote + 0x182) != 0x15FF) return puts("PromoteReference is not the code I know"), false;
		At<std::uint32_t>(RipTarget(promote + 0x24)) = _tls_index;
		At<void*>(RipTarget(promote + 0xAA)) = g_saves;
		const auto thread = RipTarget(promote + 0x184);
		At<void*>(thread) = &GetCurrentThreadId;
		int sleeps = 0;
		const auto lock = kLock.address();
		for (auto at = lock; at < lock + 0xB0; ++at) {
			if (At<std::uint16_t>(at) == 0x15FF && RipTarget(at + 2) != thread) At<void*>(RipTarget(at + 2)) = &Waits, ++sleeps;
		}
		if (!sleeps) return puts("no call of Sleep in BSSpinLock::Lock"), false;
		Replace(promote + 0x98 + At<std::int32_t>(promote + 0x94), &One);  // the list of an actor's owners
		Replace(promote + 0xC6 + At<std::int32_t>(promote + 0xC2), &One);  // "is it a big light": nothing to mark as changed

		for (auto*& f : g_table) f = reinterpret_cast<void*>(&One);
		const std::size_t process = g_runtime == Runtime::kAE ? 0xF8 : 0xF0;
		constexpr std::uint8_t level[]{ 0, 2, 0, 3, 2, 1, 0 };
		for (std::size_t i = 0; i < std::size(g_actor); ++i) {
			for (std::size_t k = 0; k < sizeof(g_actor[i]); k += 8) *reinterpret_cast<void**>(g_actor[i] + k) = g_table;
			std::memset(g_actor[i] + 8, 0, 0x28);          // no references: the game then uses the empty handle
			g_actor[i][0x11] = 4;                          // persistent already
			g_actor[i][0x18] = 0x40;                       // and in the plugin too: no saved changes to load
			g_actor[i][0x1A] = 0x3E;                       // an actor
			std::memset(g_process[i], level[i], sizeof(g_process[i]));
			*reinterpret_cast<void**>(g_actor[i] + process) = i == 0 || i == 2 ? nullptr : g_process[i];
		}
		Queue() = { g_queue, static_cast<std::uint32_t>(std::size(g_queue)), 0, 0 };
		return true;
	}

	// ---- 1: every pair
	// the patches: 0-3 the functions that take the promote lock, 4 the sleep in the lock function, AE also 5-10 the ones in the level
	// functions
	std::vector<std::uintptr_t>              g_at;
	std::vector<std::array<std::uint8_t, 8>> g_bytes[2];  // without, with
	void FindPatches()
	{
		for (const auto& taker : kTakers) g_at.push_back(FindCall(taker.address(), kTakerSpan, kLock.address()).site);
		g_at.push_back(FindSleep(kLock.address()));
		if (REL::Module::IsAE()) {
			for (const auto id : kLevelAE) g_at.push_back(FindSleep(REL::ID(id).address()));
		}
	}
	void Save(int a_with) { for (const auto at : g_at) std::memcpy(g_bytes[a_with].emplace_back().data(), &At<char>(at), 8); }
	void Patch(std::size_t a_k, bool a_on) { std::memcpy(&At<char>(g_at[a_k]), g_bytes[a_on][a_k].data(), 8); }

	std::atomic<int>         g_trial, g_step, g_done;
	std::atomic<std::size_t> g_i, g_j;
	std::atomic<bool>        g_stop;
	constexpr REL::VariantID kPendingLock{ 517924, 404440, 0x3000B78 };  // the list of pending level changes
	RE::BSSpinLock  g_object;  // stands for a lock inside an object
	RE::BSSpinLock& PendingLock() { return At<RE::BSSpinLock>(kPendingLock.address()); }
	RE::BSSpinLock& PromoteLock() { return At<RE::BSSpinLock>(kPromoteLock.address()); }
	RE::BSSpinLock& LevelLock() { return At<RE::BSSpinLock>(kLevelLock.address()); }
	const auto GameLock = [](RE::BSSpinLock& a_lock) { reinterpret_cast<void (*)(RE::BSSpinLock*, std::uint32_t)>(kLock.address())(&a_lock, 0); };

	// The locks that the promote lock's owner asks for: 0-5 the level lock, in the six functions. The others through
	// BSSpinLock::Lock: 6 the one of pending level changes, 7 one inside an object
	constexpr std::uint32_t kObject = 7, kAsks = 8;
	std::size_t     PatchOf(std::size_t a_j) { return REL::Module::IsAE() && a_j < 6 ? 5 + a_j : 4; }
	RE::BSSpinLock& LockOf(std::size_t a_j) { return a_j < 6 ? LevelLock() : a_j == kObject ? g_object : PendingLock(); }
	void Ask(std::size_t a_j)
	{
		if (a_j < 6) return ChangeLevel(a_j);
		GameLock(LockOf(a_j));
		LockOf(a_j).Unlock();
	}

	DWORD WINAPI Pair(void* a_who)
	{
		g_tls[0] = 0;
		t_who = a_who ? 1 : 0;
		for (int trial = 0;;) {
			while (g_trial == trial && !g_stop) SwitchToThread();
			if (g_stop) return 0;
			++trial;
			if (!a_who) {  // has the promote lock, asks for the other one
				Helper();
				++g_step;
				while (g_step < 2) SwitchToThread();
				Ask(g_j);
				HelperOff();
			} else {  // has the other lock, asks for the promote lock
				while (g_step < 1) SwitchToThread();
				GameLock(LockOf(g_j));
				++g_step;
				Take(g_i, 0x1000);
				LockOf(g_j).Unlock();
			}
			++g_done;
		}
	}
	bool Free(const RE::BSSpinLock& a_lock) { return *reinterpret_cast<const volatile std::uint64_t*>(&a_lock) == 0; }
	bool Freezes(std::size_t a_i, std::size_t a_j)
	{
		if (a_i == 2) Queue().size = 1;  // the queue's run asks for the lock only when something is in it
		g_i = a_i;
		g_j = a_j;
		g_step = 0;
		g_done = 0;
		++g_trial;
		bool          frozen = false;
		std::uint64_t both[2]{};
		const auto    first = std::array{ g_sleeps[0].load(), g_sleeps[1].load() };
		const auto    start = GetTickCount64();
		while (g_done < 2) {
			SwitchToThread();
			if (!both[0]) {
				if (g_sleeps[0] != first[0] && g_sleeps[1] != first[1]) both[0] = g_sleeps[0], both[1] = g_sleeps[1];  // both wait
			} else if (!frozen && g_sleeps[0] > both[0] + 20 && g_sleeps[1] > both[1] + 20) {
				frozen = true;
				*reinterpret_cast<volatile std::uint64_t*>(&LockOf(a_j)) = 0;  // take the lock away from its owner, who stands at the promote lock
			}
			if (GetTickCount64() - start > 20000) {
				puts("a thread does not come back even so, the program stops here");
				ExitProcess(3);
			}
		}
		Queue().size = 0;
		if (!Free(PromoteLock()) || !Free(LevelLock()) || !Free(LockOf(a_j))) {
			puts("a lock was not given back");
			ExitProcess(3);
		}
		return frozen;
	}
	void Matrix(const char* a_name, bool a_all, std::size_t a_leftOut = 99)
	{
		for (std::size_t k = 0; k < g_at.size(); ++k) Patch(k, a_all && k != a_leftOut);
		int  frozen[2]{}, wrong = 0;
		for (std::size_t i = 0; i < std::size(kTakers); ++i) {
			for (std::size_t j = 0; j < kAsks; ++j) {
				const bool f = Freezes(i, j);
				frozen[j == kObject] += f;
				wrong += f != (!a_all || j == kObject || a_leftOut == i || a_leftOut == PatchOf(j));
			}
		}
		printf("  %-52s %2d of 28 pairs freeze, with an object's lock %d of 4%s\n", a_name, frozen[0], frozen[1], wrong ? "   NOT AS EXPECTED" : "");
	}

	// ---- 2: full speed
	std::atomic<std::uint32_t> g_inside;
	std::atomic<std::uint64_t> g_overlaps, g_loops[6];
	void Work(std::uint64_t& a_random)
	{
		const auto me = GetCurrentThreadId();
		if (g_inside.exchange(me) != 0) ++g_overlaps;
		a_random = a_random * 6364136223846793005ull + 1442695040888963407ull;
		for (auto n = a_random >> 56; n; --n) _mm_pause();
		if (g_inside.exchange(0) != me) ++g_overlaps;
	}
	void RunQueue()  // counts what comes out
	{
		Helper();
		g_popped += Queue().size;
		Take(2, 0);
		HelperOff();
	}
	DWORD WINAPI Busy(void* a_who)
	{
		g_tls[0] = 0;
		const auto    who = reinterpret_cast<std::uintptr_t>(a_who);
		t_who = static_cast<int>(who);
		std::uint64_t random = 0x9E3779B97F4A7C15 * (who + 1);
		const auto    some = [&](std::uint32_t a_n) { return static_cast<std::size_t>((random = random * 6364136223846793005ull + 1442695040888963407ull) >> 33) % a_n; };
		while (!g_stop) {
			if (who < 2) {  // the promote lock, inside it other locks. Sometimes twice, as PromoteReference inside an alias function
				Helper();
				Work(random);
				const bool twice = some(3) == 0;
				if (twice) Helper();
				for (auto n = some(3) + 1; n; --n) {
					Ask(some(kAsks));
					Work(random);
				}
				if (some(4) == 0) Take(1, (who << 32) | (random & 0xFFFFFFF0));
				if (twice) HelperOff();
				HelperOff();
				if (some(4) == 0) RunQueue();
			} else if (who < 4) {  // another lock, inside it the promote lock. 2 also has the level lock then, as the main thread
				GameLock(PendingLock());
				if (who == 2) GameLock(LevelLock());
				for (auto n = some(3) + 1; n; --n) {
					if (some(2)) Take(some(2), (who << 32) | (random & 0xFFFFFFF0));
					Helper();
					Work(random);
					if (who == 2 && some(3) == 0) ChangeLevel(some(6));  // a level change inside it: the lock is this thread's already
					HelperOff();
				}
				if (who == 2) LevelLock().Unlock();
				PendingLock().Unlock();
			} else if (who == 4) {  // only the promote lock
				if (some(8) == 0) RunQueue();
				Helper();
				Work(random);
				HelperOff();
				Take(some(2), (who << 32) | (random & 0xFFFFFFF0));
			} else {  // only the other locks
				Ask(some(kAsks));
			}
			++g_loops[who];
		}
		return 0;
	}
	void FullSpeed(int a_seconds)
	{
		for (std::size_t k = 0; k < g_at.size(); ++k) Patch(k, true);
		g_pushed = g_popped = 0;
		const auto before = g_skipped.load();
		g_stop = false;
		HANDLE threads[6];
		for (std::uintptr_t i = 0; i < 6; ++i) threads[i] = CreateThread(nullptr, 0, &Busy, reinterpret_cast<void*>(i), 0, nullptr);
		Sleep(a_seconds * 1000);
		g_stop = true;
		bool stuck = WaitForMultipleObjects(6, threads, TRUE, 20000) != WAIT_OBJECT_0;  // a deadlocked thread never gets out of its loop
		for (const auto& n : g_loops) stuck |= n == 0;
		g_popped += Queue().size;
		std::uint64_t loops = 0;
		for (const auto& n : g_loops) loops += n;
		printf("  full speed, %d s: %llu loops, %llu waits skipped that would have frozen, %llu overlaps, queue %llu in / %llu out%s\n",
			a_seconds, loops, g_skipped - before, g_overlaps.load(), g_pushed.load(), g_popped.load(), stuck ? ", STUCK" : "");
		if (stuck || g_overlaps || g_pushed != g_popped || !Free(PromoteLock()) || !Free(LevelLock()) || !Free(PendingLock()) || !Free(g_object)) puts("  WRONG");
	}

	double Nanoseconds(void (*a_do)())
	{
		LARGE_INTEGER f, a, b;
		QueryPerformanceFrequency(&f);
		double best = 1e9;
		for (int r = 0; r < 20; ++r) {
			QueryPerformanceCounter(&a);
			for (int i = 0; i < 100000; ++i) a_do();
			QueryPerformanceCounter(&b);
			best = std::min(best, static_cast<double>(b.QuadPart - a.QuadPart) * 1e4 / static_cast<double>(f.QuadPart));
		}
		return best;
	}
}

LONG CALLBACK OnCrash(EXCEPTION_POINTERS* a_info)
{
	const auto* c = a_info->ContextRecord;
	const auto  self = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
	const auto  name = [&](std::uint64_t a_at) { return a_at > self && a_at < self + 0x1000000 ? std::format("program+{:X}", a_at - self) : std::format("exe+{:X}", a_at - kBase); };
	printf("  CRASH %08lX at %s, address %llX, thread's role %d, rax %llX rcx %llX rdx %llX rbx %llX rsi %llX rdi %llX r8 %llX\n   stack:", a_info->ExceptionRecord->ExceptionCode,
		name(c->Rip).c_str(), a_info->ExceptionRecord->NumberParameters > 1 ? a_info->ExceptionRecord->ExceptionInformation[1] : 0, t_who, c->Rax, c->Rcx, c->Rdx, c->Rbx, c->Rsi, c->Rdi, c->R8);
	for (const auto* sp = reinterpret_cast<const std::uint64_t*>(c->Rsp); sp < reinterpret_cast<const std::uint64_t*>(c->Rsp) + 60; ++sp) {
		if ((*sp > kBase + 0x1000 && *sp < kBase + 0x1800000) || (*sp > self + 0x1000 && *sp < self + 0x100000)) printf(" %s", name(*sp).c_str());
	}
	puts("");
	ExitProcess(4);
}

int main(int a_count, char** a_args)
{
	AddVectoredExceptionHandler(1, &OnCrash);
	setvbuf(stdout, nullptr, _IONBF, 0);
	if (a_count < 4) return puts("promote_freeze.exe <SkyrimSE.exe> <se|ae|vr> <ids.txt> [seconds] [speed]"), 2;
	SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
	g_runtime = a_args[2] == "se"sv ? Runtime::kSE : a_args[2] == "ae"sv ? Runtime::kAE : Runtime::kVR;
	std::ifstream ids(a_args[3]);
	std::uint64_t id;
	for (std::uint32_t at; ids >> std::dec >> id >> std::hex >> at;) g_ids[id] = at;
	g_tls[0] = 0;
	if (!Map(a_args[1])) return puts("not an unpacked exe, or its address is taken"), 2;
	if (!Prepare()) return 2;

	const auto lock = [] { Helper(); HelperOff(); };
	const auto other = [] { GameLock(PendingLock()); PendingLock().Unlock(); };
	const double without[]{ Nanoseconds(lock), Nanoseconds(other) };
	FindPatches();
	Save(0);
	const auto result = Install();
	printf("%s: %s\n", result.outcome == Outcome::kActive ? "active" : "NOT ACTIVE", result.detail.c_str());
	if (result.outcome != Outcome::kActive) return 1;
	Save(1);
	printf("  a free lock, taken and given back: the promote lock %.1f ns without the fix, %.1f with it. Any other lock %.1f, %.1f\n", without[0], Nanoseconds(lock), without[1], Nanoseconds(other));

	if (a_count < 6) {
		HANDLE pair[]{ CreateThread(nullptr, 0, &Pair, nullptr, 0, nullptr), CreateThread(nullptr, 0, &Pair, pair, 0, nullptr) };
		Matrix("without the fix", false);
		Matrix("with the fix", true);
		constexpr const char* names[]{ "PromoteReference", "DemoteReference", "the queue's run", "the helper that only locks", "BSSpinLock::Lock",
			"level by place", "level from a save", "MoveToHigh", "MoveToLow", "MoveToMiddleLow", "MoveToMiddleHigh" };
		for (std::size_t k = 0; k < g_at.size(); ++k) Matrix(std::format("without its patch of {}", names[k]).c_str(), true, k);
		g_stop = true;
		WaitForMultipleObjects(2, pair, TRUE, 5000);
	}
	g_queue[0] = {};
	FullSpeed(a_count > 4 ? atoi(a_args[4]) : 10);
	fflush(stdout);
	ExitProcess(0);
}
