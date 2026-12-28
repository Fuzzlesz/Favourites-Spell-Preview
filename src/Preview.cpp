#include "Preview.h"

#include "API/FUCK_Camera.h"
#include "SpellHand.h"

namespace Preview
{
	namespace
	{
		// a session only so FUCK runs the art and physics while the menu pauses the game. the camera's left where the game has it, and the
		// menu keeps every click and key
		class Camera final : public FUCK::ICameraClient
		{
			void OnCameraUpdate(FUCK::CameraControlState& state, float) override
			{
				state.inputAllowed = false;
				state.cameraMoves  = false;
			}
		};

		Camera                  camera;
		FUCK::MenuEventListener listener;
		bool                    open = false;

		void Begin()
		{
			open = true;
			FUCK::CameraSessionOptions options;
			options.client = &camera;
			options.base   = FUCK::CameraBase::kOffset;
			options.flags  = FUCK::CameraSessionFlags::kRunEffects;
			options.flags |= FUCK::CameraSessionFlags::kNoTurning;
			options.flags |= FUCK::CameraSessionFlags::kNoKeyboard;
			options.flags |= FUCK::CameraSessionFlags::kRunPhysics;
			FUCK::BeginCameraSession(options);
		}

		void End()
		{
			if (!open) {
				return;
			}
			open = false;
			SpellHand::Clear();
			FUCK::EndCameraSession(&camera);
		}

		// runs every frame the menu's open, even while the game's paused
		struct AdvanceMovieHook
		{
			static void AdvanceMovie(RE::FavoritesMenu* a_this, float a_interval, std::uint32_t a_currentTime)
			{
				_AdvanceMovie(a_this, a_interval, a_currentTime);
				if (!open) {
					return;
				}
				// the hands keep moving while the menu pauses the game, on whichever body's shown
				auto*      player = RE::PlayerCharacter::GetSingleton();
				const bool paused = RE::UI::GetSingleton()->GameIsPaused();
				if (paused) {
					player->UpdateAnimation(a_interval);
				}
				SpellHand::Update(a_this, player->AsActorState()->IsWeaponDrawn());
				// and the art moved since, placed where it now is
				auto* view   = RE::PlayerCamera::GetSingleton();
				if (auto* body = paused ? player->Get3D(view && view->IsInFirstPerson()) : nullptr) {
					RE::NiUpdateData data{};
					body->Update(data);
				}
				FUCK::UpdateCamera(&camera, a_interval);
			}

			static void Install()
			{
				REL::Relocation<std::uintptr_t> vtbl{ RE::FavoritesMenu::VTABLE[0] };
				_AdvanceMovie = vtbl.write_vfunc(0x5, AdvanceMovie);
			}

			static inline REL::Relocation<decltype(AdvanceMovie)> _AdvanceMovie;
		};

		struct PlayerUpdateHook
		{
			static void Update(RE::PlayerCharacter* a_this, float a_delta)
			{
				_Update(a_this, a_delta);
				SpellHand::SweepClosed();
			}

			static void Install()
			{
				REL::Relocation<std::uintptr_t> vtbl{ RE::PlayerCharacter::VTABLE[0] };
				_Update = vtbl.write_vfunc(0xAD, Update);
			}

			static inline REL::Relocation<decltype(Update)> _Update;
		};

		// the game doesn't tell the player's animation graph about an equip while paused, so the hands wouldn't change till the menu closed.
		// let through while the menu's open, as the hands animate here. found by Menu Studio
		struct EquipNotifyHook
		{
			// the player's check before telling the graph, which is false while paused. CommonLib declares it void
			static bool CanNotify(RE::PlayerCharacter* a_this)
			{
				return open || _CanNotify(a_this);
			}

			static void Install()
			{
				REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE_PlayerCharacter[0] };
				_CanNotify = vtbl.write_vfunc(0xB3, CanNotify);
			}

			static inline REL::Relocation<decltype(CanNotify)> _CanNotify;
		};
	}

	void Install()
	{
		AdvanceMovieHook::Install();
		EquipNotifyHook::Install();
		PlayerUpdateHook::Install();
		listener = FUCK::MenuEventListener([](const char* menuName, bool opening) {
			if (!menuName || menuName != RE::FavoritesMenu::MENU_NAME) {
				return;
			}
			if (opening) {
				Begin();
			} else {
				End();
			}
		});
	}
}
