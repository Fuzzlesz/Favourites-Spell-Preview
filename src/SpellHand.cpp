#include "SpellHand.h"

namespace SpellHand
{
	    namespace
    {
        constexpr auto RIGHT_NODE   = "NPC R MagicNode [RMag]";
        constexpr auto LEFT_NODE    = "NPC L MagicNode [LMag]";
		constexpr auto RIGHT_HAND   = RE::FormID{ 0x13F42 };
		constexpr auto LEFT_HAND    = RE::FormID{ 0x13F43 };  // the LeftHand one, which a Vampire Lord's spells take
		constexpr auto EITHER_HAND  = RE::FormID{ 0x13F44 };
        constexpr auto BOTH_HANDS   = RE::FormID{ 0x13F45 };  // the BothHands equip slot, which ritual spells take
		constexpr int  WAKE_FRAMES  = 600;                    // to tell loaded art it's ready. art without a graph never hears
		constexpr int  FADE_FRAMES  = 30;                     // to keep a stopped spell's light on while the next one's art loads
		constexpr int  STRAY_FRAMES = 300;                    // to watch for art still being added as it's stopped
		constexpr auto AWAY         = 100000.0f;              // units a readied hand's own art's moved down, out of sight

		// a spell's art, ours while it replaces or adds to what's there
		struct Shown
		{
			RE::BGSArtObject*                                    art   = nullptr;
			bool                                                 right = false;    // the hands its art's in
			bool                                                 left  = false;
			bool                                                 begun = false;    // applied
			RE::TESObjectLIGH*                                   light = nullptr;  // its casting light, placed with it
			RE::NiPointer<RE::NiLight>                           lit;              // and as it's placed
			std::vector<RE::NiPointer<RE::ModelReferenceEffect>> effects;          // ours, as each is found among the player's
			std::vector<const RE::ModelReferenceEffect*>         before;           // the player's effects of that art from before ours
			int                                                  waking = 0;
		};
		Shown shown;    // the hovered spell's
		Shown kept[2];  // the spell in each hand, right then left, as the game's own art for it doesn't move while the menu pauses it

		template <class F>
		void ForEachShown(F&& func)
		{
			func(shown);
			func(kept[0]);
			func(kept[1]);
		}

		// the readied spell's own art, moved away while ours takes its place, and kept away from one spell hovered to the next
		struct Away
		{
			RE::NiPointer<RE::NiAVObject> object;
			RE::NiPoint3                  at;
			bool                          left;
		};
		std::vector<Away> hidden;

		bool IsAway(const Away& a_away)
		{
			const auto& now = a_away.object->local.translate;
			return now.x == a_away.at.x && now.y == a_away.at.y && now.z == a_away.at.z - AWAY;
		}

		// only what's still where it was moved, so the game's own changes since stand
		void Restore(bool a_right, bool a_left)
		{
			std::erase_if(hidden, [&](const Away& a_away) {
				if (!(a_away.left ? a_left : a_right)) {
					return false;
				}
				if (IsAway(a_away)) {
					a_away.object->local.translate = a_away.at;
				}
				return true;
			});
		}

		// art stopped before the game had added it, which turns up after and is stopped then, even once the menu's closed
		struct Stray
		{
			RE::BGSArtObject*                            art;
			std::vector<const RE::ModelReferenceEffect*> before;
			int                                          frames;
		};
		std::vector<Stray> strays;
		bool               closed = false;  // since Clear, till Update runs again

		RE::MagicItem* shownSpell = nullptr;
		bool           shownRight = false;  // the hands it's shown in
		bool           shownLeft  = false;
		bool           charged    = false;  // the game's own art in them, as ours is
		RE::MagicItem* keptSpell[2]{};

		// the hovered entry's spell or scroll, by the formId SKSE gives each entry, else the menu's own favourites by the list's index. SkyUI and
		// vanilla both have the list as itemList
		RE::MagicItem* GetHovered(RE::FavoritesMenu* menu)
		{
			auto* movie = menu ? menu->uiMovie.get() : nullptr;
			if (!movie) {
				return nullptr;
			}
			RE::GFxValue entry, formId;
			if (movie->GetVariable(&entry, "_root.MenuHolder.Menu_mc.itemList.selectedEntry") && entry.IsObject() &&
				entry.GetMember("formId", &formId) && formId.IsNumber()) {
				return RE::TESForm::LookupByID<RE::SpellItem>(static_cast<RE::FormID>(formId.GetNumber()));
			}
			RE::GFxValue index;
			if (!movie->GetVariable(&index, "_root.MenuHolder.Menu_mc.itemList.selectedIndex") || !index.IsNumber()) {
				return nullptr;
			}
			const auto& favorites = menu->GetRuntimeData().favorites;
			const auto  at        = index.GetNumber();
			if (at < 0.0 || at >= static_cast<double>(favorites.size())) {
				return nullptr;
			}
			auto* item = favorites[static_cast<std::uint32_t>(at)].item;
			return item ? item->As<RE::SpellItem>() : nullptr;
		}

