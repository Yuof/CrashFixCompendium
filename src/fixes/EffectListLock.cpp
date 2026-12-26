// SkyrimSE.exe+05ACC43 (1.6.1170, `mov rax, [rcx]` on an invalid pointer in ActiveEffect::ShouldUpdate, or
// ScrambledBugs.dll+0004DDF in HitEffectRaceCondition::ShouldUpdate) below MagicTarget::UpdateActiveEffects
// (SkyrimSE.exe+05C35EC, AE 34527), or a silent process termination with no crash log (`ucrtbase.dll` 0xC0000409
// `_purecall` from SkyrimSE.exe+05CD3CA or +05CC6A0).
// Cause: every actor and hit object stores active magic effects in an unlocked singly linked list. Projectile jobs
// hitting an object append to its list and run UpdateActiveEffects immediately in parallel, freeing nodes under each
// other and first-updating the same effect twice so an orphaned ReferenceEffect outlives it. On actors, background 3D
// loading, beam spells, projectile jobs, dispel calls and main-thread hit-art detach all mutate active-effect and
// hit-art lists concurrently with the per-frame magic job.
// Fix: serialize per-target effect mutations and updates through a sharded recursive timed mutex (1,021 slots, 50 ms
// deadlock bound), skipping per-frame work that can run next frame when busy (hit-art updates immediately, per-frame
// actor walks after ~50 us of spinning). Leave unlinked nodes intact and route freed list nodes plus destroyed native
// ActiveEffects through a 4,096-slot deferred-free ring so concurrent lock-free readers remain valid.

#include "fix.h"
#include "hook.h"

namespace EffectListLock
{
	namespace
	{
		constexpr REL::VariantID kUpdate{ 33743, 34527, 0x557C40 };          // MagicTarget::UpdateActiveEffects
		constexpr REL::VariantID kStart{ 33744, 34528, 0x557D10 };           // updates the effects of a spell that have not started
		constexpr REL::VariantID kAdd{ 33763, 34547, 0x558740 };             // the part of AddTarget that actors and objects share
		constexpr REL::VariantID kDispel{ 33286, 34061, 0x541100 };          // ActiveEffect::Dispel
		constexpr REL::VariantID kQueue{ 33766, 34551, 0x558DD0 };           // queues a dispel for the end of the target's update
		constexpr REL::VariantID kAddict{ 33747, 34531, 0x557FF0 };          // a potion can make the target addicted: checks and ends its effects
		constexpr REL::VariantID kKind{ 33726, 34510, 0 };                   // ends the target's effects of one kind. VR reads each entry once
		constexpr REL::VariantID kVisit{ 33756, 34540, 0 };                  // MagicTarget::VisitEffects. VR reads each entry once
		constexpr REL::VariantID kShow{ 33290, 34065, 0x541490 };            // ActiveEffect::ApplyVisuals, a task from the game's queue
		constexpr REL::VariantID kRemove{ 33764, 34548, 0 };                 // removes an effect from the list. VR's list needs no change
		constexpr REL::VariantID kMove{ 33814, 34605, 0 };                   // the same for an effect that goes to another actor
		constexpr REL::VariantID kArtNode{ 34086, 34118, 0 };                // deletes a node of an effect's list of hit arts
		constexpr REL::VariantID kClear{ 12224, 12349, 0 };                  // empties a list node
		constexpr REL::VariantID kDelete{ 102158, 109588, 0 };               // operator delete
		constexpr REL::VariantID kArt{ 40470, 41463, 0x70A920 };             // updates temporary effects and detaches those that are over
		constexpr REL::VariantID kFree{ 39032, 40099, 0 };                   // frees an actor's data for close processing, with its list
		constexpr REL::VariantID kQueueDelete{ 35986, 36961, 0 };            // stops an effect's hit arts and queues its delete
		constexpr REL::VariantID kTasks{ 36016, 36991, 0x5CF480 };           // runs a task from the game's queue, such as an effect's delete

