// SkyrimSE.exe+0CB56DA (1.6.1170, `call [rax+0x30]` with RAX = 0 in BSAudioManager::UpdateSounds, AE 67727) on the
// audio thread during startup when Windows has no active audio playback device.
// Cause: after BSXAudio2Audio::Init returns false on the audio thread, the audio thread signals the startup semaphore
// and enters its regular UpdateSounds loop immediately. On the main thread, BSAudioManager::Start (AE 67657) destroys
// the uninitialized BSXAudio2Audio instance before writing the silent BSNullImplAudio fallback into g_audio, leaving a
// dangling global pointer across that window.
// Fix: NOP the 4-byte Destroy call in BSAudioManager::Start so the 120-byte BSXAudio2Audio object remains valid until
// g_audio is overwritten with BSNullImplAudio.

#include "fix.h"

namespace NoAudioDevice
{
	namespace
	{
		constexpr REL::VariantID kStart{ 66396, 67657, 0xC29600 };  // BSAudioManager::Start
		constexpr std::size_t    kSpan = 0x4B0;                     // its length on SE and VR, 0x50B on AE

		// mov r8, [rax]; mov rdx, r14; mov rcx, rax; call [r8+10h]: the class's creator deletes the old object.
		// The function has one more such delete, before the audio thread exists. Only here another call follows.
		constexpr auto        kDelete = "\x4C\x8B\x00\x49\x8B\xD6\x48\x8B\xC8\x41\xFF\x50\x10\xE8"sv;
		constexpr std::size_t kCall = 9;  // call [r8+10h]
		constexpr auto        kNop4 = "\x0F\x1F\x40\x00"sv;
	}

	Result Install()
	{
		const auto start = kStart.address();
		const auto code = Bytes(start, kSpan);
		const auto at = code.find(kDelete);
		if (at == code.npos || code.find(kDelete, at + 1) != code.npos) {
			return { Outcome::kFailed, "unexpected bytes at BSAudioManager::Start's audio backend delete, nothing patched" };
		}

		REL::safe_write(start + at + kCall, kNop4.data(), kNop4.size());
		return { Outcome::kActive,
			std::format("patched BSAudioManager::Start (+0x{:X}): keeps an uninitialized audio backend alive across fallback swap",
				at + kCall) };
	}

	const bool kRegistered = Register({
		.key = "NoAudioDevice",
		.install = Install,
	});
}