		// the hand's magic node on the body shown, first person or third
		RE::NiAVObject* HandNode(bool left)
		{
			auto* camera = RE::PlayerCamera::GetSingleton();
			auto* body   = RE::PlayerCharacter::GetSingleton()->Get3D(camera && camera->IsInFirstPerson());
			return body ? body->GetObjectByName(left ? LEFT_NODE : RIGHT_NODE) : nullptr;
		}

		RE::EffectSetting* CostliestEffectOf(RE::MagicItem* spell)
		{
			auto* effect = spell ? spell->GetCostliestEffectItem() : nullptr;
			return effect ? effect->baseEffect : nullptr;
		}

		RE::BGSArtObject* CastingArtOf(RE::MagicItem* spell)
		{
			auto* effect = CostliestEffectOf(spell);
			return effect ? effect->data.castingArt : nullptr;
		}

		RE::FormID SlotOf(RE::MagicItem* spell)
		{
			auto* item = spell ? spell->As<RE::SpellItem>() : nullptr;
			auto* slot = item ? item->GetEquipSlot() : nullptr;
			return slot ? slot->GetFormID() : 0;
		}

		bool IsBothHands(RE::MagicItem* spell) { return SlotOf(spell) == BOTH_HANDS; }

		// a spell or scroll that's equipped in a hand, not a power or a shout
		RE::MagicItem* HandSpell(RE::MagicItem* spell)
		{
			const auto slot = SlotOf(spell);
			return slot == LEFT_HAND || slot == RIGHT_HAND || slot == EITHER_HAND || slot == BOTH_HANDS ? spell : nullptr;
		}

		template <class F>
		void ForEachOfPlayer(F&& func)
		{
			auto* lists = RE::ProcessLists::GetSingleton();
			if (!lists) {
				return;
			}
			const auto handle = RE::PlayerCharacter::GetSingleton()->CreateRefHandle();
			lists->ForEachModelEffect([&](RE::ModelReferenceEffect* effect) {
				if (effect->target == handle && !effect->finished) {
					func(effect);
				}
				return RE::BSContainer::ForEachResult::kContinue;
			});
		}

		bool IsOwn(const RE::ModelReferenceEffect* effect)
		{
			bool own = false;
			ForEachShown([&](const Shown& a_shown) {
				own = own || std::ranges::any_of(a_shown.effects, [&](const auto& one) { return one.get() == effect; });
			});
			return own;
		}

		// our art or its light, which stays where it is
		bool IsOurs(const RE::NiAVObject* object)
		{
			bool ours = false;
			ForEachShown([&](const Shown& a_shown) {
				ours = ours || object == a_shown.lit.get() ||
				       std::ranges::any_of(a_shown.effects, [&](const auto& one) { return one->artObject3D.get() == object; });
			});
			return ours;
		}

		// what's shown in a hand, the hovered spell or the one kept there
		Shown* CoverOf(bool left)
		{
			if (left ? shown.left : shown.right) {
				return &shown;
			}
			auto& one = kept[left ? 1 : 0];
			return (left ? one.left : one.right) ? &one : nullptr;
		}

		bool IsLoaded(const Shown& a_shown)
		{
			const std::size_t wanted = std::size_t{ a_shown.right } + std::size_t{ a_shown.left };
			return wanted > 0 && a_shown.effects.size() == wanted &&
			       std::ranges::all_of(a_shown.effects, [](const auto& own) { return own->artObject3D != nullptr; });
		}

		// ours are the ones of its art that weren't there before it was applied, which may only turn up once the game's added them
		void FindOwn(Shown& a_shown)
		{
			const std::size_t wanted = std::size_t{ a_shown.right } + std::size_t{ a_shown.left };
			if (!a_shown.begun || a_shown.effects.size() >= wanted) {
				return;
			}
			ForEachOfPlayer([&](RE::ModelReferenceEffect* effect) {
				if (a_shown.effects.size() < wanted && effect->artObject == a_shown.art && !IsOwn(effect) &&
					std::ranges::find(a_shown.before, effect) == a_shown.before.end()) {
					a_shown.effects.emplace_back(effect);
				}
			});
		}

