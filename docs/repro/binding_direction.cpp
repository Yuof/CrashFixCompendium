// BindingDirection: the race without the game. This program maps SkyrimSE.exe (1.6.1170) into its own memory and runs the
// game's functions on several threads. Each thread is an NPC with its own behavior graph, variables and state machine. They
// share the machine's states and its binding set, as in the game. The code of the functions is unchanged.
//   cl /O2 /EHsc /std:c++20 /MT /utf-8 /I ../../src binding_direction.cpp
//   binding_direction.exe <SkyrimSE.exe> <threads> <seconds> combo|first [fix]
//     combo  the attack before is still running when the NPC enters the next one, so the bound variable is 1
//     first  no attack is running, the variable is 0
//     fix    install src/fixes/BindingDirection.cpp first
// The exe has to be unpacked first: the code of Steam's file is encrypted on disk.
// Each round does what the game does with a state machine that an NPC enters: copy the variables into it (+AC1660), start it
// (+AD7F70), copy its outputs back (+AC1660), get the state it plays (+ADE8A0, the crash). The machine is a copy of BFCO's:
// states 1 to 20 and no state 0. It prints the first crash and ends with 0 when there was none, else with 1.
#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace std::literals;

namespace
{
	std::uint8_t* g_exe;
}

// ---- the few CommonLib names the fix uses
namespace REL
{
	inline void safe_write(std::uintptr_t a_at, const void* a_data, std::size_t a_size)
	{
		std::memcpy(reinterpret_cast<void*>(a_at), a_data, a_size);  // Map makes the code writable
	}
	struct VariantID
	{
		int            se, ae;
		std::uintptr_t vr;
		std::uintptr_t address() const { return reinterpret_cast<std::uintptr_t>(g_exe + 0xAE5790); }
	};
}

#include "../../src/fixes/BindingDirection.cpp"

namespace
{
	constexpr int kStates = 20;

	template <class T>
	T& At(void* a_object, std::size_t a_offset)
	{
		return *reinterpret_cast<T*>(static_cast<std::uint8_t*>(a_object) + a_offset);
	}

	template <class F>
	F Game(std::uint32_t a_rva)
	{
		return reinterpret_cast<F>(g_exe + a_rva);
	}

	void* Zeros(std::size_t a_size = 0x1000)
	{
		return VirtualAlloc(nullptr, a_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
	}

	// ---- the game finds an object's class through a registry it fills at start-up. This one asks the object.
	void* ClassOf(void*, void* a_object) { return At<void* (**)()>(a_object, 0)[1](); }
	void* g_registryTable[8]{ nullptr, nullptr, nullptr, nullptr, reinterpret_cast<void*>(&ClassOf) };
	void* g_registry = g_registryTable;
	void* Registry(void*) { return &g_registry; }
	void* g_typesTable[8]{ nullptr, nullptr, nullptr, nullptr, nullptr, reinterpret_cast<void*>(&Registry) };
	void* g_types = g_typesTable;

	bool Map(const char* a_path)
	{
		g_exe = reinterpret_cast<std::uint8_t*>(LoadLibraryExA(a_path, nullptr, DONT_RESOLVE_DLL_REFERENCES));
		if (!g_exe || At<std::uint32_t>(g_exe, 0xAE5830) != 0x002443C6) {
			return false;
		}
		const auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(g_exe + At<std::uint32_t>(g_exe, 0x3C));
		const auto* section = IMAGE_FIRST_SECTION(nt);
		for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
			DWORD old;
			VirtualProtect(g_exe + section[i].VirtualAddress, section[i].Misc.VirtualSize, PAGE_EXECUTE_READWRITE, &old);
		}
		// the imports these functions use: the C runtime's
		const auto& imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
		for (auto* dll = &At<IMAGE_IMPORT_DESCRIPTOR>(g_exe, imports.VirtualAddress); dll->Name; ++dll) {
			const auto* name = &At<char>(g_exe, dll->Name);
			if (_strnicmp(name, "api-ms-win-crt", 14) != 0 && _stricmp(name, "VCRUNTIME140.dll") != 0) {
				continue;
			}
			const auto library = LoadLibraryA(name);
			auto*      entry = &At<std::uint64_t>(g_exe, dll->OriginalFirstThunk);
			auto*      slot = &At<FARPROC>(g_exe, dll->FirstThunk);
			for (; library && *entry; ++entry, ++slot) {
				if (!(*entry >> 63)) {
					*slot = GetProcAddress(library, &At<char>(g_exe, *entry + 2));
				}
			}
		}
		// the game's start-up code for the descriptions of hkbStateMachine and its base classes
		for (const auto init : { 0xC9C70u, 0xCA900u, 0xCBB10u, 0xD0C00u, 0xCEEC0u, 0xD2130u }) {
			Game<void (*)()>(init)();
		}
		At<void*>(g_exe, 0x31B7C00) = &g_types;
		return true;
	}

