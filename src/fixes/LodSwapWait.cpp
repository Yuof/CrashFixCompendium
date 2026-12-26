// Black-screen freeze with no crash log after confirming fast travel on the world map: the main thread spins indefinitely
// at SkyrimSE.exe+050F212 (1.6.1170, BGSTerrainManager::SetMapMode, AE 31818) below MapMenu::ProcessMessage.
// Cause: SetMapMode calls BGSTerrainUpdateManager::Update (AE 31915) in a tight loop until the terrain LOD task queue
// drains. Two object LOD task types can stall on a nonexistent .bto file: BGSQueuedObjectUpgrade leaves waitFor[i] (+0x38)
// uninitialized when child BGSTerrainNode i already carries kNoFile (0x100), leaving stale non-zero heap bytes that never
// become ready, while BGSQueuedObjectDowngrade ignores QueueLoad's result when the coarser parent block has no .bto file.
// Fix: zero waitFor[i] on kNoFile children (matching the missing-file lookup path) and make
// BGSQueuedObjectDowngrade::IsStillValid (AE 31933) return false when task->file is null so Update cancels the task.

#include "fix.h"

namespace LodSwapWait
{
	namespace
	{
		// SE and VR: BGSQueuedObjectUpgrade ctor. AE: inlined into QueueObjectUpdate.
		constexpr REL::VariantID kUpgrade{ 31091, 31918, 0x4C6E80 };
		constexpr std::size_t    kSpan = 0x119, kSpanAE = 0x509;

		// AE: `test al, 1` (kNoFile set) / `jne` past the waitFor[i] store. Shortening that rel8 jump lands on
		// `mov [r12+r14+38h], cl` with cl == 0, after which `jne` skips the child as before.
		constexpr auto         kSkipAE = "\xA8\x01\x75\x41"sv;
		constexpr auto         kWriteAE = "\x43\x88\x4C\x34\x38\x75\x0E"sv;
		constexpr std::uint8_t kToWriteAE = 0x2A;  // jne rel8, was 0x41

		// SE, VR: `xor edi, edi` / `xor ebp, ebp`, 7-byte NOP alignment pad, loop header. Zero all four waitFor bytes in RSI+38h.
		constexpr auto                        kLoop = "\x33\xFF\x33\xED\x0F\x1F\x80\x00\x00\x00\x00\x49\x8B\x4E\x30"sv;
		constexpr std::array<std::uint8_t, 7> kClear{ 0x89, 0x7E, 0x38, 0x0F, 0x1F, 0x40, 0x00 };  // mov [rsi+38h], edi / nop

		// BGSQueuedObjectDowngrade::IsStillValid: node still split (+40h & 40h) and task not cancelled (+14h == 0).
		// Identical 27 bytes + 1 trailing int3 pad across SE, AE and VR.
		constexpr REL::VariantID kStillValid{ 31125, 31933, 0x4C8340 };
		constexpr auto           kStillValidOld =
			"\x48\x8B\x41\x08\x8B\x50\x40\xC1\xEA\x06\xF6\xC2\x01\x74\x09\x80\x79\x14\x00\x75\x03\xB0\x01\xC3\x32\xC0\xC3\xCC"sv;
		constexpr std::array<std::uint8_t, 28> kStillValidNew{
			0x48, 0x8B, 0x41, 0x08,        // mov rax, [rcx+8]
			0xF6, 0x40, 0x40, 0x40,        // test byte ptr [rax+40h], 40h
			0x74, 0x0F,                    // jz no
			0x80, 0x79, 0x14, 0x00,        // cmp byte ptr [rcx+14h], 0
			0x75, 0x09,                    // jnz no
			0x48, 0x83, 0x79, 0x18, 0x00,  // cmp qword ptr [rcx+18h], 0: the block's file
			0x0F, 0x95, 0xC0,              // setnz al
			0xC3,                          // ret
			0x32, 0xC0,                    // no: xor al, al
			0xC3,                          // ret
		};
		static_assert(kStillValidNew.size() == kStillValidOld.size());
	}

	Result Install()
	{
		const bool ae = REL::Module::IsAE();
		const auto start = kUpgrade.address();
		const auto code = Bytes(start, ae ? kSpanAE : kSpan);
		const auto pattern = ae ? kSkipAE : kLoop;
		const auto at = code.find(pattern);
		if (at == code.npos || code.find(pattern, at + 1) != code.npos) {
			return { Outcome::kFailed, "unexpected bytes in object LOD upgrade loop, nothing patched" };
		}
		const auto next = at + kSkipAE.size();
		if (ae && Bytes(start + next + kToWriteAE, kWriteAE.size()) != kWriteAE) {
			return { Outcome::kFailed, "unexpected bytes at object LOD wait-flag store, nothing patched" };
		}
		const auto stillValid = kStillValid.address();
		if (Bytes(stillValid, kStillValidOld.size()) != kStillValidOld) {
			return { Outcome::kFailed, "unexpected bytes in BGSQueuedObjectDowngrade::IsStillValid, nothing patched" };
		}

		if (ae) {
			REL::safe_write(start + next - 1, kToWriteAE);
		} else {
			REL::safe_write(start + at + 4, kClear.data(), kClear.size());
		}
		REL::safe_write(stillValid, kStillValidNew.data(), kStillValidNew.size());
		return { Outcome::kActive,
			std::format("patched object LOD upgrade wait flags (+0x{:X}) and fileless downgrade validation", at) };
	}

	const bool kRegistered = Register({
		.key = "LodSwapWait",
		.install = Install,
	});
}
