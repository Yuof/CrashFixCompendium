// SkyrimSE.exe+0EE448C (1.6.1170, AE 79445), `mov eax, [rax+0x04]` in bhkCompressedMeshShape::GetMaterialID with
// RDX = 0xFFFF when an object lands on, or an actor or projectile touches, a compressed-collision mesh.
// Cause: some modded meshes assign material index 65535 to big triangles while their material table holds one to four
// entries. hkpCompressedMeshShape::GetMeshMaterial (AE 80704) multiplies the index by the table stride without bounds
// checking and returns a pointer 512 KB past the table, crashing whenever that page is unmapped.
// Fix: wrap GetMeshMaterial and clamp any returned pointer outside the table to its first entry (or nullptr when the
// table is empty). Multi-material meshes fall back to entry 0 rather than reading unrelated memory.

#include "fix.h"
#include "hook.h"

namespace CollisionMaterialIndex
{
	namespace
	{
		constexpr REL::VariantID kGetMaterial{ 78726, 80704, 0xE97490 };
		constexpr auto           kHead = "\x4C\x8B\x99\xF8\x00\x00\x00"sv;  // mov r11, [rcx+0F8h] (SE, AE, VR)
		constexpr std::size_t    kScaleAt = 0xDD;
		constexpr auto           kScale = "\x41\x0F\xB7\x80\x00\x01\x00\x00"sv;  // movzx eax, word [r8+100h]

		static_assert(offsetof(RE::hkpCompressedMeshShape, meshMaterials) == 0xF8);
		static_assert(offsetof(RE::hkpCompressedMeshShape, materialStriding) == 0x100);
		static_assert(offsetof(RE::hkpCompressedMeshShape, numMaterials) == 0x102);

		using GetMaterial_t = const RE::hkpMeshMaterial* (*)(const RE::hkpCompressedMeshShape*, std::uint32_t);
		GetMaterial_t g_getMaterial = nullptr;

		std::atomic<std::uint64_t> g_badMaterials{ 0 };

		const RE::hkpMeshMaterial* GetMaterial(const RE::hkpCompressedMeshShape* a_shape, std::uint32_t a_key)
		{
			const auto* material = g_getMaterial(a_shape, a_key);
			if (!material) {
				return nullptr;
			}

			const auto* table = a_shape->meshMaterials;
			const auto  stride = a_shape->materialStriding;
			const auto  count = a_shape->numMaterials;
			const auto  offset = reinterpret_cast<std::uintptr_t>(material) - reinterpret_cast<std::uintptr_t>(table);
			if (stride == 0 || offset < std::uintptr_t{ stride } * count) {
				return material;
			}

			if (const auto n = ++g_badMaterials; Milestone(n)) {
				logger::warn(
					"[CollisionMaterialIndex] a collision mesh names material {} of {}, read as its first material ({} so far)"sv,
					static_cast<std::int64_t>(offset) / stride, count, n);
			}
			return count ? table : nullptr;
		}
	}

	Result Install()
	{
		const auto target = kGetMaterial.address();
		if (Bytes(target + kScaleAt, kScale.size()) != kScale) {
			return { Outcome::kFailed, "the collision material lookup is not the expected code, nothing patched" };
		}

		const bool hooked = EntryState(target, kHead) == Entry::kHooked;
		if (const auto why = HookEntry(target, kHead, &GetMaterial, g_getMaterial); !why.empty()) {
			return { Outcome::kFailed, std::format("the collision material lookup: {}, nothing patched", why) };
		}
		return { Outcome::kActive,
			std::format("wrapped the collision material lookup{}: a material past the mesh's table reads as its first",
				ChainNote(hooked)) };
	}

	const bool kRegistered = Register({
		.key = "CollisionMaterialIndex",
		.install = Install,
		.trampoline = HookSize(kHead),
	});
}
