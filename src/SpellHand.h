#pragma once

// in the favourites menu, with spells readied, the hovered spell's casting art in place of what's in its hand
namespace SpellHand
{
	void Update(RE::FavoritesMenu* menu, bool readied);
	void Clear();

	// each frame the world runs, ends any art the game only adds after the menu's closed
	void SweepClosed();
}
