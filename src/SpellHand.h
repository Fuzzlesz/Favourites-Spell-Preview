#pragma once

// in the favourites menu, with spells readied, the hovered spell's casting art in place of what's in its hand
namespace SpellHand
{
	void Update(RE::FavoritesMenu* menu, bool readied);
	void Clear();
}
