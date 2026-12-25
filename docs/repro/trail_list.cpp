// PrecisionTrailList: standalone reproduction without the game. Maps Precision.dll into memory without running DLL
// startup and calls its unmodified emplace_back across worker threads, matching parallel NPC animation jobs. Only
// malloc and free are overridden so freed buffers are scrubbed immediately and writes far past the end of a buffer fault.
//   cl /O2 /EHsc /std:c++20 /MT /utf-8 /I ../../src trail_list.cpp
//   trail_list.exe <Precision.dll> <rounds> <threads> [fix]
//     fix   install src/fixes/PrecisionTrailList.cpp first
// Each thread adds two trails per round, as Redsand Particles' build does for one swing. Every second round starts with an
// empty list that has room, the others with one that has to grow. After a round every trail has to be in the list once.
// It ends with 0 when all rounds are right, else with 1.
#include <Windows.h>
#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace std::literals;

// ---- the few CommonLib names the fix uses
namespace REL
{
	inline void safe_write(std::uintptr_t a_at, const void* a_data, std::size_t a_size)
	{
		DWORD old;
		VirtualProtect(reinterpret_cast<void*>(a_at), a_size, PAGE_EXECUTE_READWRITE, &old);
		std::memcpy(reinterpret_cast<void*>(a_at), a_data, a_size);
		VirtualProtect(reinterpret_cast<void*>(a_at), a_size, old, &old);
	}
	struct Module
	{
		static Module  get() { return {}; }
		std::uintptr_t base() const { return reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)); }
	};
	struct VariantID
	{
		std::uintptr_t address() const { return 0; }
	};
}
namespace SKSE
{
	struct Trampoline
	{
		void* allocate(std::size_t) { return nullptr; }  // for hooks in SkyrimSE.exe
	};
	inline Trampoline GetTrampoline() { return {}; }
}

#include "../../src/fixes/PrecisionTrailList.cpp"

namespace
{
	constexpr int         kMaxThreads = 6, kPerThread = 2;  // the game runs up to six animation jobs at once
	constexpr std::size_t kArena = 0x4000;

	// ---- memory: each thread takes from its own arena, and an unmapped page follows
	std::uint8_t*    g_arena[kMaxThreads + 1];
	std::size_t      g_used[kMaxThreads + 1];
	thread_local int t_who = kMaxThreads;

	void* __cdecl Allocate(std::size_t a_size)
	{
		auto& used = g_used[t_who];
		auto* block = g_arena[t_who] + used + 16;
		*reinterpret_cast<std::size_t*>(block - 16) = a_size;
		used += (a_size + 31) & ~std::size_t{ 15 };
		return block;
	}

	void __cdecl Free(void* a_block)
	{
		for (auto* arena : g_arena) {
			if (a_block >= arena + 16 && a_block < arena + kArena) {
				const auto size = *reinterpret_cast<std::size_t*>(static_cast<std::uint8_t*>(a_block) - 16);
				std::memset(a_block, 0xDD, (std::min)(size, kArena / 4));
			}
		}
	}

	// ---- what the DLL's function works on
	struct Trail  // std::shared_ptr<AttackTrail>
	{
		void* trail;
		void* count;
	};
	struct List  // PrecisionHandler::_attackTrails, a std::vector
	{
		Trail *first, *last, *end;
	};
	using Push_t = void* (*)(List*, Trail*);

	bool Readable(const List& a_list)  // a race can leave anything in it
	{
		for (auto* arena : g_arena) {
			const auto *low = reinterpret_cast<Trail*>(arena), *high = reinterpret_cast<Trail*>(arena + kArena);
			if (a_list.first >= low && a_list.last >= a_list.first && a_list.last <= high) {
				return true;
			}
		}
		return false;
	}

	alignas(64) List  g_list;
	Push_t            g_push;
	std::uint8_t*     g_image;
	std::atomic<long> g_destroyed;
	void Destroy(void*) { ++g_destroyed; }

	struct Count  // the block a shared_ptr counts its owners in
	{
		void (*const* functions)(void*);
		long owners, watchers;
	};
	void (*const kFunctions[])(void*) = { Destroy, Destroy, Destroy };
	Count g_count[kMaxThreads * kPerThread];

	DWORD Fault(EXCEPTION_POINTERS* a_info, std::uintptr_t& a_at)
	{
		a_at = reinterpret_cast<std::uintptr_t>(a_info->ExceptionRecord->ExceptionAddress) - reinterpret_cast<std::uintptr_t>(g_image);
		return EXCEPTION_EXECUTE_HANDLER;
	}

	std::uintptr_t Swing(int a_who)  // 0, or where the DLL crashed
	{
		std::uintptr_t at = 0;
		__try {
			for (int i = a_who * kPerThread; i < (a_who + 1) * kPerThread; ++i) {
				Trail trail{ &g_count[i], &g_count[i] };
				g_push(&g_list, &trail);
			}
		} __except (Fault(GetExceptionInformation(), at)) {
		}
		return at;
	}

	// ---- the DLL
	struct Build
	{
		const char*   name;
		std::uint32_t stamp, push;  // the linker's time stamp, and std::vector<std::shared_ptr<AttackTrail>>::emplace_back
	};
	constexpr Build kBuilds[]{
		{ "Precision 2.0.6", 0x6A967CB2, 0x38EC0 },  // from Precision.pdb
		{ "Redsand Particles 1.3.1", 0x6B1931AC, 0x3D6C0 },
	};

