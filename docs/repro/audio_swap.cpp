// Audio Swap Probe - test plugin for Crash Fix Compendium's NoAudioDevice (SkyrimSE.exe 1.6.1170).
// Never install this to play.
//
// When the game's sound can't start, BSAudioManager::Start deletes the audio object of that attempt and stores the
// silent one a few instructions later. The audio thread updates every 1 to 2 milliseconds and rarely hits that gap.
// This plugin holds the main thread in the gap for 50 milliseconds, so updates always run in it. It changes nothing else.
//
// Needs a PC without a playback device: Start never comes here when XAudio2 starts.
// AudioSwapProbe.log names the class of the object that both threads see, and counts the updates that ran in the gap.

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
	1, 1, "AudioSwapProbe", "diagnostic", "", 1 /*no struct use*/, 1 << 1 /*signatures*/, { 0 }, 0
};

namespace {
	constexpr DWORD     kHoldMs = 50;
	constexpr uintptr_t kAudio = 0x31CA5B8;                      // the game's current audio object (BSAudio*)
	constexpr uintptr_t kAfterDelete = 0xCB0C23, kNullName = 0xCBC120;   // Start: the call right behind the delete
	constexpr uintptr_t kLoopUpdate = 0xCB6F1C, kUpdate = 0xCB5420;      // the audio thread's loop: UpdateSounds

	uintptr_t             g_base = 0;
	wchar_t               g_log[MAX_PATH];
	std::atomic<uint64_t> g_old{ 0 };      // the object that didn't start
	std::atomic<bool>     g_gap{ false };  // the main thread is between the delete and the store
	std::atomic<uint32_t> g_updates{ 0 };  // updates that began in the gap
	std::atomic<bool>     g_after{ false };

	void Line(const char* a_format, ...)
	{
		char text[256];
		va_list args;
		va_start(args, a_format);
		_vsnprintf_s(text, _TRUNCATE, a_format, args);
		va_end(args);
		if (FILE* f = _wfopen(g_log, L"a")) {  // closed after every line: the last one has to survive a crash
			fprintf(f, "@%llu [%lu] %s\n", GetTickCount64(), GetCurrentThreadId(), text);
			fclose(f);
		}
	}

	uint64_t Read(uint64_t a_at)  // never faults, whatever the object has become
	{
		uint64_t value = ~0ull;
		ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(a_at), &value, sizeof(value), nullptr);
		return value;
	}

	const char* Class(uint64_t a_object)
	{
		static thread_local char other[64];
		const auto table = Read(a_object);
		if (table == 0) return "0, deleted";
		if (table == g_base + 0x19A1720) return "BSXAudio2Audio, intact";
		if (table == g_base + 0x19A11B8) return "BSNullImplAudio, the silent one";
		if (table == g_base + 0x19A0F48) return "BSAudio, destroyed";
		_snprintf_s(other, _TRUNCATE, "%llX, not an audio class", table);
		return other;
	}

	// main thread, in place of the first call behind the delete
	void* AfterDelete()
	{
		const auto old = Read(g_base + kAudio);
		g_old = old;
		g_gap = true;  // before the first line: without the fix the audio thread can crash while it is written
		Line("main: behind the delete, object %llX, class table %s", old, Class(old));
		Sleep(kHoldMs);
		Line("main: held %lu ms, %u audio updates began in it", kHoldMs, g_updates.load());
		g_gap = false;
		return reinterpret_cast<void* (*)()>(g_base + kNullName)();
	}

	// audio thread, in place of its call to UpdateSounds
	void Update(void* a_manager)
	{
		const auto object = Read(g_base + kAudio);
		if (g_gap) {
			if (g_updates++ == 0) {
				Line("audio: first update in the gap, object %llX, class table %s", object, Class(object));
			}
		} else if (g_old && object != g_old && !g_after.exchange(true)) {
			Line("audio: first update after the store, object %llX, class table %s", object, Class(object));
		}
		reinterpret_cast<void (*)(void*)>(g_base + kUpdate)(a_manager);
	}

	bool IsCall(uintptr_t a_site, uintptr_t a_target)
	{
		int32_t rel = 0;
		memcpy(&rel, reinterpret_cast<void*>(g_base + a_site + 1), 4);
		return *reinterpret_cast<uint8_t*>(g_base + a_site) == 0xE8 && a_site + 5 + rel == a_target;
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

extern "C" __declspec(dllexport) bool SKSEPlugin_Load(const void*)
{
	wchar_t docs[MAX_PATH];
	if (FAILED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, 0, docs))) return true;
	swprintf_s(g_log, L"%s\\My Games\\Skyrim Special Edition\\SKSE\\AudioSwapProbe.log", docs);
	SYSTEMTIME t;
	GetLocalTime(&t);
	Line("==== launch %04u-%02u-%02u %02u:%02u:%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
	g_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
	uint8_t* mem = nullptr;
	for (uintptr_t a = (g_base - 0x10000) & ~uintptr_t(0xFFFF); !mem && a > g_base - 0x70000000; a -= 0x10000)
		mem = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(a), 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
	const bool ok = mem && IsCall(kAfterDelete, kNullName) && IsCall(kLoopUpdate, kUpdate);
	if (ok) {
		Redirect(kAfterDelete, mem, reinterpret_cast<void*>(&AfterDelete));
		Redirect(kLoopUpdate, mem + 16, reinterpret_cast<void*>(&Update));
	}
	Line(ok ? "both hooks installed" : "unexpected code: nothing changed");
	return true;
}