		constexpr auto kUpdateHeadSE = "\x40\x56\x41\x54\x41\x55"sv;              // push rsi / r12 / r13
		constexpr auto kUpdateHeadAE = "\x48\x8B\xC4\x55\x56\x57\x41\x54"sv;      // mov rax,rsp / push rbp / rsi / rdi / r12
		constexpr auto kUpdateHeadVR = "\x40\x53\x48\x81\xEC\x90\x00\x00\x00"sv;  // push rbx / sub rsp,90h
		constexpr auto kStartHead = "\x48\x8B\xC4\x55\x41\x54\x41\x56"sv;         // mov rax,rsp / push rbp / r12 / r14
		constexpr auto kStartHeadVR = "\x48\x8B\xC4\x55\x41\x54\x41\x57"sv;       // mov rax,rsp / push rbp / r12 / r15
		constexpr auto kAddHeadSE = kUpdateHeadAE;                                // VR too
		constexpr auto kAddHeadAE = "\x48\x8B\xC4\x55\x53\x56"sv;                 // mov rax,rsp / push rbp / rbx / rsi
		constexpr auto kDispelHead = "\x40\x53\x48\x83\xEC\x20"sv;                // push rbx / sub rsp,20h
		constexpr auto kQueueHead = "\x40\x57\x41\x56\x41\x57"sv;                 // push rdi / r14 / r15
		constexpr auto kKindHead = kQueueHead;
		constexpr auto kVisitHead = "\x48\x89\x5C\x24\x08"sv;                     // mov [rsp+8],rbx
		constexpr auto kAddictHeadSE = "\x40\x55\x41\x56\x48\x83\xEC\x48"sv;      // push rbp / r14 / sub rsp,48h
		constexpr auto kAddictHeadAE = "\x48\x8B\xC4\x57\x41\x54"sv;              // mov rax,rsp / push rdi / r12
		constexpr auto kAddictHeadVR = "\x40\x53\x57\x48\x83\xEC\x38"sv;          // push rbx / rdi / sub rsp,38h
		constexpr auto kShowHead = "\x40\x56\x57\x41\x54"sv;                      // push rsi / rdi / r12
		constexpr auto kFreeHead = kShowHead;

		void (*g_update)(RE::MagicTarget*, float) = nullptr;
		void (*g_start)(RE::MagicTarget*, void*) = nullptr;
		bool (*g_add)(RE::MagicTarget*, RE::MagicTarget::AddTargetData*) = nullptr;
		void (*g_dispel)(RE::ActiveEffect*, bool) = nullptr;
		void (*g_queue)(RE::MagicTarget*, void*, void*, RE::ActiveEffect*) = nullptr;
		void (*g_show)(RE::ActiveEffect*) = nullptr;
		void (*g_free)(RE::MiddleHighProcessData*) = nullptr;
		bool (*g_addict)(RE::MagicTarget*, void*) = nullptr;
		void (*g_kind)(RE::MagicTarget*, int, void*) = nullptr;
		void (*g_visit)(RE::MagicTarget*, RE::MagicTarget::ForEachActiveEffectVisitor*) = nullptr;
		void (*g_command)(RE::ActiveEffect*) = nullptr;
		template <int>
		RE::BSContainer::ForEachResult (*g_accept)(void*, RE::ActiveEffect*) = nullptr;
		template <int>
		bool (*g_art)(RE::ReferenceEffect*, float) = nullptr;

		// Sentinel written after ~ActiveEffect() runs. Vanilla sets castingSource (0..4) only at construction or save-load
		// discard, whereas ActiveEffect::flags continues receiving post-dispel writes on other threads.
		constexpr auto kDestroyed = static_cast<RE::MagicSystem::CastingSource>(5);

