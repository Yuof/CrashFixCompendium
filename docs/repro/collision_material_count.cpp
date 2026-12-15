// The counting build used with collisionmaterial.py: CollisionMaterialIndex's wrapper returning the game's raw pointer
// instead of clamping, so callers still read past the table as they do without the fix. Each out-of-bounds lookup is
// counted by caller and checked with VirtualQuery; the first 20 and every unmapped target are logged. With kForce,
// every out-of-bounds pointer is redirected onto a reserved PAGE_NOACCESS page to force the crash deterministically.
// Never install this to play: an unmapped address crashes the game right after the log line.

constexpr bool kForce = false;

const RE::hkpMeshMaterial* Forced()
{
	static const auto* page = static_cast<const std::uint8_t*>(VirtualAlloc(nullptr, 0x10000, MEM_RESERVE, PAGE_NOACCESS));
	return reinterpret_cast<const RE::hkpMeshMaterial*>(page + 0x7FF8);
}

const RE::hkpMeshMaterial* GetMaterial(const RE::hkpCompressedMeshShape* a_shape, std::uint32_t a_key)
{
	const auto caller = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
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

	if (kForce) {
		material = Forced();  // faults in the caller, matching an unmapped page past the table
	}

	// 1.6.1170: return addresses of the two engine callers
	const auto base = REL::Module::get().base();
	const int  kind = caller == base + 0xEE4487 ? 0 : caller == base + 0xF201E2 ? 1 : 2;  // material id, filter info

	MEMORY_BASIC_INFORMATION mbi{};
	const bool unmapped = !VirtualQuery(material, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
	                      (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0;
	++g_bad[kind];
	if (unmapped) {
		++g_unmapped;
	}
	const auto total = g_bad[0] + g_bad[1] + g_bad[2];
	if (total <= 20 || unmapped) {
		constexpr const char* kKinds[]{ "material id", "filter info", "other" };
		logger::info("[CMI-TEST] #{} {} lookup: material {} of {}, shape {:X} key {:X}, target {}"sv, total, kKinds[kind],
			static_cast<std::int64_t>(offset) / stride, count, reinterpret_cast<std::uintptr_t>(a_shape), a_key,
			unmapped ? "UNMAPPED" : "mapped");
		spdlog::default_logger()->flush();
	}
	return material;  // unchecked pointer from the game
}
