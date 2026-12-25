// AnimationEventLists: the race without the game. This program maps SkyrimSE.exe (1.6.1170) into its own memory at the exe's
// own address and runs the game's functions on two threads. One thread adds scripts to an actor's tables: scripts that listen
// (+997B30) or scripts that wait (+997960). The other thread does one of the things that can happen beside it in the game.
// The code of these functions is unchanged. What they need from the rest of the game is replaced: the allocator, reference
// counts, the way to an actor's animation graph, and the script engine that gets the event.
//   cl /O2 /EHsc /std:c++20 /MT animation_lists.cpp
//   animation_lists.exe <SkyrimSE.exe> <rounds> scripts|remove|unload [fix]
//     scripts   a second script starts to listen to the same four events
//     remove    the game removes other scripts (+997EF0), as it does when their magic effect ends. That goes through all tables
//     unload    the game unloads the actor's 3D ("GraphDeleting" through +996DD0). That deletes all requests for the actor
//     fix       hold the game's lock around the two functions that add, as src/fixes/AnimationEventLists.cpp does
// The exe has to be unpacked first: the code of Steam's file is encrypted on disk.
// It counts the rounds that crash, by address, the rounds that lose a script, and the rounds that leave a wrong count of free
// entries: a save made then can't be loaded. It stops when a thread never comes back.
#include <windows.h>
#include <intrin.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <vector>

extern "C" int _tls_index;
__declspec(thread) char g_tls[0x3000];  // the game writes to its own thread-local memory at +768h

namespace
{
	constexpr uintptr_t kBase = 0x140000000;
	constexpr uint32_t  kActor = 0x14, kEvents = 4;
	constexpr uint64_t  kScript[]{ 0xFE000D83, 0x10000D83, 0x3B000D62 };

	enum Mode { kScripts, kRemove, kUnload } g_mode;
	bool g_fix;
	bool Waits(uint32_t a_round) { return g_mode != kScripts && a_round % 2; }  // every second round adds scripts that wait

	struct ActorEvent { uint32_t actor, pad; const char* name; };
	struct Events { ActorEvent* data; uint64_t capacity; uint32_t size, pad; };
	const auto AddListener = reinterpret_cast<bool (*)(void*, const ActorEvent*, uint64_t)>(kBase + 0x997B30);
	const auto AddWaiting = reinterpret_cast<bool (*)(void*, const Events*, void*, uint32_t)>(kBase + 0x997960);
	const auto Remove = reinterpret_cast<uint64_t (*)(void*, uint64_t)>(kBase + 0x997EF0);
	const auto Deliver = reinterpret_cast<uint64_t (*)(void*, const char* const*, void*)>(kBase + 0x996DD0);
	const char* const kGraphDeleting = reinterpret_cast<const char*>(8);  // the game compares the address of the name

	alignas(64) uint8_t g_manager[0x80];  // +8 the script engine's handles, +10h the lock, +20h the table of actors
	const char*        g_name[kEvents + 1];  // only the address of a name counts. The last one is the third script's
	std::atomic<void*> g_listener;           // what the actor's animation graph sends its events to
	std::atomic<long>  g_woken;

	// ---- what the three functions need from the game
	thread_local int t_who = 2;
	uint8_t*         g_memory[3];
	size_t           g_used[3];
	void* Allocate(void*, size_t a_size, int, bool)
	{
		auto& used = g_used[t_who];
		auto* block = g_memory[t_who] + used + 16;
		*reinterpret_cast<size_t*>(block - 16) = a_size;
		used += (a_size + 31) & ~size_t{ 15 };
		return block;
	}
	void Overwrite(void* a_block)  // freed memory changes at once, so that a use after the free shows
	{
		for (auto* m : g_memory) {
			if (a_block >= m + 16 && a_block < m + 0x100000) {
				memset(a_block, 0xDD, *reinterpret_cast<size_t*>(static_cast<uint8_t*>(a_block) - 16));
			}
		}
	}
	void  Free(void*, void* a_block, bool) { Overwrite(a_block); }
	void  Delete(void* a_block, size_t) { Overwrite(a_block); }
	void* SetString(const char** a_to, const char* const* a_from) { return *a_to = *a_from, a_to; }
	void* EventSource(uint32_t) { static uint64_t source[32]; return source; }
	void  AddSink(void*, uint8_t* a_sink) { _InterlockedIncrement(reinterpret_cast<long*>(a_sink + 8)); g_listener = a_sink; }
	uint8_t g_strings[0x800];
	void* FixedStrings() { return g_strings; }
	void  Wake(void*, uint32_t, void*) { ++g_woken; }
	void  Nothing() {}
	int*  Errno() { static thread_local int e; return &e; }