		// Per-target re-entrant lock guard. Bounded to 50 ms so lock-order inversions with equip, process-level,
		// projectile or event-sink locks degrade cleanly instead of deadlocking.
		using Turn = std::unique_lock<std::recursive_timed_mutex>;
		Turn Take(const RE::MagicTarget* a_target, bool a_wait = true, int a_tries = 100)
		{
			if (!a_target) {
				return {};
			}
			struct Slot
			{
				std::recursive_timed_mutex lock;
				std::atomic<bool>          stuck = false;  // bypasses timed waits while a holder appears stalled
			};
			static constinit std::array<Slot, 1021> slots{};

			auto& [lock, stuck] = slots[reinterpret_cast<std::uintptr_t>(a_target) / 16 % slots.size()];
			Turn turn{ lock, std::defer_lock };
			while (!turn.try_lock() && --a_tries) {  // 100 tries: up to 50 microseconds
				for (int i = 0; i < 10; ++i) {
					_mm_pause();
				}
			}
			if (turn) {
				stuck.store(false, std::memory_order_relaxed);
			} else if (a_wait && !stuck) {
				stuck = !turn.try_lock_for(50ms);
			}
			return turn;
		}

		// An actor's effects lose a frame if this is left out, so it tries for a moment. An object has only this one update, with a
		// step of 1.0, and a sleeping player causes larger steps: these wait for their turn. An update inside the update of the
		// same target is left out, the outer one or the next frame does its work
		void UpdateThunk(RE::MagicTarget* a_target, float a_delta)
		{
			const bool wait = a_delta >= 1.0f;
			const Turn turn = Take(a_target, wait);
			if ((turn || wait) && !(a_target->pad10 & 1)) {
				g_update(a_target, a_delta);
			}
		}

		template <auto& Original, class... Args>
		auto InTurn(RE::MagicTarget* a_target, Args... a_args)
		{
			const Turn turn = Take(a_target);
			return Original(a_target, a_args...);
		}

		// Reanimate first checks and refreshes the target's list, then puts the new effect in the caster's
		bool AddThunk(RE::MagicTarget* a_target, RE::MagicTarget::AddTargetData* a_data)
		{
			const bool own = a_data->caster && a_data->effect->baseEffect->HasArchetype(RE::EffectArchetypes::ArchetypeID::kReanimate);
			const Turn turn = Take(a_target);
			const Turn casters = Take(own ? static_cast<RE::Actor*>(a_data->caster)->AsMagicTarget() : nullptr);
			return g_add(a_target, a_data);
		}

		// Command Daedra gives a summoned creature a new master: the summoning effect goes from the old master's list to the caster's
		void CommandThunk(RE::ActiveEffect* a_effect)
		{
			const auto target = [](const auto& a_actor) { return a_actor ? a_actor->AsMagicTarget() : nullptr; };
			auto*      creature = a_effect->GetTargetActor();
			auto*      from = target(creature ? creature->GetCommandingActor() : nullptr);
			auto*      to = target(a_effect->GetCasterActor());
			const Turn first = Take(std::min(from, to));  // always in this order: two casters may be taking each other's creature
			const Turn second = Take(std::max(from, to));
			g_command(a_effect);
		}

		// The game's loops test the first entry of a list and read it again. It is empty by then if another thread has removed the only
		// effect, so a visitor that expects an effect would crash on it
		void VisitThunk(RE::MagicTarget* a_target, RE::MagicTarget::ForEachActiveEffectVisitor* a_visitor)
		{
			struct Safe : RE::MagicTarget::ForEachActiveEffectVisitor
			{
				explicit Safe(RE::MagicTarget::ForEachActiveEffectVisitor* a_inner) : inner(a_inner) {}
				RE::BSContainer::ForEachResult Accept(RE::ActiveEffect* a_effect) override
				{
					return a_effect ? inner->Accept(a_effect) : RE::BSContainer::ForEachResult::kContinue;
				}
				RE::MagicTarget::ForEachActiveEffectVisitor* inner;
			} safe{ a_visitor };
			g_visit(a_target, &safe);
		}