		// any new art of a stopped one's that isn't ours. it may not have been added yet as it stopped, and the game can add one twice
		void Sweep()
		{
			if (strays.empty()) {
				return;
			}
			ForEachOfPlayer([](RE::ModelReferenceEffect* effect) {
				if (IsOwn(effect)) {
					return;
				}
				for (const auto& stray : strays) {
					if (effect->artObject == stray.art && std::ranges::find(stray.before, effect) == stray.before.end()) {
						effect->finished = true;
						return;
					}
				}
			});
			std::erase_if(strays, [](Stray& stray) { return --stray.frames <= 0; });
		}

		// swept each frame till there's nothing left to watch for, as the menu's own updates stop with it
		void SweepLater()
		{
			SKSE::GetTaskInterface()->AddTask([] {
				// the menu's open again, which sweeps in step with its own art. swept between, a new art's just applied would be taken
				// for a stray before it's found as its own
				if (!closed) {
					return;
				}
				Sweep();
				if (!strays.empty()) {
					SweepLater();
				}
			});
		}

		// a stopped spell's light, kept on till the next one's is, so the hand doesn't go dark between them while its art loads
		struct Fading
		{
			RE::NiPointer<RE::NiLight> lit;
			int                        frames;
		};
		std::vector<Fading> fading;

		void RemoveLight(RE::NiPointer<RE::NiLight>& lit)
		{
			if (!lit) {
				return;
			}
			if (auto& scene = RE::BSShaderManager::State::GetSingleton().shadowSceneNode[0]) {
				scene->RemoveLight(lit.get());
			}
			if (auto* parent = lit->parent) {
				parent->DetachChild(lit.get());
			}
			lit.reset();
		}

		void StopArt(Shown& a_shown)
		{
			FindOwn(a_shown);
			for (const auto& own : a_shown.effects) {
				own->finished = true;
			}
			if (a_shown.begun) {
				strays.push_back({ a_shown.art, std::move(a_shown.before), STRAY_FRAMES });
			}
			if (a_shown.lit) {
				fading.push_back({ std::move(a_shown.lit), FADE_FRAMES });
			}
			a_shown = {};
		}

		// on the magic node of each hand it's in
		void StartArt(Shown& a_shown)
		{
			auto* player  = RE::PlayerCharacter::GetSingleton();
			auto* right   = a_shown.right ? HandNode(false) : nullptr;
			auto* left    = a_shown.left ? HandNode(true) : nullptr;
			a_shown.right = right != nullptr;
			a_shown.left  = left != nullptr;
			if (!right && !left) {
				a_shown = {};
				return;
			}

			// what's still to come of this art from before stays a stray, swept once ours are found, as taking it for ours as well would
			// leave as many again unfound, held up in neither hand. two hands' worth for a spell held in both
			ForEachOfPlayer([&](RE::ModelReferenceEffect* effect) {
				if (effect->artObject == a_shown.art) {
					a_shown.before.push_back(effect);
				}
			});
			for (auto* node : { right, left }) {
				if (node) {
					player->ApplyArtObject(a_shown.art, -1.0f, nullptr, false, false, node);
				}
			}
			a_shown.begun  = true;
			a_shown.waking = WAKE_FRAMES;
		}

		std::vector<RE::NiNode*> HungFrom(bool left)
		{
			std::vector<RE::NiNode*> nodes;
			const auto add = [&](RE::NiAVObject* a_object) {
				auto* node = a_object ? a_object->AsNode() : nullptr;
				if (node && std::ranges::find(nodes, node) == nodes.end()) {
					nodes.push_back(node);
				}
			};
			add(HandNode(left));
			const auto source = left ? RE::MagicSystem::CastingSource::kLeftHand : RE::MagicSystem::CastingSource::kRightHand;
			if (auto* caster = static_cast<RE::ActorMagicCaster*>(RE::PlayerCharacter::GetSingleton()->GetMagicCaster(source))) {
				add(caster->magicNode);
			}
			return nodes;
		}