	// ---- what all NPCs share: the states, the map from a state's id to its index, the binding set
	void* g_states;  // zeros behind the last one, as in the game when it crashed
	void* g_idMap;
	void* g_set;
	int   g_plays[kStates + 1];  // stands for what each state plays

	void MakeShared()
	{
		struct Entry { std::uint64_t key, value; };
		constexpr int kEntries = 64;
		auto*         entries = static_cast<Entry*>(Zeros());
		for (int i = 0; i < kEntries; ++i) {
			entries[i].key = ~0ull;
		}
		g_states = Zeros(0x100000);
		for (std::uint64_t id = 1; id <= kStates; ++id) {
			auto* state = Zeros();
			At<void*>(state, 0) = g_exe + 0x19633C8;  // hkbStateMachine::StateInfo
			At<std::uint32_t>(state, 0x3C) = 0x80000000;
			At<void*>(state, 0x58) = &g_plays[id];
			At<int>(state, 0x68) = static_cast<int>(id);
			At<bool>(state, 0x70) = true;
			At<void*>(g_states, 8 * (id - 1)) = state;
			auto at = static_cast<std::uint32_t>(id >> 4) * 0x9E3779B1u % kEntries;
			while (entries[at].key != ~0ull) {
				at = (at + 1) % kEntries;
			}
			entries[at] = { id, id - 1 };
		}
		g_idMap = Zeros();
		At<void*>(g_idMap, 0) = entries;
		At<int>(g_idMap, 8) = kStates;
		At<int>(g_idMap, 0xC) = kEntries - 1;

		auto* bindings = Zeros();
		const char* const members[]{ "startStateId", "isActive" };  // variable 0 and 1
		for (int i = 0; i < 2; ++i) {
			At<const char*>(bindings, 0x28 * i) = members[i];
			At<int>(bindings, 0x28 * i + 0x1C) = i;
			At<std::uint8_t>(bindings, 0x28 * i + 0x20) = 0xFF;  // the whole variable, not one bit
		}
		g_set = Zeros();
		At<void*>(g_set, 0x10) = bindings;
		At<int>(g_set, 0x18) = 2;
		At<std::uint32_t>(g_set, 0x1C) = 0x80000002;
		At<int>(g_set, 0x20) = -1;
	}

	struct Npc
	{
		void*          context[8]{};
		void*          machine = Zeros();
		std::uint32_t* variables = static_cast<std::uint32_t*>(Zeros());

		Npc()
		{
			void *graph = Zeros(), *character = Zeros(), *data = Zeros(), *values = Zeros();
			auto* types = static_cast<std::uint8_t*>(Zeros());
			types[4] = 3;  // variable 0 is an int, variable 1 (type 0) a bool
			At<void*>(data, 0x20) = types;
			At<int>(data, 0x28) = 2;
			At<void*>(values, 0x10) = variables;
			At<void*>(graph, 0x88) = data;
			At<void*>(graph, 0xD8) = values;
			At<void*>(character, 0x50) = Zeros();
			At<void*>(character, 0x58) = graph;
			context[0] = character;
			context[1] = graph;
		}