		// The same for two visitors that have a loop of their own
		template <int N>
		RE::BSContainer::ForEachResult AcceptThunk(void* a_visitor, RE::ActiveEffect* a_effect)
		{
			return a_effect ? g_accept<N>(a_visitor, a_effect) : RE::BSContainer::ForEachResult::kContinue;
		}

		void DispelThunk(RE::ActiveEffect* a_effect, bool a_now)
		{
			const auto* target = a_effect->target;
			const Turn  turn = Take(target);
			if (target && a_effect->target == target) {
				g_dispel(a_effect, a_now);
			} else {  // removed while waiting; caller dispel loops terminate only once kDispelled is set
				a_effect->flags.set(RE::ActiveEffect::Flag::kDispelled);
			}
		}

		void QueueThunk(RE::MagicTarget* a_target, void* a_spell, void* a_caster, RE::ActiveEffect* a_effect)
		{
			const Turn turn = Take(a_target);
			if (a_effect->target) {  // as above
				g_queue(a_target, a_spell, a_caster, a_effect);
			}
		}

		// An effect's first update queues this task, and the effect's end frees the list that the task puts the hit art in. The
		// effect's delete goes through the same queue. If it has come first, there is nothing to show
		void ShowThunk(RE::ActiveEffect* a_effect)
		{
			const Turn turn = Take(a_effect->target);
			if (a_effect->castingSource != kDestroyed) {
				g_show(a_effect);
			}
		}

		// The delete of a removed node: another thread may still look at it, so its memory stays until 4096 more have come
		void DeleteThunk(void* a_memory, std::size_t)
		{
			static constinit std::array<std::atomic<void*>, 4096> kept{};
			static constinit std::atomic<std::size_t>             next = 0;
			if (auto* old = kept[next++ % kept.size()].exchange(a_memory)) {
				RE::free(old);
			}
		}

		// An actor is no longer processed closely, and the game frees its list. The list's effects know the actor. They end here in the
		// actor's turn and without clearing a node, and the game finds no list to free. The rest of its function runs without the turn.
		// An empty list names nobody and goes without a turn: an effect that another thread adds to it right now is lost
		void FreeThunk(RE::MiddleHighProcessData* a_data)
		{
			using Node = RE::BSSimpleList<RE::ActiveEffect*>::Node;
			static const REL::Relocation<void (*)(RE::TaskQueueInterface*, RE::ActiveEffect*)> queueDelete{ kQueueDelete };

			auto&                  list = reinterpret_cast<Node*&>(a_data->activeEffects);
			const RE::MagicTarget* target = nullptr;
			for (const auto* node = list; node && !target; node = node->next) {
				if (const auto* effect = node->item) {
					target = effect->target;
				}
			}
			if (target) {
				const Turn turn = Take(target);
				while (auto* node = list) {
					list = node->next;  // some effects look through the rest when they end
					if (node->item) {
						queueDelete(RE::TaskQueueInterface::GetSingleton(), node->item);
					}
					DeleteThunk(node, 0);
				}
			} else {
				DeleteThunk(std::exchange(list, nullptr), 0);
			}
			g_free(a_data);
		}

		// The delete of an effect. The destructor runs as before, and the memory stays like a node's
		void DestroyThunk(RE::ActiveEffect* a_effect, std::uint32_t)
		{
			if (!InGame(*reinterpret_cast<std::uintptr_t*>(a_effect))) {  // another plugin's class, perhaps on a heap of its own
				delete a_effect;
				return;
			}
			auto* potion = a_effect->spell && a_effect->spell->Is(RE::FormType::AlchemyItem) && a_effect->spell->IsDynamicForm() ?
			                   RE::TESForm::LookupByID<RE::AlchemyItem>(0x3EAE3) :
			                   nullptr;
			a_effect->~ActiveEffect();
			a_effect->castingSource = kDestroyed;
			if (potion && !potion->effects.empty()) {  // a brewed potion goes with its last effect, so a late reader finds this potion
				a_effect->spell = potion;
				a_effect->effect = potion->effects[0];
			}
			DeleteThunk(a_effect, 0);
		}

