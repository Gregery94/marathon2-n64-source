// N64 port: which of the main menu's Cheats count in Versus (n64_cheats.h: n64_cheat_on)
#include "cseries.h"
#include "n64_cheats.h"
#include "n64_infection.h"
#include "n64_gun_game.h"
#include "n64_survival.h"
extern "C" int n64_demo;	// Misc/interface.cpp

bool n64_cheat_in_versus(int cheat)
{
	if (!(cheat & N64_CHEATS_VERSUS) || n64_survival_active || n64_demo) return false;	// (Survival has a score to beat; the menu's demo shows the game as it is)
	if (n64_gun_game) return !(cheat & (N64_CHEAT_WEAPONS | N64_CHEAT_DUAL));	// (it hands out the guns itself)
	if (n64_infection) return !(cheat & (N64_CHEAT_WEAPONS | N64_CHEAT_ONE_PUNCH));	// (Fat Kid and Predator too: whoever's after the others has only their fists, and what those do is the game's own)
	return true;
}
