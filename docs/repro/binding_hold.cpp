// Binding Hold Probe - test plugin for Crash Fix Compendium's BindingDirection (SkyrimSE.exe 1.6.1170).
// Never install this to play.
//
// The game writes a binding's direction twice when an NPC enters a state machine: a wrong value, a lookup, the right value.
// Another NPC has to read it between the two writes. The two rarely meet, because an NPC that enters a state machine wrote the
// right value itself just before it reads. This plugin makes them meet. It changes nothing else.
//   An NPC that enters a state machine without a start state waits before it copies the variables into it, 3 ms at most.
//   Another NPC that works out the same binding set stays between the two writes until the first one has read, 1 ms at most.
//
// BindingHoldProbe.log has a line for every meeting: the direction of isActive that the first NPC read (1 = out of the node, the
// right one) and isActive after its copy. Without the fix the direction is 0, unless a third NPC writes the right value in
// between. isActive becomes 1 when the NPC's variable is 1, and the game crashes. With the fix the direction is always 1.
// Needs BFCO and NPCs that attack in the same frame.

#include <windows.h>
#include <shlobj.h>

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>

struct SKSEPluginVersionData {
	uint32_t dataVersion, pluginVersion;
	char name[256], author[256], supportEmail[252];
	uint32_t versionIndependenceEx, versionIndependence, compatibleVersions[16], seVersionRequired;
};
extern "C" __declspec(dllexport) SKSEPluginVersionData SKSEPlugin_Version = {
	1, 1, "BindingHoldProbe", "diagnostic", "", 0, 0, { 0x01064920 /*1.6.1170 only: fixed addresses*/ }, 0
};

namespace {
	constexpr int64_t   kWaitUs = 3000, kHoldUs = 1000;
	constexpr uintptr_t kResolveAll = 0xAE5720, kResolve = 0xAE5790;  // all bindings of a set, one binding
	constexpr uintptr_t kLookupCall = 0xAE5834, kLookup = 0xA96D60;   // the lookup between the two writes
	constexpr uintptr_t kCopyCall = 0xAC16B7, kCopy = 0xAE5080;       // copies between a set's variables and a node
	constexpr uintptr_t kStateMachine = 0x1964250;                    // hkbStateMachine's vtable
	constexpr uintptr_t kMembers = 0x201E200;                         // descriptions of its members, 28h bytes each
	constexpr int       kMemberCount = 28, kIsActive = 0x88;

	uintptr_t   g_base = 0;
	wchar_t     g_log[MAX_PATH];
	const void* g_isActive = nullptr;  // the member's description

	std::atomic<void*>    g_waiting{ nullptr };  // the set an NPC is about to read
	std::atomic<void*>    g_gap{ nullptr };      // the set another NPC holds between the two writes
	std::atomic<uint32_t> g_meetings{ 0 }, g_wrong{ 0 }, g_set{ 0 };
	thread_local void*    t_set = nullptr;

	void Line(const char* a_format, ...)
	{
		char text[256];
		int  size = _snprintf_s(text, _TRUNCATE, "@%llu [%lu] ", GetTickCount64(), GetCurrentThreadId());
		va_list args;
		va_start(args, a_format);
		_vsnprintf_s(text + size, sizeof(text) - size, _TRUNCATE, a_format, args);
		va_end(args);
		strcat_s(text, "\n");
		// opened for every line: the last one has to survive a crash. Appending like this, two threads can't overwrite each other
		const auto file = CreateFileW(g_log, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, 0, nullptr);
		if (file != INVALID_HANDLE_VALUE) {
			DWORD written;
			WriteFile(file, text, static_cast<DWORD>(strlen(text)), &written, nullptr);
			CloseHandle(file);
		}
	}

	template <class T>
	T At(const void* a_object, size_t a_offset)
	{
		return *reinterpret_cast<const T*>(static_cast<const uint8_t*>(a_object) + a_offset);
	}

	template <class Test>
	void Until(int64_t a_us, Test a_test)
	{
		LARGE_INTEGER now, end, second;
		QueryPerformanceFrequency(&second);
		QueryPerformanceCounter(&end);
		end.QuadPart += second.QuadPart * a_us / 1000000;
		do {
			if (a_test()) return;
			YieldProcessor();
			QueryPerformanceCounter(&now);
		} while (now.QuadPart < end.QuadPart);
	}

	// 0 if a binding of isActive points into the node now (BFCO's power attacks have two)
	int Direction(const void* a_set)
	{
		const auto* binding = At<const uint8_t*>(a_set, 0x10);
		for (int i = 0; i < At<int>(a_set, 0x18); ++i, binding += 0x28) {
			if (At<int>(binding, 0x10) == kIsActive + 1 && !(At<uint8_t>(binding, 0x24) & 1)) return 0;
		}
		return 1;
	}

	void Resolve(void* a_set, void* a_binding, void* a_node)
	{
		t_set = a_set;
		reinterpret_cast<void (*)(void*, void*, void*)>(g_base + kResolve)(a_set, a_binding, a_node);
		t_set = nullptr;
	}