		void NewMachine()  // as the game's copy constructor leaves it
		{
			std::memset(machine, 0, 0x108);
			At<void*>(machine, 0) = g_exe + 0x1964250;  // hkbStateMachine
			At<std::uint32_t>(machine, 8) = 0x1FFFF;
			At<void*>(machine, 0x10) = g_set;
			At<std::uint8_t>(machine, 0x42) = 2;
			for (const auto id : { 0x48, 0x6C, 0x70, 0x74, 0x78, 0x7C, 0xFC }) {
				At<int>(machine, id) = -1;
			}
			At<std::uint8_t>(machine, 0x85) = 32;
			At<std::uint8_t>(machine, 0x87) = 2;
			At<void*>(machine, 0x90) = g_states;
			At<int>(machine, 0x98) = At<int>(machine, 0x9C) = kStates;
			At<void*>(machine, 0xA8) = g_idMap;
			for (const auto capacity : { 0x24, 0xBC, 0xCC, 0xDC, 0xEC }) {
				At<std::uint32_t>(machine, capacity) = 0x80000000;
			}
			At<std::uint16_t>(machine, 0x102) = 0xFFFE;  // the index of state 0, which this machine doesn't have
		}
	};

	CONTEXT g_context;
	void*   g_crashAt;

	int Keep(const EXCEPTION_POINTERS* a_info)
	{
		g_context = *a_info->ContextRecord;
		g_crashAt = a_info->ExceptionRecord->ExceptionAddress;
		return EXCEPTION_EXECUTE_HANDLER;
	}

	bool Crashes(void* a_machine, void*& a_plays)
	{
		__try {
			a_plays = Game<void* (*)(void*)>(0xADE8A0)(a_machine);
			return false;
		} __except (Keep(GetExceptionInformation())) {
			return true;
		}
	}
}

int main(int a_argc, char** a_argv)
{
	if (a_argc < 5 || !Map(a_argv[1])) {
		std::puts("binding_direction.exe <unpacked SkyrimSE.exe 1.6.1170> <threads> <seconds> combo|first [fix]");
		return 2;
	}
	const bool combo = "combo"sv == a_argv[4];
	MakeShared();
	if (a_argc > 5) {
		const auto result = BindingDirection::Install();
		std::puts(result.detail.c_str());
		if (result.outcome != Outcome::kActive) {
			return 2;
		}
	}

	std::atomic<bool>          stop{ false }, first{ true };
	std::atomic<std::uint64_t> rounds{ 0 }, crashes{ 0 }, wrong{ 0 };
	std::vector<std::thread>   threads;
	for (int t = 0; t < std::atoi(a_argv[2]); ++t) {
		threads.emplace_back([&, t] {
			Npc           npc;
			std::uint64_t n = 0;
			for (; !stop; ++n) {
				const auto attack = 1 + static_cast<std::uint32_t>((n + t) % kStates);
				npc.NewMachine();
				npc.variables[0] = attack;
				npc.variables[1] = combo;
				const auto copy = Game<std::uint32_t (*)(void*, void*, bool)>(0xAC1660);
				const auto outputs = copy(npc.machine, npc.context, false);
				Game<void (*)(void*, void*)>(0xAD7F70)(npc.machine, npc.context);
				if (outputs) {
					copy(npc.machine, npc.context, true);
				}
				void* plays = nullptr;
				if (Crashes(npc.machine, plays)) {
					++crashes;
					if (first.exchange(false)) {
						std::printf("SkyrimSE.exe+%llX  RAX %llX  RCX %llX  isActive %d\n",
							static_cast<unsigned long long>(static_cast<std::uint8_t*>(g_crashAt) - g_exe), g_context.Rax, g_context.Rcx,
							At<bool>(npc.machine, 0x88));
					}
				} else if (plays != &g_plays[attack]) {
					++wrong;
				}
			}
			rounds += n;
		});
	}
	Sleep(std::atoi(a_argv[3]) * 1000);
	stop = true;
	for (auto& thread : threads) {
		thread.join();
	}
	std::printf("%llu rounds, %llu crashes, %llu wrong states\n", rounds.load(), crashes.load(), wrong.load());
	return crashes + wrong ? 1 : 0;
}