	bool Import(const char* a_name, void* a_to)
	{
		const auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(g_image + reinterpret_cast<IMAGE_DOS_HEADER*>(g_image)->e_lfanew);
		auto*       dll = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(
            g_image + nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
		for (; dll->Name; ++dll) {
			const auto* names = reinterpret_cast<std::uint64_t*>(g_image + dll->OriginalFirstThunk);
			for (int i = 0; names[i]; ++i) {
				if (!(names[i] >> 63) && !std::strcmp(reinterpret_cast<char*>(g_image + names[i] + 2), a_name)) {
					REL::safe_write(reinterpret_cast<std::uintptr_t>(g_image + dll->FirstThunk + 8 * i), &a_to, sizeof(a_to));
					return true;
				}
			}
		}
		return false;
	}
}

int main(int a_argc, char** a_argv)
{
	const int rounds = a_argc > 2 ? std::atoi(a_argv[2]) : 0, threads = a_argc > 3 ? std::atoi(a_argv[3]) : 0;
	if (rounds < 1 || threads < 1 || threads > kMaxThreads) {
		std::puts("trail_list.exe <Precision.dll> <rounds> <threads, 1 to 6> [fix]");
		return 2;
	}
	g_image = reinterpret_cast<std::uint8_t*>(LoadLibraryExA(a_argv[1], nullptr, DONT_RESOLVE_DLL_REFERENCES));
	if (!g_image) {
		std::puts("can't load the DLL");
		return 2;
	}
	const auto stamp = reinterpret_cast<IMAGE_NT_HEADERS64*>(g_image + reinterpret_cast<IMAGE_DOS_HEADER*>(g_image)->e_lfanew)->FileHeader.TimeDateStamp;
	const Build* build = nullptr;
	for (const auto& known : kBuilds) {
		if (known.stamp == stamp) {
			build = &known;
		}
	}
	if (!build || !Import("malloc", &Allocate) || !Import("free", &Free)) {
		std::puts("not a build this program knows");
		return 2;
	}
	g_push = reinterpret_cast<Push_t>(g_image + build->push);

	if (a_argc > 4) {
		const auto result = PrecisionTrailList::Install();
		std::printf("fix: %s\n", result.detail.c_str());
		if (result.outcome != Outcome::kActive) {
			return 1;
		}
	}

	for (auto*& arena : g_arena) {
		arena = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, kArena + 0x1000, MEM_RESERVE, PAGE_NOACCESS));
		VirtualAlloc(arena, kArena, MEM_COMMIT, PAGE_READWRITE);
	}
	for (auto& count : g_count) {
		count = { kFunctions, 1, 1 };
	}

	std::atomic<int>            go{ 0 }, back{ 0 };
	std::uintptr_t              crash[kMaxThreads]{};
	std::vector<std::thread>    pool;
	for (int who = 0; who < threads; ++who) {
		pool.emplace_back([&, who] {
			t_who = who;
			std::uint32_t random = 2463534242u + 77u * who;
			for (int round = 1; round <= rounds; ++round) {
				while (go.load(std::memory_order_acquire) != round) {
					_mm_pause();
				}
				random ^= random << 13, random ^= random >> 17, random ^= random << 5;
				for (auto n = random % 32; n; --n) {  // the swings don't start in the same nanosecond
					_mm_pause();
				}
				crash[who] = Swing(who);
				back.fetch_add(1, std::memory_order_release);
			}
		});
	}

	const int                     trails = threads * kPerThread;
	long                          crashed = 0, wrong = 0, lost = 0, empty = 0;
	std::map<std::uintptr_t, int> where;
	for (int round = 1; round <= rounds; ++round) {
		std::memset(g_used, 0, sizeof(g_used));
		for (auto* arena : g_arena) {
			std::memset(arena, 0, round > 1 && crashed ? kArena : 0x400);
		}
		g_list = {};
		if (round % 2) {
			g_list.first = g_list.last = static_cast<Trail*>(Allocate(64 * sizeof(Trail)));
			g_list.end = g_list.first + 64;
		}
		back = 0;
		go.store(round, std::memory_order_release);
		const auto limit = GetTickCount64() + 5000;
		while (back.load(std::memory_order_acquire) != threads) {
			_mm_pause();
			if (GetTickCount64() > limit) {
				std::printf("%s, %d threads: a thread did not come back in round %d\n", build->name, threads, round);
				std::fflush(stdout);
				TerminateProcess(GetCurrentProcess(), 1);
			}
		}

		bool crashes = false;
		for (int who = 0; who < threads; ++who) {
			if (crash[who]) {
				crashes = true;
				++where[crash[who]];
			}
		}
		if (crashes) {
			++crashed;
			continue;
		}
		int        found[kMaxThreads * kPerThread]{}, bad = 0;
		const auto size = Readable(g_list) ? g_list.last - g_list.first : 0;
		for (std::ptrdiff_t i = 0; i < size; ++i) {
			int k = 0;
			while (k < trails && g_list.first[i].trail != &g_count[k]) {
				++k;
			}
			(k < trails ? found[k] : bad)++;
		}
		int missing = 0, twice = 0;
		for (int k = 0; k < trails; ++k) {
			missing += found[k] == 0;
			twice += found[k] > 1;
		}
		lost += missing > 0;
		empty += bad > 0;
		wrong += missing || bad || twice || size != trails;
	}
	for (auto& thread : pool) {
		thread.join();
	}

	std::printf("%s, %d threads, %d rounds: %ld crashed, %ld left a wrong list (%ld lost a trail, %ld have an empty entry), %ld trails destroyed\n",
		build->name, threads, rounds, crashed, wrong, lost, empty, g_destroyed.load());
	for (const auto& [at, n] : where) {
		if (at < 0x400000) {
			std::printf("  Precision.dll+%06llX  %d\n", static_cast<unsigned long long>(at), n);
		} else {
			std::printf("  in malloc or free  %d\n", n);
		}
	}
	return crashed || wrong || g_destroyed ? 1 : 0;
}