	// between the two writes
	void* Lookup(const void* a_member, const char* a_attribute)
	{
		auto* found = reinterpret_cast<void* (*)(const void*, const char*)>(g_base + kLookup)(a_member, a_attribute);
		void* none = nullptr;
		if (a_member == g_isActive && t_set && g_waiting == t_set && g_gap.compare_exchange_strong(none, t_set)) {
			Until(kHoldUs, [] { return g_waiting != t_set; });
			g_gap = nullptr;
		}
		return found;
	}

	void Copy(void* a_set, void* a_context, bool a_toVariables, void* a_node)
	{
		const auto copy = reinterpret_cast<void (*)(void*, void*, bool, void*)>(g_base + kCopy);
		// a state machine that isn't started and has no state: the file's start state doesn't exist
		const bool unstarted = !a_toVariables && At<uintptr_t>(a_node, 0) == g_base + kStateMachine && !At<bool>(a_node, kIsActive) &&
		                       At<uint16_t>(a_node, 0x102) == 0xFFFE;
		void* none = nullptr;
		if (!unstarted || !g_waiting.compare_exchange_strong(none, a_set)) {
			return copy(a_set, a_context, a_toVariables, a_node);
		}
		Until(kWaitUs, [=] { return g_gap == a_set; });
		const bool met = g_gap == a_set;
		const int  direction = Direction(a_set);
		copy(a_set, a_context, a_toVariables, a_node);
		const bool held = met && g_gap == a_set;  // the other NPC didn't leave the gap before the copy was done
		g_waiting = nullptr;
		if (held) {
			const auto meeting = ++g_meetings;
			const auto wrong = g_wrong += !direction;
			const auto set = g_set += At<bool>(a_node, kIsActive);
			Line("meeting %u: direction %d, isActive 0 -> %d; so far %u wrong directions, isActive set %u times; %s", meeting, direction,
				At<bool>(a_node, kIsActive), wrong, set, reinterpret_cast<const char*>(At<uintptr_t>(a_node, 0x38) & ~uintptr_t{ 1 }));
		}
	}

	uintptr_t Target(uintptr_t a_site)  // of a call, as an offset in the exe
	{
		if (*reinterpret_cast<uint8_t*>(g_base + a_site) != 0xE8) return 0;
		int32_t rel;
		memcpy(&rel, reinterpret_cast<void*>(g_base + a_site + 1), 4);
		return a_site + 5 + rel;
	}

	void Redirect(uintptr_t a_site, uint8_t* a_slot, void* a_to)
	{
		memcpy(a_slot, "\xFF\x25\x00\x00\x00\x00", 6);  // jmp [rip+0]
		memcpy(a_slot + 6, &a_to, 8);
		const auto rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(a_slot) - (g_base + a_site + 5));
		auto*      at = reinterpret_cast<void*>(g_base + a_site + 1);
		DWORD      old;
		VirtualProtect(at, 4, PAGE_EXECUTE_READWRITE, &old);
		memcpy(at, &rel, 4);
		VirtualProtect(at, 4, old, &old);
		FlushInstructionCache(GetCurrentProcess(), at, 4);
	}
}

// The fix leaves the lookup's call as it is, so this plugin works before and after it
extern "C" __declspec(dllexport) bool SKSEPlugin_Load(const void*)
{
	wchar_t docs[MAX_PATH];
	if (FAILED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, 0, docs))) return true;
	swprintf_s(g_log, L"%s\\My Games\\Skyrim Special Edition\\SKSE\\BindingHoldProbe.log", docs);
	SYSTEMTIME t;
	GetLocalTime(&t);
	Line("==== launch %04u-%02u-%02u %02u:%02u:%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
	g_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));

	uintptr_t resolveCall = 0;
	for (uintptr_t at = kResolveAll; at < kResolveAll + 0x61; ++at) {
		if (Target(at) == kResolve) resolveCall = at;
	}
	if (resolveCall && Target(kLookupCall) == kLookup && Target(kCopyCall) == kCopy) {
		for (int i = 0; i < kMemberCount; ++i) {
			const auto* member = reinterpret_cast<const uint8_t*>(g_base + kMembers + 0x28 * i);
			if (strcmp(At<const char*>(member, 0), "isActive") == 0) g_isActive = member;
		}
	}
	uint8_t* mem = nullptr;
	for (uintptr_t a = (g_base - 0x10000) & ~uintptr_t(0xFFFF); g_isActive && !mem && a > g_base - 0x70000000; a -= 0x10000)
		mem = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(a), 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
	if (mem) {
		Redirect(resolveCall, mem, reinterpret_cast<void*>(&Resolve));
		Redirect(kLookupCall, mem + 16, reinterpret_cast<void*>(&Lookup));
		Redirect(kCopyCall, mem + 32, reinterpret_cast<void*>(&Copy));
	}
	Line(mem ? "three hooks installed" : "unexpected code: nothing changed");
	return true;
}