		// the readied spell's own art, which the game can add again as it changes state, so any it adds are moved away each frame too. a
		// hand's first moved once ours are there to take its place, so they're never taken for theirs, and the readied art isn't gone
		// before ours shows, then kept away till nothing of ours is in it, so it doesn't come back between one spell hovered and the next
		void HideReadied()
		{
			ForEachShown([](Shown& a_shown) { FindOwn(a_shown); });
			Restore(!CoverOf(false), !CoverOf(true));

			for (const bool left : { false, true }) {
				const auto* cover = CoverOf(left);
				if (!cover) {
					continue;
				}
				const bool ready = IsLoaded(*cover);
				// the hand's magic node, and the caster's own, which the game may hang the readied art from on the other body
				for (auto* hung : HungFrom(left)) {
					// moved far below rather than hidden or shrunk, as the game hides and shows the art and its parts itself (its glows by their
					// sequences), and its glows face the camera whatever their scale. its light goes with it
					for (const auto& child : hung->GetChildren()) {
						if (!child || IsOurs(child.get())) {
							continue;
						}
						// again if the game's placed it since
						auto away = std::ranges::find(hidden, child.get(), [](const Away& a_away) { return a_away.object.get(); });
						if (away == hidden.end() && !ready) {
							continue;  // ours may be among what's new
						}
						if (away == hidden.end()) {
							away = hidden.insert(hidden.end(), Away{ child, child->local.translate, left });
						} else if (!IsAway(*away)) {
							away->at = child->local.translate;
						} else {
							continue;
						}
						child->local.translate.z -= AWAY;
					}
				}
			}
		}

		// off once a light that's coming is on, or straight away with none coming
		void FadeLights(bool a_now)
		{
			bool waiting = false;
			ForEachShown([&](const Shown& a_shown) { waiting = waiting || (a_shown.art && a_shown.light && !a_shown.lit); });
			waiting = waiting && !a_now;
			for (auto& one : fading) {
				if (!waiting || --one.frames <= 0) {
					RemoveLight(one.lit);
				}
			}
			std::erase_if(fading, [](const Fading& one) { return !one.lit; });
		}

		// the art's graph waits in its intro, dim, until it's told the spell's ready, which it can only be once the art's loaded. its hand
		// only matters to the graph's way in, which the right hand's event takes for either
		void Wake(Shown& a_shown)
		{
			if (a_shown.waking <= 0) {
				return;
			}
			FindOwn(a_shown);

			// its light on its own art, once that's loaded, so it comes and goes with it. hung from the hand, it went on the readied art's
			// light node, and out of sight with it
			if (a_shown.light && !a_shown.lit) {
				for (const auto& own : a_shown.effects) {
					if (auto* node = own->artObject3D ? own->artObject3D->AsNode() : nullptr) {
						a_shown.lit.reset(a_shown.light->GenDynamic(RE::PlayerCharacter::GetSingleton(), node, false, true, false));
						break;
					}
				}
			}

			const std::size_t wanted = std::size_t{ a_shown.right } + std::size_t{ a_shown.left };
			bool              told   = a_shown.effects.size() == wanted;
			for (const auto& own : a_shown.effects) {
				told = own->artObject3D && own->NotifyAnimationGraph("MRh_SpellReady_Event") && told;
			}
			a_shown.waking = told ? 0 : a_shown.waking - 1;
		}

		// whether a hand holds a spell, which readied is the only hand the art's shown in, not a weapon's or an empty fist
		bool HoldsSpell(bool left)
		{
			auto* object = RE::PlayerCharacter::GetSingleton()->GetEquippedObject(left);
			return object && object->As<RE::MagicItem>();
		}

		// a hand a one-hand spell's kept to can show it holding a spell or nothing, as a Vampire Lord's left, whose spells can be taken off
		bool IsFreeFor(bool left)
		{
			auto* object = RE::PlayerCharacter::GetSingleton()->GetEquippedObject(left);
			return !object || object->As<RE::MagicItem>();
		}

		// readied, the left hand's the one spells are shown in when the spell's equipped there and not in the right, or when it holds a
		// spell and the right doesn't, as with a weapon or nothing in the right
		bool IsInLeftHand(RE::MagicItem* spell)
		{
			if (const auto slot = SlotOf(spell); slot == LEFT_HAND || slot == RIGHT_HAND) {
				return slot == LEFT_HAND;
			}
			auto*      player = RE::PlayerCharacter::GetSingleton();
			auto*      left   = player->GetEquippedObject(true);
			auto*      right  = player->GetEquippedObject(false);
			const bool magic  = left && left->As<RE::MagicItem>() && !(right && right->As<RE::MagicItem>());
			return spell && right != spell && (left == spell || magic);
		}