		// The main thread updates every hit art once per frame. When one is over, the game takes it out of its effect's list right after
		// that. Both have to belong to one turn, so DetachThunk gives it back. ArtThunk does not detach it itself, because a plugin's hook
		// around Update, such as Illuminated's, still uses the hit art after this. A loader thread that applies saved changes calls this too
		// and detaches nothing. It gets no turn, because it does not have the game's lock of all hit arts. After a load the game updates hit
		// arts under that lock as well, but only those that belong to no effect
		Turn g_over;  // main thread only: the turn of a hit art that is over
		template <int N>
		bool ArtThunk(RE::ReferenceEffect* a_art, float a_delta)
		{
			static const auto effectController = RE::VTABLE_ActiveEffectReferenceEffectController[0].address();
			const auto        owner = reinterpret_cast<const volatile DWORD&>(RE::ProcessLists::GetSingleton()->magicEffectsLock);  // the thread that has it
			auto*             controller = owner == GetCurrentThreadId() ? a_art->controller : nullptr;
			if (!controller || *reinterpret_cast<std::uintptr_t*>(controller) != effectController) {
				return g_art<N>(a_art, a_delta);
			}
			const auto* target = static_cast<RE::ActiveEffectReferenceEffectController*>(controller)->effect->target;
			Turn turn = Take(target, false, 1);
			if ((target && !turn) || g_art<N>(a_art, a_delta)) {
				return true;
			}
			g_over = std::move(turn);
			return false;
		}

		// Called for every expiring temporary effect, including city decals; active decals bypass the fix entirely
		void DetachThunk(RE::BSTempEffect* a_art)
		{
			a_art->Detach();
			g_over = {};
		}
	}