	void* g_handlesTable[32];
	void* g_engineTable[64];
	struct Object { void** table; long references; };
	Object g_handles{ g_handlesTable, 1 }, g_engine{ g_engineTable, 1 };

	template <class T>
	T& At(uint32_t a_offset) { return *reinterpret_cast<T*>(kBase + a_offset); }
	template <class F>
	void Replace(uint32_t a_offset, F a_with)  // mov rax, a_with / jmp rax
	{
		At<uint16_t>(a_offset) = 0xB848;
		memcpy(&At<uint8_t>(a_offset + 2), &a_with, 8);
		At<uint16_t>(a_offset + 10) = 0xE0FF;
	}

	bool Map(const char* a_exe)
	{
		std::ifstream     file(a_exe, std::ios::binary);
		std::vector<char> b(std::istreambuf_iterator<char>(file), {});
		if (b.size() < 0x1000) return false;
		const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(b.data() + reinterpret_cast<const IMAGE_DOS_HEADER*>(b.data())->e_lfanew);
		if (!VirtualAlloc(reinterpret_cast<void*>(kBase), nt->OptionalHeader.SizeOfImage, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE)) return false;
		const auto* s = IMAGE_FIRST_SECTION(nt);
		for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
			memcpy(&At<char>(s[i].VirtualAddress), b.data() + s[i].PointerToRawData, min(s[i].SizeOfRawData, s[i].Misc.VirtualSize));
		}
		return At<uint32_t>(0x997B30) == 0x55C48B48;  // mov rax,rsp / push rbp: the unpacked 1.6.1170
	}

	// ---- the lock, the way the game takes it and gives it back
	struct Hold
	{
		volatile long* lock = g_fix ? reinterpret_cast<long*>(g_manager + 0x10) : nullptr;  // thread, count
		Hold()
		{
			void* guard;
			if (lock) reinterpret_cast<void (*)(void**, volatile long*)>(kBase + 0x1949B0)(&guard, lock);
		}
		~Hold()
		{
			if (!lock) return;
			if (lock[1] == 1) {
				lock[0] = 0;
				_mm_mfence();
				_InterlockedExchange(&lock[1], 0);
			} else {
				_InterlockedDecrement(&lock[1]);
			}
		}
	};
	void Listen(const char* a_name, uint64_t a_script)
	{
		const ActorEvent event{ kActor, 0, a_name };
		const Hold       hold;
		AddListener(g_manager, &event, a_script);
	}
	void WaitFor(const char* a_name, uint32_t a_stack)
	{
		ActorEvent   event{ kActor, 0, a_name };
		const Events events{ &event, 1, 1, 0 };
		const Hold   hold;
		AddWaiting(g_manager, &events, &g_engine, a_stack);
	}
	void Send(const char* a_name)
	{
		if (void* listener = g_listener) Deliver(listener, &a_name, nullptr);
	}
	void Unload()  // the actor's graph dispatches GraphDeleting once; later registrations attach to a fresh graph
	{
		if (void* listener = g_listener.exchange(nullptr)) Deliver(listener, &kGraphDeleting, nullptr);
	}

	// ---- a crash ends that thread's part of the round
	thread_local CONTEXT  t_start;
	thread_local bool     t_running;
	std::atomic<uint64_t> g_crash[3];
	LONG CALLBACK OnCrash(EXCEPTION_POINTERS* a_info)
	{
		auto* c = a_info->ContextRecord;
		if (!t_running) return EXCEPTION_CONTINUE_SEARCH;
		g_crash[t_who] = c->Rip;
		if (auto* lock = reinterpret_cast<long*>(g_manager + 0x10); lock[0] == static_cast<long>(GetCurrentThreadId())) lock[0] = lock[1] = 0;
		*c = t_start;
		return EXCEPTION_CONTINUE_EXECUTION;
	}
	template <class F>
	bool Try(F a_do)
	{
		g_crash[t_who] = 0;
		t_running = true;
		RtlCaptureContext(&t_start);
		if (!g_crash[t_who]) a_do();
		t_running = false;
		return !g_crash[t_who];
	}

	void Spin(uint64_t a_ticks) { for (const auto end = __rdtsc() + a_ticks; __rdtsc() < end;) {} }
	std::atomic<uint32_t> g_round, g_done[2];
	DWORD WINAPI Thread(void* a_who)
	{
		t_who = a_who ? 1 : 0;
		g_tls[0] = 0;
		uint32_t round = 0, random = 1234567 + t_who;
		for (;;) {
			while (g_round == round) _mm_pause();
			++round;
			Try([&] {
				for (uint32_t i = 0; i < kEvents && !g_crash[t_who]; ++i) {
					random = random * 1664525 + 1013904223;
					Spin(random >> 20);  // up to 4096 ticks, about a microsecond
					if (t_who && g_mode == kRemove) Remove(g_manager, 0x200000014 + (uint64_t{ i } << 32));
					else if (t_who && g_mode == kUnload) Unload();
					else if (Waits(round)) WaitFor(g_name[i], i);
					else Listen(g_name[i], kScript[t_who]);
				}
			});
			g_done[t_who] = round;
		}
	}

	// ---- a table: +4 capacity, +20h entries. An entry with no link to a next one is free
	struct Entry { uint64_t key; uint8_t* value; uint64_t next; };
	template <class F>
	void ForEach(uint8_t* a_table, F a_do)
	{
		auto* entries = *reinterpret_cast<Entry**>(a_table + 0x20);
		for (uint32_t i = 0; entries && i < *reinterpret_cast<uint32_t*>(a_table + 4); ++i) {
			if (entries[i].next) a_do(entries[i]);
		}
	}
	// A table also counts its free entries, at +8. A save gets "capacity - free" as the number of entries (+998AF0 for an actor,
	// +9966F0 for an event), and after it the entries that are there
	bool WrongCount()
	{
		bool       wrong = false;
		const auto check = [&](uint8_t* a_table) {
			uint32_t used = 0;
			ForEach(a_table, [&](Entry&) { ++used; });
			wrong |= *reinterpret_cast<uint32_t*>(a_table + 4) - *reinterpret_cast<uint32_t*>(a_table + 8) != used;
		};
		Try([&] {
			ForEach(g_manager + 0x20, [&](Entry& actor) {
				check(actor.value + 0x28);
				ForEach(actor.value + 0x28, [&](Entry& event) { check(event.value + 0x48); });
			});
		});
		return wrong;
	}
	bool Complete(uint32_t a_round)  // is every script in the tables, or has it been woken
	{
		uint32_t found = 0;
		const bool ok = Try([&] {
			if (Waits(a_round)) {
				for (uint32_t i = 0; i < kEvents; ++i) Send(g_name[i]);  // wakes everybody who still waits
				found = g_woken;
				return;
			}
			ForEach(g_manager + 0x20, [&](Entry& actor) { ForEach(actor.value + 0x28, [&](Entry& event) { ForEach(event.value + 0x48, [&](Entry&) { ++found; }); }); });
		});
		if (g_mode == kUnload && !Waits(a_round)) return ok;  // the requests from before the unloading are gone, as they should be
		return ok && found == (g_mode == kScripts ? 2 * kEvents : kEvents);
	}
	void Empty(uint32_t a_round)  // as after a race change
	{
		ForEach(g_manager + 0x20, [](Entry& e) { e.next = 0; });
		*reinterpret_cast<uint32_t*>(g_manager + 0x28) = *reinterpret_cast<uint32_t*>(g_manager + 0x24);
		*reinterpret_cast<uint64_t*>(g_manager + 0x10) = 0;
		g_used[0] = g_used[1] = g_used[2] = 0;
		g_listener = nullptr;
		g_woken = 0;
		g_engine.references = 1;
		if (Waits(a_round)) Listen(g_name[kEvents], kScript[2]);  // the actor has a listener already
	}
}

