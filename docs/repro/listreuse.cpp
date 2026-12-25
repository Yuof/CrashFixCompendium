// List Reuse Probe - diagnostic SKSE plugin (loose DLL for one test launch, SkyrimSE 1.6.1170). Never install to play.
// An unequip frees the item's ExtraDataList (0x20 bytes) at three places in InventoryChanges_UnwearAndRestackList
// (+22CA20). Whether a menu row that still points to it crashes depends on what the allocator puts there next. This
// leaves the block in the state shown in the reported crash log: reused by the InventoryUpdateData posted right after.
// Only blocks the game itself is freeing are written, and they are never given back (32 bytes leaked per unequip).
#include <windows.h>
#include <shlobj.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

struct SKSEPluginVersionData {
	uint32_t dataVersion, pluginVersion;
	char name[256], author[256], supportEmail[252];
	uint32_t versionIndependenceEx, versionIndependence, compatibleVersions[16], seVersionRequired;
};
extern "C" __declspec(dllexport) SKSEPluginVersionData SKSEPlugin_Version = {
	1, 1, "ListReuseProbe", "diagnostic", "", 1 /*no struct use*/, 1 << 1 /*signatures*/, { 0 }, 0
};

namespace {
	constexpr uintptr_t kFree = 0x153AB8C, kMessageVtable = 0x1905C18, kSites[] = { 0x22CF73, 0x22CFEF, 0x22D085 };
	uintptr_t g_base = 0;
	wchar_t g_log[MAX_PATH];
	std::atomic<uint32_t> g_count;

	void Line(const char* a_text)
	{
		if (FILE* f = _wfopen(g_log, L"a")) { fputs(a_text, f); fclose(f); }
	}
	// in place of the free of a list whose destructor has run
	void Reuse(uint64_t* a_list, size_t)
	{
		a_list[0] = g_base + kMessageVtable;
		a_list[1] = 0;
		a_list[2] = 0x100000;                              // inventoryRef: the player's handle in the log
		a_list[3] = reinterpret_cast<uint64_t>(a_list);    // updateObj: any heap address, the list reads it as its lock
		char s[96];
		_snprintf_s(s, _TRUNCATE, "@%llu reused %p (%u so far)\n", GetTickCount64(), static_cast<void*>(a_list), ++g_count);
		Line(s);
	}
}

extern "C" __declspec(dllexport) bool SKSEPlugin_Load(const void*)
{
	wchar_t docs[MAX_PATH];
	if (FAILED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, 0, docs))) return true;
	swprintf_s(g_log, L"%s\\My Games\\Skyrim Special Edition\\SKSE\\ListReuseProbe.log", docs);
	_wremove(g_log);
	g_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
	uint8_t* mem = nullptr;
	for (uintptr_t a = (g_base - 0x10000) & ~uintptr_t(0xFFFF); !mem && a > g_base - 0x70000000; a -= 0x10000)
		mem = static_cast<uint8_t*>(VirtualAlloc(reinterpret_cast<void*>(a), 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
	bool ok = mem != nullptr;
	for (const auto site : kSites) {
		int32_t rel = 0;
		memcpy(&rel, reinterpret_cast<void*>(g_base + site + 1), 4);
		ok = ok && *reinterpret_cast<uint8_t*>(g_base + site) == 0xE8 && site + 5 + rel == kFree;
	}
	if (ok) {
		void* target = reinterpret_cast<void*>(&Reuse);
		memcpy(mem, "\xFF\x25\x00\x00\x00\x00", 6);        // jmp [rip+0]
		memcpy(mem + 6, &target, 8);
		for (const auto site : kSites) {
			const int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(mem) - (g_base + site + 5));
			auto* at = reinterpret_cast<void*>(g_base + site + 1);
			DWORD old;
			VirtualProtect(at, 4, PAGE_EXECUTE_READWRITE, &old);
			memcpy(at, &rel, 4);
			VirtualProtect(at, 4, old, &old);
		}
		FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
	}
	Line(ok ? "probe patched\n" : "unexpected code: nothing changed\n");
	return true;
}