		// it takes the place of the spell in its hand, never a weapon's or an empty fist, even when it's the same art, as one just equipped
		// isn't readied till the game runs again. both hands for a spell held in both. nothing for what isn't a spell
		void Show(RE::MagicItem* spell)
		{
			const bool both   = IsBothHands(spell);
			auto*      art    = CastingArtOf(spell);
			const bool inLeft = !both && IsInLeftHand(spell);
			const auto slot   = SlotOf(spell);
			bool       left   = HoldsSpell(true) && (both || inLeft);
			bool       right  = HoldsSpell(false) && (both || !left);
			if (slot == LEFT_HAND || slot == RIGHT_HAND) {
				left  = slot == LEFT_HAND && IsFreeFor(true);
				right = slot == RIGHT_HAND && IsFreeFor(false);
			}
			right             = art && right;
			left              = art && left;

			// kept as it is while it's in the same hands, as an equip that changes nothing about it
			if (spell == shownSpell && right == shownRight && left == shownLeft) {
				return;
			}
			StopArt(shown);
			shownSpell = spell;
			shownRight = right;
			shownLeft  = left;
			if (right || left) {
				shown.art   = art;
				shown.right = right;
				shown.left  = left;
				shown.light = CostliestEffectOf(spell)->data.light;  // as the hand's own light is moved away with its art
			}
		}

		// the spell in a hand, ours in place of the game's while the hovered spell isn't there, as the game's own art stays still while
		// the menu pauses it, and one equipped meanwhile stays dim till the game runs again
		void Keep(bool a_readied)
		{
			auto* player = RE::PlayerCharacter::GetSingleton();
			for (const bool left : { false, true }) {
				const int  hand    = left ? 1 : 0;
				auto*      object  = player->GetEquippedObject(left);
				auto*      spell   = object ? object->As<RE::MagicItem>() : nullptr;
				auto*      art     = CastingArtOf(spell);
				const bool covered = left ? shownLeft : shownRight;
				auto*      want    = a_readied && art && !covered ? spell : nullptr;
				if (want == keptSpell[hand]) {
					continue;
				}
				StopArt(kept[hand]);
				keptSpell[hand] = want;
				if (want) {
					auto& one = kept[hand];
					one.art   = art;
					one.right = !left;
					one.left  = left;
					one.light = CostliestEffectOf(want)->data.light;
				}
			}
		}

		// readied, the game's own art in a hand holding a spell is held charged as ours is, told each frame so a spell equipped meanwhile
		// is too, and let go as the menu closes. its graph takes the event of the hand it's in, unlike ours
		void Charge(bool a_charge)
		{
			if (!a_charge && !charged) {
				return;
			}
			charged      = a_charge;
			auto* player = RE::PlayerCharacter::GetSingleton();
			for (const bool left : { false, true }) {
				const auto source = left ? RE::MagicSystem::CastingSource::kLeftHand : RE::MagicSystem::CastingSource::kRightHand;
				auto*      caster = static_cast<RE::ActorMagicCaster*>(player->GetMagicCaster(source));
				if (caster && (!a_charge || HoldsSpell(left))) {
					const auto* event = left ? (a_charge ? "MLh_SpellReady_Event" : "MLh_Equipped_Event") :
											   (a_charge ? "MRh_SpellReady_Event" : "MRh_Equipped_Event");
					caster->NotifyAnimationGraph(event);
				}
			}
		}
	}

	void Update(RE::FavoritesMenu* menu, bool readied)
	{
		closed = false;
		Show(readied ? HandSpell(GetHovered(menu)) : nullptr);
		Keep(readied);
		ForEachShown([](Shown& a_shown) {
			if (a_shown.art && !a_shown.begun) {
				StartArt(a_shown);
			}
		});
		Charge(readied);
		HideReadied();
		ForEachShown([](Shown& a_shown) { Wake(a_shown); });
		FadeLights(false);
		Sweep();
	}

	void Clear()
	{
		ForEachShown([](Shown& a_shown) { StopArt(a_shown); });
		FadeLights(true);
		Restore(true, true);
		Charge(false);
		closed = true;
		SweepLater();
		shownSpell   = nullptr;
		shownRight   = false;
		shownLeft    = false;
		keptSpell[0] = nullptr;
		keptSpell[1] = nullptr;
	}
}