int main(int a_count, char** a_args)
{
	const char* const modes[]{ "scripts", "remove", "unload" };
	int mode = 0;
	while (a_count > 3 && mode < 3 && strcmp(a_args[3], modes[mode])) ++mode;
	if (a_count < 4 || mode == 3) return puts("animation_lists.exe <SkyrimSE.exe> <rounds> scripts|remove|unload [fix]"), 2;
	g_mode = static_cast<Mode>(mode);
	g_fix = a_count > 4;
	if (!Map(a_args[1])) return puts("not an unpacked SkyrimSE.exe 1.6.1170, or its address is taken"), 2;

	At<uint32_t>(0x35F0878) = _tls_index;
	At<uint32_t>(0x35F11D0) = 2;  // the game's memory manager is ready
	At<void*>(0x31AFBA8) = g_manager;
	Replace(0xCC40C0, &Allocate); Replace(0xCC4510, &Free); Replace(0x153AB8C, &Delete);
	Replace(0xCEC680, &SetString); Replace(0xCEC820, &SetString); Replace(0xCEC740, &Nothing);  // BSFixedString
	Replace(0x999EC0, &EventSource); Replace(0x2F7F80, &AddSink); Replace(0x6B0350, &Nothing);
	Replace(0x14EF60, &FixedStrings); Replace(0x9C9530, &Nothing); Replace(0x9C96A0, &Nothing);
	Replace(0x14259F0, &Nothing);
	At<void*>(0x174F4B8) = &GetCurrentThreadId; At<void*>(0x174F4C0) = &Sleep;
	At<void*>(0x174FF08) = &Errno; At<void*>(0x174FF00) = &Nothing;
	for (auto*& f : g_handlesTable) f = &Nothing;
	for (auto*& f : g_engineTable) f = &Nothing;
	g_engineTable[0x2B] = &Wake;
	*reinterpret_cast<const char**>(g_strings + 0x2B0) = kGraphDeleting;
	*reinterpret_cast<void**>(g_manager + 8) = &g_handles;
	*reinterpret_cast<uintptr_t*>(g_manager + 0x30) = kBase + 0x20193FC;  // the end mark of the table of actors
	for (auto*& m : g_memory) m = static_cast<uint8_t*>(VirtualAlloc(nullptr, 0x100000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
	AddVectoredExceptionHandler(1, &OnCrash);

	uint64_t random = 0x9E3779B97F4A7C15;
	const auto newNames = [&] {
		for (auto*& name : g_name) {
			random ^= random << 13; random ^= random >> 7; random ^= random << 17;
			name = reinterpret_cast<const char*>(0x20000000000 + (random & 0xFFFFFFFF0));
		}
	};
	newNames();
	Listen(g_name[0], kScript[0]);  // gives the table of actors its memory, which then stays
	static Entry actors[8];
	memcpy(actors, *reinterpret_cast<void**>(g_manager + 0x40), sizeof(actors));
	*reinterpret_cast<void**>(g_manager + 0x40) = actors;

	for (intptr_t i = 0; i < 2; ++i) SetThreadAffinityMask(CreateThread(nullptr, 0, &Thread, reinterpret_cast<void*>(i), 0, nullptr), 4ull << (2 * i));
	const uint32_t           rounds = atoi(a_args[2]);
	uint32_t                 done = 0, crashed = 0, lost = 0, wrong = 0;
	bool                     stuck = false;
	std::map<uint64_t, long> where;
	for (uint32_t round = 1; round <= rounds && !stuck; ++round) {
		if (round % 100 == 0) newNames();
		Empty(round);
		g_round = round;
		const auto start = GetTickCount64();
		while (g_done[0] != round || g_done[1] != round) {
			_mm_pause();
			if (GetTickCount64() - start > 2000) {
				stuck = true;
				break;
			}
		}
		done = round;
		if (stuck) printf("round %u: a thread does not come back, the program stops here\n", round);
		else if (const uint64_t at = g_crash[0] ? g_crash[0] : g_crash[1]) ++crashed, ++where[at - kBase];
		else {
			wrong += WrongCount();
			lost += !Complete(round);
		}
	}
	printf("%u rounds: %u crashed, %u lost a script, %u left a wrong count\n", done, crashed, lost, wrong);
	for (const auto& [at, n] : where) printf("  SkyrimSE.exe+%07llX  %ld\n", at, n);
	fflush(stdout);
	ExitProcess(0);
}
