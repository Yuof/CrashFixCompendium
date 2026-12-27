// SkyrimSE.exe+0ADE8D7 (1.6.1170, `mov rax, [rax+0x58]` with RAX = 0 and RCX = 7FFF in hkbStateMachine::GetActiveChild,
// AE 59402) or +0AD6D1C (`cmp byte ptr [rdi+0x42], 0x02` with invalid RDI) on an NPC animation job, with a BFCO attack
// hkbStateMachine such as Bfco_Attack123Temp_Behavior on the stack.
// Cause: every actor playing a behavior file shares one hkbVariableBindingSet instance, yet the engine re-resolves its
// bindings whenever a node is cloned (AE 59474). The resolver zeroes binding->flags (+0x24, 0 = variable-to-node), looks up
// "hkb.RoleAttribute", and writes 1 (node-to-variable) for outputs. A second NPC thread reading binding->flags in between
// treats an output binding on hkbStateMachine::isActive as an input, copies 1 into the newly cloned machine, and causes
// hkbStateMachine::Activate to return early with currentStateIndex left at -1 (7FFF).
// Fix: NOP the initial 4-byte zero store and write the lookup result once via setne after FindAttribute returns.

#include "fix.h"

namespace BindingDirection
{
	namespace
	{
		constexpr REL::VariantID kResolve{ 58811, 59474, 0xA5E570 };  // resolves one binding in hkbVariableBindingSet
		constexpr std::size_t    kSpan = 0xCF;

		// rbx = Binding* (flags at +24h), rsi = hkbVariableBindingSet* (hasOutputBindings at +24h).
		// Keep the 5-byte FindAttribute("hkb.RoleAttribute") call in place so hooks on it remain valid.
		constexpr auto        kClear = "\xC6\x43\x24\x00"sv;  // mov byte ptr [rbx+24h], 0
		constexpr std::size_t kCallSize = 5;
		constexpr auto        kSet =
			"\x48\x85\xC0"         // test rax, rax
			"\x74\x11"             // je end
			"\x48\x8B\x00"         // mov rax, [rax]
			"\xF6\x40\x02\x10"     // test byte ptr [rax+2], 10h: an output of the node?
			"\x74\x08"             // je end
			"\xC6\x43\x24\x01"     // mov byte ptr [rbx+24h], 1
			"\xC6\x46\x24\x01"sv;  // mov byte ptr [rsi+24h], 1

		constexpr auto kNop4 = "\x0F\x1F\x40\x00"sv;
		constexpr auto kOnce =
			"\x48\x85\xC0"         // test rax, rax
			"\x74\x07"             // je to the setne, which then writes 0
			"\x48\x8B\x00"         // mov rax, [rax]
			"\xF6\x40\x02\x10"     // test byte ptr [rax+2], 10h
			"\x0F\x95\x43\x24"     // setne byte ptr [rbx+24h]
			"\x74\x04"             // je end
			"\xC6\x46\x24\x01"sv;  // mov byte ptr [rsi+24h], 1
		static_assert(kNop4.size() == kClear.size() && kOnce.size() == kSet.size());
	}

	Result Install()
	{
		const auto start = kResolve.address();
		const auto code = Bytes(start, kSpan);
		const auto at = code.find(kClear);
		const auto call = at + kClear.size();
		if (at == code.npos || code[call] != '\xE8' || !code.substr(call + kCallSize).starts_with(kSet)) {
			return { Outcome::kFailed,
				"unexpected bytes in hkbVariableBindingSet binding resolver, nothing patched" };
		}

		REL::safe_write(start + at, kNop4.data(), kNop4.size());
		REL::safe_write(start + call + kCallSize, kOnce.data(), kOnce.size());
		return { Outcome::kActive,
			std::format("patched hkbVariableBindingSet resolver (+0x{:X}) to write binding direction once", at) };
	}

	const bool kRegistered = Register({
		.key = "BindingDirection",
		.install = Install,
	});
}