	Result Install()
	{
		const bool ae = REL::Module::IsAE(), vr = REL::Module::IsVR();
		const auto hooks = [&](const auto& a_each) {
			a_each(kUpdate, vr ? kUpdateHeadVR : ae ? kUpdateHeadAE : kUpdateHeadSE, &UpdateThunk, g_update);
			a_each(kStart, vr ? kStartHeadVR : kStartHead, &InTurn<g_start, void*>, g_start);
			a_each(kAdd, ae ? kAddHeadAE : kAddHeadSE, &AddThunk, g_add);
			a_each(kDispel, kDispelHead, &DispelThunk, g_dispel);
			a_each(kQueue, kQueueHead, &QueueThunk, g_queue);
			a_each(kAddict, vr ? kAddictHeadVR : ae ? kAddictHeadAE : kAddictHeadSE, &InTurn<g_addict, void*>, g_addict);
			a_each(kShow, kShowHead, &ShowThunk, g_show);
			if (!vr) {
				a_each(kKind, kKindHead, &InTurn<g_kind, int, void*>, g_kind);
				a_each(kVisit, kVisitHead, &VisitThunk, g_visit);
				a_each(kFree, kFreeHead, &FreeThunk, g_free);
			}
		};
		std::vector<std::uintptr_t> deletes, clears, detaches, destroys;
		// a_to: the call at the end of a_code goes there
		const auto find = [](auto& a_found, const REL::VariantID& a_in, std::size_t a_span, std::string_view a_code, const REL::VariantID* a_to = nullptr) {
			for (auto at = a_in.address(); at < a_in.address() + a_span; ++at) {
				if (Bytes(at, a_code.size()) == a_code && (!a_to || Rel32Target(at + a_code.size() - 1) == a_to->address())) {
					a_found.push_back(at);
				}
			}
		};
		if (!vr) {
			find(deletes, kRemove, 0x110, "\xE8"sv, &kDelete);
			find(deletes, kMove, 0x110, "\xE8"sv, &kDelete);
			find(deletes, kArtNode, 0x110, "\xE8"sv, &kDelete);  // a loader thread that restores an effect reads this list without a turn
			// mov qword ptr [node+8],0 / xor r8d,r8d / xor edx,edx / mov rcx,node / call, with the node in rsi and in rbx
			find(clears, kRemove, 0x110, "\x48\xC7\x46\x08\x00\x00\x00\x00\x45\x33\xC0\x33\xD2\x48\x8B\xCE\xE8"sv, &kClear);
			find(clears, kRemove, 0x110, "\x48\xC7\x43\x08\x00\x00\x00\x00\x45\x33\xC0\x33\xD2\x48\x8B\xCB\xE8"sv, &kClear);
		}
		find(detaches, kArt, 0x90, "\xFF\x90\x38\x01\x00\x00"sv);  // call [rax+138h]: BSTempEffect::Detach
		// mov edx,1 / mov rcx,rbx / call [rax+98h]: ActiveEffect's destructor, with the delete of its memory
		find(destroys, kTasks, 0x2000, "\xBA\x01\x00\x00\x00\x48\x8B\xCB\xFF\x90\x98\x00\x00\x00"sv);
		bool unknown = !vr && (deletes.size() < (ae ? 3 : 5) || clears.size() != 2), chained = false;
		unknown |= detaches.size() != 1 || destroys.size() != 1;
		hooks([&](const auto& a_id, std::string_view a_head, auto, auto&) {
			const auto state = EntryState(a_id.address(), a_head);
			unknown |= state == Entry::kUnknown;
			chained |= state == Entry::kHooked;
		});
		if (unknown) {
			return { Outcome::kFailed, "unexpected bytes in active-effect routines, nothing patched" };
		}
		std::string why;
		hooks([&](const auto& a_id, std::string_view a_head, auto a_thunk, auto& a_original) {
			if (why.empty()) {
				why = HookEntry(a_id.address(), a_head, a_thunk, a_original);
			}
		});
		if (!why.empty()) {
			return { Outcome::kFailed, why };
		}
		for (const auto site : clears) {
			REL::safe_fill(site, REL::NOP, 21);
		}
		for (const auto site : deletes) {
			SKSE::GetTrampoline().write_call<5>(site, DeleteThunk);
		}
		SKSE::GetTrampoline().write_call<6>(detaches[0], DetachThunk);
		SKSE::GetTrampoline().write_call<6>(destroys[0] + 8, DestroyThunk);
		const auto slot = [](const REL::VariantID& a_table, std::size_t a_slot, auto a_thunk, auto& a_original) {
			a_original = reinterpret_cast<decltype(a_thunk)>(REL::Relocation<std::uintptr_t>{ a_table }.write_vfunc(a_slot, a_thunk));
		};
		slot(RE::VTABLE_ModelReferenceEffect[0], 0x28, &ArtThunk<0>, g_art<0>);  // Update
		slot(RE::VTABLE_ShaderReferenceEffect[0], 0x28, &ArtThunk<1>, g_art<1>);
		slot(RE::VTABLE_SummonPlacementEffect[0], 0x28, &ArtThunk<2>, g_art<2>);
		slot(RE::VTABLE_CommandSummonedEffect[0], 0x14, &CommandThunk, g_command);  // Start
		slot(RE::VTABLE_FindEffectKeywordOnTargetFunctor[0], 1, &AcceptThunk<0>, g_accept<0>);
		slot(RE::VTABLE___ResetElapsedTimeMatchingEffects[0], 1, &AcceptThunk<1>, g_accept<1>);
		return { Outcome::kActive, std::format("serialized per-target active-effect updates with deferred node and effect reclamation{}", ChainNote(chained)) };
	}

	const bool kRegistered = Register({
		.key = "EffectListLock",
		.install = Install,
		.trampoline = HookSize(kUpdateHeadVR) + HookSize(kStartHead) + HookSize(kAddHeadSE) + HookSize(kDispelHead) +
	                  HookSize(kQueueHead) + HookSize(kKindHead) + HookSize(kVisitHead) + HookSize(kAddictHeadSE) +
	                  HookSize(kShowHead) + HookSize(kFreeHead) + 3 * kAbsJumpSize,
	});
}
